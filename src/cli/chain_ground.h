#ifndef NAULA_CHAIN_GROUND_H
#define NAULA_CHAIN_GROUND_H

#include "chain_decide.h"
#include "chain_prepare.h"

/**
 * Asks the home how its branches stand to `commit`, the one of `update` that waits. `*moved` is a literal that says which
 * branch is elsewhere, or NULL. A repo that got a `development` branch moved, as custody reads that one from then on.
 * `cache` is where naula's clones are.
 */
naula_status chain_ground_find(const char *cache, const chain_update *update, const char *commit, chain_ground *ground,
                               const char **moved, naula_refusal *refusal);

/** LANDED: the home took it. CHANGED: the branches are not as they were found, so nothing was pushed. */
typedef enum chain_push { CHAIN_PUSH_LANDED = 0, CHAIN_PUSH_CHANGED = 1, CHAIN_PUSH_REFUSED = 2 } chain_push;

/**
 * Moves the home's working branch to `commit` by a plain push, after reading both branches once more. REFUSED gives the
 * host's words in `refusal`, and such a push may have arrived all the same, which only another look tells. An error is of
 * what came before the push.
 */
naula_status chain_ground_land(const char *cache, const chain_update *update, const char *commit, chain_push *pushed,
                               naula_refusal *refusal);

#if defined(NAULA_TEST_HOOKS)
/** Runs the script `NAULA_TEST_CHAIN_SCRIPT` names with `point` and `name`, for a test to act as a person would. */
void chain_test_reach(const char *point, const char *name);
#define CHAIN_REACH(point, name) chain_test_reach(point, name)
#else
#define CHAIN_REACH(point, name) ((void)0)
#endif

#endif
