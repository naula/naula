#ifndef NAULA_COMMIT_INDEX_H
#define NAULA_COMMIT_INDEX_H

#include <stddef.h>
#include <stdint.h>

#include "naula/provider.h"

/**
 * The commits some references reach, with their parents and their `repo.json`, asked of git many at a time and then
 * answered from memory: custody asks of every commit of a history, and a git started for each takes half an hour over a
 * few thousand. What it holds is what git says of each commit alone; what it does not hold, or is unsure of, is for the
 * caller to ask of git itself.
 */
typedef struct commit_index commit_index;

/** Indexes every commit the references below `prefix`, which ends in `/`, reach in the repo at `repository`. */
naula_status commit_index_load(const char *repository, const char *prefix, commit_index **index,
                               naula_refusal *refusal);

/** 1 with `commit` filled when one of the references reaches the commit of the full id `id`. */
int commit_index_find(const commit_index *index, const char *id, naula_commit *commit);

/**
 * A copy of `repo.json` as the commit `id` holds it, NUL-terminated past `length`; `*bytes` is NULL when it holds no such
 * file. `*known` is 0 when the index cannot say.
 */
naula_status commit_index_file(commit_index *index, const char *id, int *known, uint8_t **bytes, size_t *length,
                               naula_refusal *refusal);

void commit_index_release(commit_index *index);

#endif
