#ifndef NAULA_CHAIN_DECIDE_H
#define NAULA_CHAIN_DECIDE_H

#include <stddef.h>
#include <stdint.h>

#include "commit_checks.h"

/**
 * How long a run has to appear and an answer may take, and how often each failed job is run again, a repo is started on
 * again because a branch moved, and the host is asked once more for a push or a rerun it did not take.
 */
typedef struct chain_limits {
    int64_t appear_ms;
    int64_t answer_ms;
    unsigned failed_reruns;
    unsigned restarts;
    unsigned tries;
} chain_limits;

/**
 * How the home's branches stand to the update. STANDS: the working branch is where the update starts and the update's
 * branch at its commit. HELD: the working branch holds the commit already. MOVED: either is elsewhere. DROPPED: the
 * update's branch is gone and nothing else moved. UNHEARD: the home did not say, or not what its CI says.
 */
typedef enum chain_ground {
    CHAIN_GROUND_UNHEARD = 0,
    CHAIN_GROUND_STANDS = 1,
    CHAIN_GROUND_HELD = 2,
    CHAIN_GROUND_MOVED = 3,
    CHAIN_GROUND_DROPPED = 4
} chain_ground;

/**
 * One look at an update. `waited_ms` is how long it waits and `answered_ms` how long ago its host first spoke of its CI.
 * `verdict` is read only where the ground is STANDS or HELD. `failed_reruns` counts the reruns of the check the verdict
 * hangs on after a failure; `is_rerunnable` says that it can be run again at all, and `is_rerun_pending` that it was asked
 * for and the host still shows the attempt before it. `failed_pushes` are landings the home did not take though it stood.
 */
typedef struct chain_wait {
    int64_t waited_ms;
    int64_t answered_ms;
    chain_ground ground;
    commit_verdict verdict;
    int is_rerunnable;
    int is_rerun_pending;
    unsigned failed_reruns;
    unsigned restarts;
    unsigned failed_pushes;
} chain_wait;

typedef enum chain_action {
    CHAIN_WAIT = 0,
    CHAIN_RERUN = 1,
    CHAIN_LAND = 2,
    CHAIN_START_AGAIN = 3,
    CHAIN_FAIL = 4,
    CHAIN_UNANSWERED = 5
} chain_action;

/** What one look at a waiting update asks for. Nothing but a commit that passed, where the look found it, is landed. */
chain_action chain_decide(const chain_wait *wait, const chain_limits *limits);

typedef enum chain_turn { CHAIN_TURN_WAITS = 0, CHAIN_TURN_COMES = 1, CHAIN_TURN_NEVER_COMES = 2 } chain_turn;

/**
 * Whether a repo is started: once all it needs has landed, and never after the first stop, though one that was begun
 * before is finished.
 */
chain_turn chain_decide_turn(int is_begun, int is_stopped, size_t open_needs);

/** The time from `since` to `now`, 0 where the clock went back. */
int64_t chain_elapsed(int64_t since, int64_t now);

/**
 * How long a host that refused `rate_limited` with `detail` is not to be asked, from `now` in seconds since 1970: until the
 * time named there, and 0 where none is named or it is over.
 */
int64_t chain_budget_wait(const char *detail, int64_t now);

#endif
