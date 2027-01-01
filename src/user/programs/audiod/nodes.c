/*
 * nodes.c - audiod's graph, and the nodes other programs add to it.
 *
 * A program's node is run by the graph like any other, but its work is done
 * elsewhere: run_guest() takes what the program made of the block before,
 * hands it the new block and goes on. So nothing here ever waits for a
 * program; refill() in audiod.c gives them time where there is some.
 */
#include "nodes.h"
#include "audiorule.h"
#include "mic.h"
#include "users.h"
#include "rat.h"

_Static_assert(AG_BLOCK_MAX == AUDIO_BLOCK && AG_NODES_MAX == AUDIO_NODES_MAX &&
               AG_PORTS_MAX == AUDIO_PORTS_MAX && AG_LINKS_MAX == AUDIO_LINKS_MAX &&
               AUDIO_RULE_SYSTEM == AUDIO_SYSTEM, "the graph and the protocol must agree");

#define PAGES(n) (((n) + 4095) & ~(uint64_t)4095)
#define ASLEEP 16               /* late so many times in a row: not waited for */

/* Times worked on blocks: this second's so far, and the last full one's. */
struct work {
    uint64_t sum, most;         /* ns */
    uint32_t count;
    uint32_t average, peak;     /* us */
};

struct node {
    uint32_t id;                /* 0: none */
    uint32_t uid;
    uint64_t pid;               /* 0: audiod's own */
    struct audio_node_memory *mem;      /* a program's: shared with it */
    float *out;                 /* our copy of its outputs, `out_size` bytes */
    uint64_t out_size;
    uint32_t delay, late, late_now;   /* late_now: in a row, up to now */
    uint64_t asked;             /* the block it was given last */
    int      by_call;           /* AUDIO_BY_CALL: no messages, and ... */
    uint64_t waiter;            /* ... the thread waiting for a block, or 0 */
    uint64_t urgent;            /* the thread we made urgent, or 0 */
    uint64_t helper[AUDIO_HELPERS_MAX];     /* processes that are urgent with it */
    int      helpers;
    struct work work;
    int64_t  last_late;
};

static struct audiograph graph;
static struct node nodes[AG_NODES_MAX];     /* by the graph's own numbers */
static uint32_t next_id = 1;
static int programs = -1, card = -1, mic = -1;

static uint64_t block, frame;               /* the next block's number and first frame */
static int64_t heard_at;
static uint32_t rate;
static struct audio_transport transport = { 0, 120000, 0 };

/* The links of the card and the microphone while these are away, by the nodes'
   numbers; theirs, which change, are CARD and MIC here. */
#define CARD 0xFFFFFFFE
#define MIC  0xFFFFFFFF
static struct kept { uint32_t from, out, to, in; } kept[AG_LINKS_MAX];
static int kept_count;

static struct work own;                     /* audiod's, on whole blocks */
static struct audio_top_event events[AUDIO_EVENTS_MAX];     /* a ring */
static uint32_t event_count;                /* ever */

static void worked(struct work *w, uint64_t ns)
{
    if (ns > 10000000000ull)
        ns = 10000000000ull;                /* a program says it: nothing wild */
    w->sum += ns;
    w->count++;
    if (ns > w->most)
        w->most = ns;
}

static void next_second(struct work *w)
{
    w->average = w->count ? (uint32_t)(w->sum / w->count / 1000) : 0;
    w->peak = (uint32_t)(w->most / 1000);
    w->sum = w->most = w->count = 0;
}

static void event(uint32_t id, const char *name)
{
    struct audio_top_event *e = &events[event_count++ % AUDIO_EVENTS_MAX];
    memset(e, 0, sizeof *e);
    e->time = sys_clock();
    e->id = id;
    for (int i = 0; name[i] && i < AUDIO_NAME_MAX - 1; i++)
        e->name[i] = name[i];
}

void nodes_dropout(void)
{
    event(0, "");
}

/* Node n had nothing to give for a block; the first of several is an event. */
static void was_late(struct node *n)
{
    n->late++;
    n->last_late = sys_clock();
    if (n->late_now++ == 0)
        event(n->id, graph.nodes[n - nodes].name);
}

