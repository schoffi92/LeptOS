/* libpriv2.so - privtest's second private library: libpriv.so needs it,
   found through libpriv.so's own RUNPATH ($ORIGIN: its own folder). */
int priv2_value(void)
{
    return 40;
}
