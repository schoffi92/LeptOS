/*
 * Drawing on several threads (docs/opengl.md, "Threads").
 *
 * The framebuffer's rows are dealt out in stripes of STRIPE rows: stripe
 * s belongs to band s % n, for n threads. Each thread draws only its own
 * band's rows, so no two threads ever touch the same pixel, its depth or
 * its stencil, and need no locks between them.
 *
 * A drawing command (glEnd, glDrawArrays, glDrawElements, a display list's
 * primitives ...) sets its triangles up on the calling thread and queues
 * them here (gl_bands_add). The next command outside glBegin/glEnd
 * (GET_CONTEXT), a line or a point, a swap, or a full queue draws them
 * (gl_bands_flush): every thread draws its band of every queued triangle,
 * in the order they came, and the flush returns when all are done. State
 * cannot change while triangles wait: every command that could change it
 * flushes first. So each pixel sees its triangles in order, with the same
 * arithmetic as on one thread: the picture is the same, bit for bit.
 *
 * A batch with few pixels in all is drawn on the calling thread: waking
 * the others would cost more than it saves. With one thread (one
 * processor, or LEPTOS_GL_THREADS=1) nothing is queued: each triangle is
 * drawn at once, as before.
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gl_internal.h"

#define MAX_THREADS 8
#define STRIPE      16          /* rows a band takes at a time */
#define QUEUE_MAX   1024        /* triangles before a flush is forced */
#define SMALL_BATCH 4096        /* bounding-box pixels below which one thread draws */

static int threads;             /* 0: not decided yet */
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;  /* one flush at a time */

/* The workers: band 1 .. n-1 (the calling thread draws band 0). */
static pthread_t workers[MAX_THREADS];
static int nworkers;            /* started so far */
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_start = PTHREAD_COND_INITIALIZER;
static pthread_cond_t job_done = PTHREAD_COND_INITIALIZER;
static uint64_t job_gen;        /* a new job: one more */
static gl_context *job_ctx;
static int job_bands;           /* n: the bands of this job */
static int job_left;            /* workers still drawing */

static int decide_threads(void)
{
    const char *env = getenv("LEPTOS_GL_THREADS");
    int n = env && *env ? atoi(env) : 0;
    if (n <= 0) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        n = cpus > 0 ? (int)cpus : 1;
    }
    return n > MAX_THREADS ? MAX_THREADS : n;
}

static int thread_count(void)
{
    if (!threads)
        threads = decide_threads();
    return threads;
}

int lglGetThreads(void)
{
    return thread_count();
}

int lglSetThreads(int n)
{
    gl_context *c = gl_current;
    if (c && c->ntris)
        gl_bands_flush(c);
    threads = n <= 0 ? decide_threads() : n > MAX_THREADS ? MAX_THREADS : n;
    return threads;
}

/* Band `band` of n: its stripes of every queued triangle. */
static void draw_band(gl_context *c, int band, int n)
{
    struct gl_frag_info fi;
    memset(&fi, 0, sizeof fi);
    for (int i = 0; i < c->ntris; i++) {
        const struct gl_tri *t = &c->tris[i];
        for (int s = t->y0 / STRIPE; s <= t->y1 / STRIPE; s++)
            if (s % n == band)
                gl_raster_rows(c, t, s * STRIPE, s * STRIPE + STRIPE - 1, &fi);
    }
}

static void *worker(void *arg)
{
    int band = (int)(intptr_t)arg;
    uint64_t seen = 0;
    pthread_mutex_lock(&job_lock);
    for (;;) {
        while (job_gen == seen)
            pthread_cond_wait(&job_start, &job_lock);
        seen = job_gen;
        if (band >= job_bands)
            continue;                   /* fewer bands this time */
        gl_context *c = job_ctx;
        int n = job_bands;
        pthread_mutex_unlock(&job_lock);
        draw_band(c, band, n);
        pthread_mutex_lock(&job_lock);
        if (--job_left == 0)
            pthread_cond_signal(&job_done);
    }
    return NULL;
}

/* Workers for bands 1 .. n-1, started as first needed; fewer if a thread
   cannot be made (the bands are then fewer). */
static int ensure_workers(int n)
{
    while (nworkers < n - 1) {
        if (pthread_create(&workers[nworkers], NULL, worker,
                           (void *)(intptr_t)(nworkers + 1)) != 0)
            break;
        pthread_detach(workers[nworkers]);
        nworkers++;
    }
    return nworkers + 1;
}

void gl_bands_flush(gl_context *c)
{
    if (!c->ntris)
        return;
    int n = thread_count();
    pthread_mutex_lock(&pool_lock);
    if (n > 1 && c->tri_pixels >= SMALL_BATCH)
        n = ensure_workers(n);
    else
        n = 1;
    if (n == 1) {
        draw_band(c, 0, 1);
    } else {
        pthread_mutex_lock(&job_lock);
        job_ctx = c;
        job_bands = n;
        job_left = n - 1;
        job_gen++;
        pthread_cond_broadcast(&job_start);
        pthread_mutex_unlock(&job_lock);
        draw_band(c, 0, n);
        pthread_mutex_lock(&job_lock);
        while (job_left > 0)
            pthread_cond_wait(&job_done, &job_lock);
        pthread_mutex_unlock(&job_lock);
    }
    c->ntris = 0;
    c->tri_pixels = 0;
    pthread_mutex_unlock(&pool_lock);
}

void gl_bands_add(gl_context *c, const struct gl_tri *t)
{
    if (thread_count() == 1) {
        struct gl_frag_info fi;
        memset(&fi, 0, sizeof fi);
        gl_raster_rows(c, t, t->y0, t->y1, &fi);
        return;
    }
    if (c->ntris == c->cap_tris) {
        int cap = c->cap_tris ? c->cap_tris * 2 : 64;
        struct gl_tri *grown = cap <= QUEUE_MAX ? realloc(c->tris, (size_t)cap * sizeof *grown)
                                                : NULL;
        if (!grown) {                   /* full (or no memory): draw what waits */
            gl_bands_flush(c);
            if (!c->cap_tris) {         /* nowhere to queue at all: draw it here */
                struct gl_frag_info fi;
                memset(&fi, 0, sizeof fi);
                gl_raster_rows(c, t, t->y0, t->y1, &fi);
                return;
            }
        } else {
            c->tris = grown;
            c->cap_tris = cap;
        }
    }
    c->tris[c->ntris++] = *t;
    c->tri_pixels += (uint64_t)(t->x1 - t->x0 + 1) * (uint64_t)(t->y1 - t->y0 + 1);
}

void gl_bands_free(gl_context *c)
{
    free(c->tris);
    c->tris = NULL;
    c->ntris = c->cap_tris = 0;
}
