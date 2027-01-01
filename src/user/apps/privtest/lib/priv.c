/* libpriv.so - privtest's private library: in the tests pack's lib/,
   not in /lib. It needs libpriv2.so beside it (RUNPATH $ORIGIN). */
int priv2_value(void);

int priv_answer(void)
{
    return priv2_value() + 2;
}