static int find(uint32_t id)
{
    for (int n = 0; id && n < AG_NODES_MAX; n++)
        if (nodes[n].id == id)
            return n;
    return -1;
}

static void enter(int n, uint32_t uid, uint64_t pid)
{
    memset(&nodes[n], 0, sizeof nodes[n]);
    nodes[n].id = next_id++;
    nodes[n].uid = uid;
    nodes[n].pid = pid;
}

static void answer_waiter(struct node *n, int64_t status)
{
    struct audio_reply rp;
    if (!n->waiter)
        return;
    memset(&rp, 0, sizeof rp);
    rp.status = status;
    sys_reply(RAT_REPLY_TO_THREAD | n->waiter, &rp, sizeof rp);
    n->waiter = 0;
}

/* ---- audiod's own ------------------------------------------------------------ */

void nodes_init(ag_process run, float *out)
{
    ag_init(&graph);
    programs = ag_add(&graph, "Programs", 0, 2, 0, out, run, 0);
    enter(programs, AUDIO_SYSTEM, 0);
    for (uint32_t c = 0; c < 2; c++) {
        kept[c].from = nodes[programs].id;
        kept[c].to = CARD;
        kept[c].out = kept[c].in = c;
    }
    kept_count = 2;
}

static uint32_t name_of(int n)
{
    return n == card ? CARD : n == mic ? MIC : nodes[n].id;
}

static int named(uint32_t name)
{
    return name == CARD ? card : name == MIC ? mic : find(name);
}

/* Node n, one of these two, goes: its links are kept for the next one. */
static void keep_links(int n)
{
    for (int l = 0; l < AG_LINKS_MAX; l++) {
        const struct ag_link *k = &graph.links[l];
        if (k->used && (k->to == n || k->from == n) && kept_count < AG_LINKS_MAX)
            kept[kept_count++] = (struct kept){ name_of(k->from), k->out, name_of(k->to), k->in };
    }
    ag_remove(&graph, n);
    nodes[n].id = 0;
}

/* ... and comes: it gets them back, but not those of nodes that have ended
   meanwhile. A link between these two waits for the second. */
static void restore_links(void)
{
    int left = 0;
    for (int k = 0; k < kept_count; k++) {
        struct kept e = kept[k];
        int from = named(e.from), to = named(e.to);
        if (from >= 0 && to >= 0)
            ag_link(&graph, from, e.out, to, e.in);
        else if ((from < 0 && e.from >= CARD) || (to < 0 && e.to >= CARD))
            kept[left++] = e;
    }
    kept_count = left;
}

/* Which of the card's inputs have a link: a bit each. */
static uint32_t card_heard(void)
{
    uint32_t heard = 0;
    for (int l = 0; l < AG_LINKS_MAX; l++)
        if (graph.links[l].used && graph.links[l].to == card)
            heard |= 1u << graph.links[l].in;
    return heard;
}

/* The card's inputs in `before` that have lost their last link hear Programs
   again. */
static void card_mend(uint32_t before)
{
    uint32_t lost = before & ~card_heard();
    for (uint32_t c = 0; c < 2; c++)
        if (lost & (1u << c))
            ag_link(&graph, programs, c, card, c);
}

int nodes_card_add(const char *name, float *in, float *out, ag_process run, uint32_t card_rate)
{
    card = ag_add(&graph, name, 2, 2, in, out, run, 0);
    if (card < 0)
        return card;
    enter(card, AUDIO_SYSTEM, 0);
    rate = card_rate;
    uint32_t before = 0;
    for (int k = 0; k < kept_count; k++)
        if (kept[k].to == CARD)
            before |= 1u << kept[k].in;
    restore_links();
    card_mend(before);
    return 0;
}

void nodes_card_remove(void)
{
    if (card < 0)
        return;
    keep_links(card);
    card = -1;
}

int nodes_mic_add(float *out, ag_process run)
{
    mic = ag_add(&graph, AUDIO_MIC_NAME, 0, 2, 0, out, run, 0);
    if (mic < 0)
        return mic;
    enter(mic, AUDIO_SYSTEM, 0);
    restore_links();
    return 0;
}

void nodes_mic_remove(void)
{
    if (mic < 0)
        return;
    keep_links(mic);
    mic = -1;
}

