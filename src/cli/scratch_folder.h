#ifndef NAULA_SCRATCH_FOLDER_H
#define NAULA_SCRATCH_FOLDER_H

#include "naula/status.h"

/**
 * Makes a folder no other run has used, `<cache_directory>/<kind>/<process>-<UTC stamp>[-<n>]`, and removes every one of
 * that kind whose process is gone, a crashed run's included, and nothing of another name. It assumes a cache used from
 * one machine and one process id namespace; a cache shared across them could lose a live run's folder to another
 * machine's sweep. Close with cli_scratch_close.
 */
naula_status cli_scratch_open(const char *cache_directory, const char *kind, char **folder, naula_refusal *refusal);

/** Removes the folder and all in it, and releases its name. NULL does nothing. */
void cli_scratch_close(char *folder);

#endif
