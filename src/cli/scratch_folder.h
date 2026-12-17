#ifndef NAULA_SCRATCH_FOLDER_H
#define NAULA_SCRATCH_FOLDER_H

#include <stddef.h>
#include <stdint.h>

#include "naula/status.h"

/** A folder for this run and this user alone, held open until it is closed and removed. */
typedef struct cli_scratch cli_scratch;

/**
 * Makes a folder no other run has used, `<cache_directory>/<kind>/<process>-<UTC stamp>[-<n>]`, and removes every one of
 * that kind whose process is gone, a crashed run's included, and nothing of another name. Refused `cache-unsafe` where
 * another user owns the cache folder or can write into it. It assumes a cache used from one machine and one process id namespace;
 * a cache shared across them could lose a live run's folder to another machine's sweep.
 */
naula_status cli_scratch_open(const char *cache_directory, const char *kind, cli_scratch **scratch,
                              naula_refusal *refusal);

const char *cli_scratch_path(const cli_scratch *scratch);

/** Makes the file `name`, which must not exist, in the folder held open. */
naula_status cli_scratch_write(const cli_scratch *scratch, const char *name, const uint8_t *bytes, size_t length,
                               naula_refusal *refusal);

/** Reads the file `name` from the folder held open, never by its path; NAULA_NOT_FOUND when there is none. */
naula_status cli_scratch_read(const cli_scratch *scratch, const char *name, uint8_t **bytes, size_t *length,
                              naula_refusal *refusal);

/** Removes the folder and all in it. NULL does nothing. */
void cli_scratch_close(cli_scratch *scratch);

#endif
