#ifndef NAULA_COMMIT_CHECKS_H
#define NAULA_COMMIT_CHECKS_H

#include <stddef.h>

#include "cli.h"
#include "naula/home.h"
#include "naula/provider.h"
#include "naula/status.h"

/**
 * What CI says of one commit. COMMIT_UNTESTED: a workflow has no run that tested it, or it cannot be told whether one did.
 * COMMIT_WITHOUT_CI: no workflow file a push may start and no check at all.
 */
typedef enum commit_verdict {
    COMMIT_PASSED = 0,
    COMMIT_RUNNING = 1,
    COMMIT_FAILED = 2,
    COMMIT_UNCLAIMED = 3,
    COMMIT_UNTESTED = 4,
    COMMIT_WITHOUT_CI = 5
} commit_verdict;

/**
 * The workflow files a push to one branch starts at a commit, and those whose `on` could not be read. Each is named as the
 * host's checks name it: by its path, or where `are_named` is set, as on Gitea and Forgejo, by the name in front of
 * ` / <job>`. `may_start_count` counts those only some changed paths start, and `untold_count` those started whose checks
 * cannot be told from another's.
 */
typedef struct commit_workflows {
    char **starting;
    size_t starting_count;
    char **unreadable;
    size_t unreadable_count;
    size_t may_start_count;
    size_t untold_count;
    int are_named;
} commit_workflows;

/**
 * Judges a commit by its workflows: those listed, and any other a push ran on it. A workflow with a green run passed
 * whatever else it has, and the commit is the worst of its workflows. A check with no number is judged alone, so a green
 * one never covers a red one of its name. `decisive` is the check the verdict hangs on, NULL where none does.
 */
commit_verdict commit_judge(const commit_workflows *workflows, const naula_check *checks, size_t count,
                            const naula_check **decisive);

/**
 * Reads the workflow files of `commit` in the git repository `repository`, from the folders a host of `provider` takes them
 * from. A folder that does not exist holds none; one that cannot be read is refused.
 */
naula_status commit_workflows_in(const char *repository, const char *provider, const char *commit, const char *branch,
                                 commit_workflows *workflows, naula_refusal *refusal);

/** commit_workflows_in over the history this run fetched from `home`, which asks the host nothing more. */
naula_status commit_workflows_read(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                   commit_workflows *workflows, naula_refusal *refusal);

/**
 * The verdict of the whole commit id `commit` at `home`, judged as a push to `branch`. `url` is the decisive check's
 * address or NULL, released with naula_memory_release. Whatever cannot be read is an error and never a verdict.
 */
naula_status commit_verdict_read(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                 commit_verdict *verdict, char **url, naula_refusal *refusal);

void commit_workflows_release(commit_workflows *workflows);

#endif
