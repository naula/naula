#ifndef NAULA_CHAIN_PREPARE_H
#define NAULA_CHAIN_PREPARE_H

#include <stddef.h>

#include "chain.h"

#define CHAIN_BRANCH_PREFIX "naula-update/"

/** The whole commit an update pins the dependency `id` at. */
typedef struct chain_pin {
    const char *id;
    const char *commit;
} chain_pin;

/**
 * UNPREPARED: chain_prepare did not get to an answer. NOTHING: no pin goes forward, as each is there already, is at a
 * newer commit or lies beside its dependency's branch, which `has_pin_beside` tells from a repo that is up to date. READY:
 * the home's update branch holds the commit made now. TAKEN_UP: it held the pins before, with whatever a person put on
 * top. FOREIGN_BRANCH: a branch below `naula-update/` holds a commit that neither the working branch nor this update
 * holds, and it is no update naula itself left there, so nothing was pushed.
 */
typedef enum chain_prepared {
    CHAIN_UNPREPARED = 0,
    CHAIN_NOTHING = 1,
    CHAIN_READY = 2,
    CHAIN_TAKEN_UP = 3,
    CHAIN_FOREIGN_BRANCH = 4
} chain_prepared;

/**
 * What became of one repo's update. `branch` is its branch on the home `home`, or the foreign one, and
 * `branch_url` where the host shows it; both NULL for NOTHING.
 * `commit` is the newest commit of the update, empty where there is none. It starts at `start`, the tip of
 * `working_branch`, the branch custody reads. `clone` is naula's own clone, which holds `commit`, and `url` what it is
 * of. `has_pin_beside`: a pin stayed though its dependency's branch does not hold it. Release with chain_update_release.
 */
typedef struct chain_update {
    chain_prepared prepared;
    char *branch;
    char *branch_url;
    char commit[65];
    char start[65];
    char *working_branch;
    char *home;
    char *url;
    char *clone;
    int has_pin_beside;
} chain_update;

/**
 * Puts the pins on a branch of the repo's home made for exactly them, named by the tip it starts at and what it sets, and
 * pushes that branch alone, never by force. Everything happens in naula's own clone below the cache. The commit changes
 * repo.json alone and is pushed only once `naula check` passes it as a push to the working branch. Only pins that move
 * forward are set, never one a task holds nor a copied entry. A home whose working branch moved meanwhile is started on
 * again, twice at most.
 *
 * A dependency that took a commit since the run read it is read again, so a pin may name one just landed. What it changed
 * in the repo's home stays when it refuses: at most the one update branch, which the next run takes up.
 */
naula_status chain_prepare(cli_context *context, const chain_repo *repo, const chain_pin *pins, size_t pin_count,
                           chain_update *update, naula_refusal *refusal);
void chain_update_release(chain_update *update);

/**
 * Whether `refusal` says only that something was not answered now, as by a silent host, a spent budget or a cache another
 * naula holds, so that the same asked again later may go through.
 */
int chain_is_silence(naula_status status, const naula_refusal *refusal);

/**
 * Where a person reads `branch` of the repo cloned from `clone_url`, without a credential and released with
 * naula_memory_release: the clone url itself for a provider whose pages naula does not know. NULL without memory.
 */
char *chain_branch_url(const char *provider, const char *clone_url, const char *branch);

#if defined(NAULA_TEST_HOOKS)
/** COMMITTED: the commit is made and checked. PUSHING: right before the push. PUSHED: right after it. */
typedef enum chain_test_point { CHAIN_TEST_COMMITTED = 0, CHAIN_TEST_PUSHING = 1, CHAIN_TEST_PUSHED = 2 } chain_test_point;
typedef void (*chain_test_hook)(chain_test_point point, void *context);

/** Calls `hook` at every chain_test_point, so a test does there what another run, a person or a crash would. */
void chain_prepare_test_hook(chain_test_hook hook, void *context);
#endif

#endif
