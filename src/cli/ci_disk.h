#ifndef NAULA_CI_DISK_H
#define NAULA_CI_DISK_H

#include <stddef.h>

#include "naula/status.h"

/** Refuses with `ci-file-failed` and the system's own words for `error`. */
naula_status ci_disk_refuse(const char *path, unsigned long error, naula_refusal *refusal);

/** Gives `below` under `root` exactly `bytes`, making the folders on the way and following no link. */
naula_status ci_disk_write(const char *root, const char *below, const char *bytes, size_t length, naula_refusal *refusal);

/** The names in `folder`, none where no folder is; one that is there and cannot be read is refused, never taken for empty. */
naula_status ci_disk_names(const char *folder, char ***names, size_t *count, naula_refusal *refusal);

#endif
