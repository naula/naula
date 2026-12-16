#ifndef NAULA_STATUS_GIT_H
#define NAULA_STATUS_GIT_H

#include <stddef.h>

#include "naula/run.h"

/**
 * Asks git about the checkout at `folder` so that nothing changes and nothing it names runs: no optional lock, no file
 * monitor, no signature checked, no host reached for a missing object, and a minute at most. Where the folder's own `.git` is broken git fails rather
 * than answer for a repo around it, unless status_git_can_stay says it cannot be kept from looking there.
 *
 * `*reason` is NULL once git answered, `result` then holding the answer to release; else it says why not in git's own
 * first line, and `result` holds nothing. The status is NAULA_OK either way, or NAULA_OUT_OF_MEMORY.
 */
naula_status status_git(const char *folder, const char *const *arguments, naula_run_result *result, char **reason);

/** status_git with `length` bytes of `input`, taking the exit code `tolerated` as an answer beside 0. */
naula_status status_git_with_input(const char *folder, const char *const *arguments, const char *input, size_t length,
                                   int tolerated, naula_run_result *result, char **reason);

/** Whether git can be kept to `folder` alone: its path, absolute, has no character that separates a list of them. */
int status_git_can_stay(const char *folder);

#endif
