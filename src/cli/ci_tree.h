#ifndef NAULA_CI_TREE_H
#define NAULA_CI_TREE_H

#include <stddef.h>

#include "ci_commit_git.h"
#include "ci_job.h"
#include "naula/status.h"

/** What git holds at one path: `mode`, `blob` and `path` lie in the text of the tree they were read from. */
typedef struct tree_entry {
    const char *mode;
    const char *blob;
    const char *path;
} tree_entry;

typedef struct tree_files {
    char *text;
    tree_entry *entries;
    size_t count;
} tree_files;

/** Whether the `writes` of one of the jobs name `path`. */
int ci_tree_is_named(const ci_job *jobs, size_t count, const char *path);

/** The files of `commit` the `writes` of the jobs name. */
naula_status ci_tree_read(const ci_commit_git *git, const char *commit, const ci_job *jobs, size_t count, tree_files *tree,
                          naula_refusal *refusal);

const tree_entry *ci_tree_find(const tree_files *tree, const char *path);

/** Puts files into the index, and takes out those whose `blob` is NULL. */
naula_status ci_tree_stage(const ci_commit_git *git, const tree_entry *changes, size_t count, naula_refusal *refusal);

void ci_tree_release(tree_files *tree);

#endif
