#ifndef NAULA_CLI_WORKTREES_H
#define NAULA_CLI_WORKTREES_H

#include <stddef.h>

#include "naula/status.h"

/**
 * Linked worktrees, read from git's own files: a clone keeps `.git/worktrees/<id>/gitdir`, naming the worktree's `.git`,
 * which is a file naming that folder back. Both are absolute paths unless git was told otherwise, so moving the clone
 * breaks every one of them.
 */

/** What a folder's `.git` is: none, the git folder of a clone, or something that leads to a git folder elsewhere. */
typedef enum cli_git_kind { CLI_GIT_NONE, CLI_GIT_CLONE, CLI_GIT_LEADS_ELSEWHERE } cli_git_kind;

naula_status cli_git_kind_of(const char *folder, cli_git_kind *kind);

/** The git folder the `.git` file in `folder` names, absolute with `/` alone; NULL where it names none. */
naula_status cli_git_folder_named_by(const char *folder, char **git_folder);

typedef struct cli_worktrees {
    char **paths;
    size_t count;
} cli_worktrees;

/**
 * The folders of every linked worktree of the clone at `clone` that lives: one whose folder still leads back to the
 * clone, and one git was told to keep (`git worktree lock`) while its folder is away.
 */
naula_status cli_worktrees_of(const char *clone, cli_worktrees *worktrees);
void cli_worktrees_release(cli_worktrees *worktrees);

/**
 * Why moving the clone at `clone` would break a worktree that cli_worktrees_settle cannot mend, naming it and what to do;
 * NULL where the clone can move. The caller releases it.
 */
naula_status cli_worktrees_block_move(const char *clone, char **why);

/**
 * Makes every worktree of the clone that moved from `from` to `to` lead to it again, and the clone to them, one inside its
 * own folder included. Judged from git's files alone, so it may be run again after a kill, and changes nothing once both
 * sides agree.
 */
naula_status cli_worktrees_settle(const char *from, const char *to, naula_refusal *refusal);

#endif