int nodes_mic_heard(void)
{
    for (int l = 0; l < AG_LINKS_MAX; l++)
        if (mic >= 0 && graph.links[l].used && graph.links[l].from == mic)
            return 1;
    return 0;
}

void nodes_mic_late(int late)
{
    if (late)
        was_late(&nodes[mic]);
    else
        nodes[mic].late_now = 0;
}

/* ---- Programs' nodes ----------------------------------------------------------- */

static int finished(const struct node *n)
{
    return __atomic_load_n(&n->mem->done, __ATOMIC_ACQUIRE) == n->asked;
}

/* Its program hears that there is a block. */
static void tell(struct node *n)
{
    if (n->by_call) {
        answer_waiter(n, 0);                /* nobody waits: its next call sees the block */
        return;
    }
    struct rat_message msg;
    memset(&msg, 0, sizeof msg);
    msg.type = AUDIO_MSG_BLOCK;
    memcpy(msg.data, &n->id, sizeof n->id);
    sys_send(n->pid, &msg);                 /* its mailbox is full: it will see the block all the same */
}

static void run_guest(void *context, const float *in, float *out, uint32_t frames)
{
    struct node *n = context;
    struct audio_node_memory *m = n->mem;
    (void)in;                               /* it is in m already: see add() */

    if (n->asked && finished(n)) {
        const float *made = m->data + graph.nodes[n - nodes].ins * AUDIO_BLOCK;
        memcpy(out, made, n->out_size);
        n->late_now = 0;
        worked(&n->work, m->took);
    } else {
        memset(out, 0, n->out_size);
        if (n->asked)                       /* nothing was asked before the first block */
            was_late(n);
    }

    m->frame = frame;
    m->time = heard_at;
    m->frames = frames;
    m->rate = rate;
    m->transport = transport;
    n->asked = block;
    __atomic_store_n(&m->block, block, __ATOMIC_RELEASE);
    tell(n);
}

int nodes_busy(void)
{
    for (int i = 0; i < AG_NODES_MAX; i++)
        if (nodes[i].id && nodes[i].mem && nodes[i].asked && nodes[i].late_now < ASLEEP &&
            !finished(&nodes[i]))
            return 1;
    return 0;
}

void nodes_run(int64_t heard)
{
    block++;
    heard_at = heard;
    int64_t began = sys_clock();
    ag_run(&graph, AUDIO_BLOCK);
    worked(&own, (uint64_t)(sys_clock() - began));
    static uint32_t since;
    since += AUDIO_BLOCK;
    if (since >= rate) {
        since = 0;
        next_second(&own);
        for (int i = 0; i < AG_NODES_MAX; i++)
            next_second(&nodes[i].work);
    }
    frame += AUDIO_BLOCK;
    if (transport.playing)
        transport.position += AUDIO_BLOCK;
}

/* The thread that works on a node's blocks goes before others (docs/smp.md,
   "Urgent threads"). It is urgent as long as it is the node's; the kernel
   limits how long it may compute. */
static void set_urgent(struct node *n, uint64_t tid)
{
    if (n->urgent == tid)
        return;
    if (n->urgent)
        sys_procctl(RAT_PROC_SETRT, n->urgent, 0);
    if (tid)
        sys_procctl(RAT_PROC_SETRT, tid, AUDIO_RT_NODE);
    n->urgent = tid;
}

/* A process a node's thread waits for in every block, such as one that an
   effect runs in: it must not wait behind busy programs either. */
static int helps(const struct node *n, uint64_t pid)
{
    for (int h = 0; h < n->helpers; h++)
        if (n->helper[h] == pid)
            return 1;
    return 0;
}

/* Whose process it is, or -1. */
static int64_t owner(uint64_t pid)
{
    static struct rat_procinfo all[RAT_PROCSTAT_MAX];
    struct rat_procstat st = { .buffer = (uint64_t)all, .max = RAT_PROCSTAT_MAX };
    if (sys_procstat(&st) < 0)
        return -1;
    for (uint64_t i = 0; i < st.count; i++)
        if (all[i].pid == pid && all[i].state == 0)
            return all[i].uid;
    return -1;
}

