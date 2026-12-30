#ifndef NAULA_CI_GIT_H
#define NAULA_CI_GIT_H

#include <stddef.h>

#include "naula/run.h"
#include "naula/status.h"

#define CI_GIT_VARIABLE_LIMIT 16

/**
 * A bare git folder naula makes for one commit and removes again, the only one it works in where a token is. git runs there
 * without the configuration, hooks, attributes and login of the repo, the person and the machine, so nothing the repo or a
 * job left can run a program or change a byte.
 */
typedef struct ci_git {
    const char *parent;
    char *folder;
    char *variables[CI_GIT_VARIABLE_LIMIT + 1];
    size_t variable_count;
} ci_git;

/** Makes the folder `git` in `parent`, refused where one is there, for ids as long as `commit`. */
naula_status ci_git_open(const char *parent, const char *commit, ci_git *git, naula_refusal *refusal);

/** Hands git `variable`, `NAME=value`, from now on, and owns it; NULL is answered as no memory. */
naula_status ci_git_set(ci_git *git, char *variable);

/** Runs git there; one that fails is refused with its words, in which `secret`, NULL for none, is hidden. */
naula_status ci_git_run(const ci_git *git, const char *const *arguments, const char *secret, naula_run_result *result,
                        naula_refusal *refusal);

/** ci_git_run for the first line git prints, an id, or for none where `answer` is NULL. */
naula_status ci_git_ask(const ci_git *git, const char *const *arguments, char answer[65], naula_refusal *refusal);

/** The address of `origin` as the checkout `repository` states it itself, without what a person's git makes of it. */
naula_status ci_git_origin(const ci_git *git, const char *repository, char **url, naula_refusal *refusal);

naula_status ci_git_close(ci_git *git, naula_refusal *refusal);

#endif
