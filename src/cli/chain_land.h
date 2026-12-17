#ifndef NAULA_CHAIN_LAND_H
#define NAULA_CHAIN_LAND_H

#include <stddef.h>
#include <stdint.h>

#include "chain.h"
#include "chain_prepare.h"
#include "commit_checks.h"
#include "disk.h"

/** What became of a repo of the plan, each exactly one of these; NONE for one the plan is not about, or not settled yet. */
typedef enum chain_end {
    CHAIN_END_NONE = 0,
    CHAIN_END_LANDED = 1,
    CHAIN_END_CURRENT = 2,
    CHAIN_END_FAILED = 3,
    CHAIN_END_UNANSWERED = 4,
    CHAIN_END_NOT_REACHED = 5,
    CHAIN_END_WOULD_FAIL = 6,
    CHAIN_END_LEFT_OUT = 7
} chain_end;

/**
 * A run of a repo's CI naula wanted run again: after `attempt`, where `is_asked`, `failures` times for a failure. Its host
 * refused that `refusals` times.
 */
typedef struct chain_rerun {
    uint64_t number;
    unsigned attempt;
    int is_asked;
    unsigned failures;
    unsigned refusals;
} chain_rerun;

/**
 * One repo on its way to an end. `is_begun` once its home holds something of it, and `is_waiting` while `commit` there
 * waits for its CI, which the working branch held before where `is_there`, with nothing left to move. `since`, once
 * `is_timed`, is when the wait for it began, and `answered_since`, once `is_answered`, when its host first answered, by the
 * run's own clock. A push its home did not take is not tried again before `not_before`. A host that asked to be left alone
 * is asked nothing before `budget_until`, in seconds since 1970, and refused the caller `refused_looks` times in a row. The
 * repos that need it pin `commit`. `later` is what its runs on the working branch say, where `is_later_read`, and
 * `later_runs` what each workflow the plan names as one of that branch alone does. `moved` is the branch that moved last, a
 * literal, `refused` the last words of a host that did not do something, and `reason` with `url` why it stopped.
 */
typedef struct chain_landing {
    chain_end end;
    int is_begun;
    int is_waiting;
    int is_there;
    int is_silent;
    int is_timed;
    int is_answered;
    int64_t since;
    int64_t answered_since;
    int64_t not_before;
    int64_t budget_until;
    unsigned refused_looks;
    chain_update update;
    char commit[65];
    unsigned restarts;
    unsigned failed_pushes;
    chain_rerun *reruns;
    size_t rerun_count;
    commit_answer answer;
    commit_answer later;
    int is_later_read;
    workflow_answer *later_runs;
    const char *moved;
    char *refused;
    char *reason;
    char *url;
} chain_landing;

/**
 * Refuses `chain-running` while another run lands a chain on this root. The system lets go of the lock however its holder
 * ends.
 */
naula_status chain_land_lock(const char *cache_directory, const char *root, disk_lock **lock, naula_refusal *refusal);

/**
 * Carries the plan out, saying each step as it happens and at the end what became of every repo. `*is_whole` says that
 * everything was read and everything planned landed, but what turned out to have CI for its own branch alone. An error is
 * of this machine alone: what a host did is said of its repo.
 *
 * Whatever ends the process, each repo is at its home as a branch that waits or as a commit that landed, and the next run
 * goes on from there.
 */
naula_status chain_land(const chain *chain, const cli_arguments *arguments, int *is_whole, naula_refusal *refusal);

#endif