static int64_t add_helper(uint64_t client, uint32_t uid, uint32_t id, uint64_t pid)
{
    int i = find(id);
    if (i < 0)
        return RAT_ENOENT;
    struct node *n = &nodes[i];
    if (!n->mem || n->pid != client)
        return RAT_EPERM;
    if (!n->by_call || !pid)                /* (0 would be ourselves) */
        return RAT_EINVAL;
    if (helps(n, pid))
        return 0;
    /* We hear of its end from here on, so its number is not another's while
       it stands in the list. */
    int64_t whose, r;
    if (sys_watch(pid) < 0 || (whose = owner(pid)) < 0)
        return RAT_ENOPROC;
    if (whose != uid)
        return RAT_EPERM;
    if (n->helpers == AUDIO_HELPERS_MAX)
        return RAT_EFULL;
    if ((r = sys_procctl(RAT_PROC_SETRT, pid, AUDIO_RT_NODE)) < 0)
        return r;
    n->helper[n->helpers++] = pid;
    return 0;
}

static void drop_helpers(struct node *n)
{
    while (n->helpers) {
        uint64_t pid = n->helper[--n->helpers];
        int other = 0;                      /* it may help another node, too */
        for (int i = 0; i < AG_NODES_MAX; i++)
            other |= nodes[i].id && helps(&nodes[i], pid);
        if (!other)
            sys_procctl(RAT_PROC_SETRT, pid, 0);
    }
}

static void drop(int i)
{
    struct node *n = &nodes[i];
    uint32_t before = card >= 0 ? card_heard() : 0;
    ag_remove(&graph, i);
    card_mend(before);
    set_urgent(n, 0);
    drop_helpers(n);
    answer_waiter(n, RAT_ENOENT);
    sys_shm_unmap((uint64_t)n->mem);
    if (n->out)
        sys_munmap((uint64_t)n->out, PAGES(n->out_size));
    n->id = 0;
    n->mem = 0;
}

void nodes_ended(uint64_t pid)
{
    for (int i = 0; i < AG_NODES_MAX; i++)
        for (int h = 0; h < nodes[i].helpers; h++)
            if (nodes[i].helper[h] == pid)
                nodes[i].helper[h--] = nodes[i].helper[--nodes[i].helpers];
    for (int i = 0; i < AG_NODES_MAX; i++)
        if (nodes[i].id && nodes[i].mem && nodes[i].pid == pid)
            drop(i);
}

/* A name is shown on terminals and in windows: no control characters. */
static int name_ok(const char *name)
{
    if (!name[0] || (name[0] >= '0' && name[0] <= '9'))     /* digits: a node's number */
        return 0;
    for (; *name; name++)
        if ((unsigned char)*name < ' ' || *name == 0x7F || *name == ':')
            return 0;
    return 1;
}

static void add(uint64_t client, uint32_t uid, const struct audio_graph_request *rq,
                struct audio_reply *rp)
{
    rp->status = RAT_EINVAL;
    if (!name_ok(rq->name) || rq->ins > AUDIO_PORTS_MAX || rq->outs > AUDIO_PORTS_MAX ||
        rq->ins + rq->outs == 0 || rq->delay > AUDIO_DELAY_MAX || rq->command > AUDIO_BY_CALL)
        return;
    int its = 0;
    for (int i = 0; i < AG_NODES_MAX; i++)
        its += nodes[i].id && nodes[i].mem && nodes[i].pid == client;
    int used = 0;
    for (int i = 0; i < AG_NODES_MAX; i++)
        used += nodes[i].id != 0;
    rp->status = RAT_EFULL;                 /* two places are the card's and the microphone's */
    if (its == AUDIO_NODES_EACH || used + (card < 0) + (mic < 0) >= AG_NODES_MAX)
        return;

    uint64_t port = AUDIO_BLOCK * sizeof(float);
    struct rat_shm shm;
    rp->status = sys_shm_create(sizeof(struct audio_node_memory) + (rq->ins + rq->outs) * port, &shm);
    if (rp->status < 0)
        return;
    struct audio_node_memory *mem = (struct audio_node_memory *)shm.address;
    int64_t out = rq->outs ? sys_mmap(0, PAGES(rq->outs * port)) : 0;
    if (out < 0 || (rp->status = sys_shm_grant(shm.id, client, 0)) < 0) {
        if (out < 0)
            rp->status = out;
        else if (out)
            sys_munmap((uint64_t)out, PAGES(rq->outs * port));
        sys_shm_unmap(shm.address);
        return;
    }

