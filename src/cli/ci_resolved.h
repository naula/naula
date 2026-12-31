#ifndef NAULA_CI_RESOLVED_H
#define NAULA_CI_RESOLVED_H

#include "ci_file.h"

/**
 * ci.resolved.json for `file`, whose shared workflows are read: what each job with `use` does, so a review shows what a new
 * pin runs, and nothing ci.json says itself. NULL when memory ran out; release with naula_memory_release.
 */
char *ci_resolved_text(const ci_file *file);

/**
 * Gives the jobs with `use` of `file`, read from ci.json without a reader, what the resolved form says they do. Refused with
 * `ci-resolved-stale` where it was made from another ci.json, and with `ci-resolved-invalid` where it says anything else or
 * leaves one of them out. `file` is the caller's to release, whatever this answers.
 */
naula_status ci_resolved_read(const uint8_t *bytes, size_t length, ci_file *file, naula_refusal *refusal);

#endif
