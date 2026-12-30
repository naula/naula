#ifndef NAULA_CI_RESOLVED_H
#define NAULA_CI_RESOLVED_H

#include "ci_file.h"

/**
 * ci.resolved.json for `file`, whose shared workflows are read: every job with its commands, so a review shows what a new
 * pin runs. A command stands on one line where it fits. NULL when memory ran out; release with naula_memory_release.
 */
char *ci_resolved_text(const ci_file *file);

#endif
