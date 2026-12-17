#ifndef NAULA_PASSED_COMMIT_H
#define NAULA_PASSED_COMMIT_H

#include <stddef.h>

#include "cli.h"
#include "commit_checks.h"

#define PASSED_COMMIT_LIMIT 50

/**
 * The newest commit of a development branch that passed its CI. `id` is empty where none did. Both counts are of the
 * commits on the branch's own line, where a merge is one commit whatever it brought in: `count` from the pin to `id`, and
 * `not_passed` the newer ones looked at that did not pass. `newest` is the verdict of the true tip, with `newest_url` the
 * check it hangs on or NULL; COMMIT_WITHOUT_CI there with a `not_passed` means that the pin had CI. `is_cut`: the limit was
 * reached before the pin. `failed_at` says where `id` failed at one home though another says passed, NULL for nowhere.
 * `is_unheard_of`: no home's host says anything of CI, so the true tip was taken unjudged.
 */
typedef struct passed_commit {
    char id[65];
    size_t count;
    commit_verdict newest;
    char *newest_url;
    char *failed_at;
    size_t not_passed;
    int is_cut;
    int is_unheard_of;
} passed_commit;

/**
 * Looks from the true tip of `resolution` back along its first parents, at no commit that does not hold `pinned`, for the
 * newest that passed at any home that serves the tip, each judging it as a push to its own development branch. The true
 * tip is taken too where neither it nor `pinned` has CI at any of them. A commit that passed at none while a home could not
 * be read, now or while resolving, ends the search with an error that names it, as one after it may be older than one that
 * passed. The caller knows that the home `serving` holds both commits, the true tip holds `pinned` and is another commit.
 * Release with passed_commit_release.
 */
naula_status passed_commit_find(cli_context *context, const naula_resolution *resolution, size_t serving,
                                const char *pinned, passed_commit *found, naula_refusal *refusal);

/** Whether the host of `home` says anything of a commit's CI at all. */
naula_status passed_commit_host_tells(const cli_context *context, const naula_place *home, int *tells,
                                      naula_refusal *refusal);

/** The branch the resolver read the home's tip from: `development`, or the default branch only where there is none. */
naula_status passed_commit_branch(const cli_context *context, const naula_resolution *resolution, size_t home,
                                  const char **branch, naula_refusal *refusal);

/** Why the true tip was passed over, released with naula_memory_release; NULL when memory ran out. */
char *passed_commit_reason(const passed_commit *found);

void passed_commit_release(passed_commit *found);

#endif
