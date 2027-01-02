#ifndef NAULA_CLI_PACE_H
#define NAULA_CLI_PACE_H

#include <stddef.h>
#include <stdint.h>

/** How far a long piece of work is, said to a person at a terminal as whole lines on standard error. */
typedef struct cli_pace {
    int is_said;
    int64_t said_at;
} cli_pace;

/** Starts the clock; nothing is said where no person reads standard error. */
cli_pace cli_pace_start(void);

/** Says `<what>: <done> of <total>` when the last line is ten seconds old; a `total` of 0 is one not known yet. */
void cli_pace_say(cli_pace *pace, const char *what, size_t done, size_t total);

#endif
