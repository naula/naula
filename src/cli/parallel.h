#ifndef NAULA_PARALLEL_H
#define NAULA_PARALLEL_H

#include <stddef.h>

/** How many processors the machine has, at least 1. */
size_t cli_processor_count(void);

/** As many workers as the machine has processors, from 1 to 64. */
size_t cli_worker_count(void);

/**
 * Calls `work(context, index)` once for each index below `count`, on up to `workers` threads, and returns when all are
 * done. A thread that cannot start leaves its share to the others, and the caller's own thread always works.
 */
void cli_for_each(size_t count, size_t workers, void (*work)(void *context, size_t index), void *context);

#endif
