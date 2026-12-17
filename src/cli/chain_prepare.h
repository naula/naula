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
 * NOTHING: the repo holds every pin already, or a newer commit. READY: the home's update branch holds the commit made now.
 * TAKEN_UP: it held the pins before, with whatever a person put on top. FOREIGN_BRANCH: a branch below `naula-update/`
 * holds a commit that neither the working branch nor this update holds, so nothing was pushed.
 */
typedef enum chain_prepared {
    CHAIN_NOTHING = 0,
    CHAIN_READY = 1,
    CHAIN_TAKEN_UP = 2,
    CHAIN_FOREIGN_BRANCH = 3
} chain_prepared;

/**
 * What became of one repo's update. `branch` is its branch on the home `home`, or the foreign one; NULL for NOTHING.
 * `commit` is the newest commit of the update, empty where there is none. It starts at `start`, the tip of
 * `working_branch`, the branch custody reads. `clone` is naula's own clone, which holds `commit`, and `url` what it is
 * of. Release with chain_update_release.
 */
typedef struct chain_update {
    chain_prepared prepared;
    char *branch;
    char commit[65];
    char start[65];
    char *working_branch;
    char *home;
    char *url;
    char *clone;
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

#if defined(NAULA_TEST_HOOKS)
/** COMMITTED: the commit is made and checked. PUSHING: right before the push. PUSHED: right after it. */
typedef enum chain_test_point { CHAIN_TEST_COMMITTED = 0, CHAIN_TEST_PUSHING = 1, CHAIN_TEST_PUSHED = 2 } chain_test_point;
typedef void (*chain_test_hook)(chain_test_point point, void *context);

/** Calls `hook` at every chain_test_point, so a test does there what another run, a person or a crash would. */
void chain_prepare_test_hook(chain_test_hook hook, void *context);
#endif

#endif
