#ifndef NAULA_CI_CHANGES_H
#define NAULA_CI_CHANGES_H

#include <stddef.h>

#include "disk.h"
#include "naula/status.h"

/**
 * What a job changes in a checkout, as a commit would hold it: git writes the folder as a tree before and after, in an
 * index and an object folder of naula's own below the git folder, so the person's index and objects stay as they are. A
 * file git ignores and does not track is not seen.
 */
typedef struct ci_changes {
    const char *repository;
    char *git_folder;
    char *index;
    char *objects;
    char *alternates;
    disk_lock *lock;
    char *before;
    char *after;
    /** Whether the folder differed from the last commit before the job began. */
    int was_changed;
} ci_changes;

/** Takes the folder as it is now. End `changes` with ci_changes_end whatever this answers. */
naula_status ci_changes_start(const char *repository, ci_changes *changes, naula_refusal *refusal);

/**
 * Every path a commit would hold otherwise than at the start, each ended by a NUL within `length`, `/` between its names and one
 * that is gone included. Release with naula_memory_release.
 */
naula_status ci_changes_paths(ci_changes *changes, char **paths, size_t *length, naula_refusal *refusal);

/** Whether git ignores the file `path`, asked once ci_changes_paths has answered. */
naula_status ci_changes_ignored(const ci_changes *changes, const char *path, int *ignored, naula_refusal *refusal);

/** Removes what the comparison needed. */
void ci_changes_end(ci_changes *changes);

#endif
