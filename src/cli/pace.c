#include "pace.h"

#include <stdio.h>

#include "cli.h"
#include "naula/memory.h"

#define QUIET_MILLISECONDS 10000

#if defined(NAULA_TEST_HOOKS)
/** NAULA_TEST_PACE has every step said, as to a person at a terminal whose run takes long. */
static int is_each_said(void) {
    char *stated = cli_environment("NAULA_TEST_PACE");
    int is_stated = stated != NULL;
    naula_memory_release(stated);
    return is_stated;
}
#else
static int is_each_said(void) {
    return 0;
}
#endif

cli_pace cli_pace_start(void) {
    return (cli_pace){cli_is_watched() || is_each_said(), cli_steady_milliseconds()};
}

void cli_pace_say(cli_pace *pace, const char *what, size_t done, size_t total) {
    int64_t now = pace->is_said ? cli_steady_milliseconds() : 0;
    if (!pace->is_said || (now - pace->said_at < QUIET_MILLISECONDS && !is_each_said())) {
        return;
    }
    pace->said_at = now;
    if (total == 0) {
        cli_print_plain_format(stderr, "%s: %zu so far", what, done);
    } else {
        cli_print_plain_format(stderr, "%s: %zu of %zu", what, done, total);
    }
    fputc('\n', stderr);
}
