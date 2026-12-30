#ifndef NAULA_CI_MADE_H
#define NAULA_CI_MADE_H

#include <stddef.h>

#include "ci_file.h"
#include "ci_git.h"
#include "naula/status.h"

/** A file a job made: its path in the repo, the id git gives its bytes, and the one it gives them with line feeds alone. */
typedef struct ci_made_file {
    char *path;
    char *blob;
    char *text_blob;
} ci_made_file;

/** Every file the `writes` of a job name, and `base`, the whole commit the job started from. */
typedef struct ci_made {
    ci_made_file *files;
    size_t count;
    char base[65];
} ci_made;

/** The commit the checkout stands on, asked before a job runs, since its programs may change what git answers after it. */
naula_status ci_made_read_base(const char *repository, char base[65], naula_refusal *refusal);

/**
 * Copies the files `writes` names into the new folder `folder`, below `files`, beside a file `job` with the job's name and
 * `base`: what one machine hands to another that commits them. They are found on the disk and not with git, so one
 * .gitignore names is taken as well.
 */
naula_status ci_made_hand_over(const char *repository, const ci_job *job, const char *base, const char *folder,
                               naula_refusal *refusal);

/**
 * The files of a folder ci_made_hand_over made, still without their ids. Programs of the repo ran beside the one that
 * made it, so nothing in it is believed: refused is a path that is not plain (`ci-file-unsafe`), anything but a plain file
 * (`ci-file-not-plain`), a file `writes` does not name or that says what runs (`ci-file-unnamed`), and more than
 * CI_MADE_COUNT_LIMIT files or CI_MADE_BYTE_LIMIT bytes (`ci-files-too-large`). A lie in `base` can only hide from the
 * commit that somebody else changed one of the job's own files.
 */
naula_status ci_made_handed_over(const ci_job *job, const char *folder, ci_made *made, naula_refusal *refusal);

/** Stores the bytes of those files in `git` and fills in their ids. */
naula_status ci_made_store(const ci_git *git, const char *folder, ci_made *made, naula_refusal *refusal);

#define CI_MADE_COUNT_LIMIT 10000
#define CI_MADE_BYTE_LIMIT (100u * 1024 * 1024)

/** Whether an entry of the job's `writes` names `path`. */
int ci_made_is_named(const ci_job *job, const char *path);

void ci_made_release(ci_made *made);

#endif
