#ifndef NAULA_CLI_WORKTREES_H
#define NAULA_CLI_WORKTREES_H

#include <stddef.h>

#include "naula/status.h"

/**
 * Linked worktrees, read from git's own files: a clone keeps a record for each, `.git/worktrees/<id>/gitdir`, naming the
 * worktree's `.git`, which is a file naming that record back. A worktree works as long as its own `.git` leads to the
 * record; the record may be out of date, or name a folder another clone has taken since. Both names are absolute paths
 * unless git was told otherwise, so moving either side breaks them.
 *
 * @implNote naula writes both files itself. `git worktree repair` came with git 2.29 and goes over every record of the
 * clone, not only those it is given, so it takes over another clone's worktree where an old record names its folder.
 */

/** What a folder's `.git` is: none, the git folder of a clone, or something that leads to a git folder elsewhere. */
typedef enum cli_git_kind { CLI_GIT_NONE, CLI_GIT_CLONE, CLI_GIT_LEADS_ELSEWHERE } cli_git_kind;

naula_status cli_git_kind_of(const char *folder, cli_git_kind *kind);

/** The git folder the `.git` file in `folder` names, absolute with `/` alone; NULL where it names none. */
naula_status cli_git_folder_named_by(const char *folder, char **git_folder);

typedef struct cli_paths {
    char **items;
    size_t count;
} cli_paths;

void cli_paths_release(cli_paths *paths);

/** Adds a copy of `path`. */
naula_status cli_paths_add(cli_paths *paths, const char *path);

/**
 * The folders of every linked worktree of the clone at `clone` that lives: one whose folder still leads back to the
 * clone, and one git was told to keep (`git worktree lock`) while its folder is away.
 */
naula_status cli_worktrees_of(const char *clone, cli_paths *worktrees);

/**
 * What moving a folder means for the linked worktrees it has to do with: those of the clone in it and of every clone and
 * submodule anywhere below it, wherever they lie, and those of other clones that lie in it. `why` is why one would break,
 * naming it and what to do, NULL where the folder can move. `stale_records[i]` is the record of a worktree moved by hand
 * to `true_folders[i]`, which cli_worktrees_correct sets right before the move. `away` are the folders records name where
 * nothing is and no worktree naula found leads back, and `away_advice[i]` is what to tell of `away[i]`.
 */
typedef struct cli_move_judgement {
    char *why;
    cli_paths stale_records;
    cli_paths true_folders;
    cli_paths away;
    cli_paths away_advice;
} cli_move_judgement;

/**
 * Judges the move of the clone at `clone` to `target`; `known` are folders elsewhere whose `.git` is a file, as a scan
 * found them.
 */
naula_status cli_worktrees_judge_move(const char *clone, const char *target, const cli_paths *known,
                                      cli_move_judgement *judgement);
void cli_move_judgement_release(cli_move_judgement *judgement);

/** Makes the record at `record` name the worktree at `folder`, which leads to it already. */
naula_status cli_worktrees_correct(const char *record, const char *folder, naula_refusal *refusal);

/**
 * Makes every worktree cli_worktrees_judge_move looked at lead to its record again, and the record to it, once the folder
 * moved from `from` to `to`, then asks git in each whether it works. Judged from git's files alone, so it may be run again
 * after a kill, and run with both paths exchanged it takes back what it did.
 */
naula_status cli_worktrees_settle(const char *from, const char *to, naula_refusal *refusal);

#endif
