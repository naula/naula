#ifndef NAULA_CI_COMMIT_GIT_H
#define NAULA_CI_COMMIT_GIT_H

#include <stddef.h>

#include "naula/run.h"
#include "naula/status.h"

#define CI_COMMIT_GIT_VARIABLE_LIMIT 16

/**
 * A bare git folder naula makes for one commit and removes again, the only one it works in where a token is. git runs there
 * without the configuration, hooks, attributes and login of the repo, the person and the machine, so nothing the repo or a
 * job left can run a program or change a byte.
 */
typedef struct ci_commit_git {
    const char *parent;
    char *folder;
    char *variables[CI_COMMIT_GIT_VARIABLE_LIMIT + 1];
    size_t variable_count;
    /** `NAULA_CI_TOKEN=<token>` and the login as http sends it, NULL without a token. */
    char *token_variable;
    char *encoded_login;
} ci_commit_git;

/** Makes the folder `git` in `parent`, refused where one is there, for ids as long as `commit`. */
naula_status ci_commit_git_open(const char *parent, const char *commit, ci_commit_git *git, naula_refusal *refusal);

/** Hands git `variable`, `NAME=value`, from now on, and owns it; NULL is answered as no memory. */
naula_status ci_commit_git_set(ci_commit_git *git, char *variable);

/** Makes its commits by `NAULA_CI_AUTHOR` and `NAULA_CI_COMMITTER`, each `name <mail>`; both must be given. */
naula_status ci_commit_git_set_people(ci_commit_git *git, naula_refusal *refusal);

/** Keeps the token for ci_commit_git_run_with_token, and out of every word of git's from now on. */
naula_status ci_commit_git_set_login(ci_commit_git *git, const char *user, const char *token);

/** Runs git there without the token; one that fails is refused with its words. */
naula_status ci_commit_git_run(const ci_commit_git *git, const char *const *arguments, naula_run_result *result,
                               naula_refusal *refusal);

/** The same with the token, where one is, in the variable `NAULA_CI_TOKEN`: only for a git that talks to the home. */
naula_status ci_commit_git_run_with_token(const ci_commit_git *git, const char *const *arguments, naula_run_result *result,
                                          naula_refusal *refusal);

/** ci_commit_git_run for the first line git prints, an id, or for none where `answer` is NULL. */
naula_status ci_commit_git_ask(const ci_commit_git *git, const char *const *arguments, char answer[65],
                               naula_refusal *refusal);

/** The address of `origin` as the checkout `repository` states it itself, without what a person's git makes of it. */
naula_status ci_commit_git_origin(const ci_commit_git *git, const char *repository, char **url, naula_refusal *refusal);

naula_status ci_commit_git_close(ci_commit_git *git, naula_refusal *refusal);

#endif