    /* Its inputs are added up in the shared memory itself. The program can
       write there too, but only it hears them. */
    int n = ag_add(&graph, rq->name, rq->ins, rq->outs, mem->data, (float *)out, run_guest, 0);
    enter(n, uid, client);
    graph.nodes[n].context = &nodes[n];
    nodes[n].mem = mem;
    nodes[n].out = (float *)out;
    nodes[n].out_size = rq->outs * port;
    nodes[n].delay = rq->delay;
    nodes[n].by_call = rq->command == AUDIO_BY_CALL;
    sys_watch(client);
    rp->status = 0;
    rp->stream = nodes[n].id;
    rp->frames = AUDIO_BLOCK;
    rp->shm_id = shm.id;
}

/* ---- Calls ----------------------------------------------------------------------- */

static int in_group(uint32_t uid)
{
    static struct users_entry all[64];
    int n = users_list(all, 64);
    for (int i = 0; i < n; i++)
        if (all[i].uid == uid)
            return users_member(AUDIO_GROUP, all[i].name);
    return 0;
}

/* Is the user in the group audio? The answer is in files, and while audiod
   waits for them it makes no sound. So an answer counts for ten seconds, and
   root, who may do everything, is not looked up. */
static int member(uint32_t uid)
{
    static struct { uint32_t uid; int is; int64_t until; } known[8];
    static uint32_t next;
    if (uid == RAT_ROOT_UID)
        return 1;
    int64_t now = sys_clock();
    for (int i = 0; i < 8; i++)
        if (known[i].uid == uid && now < known[i].until)
            return known[i].is;
    int is = in_group(uid), k = -1;
    for (int i = 0; i < 8; i++)
        if (known[i].uid == uid)
            k = i;                          /* an old answer: replaced */
    if (k < 0)
        k = (int)(next++ % 8);
    known[k].uid = uid;
    known[k].is = is;
    known[k].until = now + 10000000000;
    return is;
}

static int64_t change_link(uint32_t uid, const struct audio_graph_request *rq)
{
    int from = find(rq->from), to = find(rq->to);
    if (from < 0 || to < 0)
        return RAT_ENOENT;
    if (!audio_may_link(uid, member(uid), nodes[from].uid, nodes[to].uid))
        return RAT_EPERM;
    int r = rq->op == AUDIO_LINK ? ag_link(&graph, from, rq->out, to, rq->in)
                                 : ag_unlink(&graph, from, rq->out, to, rq->in);
    return r == 0 ? 0 : r == AG_ELOOP ? RAT_ELOOP : r == AG_EEXIST ? RAT_EEXIST
         : r == AG_EFULL ? RAT_EFULL : RAT_EINVAL;
}

static int64_t change_transport(uint32_t uid, const struct audio_graph_request *rq)
{
    if (rq->command == AUDIO_T_GET)
        return 0;
    if (uid != RAT_ROOT_UID && !member(uid))
        return RAT_EPERM;
    switch (rq->command) {
    case AUDIO_T_PLAY:
        transport.playing = 1;
        return 0;
    case AUDIO_T_STOP:
        transport.playing = 0;
        return 0;
    case AUDIO_T_LOCATE:
        transport.position = rq->value;
        return 0;
    case AUDIO_T_TEMPO:
        if (rq->value < AUDIO_TEMPO_MIN || rq->value > AUDIO_TEMPO_MAX)
            return RAT_EINVAL;
        transport.tempo = (uint32_t)rq->value;
        return 0;
    }
    return RAT_EINVAL;
}

static void describe(struct audio_graph *g)
{
    memset(g, 0, sizeof *g);
    g->transport = transport;
    for (int i = 0; i < AG_NODES_MAX; i++) {
        if (!nodes[i].id)
            continue;
        struct audio_graph_node *d = &g->node[g->nodes++];
        d->id = nodes[i].id;
        d->uid = nodes[i].uid;
        d->ins = graph.nodes[i].ins;
        d->outs = graph.nodes[i].outs;
        d->delay = nodes[i].mem ? AUDIO_BLOCK + nodes[i].delay : i == mic ? mic_delay() : 0;
        d->late = nodes[i].late;
        for (int c = 0; c < AUDIO_NAME_MAX - 1; c++)
            d->name[c] = graph.nodes[i].name[c];
    }
    for (int l = 0; l < AG_LINKS_MAX; l++) {
        const struct ag_link *k = &graph.links[l];
        if (k->used)
            g->link[g->links++] = (struct audio_graph_link){ nodes[k->from].id, k->out,
                                                             nodes[k->to].id, k->in };
    }
}

