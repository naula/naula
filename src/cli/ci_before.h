#ifndef NAULA_CI_BEFORE_H
#define NAULA_CI_BEFORE_H

#include <stddef.h>
#include <stdint.h>

#include "ci_file.h"
#include "download/sha256.h"
#include "naula/status.h"

/**
 * A committed file `writes` names: the id the commit has for it, and the hash of its bytes on the disk, which its attributes
 * let differ from git's. The hash is "" where no plain file is there.
 */
typedef struct ci_before_file {
    char *path;
    char blob[65];
    char hash[DOWNLOAD_SHA256_HEX_SIZE];
} ci_before_file;

/** How a checkout stands before a job runs, `base` being its whole commit: its programs may change what git says later. */
typedef struct ci_before {
    char base[65];
    ci_before_file *files;
    size_t count;
} ci_before;

/**
 * Reads the checkout, which has to stand as its commit does in every file `writes` names (ci_clean_check). A committed file
 * that only a star names has to be on the disk (`ci-file-not-checked-out`): one a sparse checkout left out would look like
 * one the job removed. A checkout with no commit yet is `ci-no-commit`, one
 * whose commit is lost `ci-commit-missing`.
 */
naula_status ci_before_read(const char *repository, const ci_job *job, ci_before *before, naula_refusal *refusal);

/** The committed file at `path`, NULL where `writes` names none there. */
const ci_before_file *ci_before_find(const ci_before *before, const char *path);

/** Whether the committed file at `path` held exactly these bytes. */
int ci_before_held(const ci_before *before, const char *path, const uint8_t *bytes, size_t length);

void ci_before_release(ci_before *before);

#endif
