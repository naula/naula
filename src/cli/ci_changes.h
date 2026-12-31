#ifndef NAULA_CI_CHANGES_H
#define NAULA_CI_CHANGES_H

#include <stddef.h>

#include "disk.h"
#include "folder_scan.h"
#include "ignore_rules.h"
#include "naula/status.h"

/**
 * What a job changes in a checkout, told by naula's own reading of every file before and after it. git is asked once, before
 * the job, for what it tracks and ignores; after it no git runs and nothing the job may have changed is believed, its
 * configuration, index, filters, hooks and ignore files least of all. Nothing is written into the git folder. What git
 * ignored before the job is not seen, nor what is inside the git folder.
 */
typedef struct ci_changes {
    const char *repository;
    disk_lock *lock;
    char *listed;
    folder_tracked tracked;
    ignore_rules rules;
    folder_scan before;
    folder_scan after;
} ci_changes;

/** Refuses a folder below the top of its checkout, where the paths of its ci.json would name other files than git's do. */
naula_status ci_changes_refuse_below_the_top(const char *repository, naula_refusal *refusal);

/** Takes the folder as it is now. End `changes` with ci_changes_end whatever this answers. */
naula_status ci_changes_start(const char *repository, ci_changes *changes, naula_refusal *refusal);

/**
 * Every path that is otherwise than at the start, each ended by a NUL within `length`, `/` between its names, in order, and
 * one that is gone included. Release with naula_memory_release.
 */
naula_status ci_changes_paths(ci_changes *changes, char **paths, size_t *length, naula_refusal *refusal);

/** Whether the file `path`, which is there, is one git ignores, asked once ci_changes_paths has answered. */
int ci_changes_ignored(const ci_changes *changes, const char *path);

void ci_changes_end(ci_changes *changes);

#endif
