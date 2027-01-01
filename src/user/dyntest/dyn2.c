/* libdyn2.so - the library libdyn1.so needs: the second level of a chain. */

int dyn2_counter = 100;         /* the program reads and changes it (a copy relocation) */

/* The order the libraries' constructors ran in (1 = libdyn1, 2 = libdyn2). */
int dyn_init_order[4];
int dyn_init_count;

void dyn_note(int who)
{
    if (dyn_init_count < 4)
        dyn_init_order[dyn_init_count++] = who;
}

int dyn2_get_counter(void)
{
    return dyn2_counter;        /* through the GOT: the program's copy, if it has one */
}

int dyn2_twice(int x)
{
    return 2 * x;
}

__attribute__((constructor)) static void dyn2_init(void)
{
    dyn_note(2);
}
