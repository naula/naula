#ifndef NAULA_CHAIN_REPORT_H
#define NAULA_CHAIN_REPORT_H

#include "chain_land.h"

/** Where a landing says what it does. A reader that goes away closes it, and the landing goes on without one. */
typedef struct chain_report {
    const chain *chain;
    const chain_landing *landings;
    int as_json;
    int is_closed;
} chain_report;

/**
 * PREPARED, TAKEN_UP: its update is at its home, made now or found there. WAITING: for its CI. RERUN: a job runs again.
 * SILENT: its host does not answer, said once for all the repos of one host. REFUSED: the home did not take a push.
 * AGAIN: a branch moved, so the repo is started on again.
 */
typedef enum chain_event {
    CHAIN_EVENT_PREPARED = 0,
    CHAIN_EVENT_TAKEN_UP = 1,
    CHAIN_EVENT_WAITING = 2,
    CHAIN_EVENT_RERUN = 3,
    CHAIN_EVENT_SILENT = 4,
    CHAIN_EVENT_REFUSED = 5,
    CHAIN_EVENT_AGAIN = 6,
    CHAIN_EVENT_LANDED = 7,
    CHAIN_EVENT_CURRENT = 8,
    CHAIN_EVENT_STOPPED = 9
} chain_event;

/**
 * Says what happened to the repo now, as one line of text or of JSON with the time, and hands it to the reader at once.
 * `reason` and `url` are NULL where there is none. NAULA_OUT_OF_MEMORY says nothing.
 */
naula_status chain_report_event(chain_report *report, size_t repo, chain_event event, const char *reason, const char *url);

/** Says what became of every repo of the plan, each under its one end. */
naula_status chain_report_summary(chain_report *report, int is_whole);

/** Hands what was printed so far to the reader. */
void chain_report_flush(chain_report *report);

#endif
