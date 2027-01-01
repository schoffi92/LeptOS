/* libtlib.so.1.2.0 - the test library pack's library (soname libtlib.so.1):
   pkg install tlib puts it in /lib, with the link libtlib.so.1. */
int tlib_version(void)
{
    return 120;
}
