#ifndef NAULA_STATUS_GIT_H
#define NAULA_STATUS_GIT_H

#include <stddef.h>

#include "naula/run.h"

/**
 * Asks git about the checkout at `folder` so that nothing changes and nothing it names runs: no optional lock, no file
 * monitor, no missing object fetched, and a minute at most. `*reason` is NULL once git answered, `result` then holding
 * the answer to release; else it says why not in git's own first line, and `result` holds nothing. The status is
 * NAULA_OK either way, or NAULA_OUT_OF_MEMORY.
 */
naula_status status_git(const char *folder, const char *const *arguments, naula_run_result *result, char **reason);

/** status_git with `length` bytes of `input`, taking the exit code `tolerated` as an answer beside 0. */
naula_status status_git_with_input(const char *folder, const char *const *arguments, const char *input, size_t length,
                                   int tolerated, naula_run_result *result, char **reason);

#endif
