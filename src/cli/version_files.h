#ifndef NAULA_VERSION_FILES_H
#define NAULA_VERSION_FILES_H

#include <stddef.h>

#include "naula/status.h"

/**
 * The ids of every version of `repo.json` that a commit below `prefix`, which ends in `/`, holds and the repo at
 * `repository` does not, each once, released with naula_memory_release. Refused where the repo lacks one of those
 * commits or the tree at the top of one, since a version could be named there.
 *
 * @implNote A tree names its files by their ids, so a host that leaves a version out cannot hide that there is one. Git
 * answers `missing` for `<commit>:repo.json` both where the commit has no such file and where the host kept it back.
 */
naula_status version_files_missing(const char *repository, const char *prefix, char (**ids)[65], size_t *count,
                                   naula_refusal *refusal);

#endif
