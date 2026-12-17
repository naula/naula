#ifndef NAULA_COMMIT_CHECKS_H
#define NAULA_COMMIT_CHECKS_H

#include <stddef.h>

#include "cli.h"
#include "naula/home.h"
#include "naula/provider.h"
#include "naula/status.h"

/**
 * What CI says of one commit. COMMIT_UNTESTED: a workflow has no run that tested it, or it cannot be told whether one did.
 * COMMIT_WITHOUT_CI: no push can start a workflow there and no other reporter spoke but neutral ones, though a run of
 * another event, such as a schedule's, may have landed on the commit. COMMIT_UNREAD: nobody asked, or nobody answered, as
 * every answer is until it is filled.
 */
typedef enum commit_verdict {
    COMMIT_UNREAD = 0,
    COMMIT_PASSED = 1,
    COMMIT_RUNNING = 2,
    COMMIT_FAILED = 3,
    COMMIT_UNCLAIMED = 4,
    COMMIT_UNTESTED = 5,
    COMMIT_WITHOUT_CI = 6
} commit_verdict;

/**
 * Whether what one home says of a commit stands in place of what another said: a pass ends the question, else the gravest
 * stands, and gravest of all is an answer nobody read.
 */
int commit_verdict_outweighs(commit_verdict said, commit_verdict standing);

/**
 * The workflow files a push to one branch starts at a commit, and those whose `on` could not be read. Each is named as the
 * host's checks name it: by its path, or where `are_named` is set, as on Gitea and Forgejo, by the name in front of
 * ` / <job>`, and `others` then names the files this push need not start, whose jobs are judged together where a push ran
 * them. `may_start_count` counts those only some changed paths start, and `untold_count` those started whose checks cannot
 * be told from another's. `shared` holds the names more than one file states or could state, of files this push need not
 * start, `nameless_count` how many of those state none and `unread_name_count` how many state one that cannot be read.
 * `file_count` counts every workflow file there is, whatever starts it.
 */
typedef struct commit_workflows {
    char **starting;
    size_t starting_count;
    char **unreadable;
    size_t unreadable_count;
    char **others;
    size_t others_count;
    char **shared;
    size_t shared_count;
    size_t nameless_count;
    size_t unread_name_count;
    size_t may_start_count;
    size_t untold_count;
    int are_named;
    size_t file_count;
} commit_workflows;

/**
 * Judges a commit by its workflows: those listed, and any other a push ran on it. Only a push's runs count, on whatever
 * branch. A workflow with a green one passed whatever else it has, one skipped whole is untested, and the commit is the
 * worst of its workflows. A check with no number is judged alone, so a green one never covers a red one of its name, and a
 * neutral or skipped one of another reporter is not weighed. A push's job more than one file may have posted is no pass.
 * `decisive` is the check the verdict hangs on, NULL where none was weighed or a run is missing.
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
 *
 * Any branch of the home may hold the commit, and the workflow files judged are the commit's own, so whoever may push a
 * branch can have a commit of his called passed. A caller that takes one must prove by itself that `branch` holds it.
 */
naula_status commit_verdict_read(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                 commit_verdict *verdict, char **url, naula_refusal *refusal);

/**
 * A verdict, COMMIT_UNREAD after an error, and the check it hangs on: its address, released with naula_memory_release, or NULL, and the `number` and
 * `attempt` of the run it is, both 0 for none. A check whose number is 0 cannot be run again. `is_skipped`: it is untested
 * for good, as every workflow a push starts has ended and at least one skipped all its jobs, which `url` then is of.
 */
typedef struct commit_answer {
    commit_verdict verdict;
    char *url;
    uint64_t number;
    unsigned attempt;
    int is_skipped;
} commit_answer;

/** What the runs of one workflow say: its verdict, COMMIT_UNTESTED for none, and the address of the run or NULL. */
typedef struct workflow_answer {
    commit_verdict verdict;
    char *url;
} workflow_answer;

/** commit_verdict_read that says which run decides. */
naula_status commit_answer_read(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                commit_answer *answer, naula_refusal *refusal);

/**
 * commit_answer_read of what runs on `branch` say alone, as a commit that passed on one branch may fail on another. A check
 * whose host names no branch counts as one of it.
 */
naula_status commit_answer_read_on(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                   commit_answer *answer, naula_refusal *refusal);

/**
 * Fills `answers`, one for each of the workflows `names`, as the host's checks name them, with what their runs on `branch`
 * alone say; after an error those it did not get to are COMMIT_UNREAD. Release each `url` with naula_memory_release, then
 * too.
 */
naula_status workflow_answers_read(cli_context *context, const naula_place *home, const char *commit, const char *branch,
                                   char *const *names, size_t name_count, workflow_answer *answers, naula_refusal *refusal);

void commit_workflows_release(commit_workflows *workflows);

#endif