void nodes_top(struct audio_top *t)
{
    memset(t, 0, sizeof *t);
    t->now = sys_clock();
    t->rate = rate;
    t->block = AUDIO_BLOCK;
    t->average = own.average;
    t->most = own.peak;
    for (int i = 0; i < AG_NODES_MAX; i++) {
        const struct node *n = &nodes[i];
        if (!n->id || (!n->mem && i != mic))
            continue;
        struct audio_top_node *d = &t->node[t->nodes++];
        d->id = n->id;
        d->late = n->late;
        d->average = n->work.average;
        d->most = n->work.peak;
        d->last_late = n->last_late;
        for (int c = 0; c < AUDIO_NAME_MAX - 1; c++)
            d->name[c] = graph.nodes[i].name[c];
    }
    for (; t->events < AUDIO_EVENTS_MAX && t->events < event_count; t->events++)
        t->event[t->events] = events[(event_count - 1 - t->events) % AUDIO_EVENTS_MAX];
}

/* The program finished block `done` of a node, and waits for the next. The
   answer is here already if it was late: then it gets the newest. */
static int64_t wait_block(uint64_t client, uint64_t tid, uint32_t id, uint64_t done)
{
    int i = find(id);
    if (i < 0)
        return RAT_ENOENT;
    struct node *n = &nodes[i];
    if (!n->mem || n->pid != client)
        return RAT_EPERM;
    if (!n->by_call)
        return RAT_EINVAL;
    set_urgent(n, tid);
    if (n->asked && n->asked != done)
        return 0;
    answer_waiter(n, RAT_EINTR);            /* another thread of it: one is enough */
    n->waiter = tid;
    return 1;
}

void nodes_cancel(uint64_t tid)
{
    for (int i = 0; i < AG_NODES_MAX; i++)
        if (nodes[i].id && nodes[i].waiter == tid)
            answer_waiter(&nodes[i], RAT_EINTR);
}

int nodes_call(uint64_t client, uint64_t tid, uint32_t uid, const struct audio_graph_request *rq)
{
    if (rq->op == AUDIO_GRAPH) {
        static struct audio_graph g;
        describe(&g);
        sys_reply(client, &g, sizeof g);
        return 0;
    }
    if (rq->op == AUDIO_TRANSPORT) {
        struct audio_transport_reply t = { .status = change_transport(uid, rq) };
        t.transport = transport;
        sys_reply(client, &t, sizeof t);
        return 0;
    }
    struct audio_reply rp;
    memset(&rp, 0, sizeof rp);
    if (rq->op == AUDIO_NODE_WAIT) {
        rp.status = wait_block(client, tid, rq->from, rq->value);
        if (rp.status <= 0)
            sys_reply(RAT_REPLY_TO_THREAD | tid, &rp, sizeof rp);
        return rp.status >= 0;
    }
    if (rq->op == AUDIO_NODE_ADD) {
        if (uid == RAT_ROOT_UID || member(uid))
            add(client, uid, rq, &rp);
        else
            rp.status = RAT_EPERM;
    } else if (rq->op == AUDIO_NODE_REMOVE) {
        int n = find(rq->from);
        rp.status = n < 0 ? RAT_ENOENT : !nodes[n].mem || nodes[n].pid != client ? RAT_EPERM : 0;
        if (rp.status == 0)
            drop(n);
    } else if (rq->op == AUDIO_NODE_HELPER) {
        rp.status = add_helper(client, uid, rq->from, rq->value);
    } else if (rq->op == AUDIO_LINK || rq->op == AUDIO_UNLINK) {
        rp.status = change_link(uid, rq);
    } else {
        rp.status = RAT_EINVAL;
    }
    sys_reply(client, &rp, sizeof rp);
    return 0;
}
