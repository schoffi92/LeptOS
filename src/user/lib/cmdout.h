#pragma once

/*
 * The output of a native command. print and rat_printf write to the system
 * log, which is right for a service. A command somebody types should answer
 * where it was typed, or into the pipe or file it was given: it calls
 *
 *     cmd_output(0);
 *
 * first thing in main, and print and rat_printf then go to its standard
 * output. Started without one (at boot, by a native program), it still
 * writes to the system log. log_too: to the log in any case, for a command
 * whose work should be on record (pkg).
 */
void cmd_output(int log_too);
