#ifndef NAULA_PASSED_COMMIT_H
#define NAULA_PASSED_COMMIT_H

#include <stddef.h>

#include "cli.h"
#include "commit_checks.h"

#define PASSED_COMMIT_LIMIT 50

/**
 * The newest commit of a development branch that passed its CI. `id` is empty where none did, and `count` is how many
 * commits it holds that the pin does not. `newest` is the verdict of the true tip, with `newest_url` the check it hangs on
 * or NULL. `not_passed` counts the commits looked at that did not pass, all newer than `id`. `is_cut`: the limit was
 * reached before the pin. `is_unheard_of`: the host says nothing of CI, so the true tip was taken unjudged.
 */
typedef struct passed_commit {
    char id[65];
    size_t count;
    commit_verdict newest;
    char *newest_url;
    size_t not_passed;
    int is_cut;
    int is_unheard_of;
} passed_commit;

/**
 * Looks from the true tip of `resolution` back along its first parents, at no commit that does not hold `pinned`, for the
 * newest that passed. The true tip is taken too where it has no CI. A commit whose checks cannot be read ends the search
 * with an error that names it, as one after it may be older than one that passed. The caller knows that the true tip holds
 * `pinned` and is another commit. Release with passed_commit_release.
 */
naula_status passed_commit_find(cli_context *context, const naula_resolution *resolution, const char *pinned,
                                passed_commit *found, naula_refusal *refusal);

/** Whether the host of `home` says anything of a commit's CI at all. */
naula_status passed_commit_host_tells(const cli_context *context, const naula_place *home, int *tells,
                                      naula_refusal *refusal);

/** Why the true tip was passed over, released with naula_memory_release; NULL when memory ran out. */
char *passed_commit_reason(const passed_commit *found);

void passed_commit_release(passed_commit *found);

#endif
