#ifndef NAULA_STATUS_INTERNAL_H
#define NAULA_STATUS_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "cli.h"
#include "naula/status.h"

typedef enum status_fold { STATUS_NOT_FOLDED = 0, STATUS_NESTED = 1, STATUS_ARCHIVED = 2, STATUS_QUIET = 3 } status_fold;

/** A branch, or a detached HEAD when `name` is NULL, holding commits no remote off this disk is known to hold. */
typedef struct status_branch {
    char *name;
    char *worktree;
    size_t commits;
    size_t kept;
    int by_others;
} status_branch;

/**
 * One working tree. `branch` is NULL on a detached HEAD, `head` before the first commit. `deleted` counts the files gone
 * from the disk alone, which git still holds, apart from those `changed`. A tree that `is_gone` is a worktree git still
 * lists whose folder is not there any more: only its `head` is known, which may be all that holds its commits.
 */
typedef struct status_tree {
    char *path;
    char *shown;
    char *git_directory;
    char *common_directory;
    status_fold fold;
    int outside_root;
    int is_main;
    int is_only_counted;
    int is_gone;
    size_t changed;
    size_t deleted;
    size_t untracked;
    size_t submodules_moved;
    char *first_moved_submodule;
    char *head;
    char *branch;
    char *upstream;
    size_t ahead;
    size_t behind;
    const char *in_progress;
    char *unreadable;
} status_tree;

/** Every working tree sharing one git directory: those below the root first, the main one leading. */
typedef struct status_repo {
    status_tree *trees;
    size_t tree_count;
    status_fold fold;
    int read;
    char *remote;
    char **far_remotes;
    size_t far_remote_count;
    int has_local_remote;
    size_t stashes;
    size_t tag_only;
    status_branch *branches;
    size_t branch_count;
    int64_t fetched;
    char *unreadable;
} status_repo;

typedef struct status_scan {
    status_repo *repos;
    size_t count;
} status_scan;

/** A folder the walk found to hold a checkout, or one it could not look into, in which case `unreadable` says why. */
typedef struct status_found {
    char *path;
    char *unreadable;
    status_fold fold;
} status_found;

typedef struct status_found_list {
    status_found *items;
    size_t count;
} status_found_list;

/** The real folder of the root: `--root`, else the nearest folder above this one that is a naula root, else this one. */
naula_status status_open_root(const cli_arguments *arguments, char **root, naula_refusal *refusal);

/**
 * Every checkout at or below `below`, itself at or below `root`, each with what folds it away, outer ones first. Links
 * are never entered.
 */
naula_status status_find(const char *root, const char *below, status_found_list *found, naula_refusal *refusal);
void status_found_release(status_found_list *found);

/**
 * Reads every repo status_find finds, by shown path. A repo folded as nested with no remote off this disk is only
 * counted, with `read` 0, unless `all`. Nothing is written to any of them.
 */
naula_status status_scan_root(const char *root, const char *below, int all, status_scan *scan, naula_refusal *refusal);
void status_scan_release(status_scan *scan);
void status_tree_release(status_tree *tree);

/** 1 for a url on this machine: a path, a drive letter, or file:// with no other host. 0 for a share and all others. */
int status_url_is_local(const char *url);

/** Fills the git directories of the tree at `path`, or `unreadable`. */
naula_status status_open_tree(status_tree *tree);
/** Fills what one working tree alone holds, or `unreadable`, after status_open_tree. */
naula_status status_read_tree(status_tree *tree);
/**
 * Whether the checkout at `path` surely has no remote off this disk and no worktree elsewhere, told from its files alone
 * so that thousands of them cost no program. 0 wherever only git could say.
 */
int status_is_surely_local(const char *path);
/** Fills the repo's remotes, or `unreadable`, from its first tree. */
naula_status status_read_remotes(status_repo *repo);
/** Adds the repo's worktrees that are not among its trees yet, opened, as outside the root, those gone included. */
naula_status status_add_worktrees(status_repo *repo);
/** Fills what the trees of a repo share, or `unreadable`, after each tree was read. */
naula_status status_read_repo(status_repo *repo);

#endif
