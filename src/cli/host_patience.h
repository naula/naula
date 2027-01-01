#ifndef NAULA_CLI_HOST_PATIENCE_H
#define NAULA_CLI_HOST_PATIENCE_H

#include <stdint.h>

#define HOST_PATIENCE_MILLISECONDS 120000

typedef enum host_advice { HOST_ANSWERED, HOST_WAIT, HOST_GIVE_UP } host_advice;

/** What this run knows of one host; all zero before the first request. */
typedef struct host_record {
    int has_answered;
    int is_given_up;
    int is_silent;
    int64_t silent_since;
} host_record;

/**
 * What to do after a request at `now`. Only a host that answered in this run before is waited for, as then the
 * connection dropped; one never heard is most likely named wrong or down. Once the wait was in vain every later
 * request is made a single time, until the host answers again.
 */
host_advice host_patience_judge(host_record *record, int reached, int64_t now);

/** A `forge_patience` for every host of this run, which waits itself and says once that it does. */
int host_patience_ask(const char *url, int reached);

/** Whether git's words tell of a connection that failed, rather than of a host that answered. */
int host_patience_is_lost(const char *git_words);

#endif
