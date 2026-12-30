#ifndef NAULA_CI_SHARED_H
#define NAULA_CI_SHARED_H

#include "ci_job.h"

/**
 * A shared workflow: a file of another repo, at one commit, that describes one job. schema/ci-shared.schema.json states
 * that file, and test/cli/ci_shared_test.c holds the two to each other.
 */
typedef struct ci_shared {
    char *name;
    naula_reference reference;
    char *commit;
    char *path;
} ci_shared;

/** Where a shared workflow's file comes from. `read` answers its bytes, released with naula_memory_release. */
typedef struct ci_shared_reader {
    naula_status (*read)(void *context, const ci_shared *shared, uint8_t **bytes, size_t *length,
                         naula_refusal *refusal);
    void *context;
} ci_shared_reader;

/** Reads `{ "id", "at", "commit", "path" }` into the zeroed `shared`, whose `name` the caller has set. */
naula_status ci_shared_read_entry(const cJSON *json, const member_path *path, ci_shared *shared,
                                  naula_refusal *refusal);

/** Judges the values of `with` as far as ci.json alone can: which inputs there are, and their kinds, is the file's. */
naula_status ci_shared_check_values(const cJSON *with, const member_path *path, naula_refusal *refusal);

/**
 * Reads what `job` does from the shared workflow, `with` (NULL for none) put in for its inputs. What is wrong in the
 * workflow's own file is refused with `ci-shared-invalid` and names that file, its commit and the member in it.
 */
naula_status ci_shared_read_work(const ci_shared *shared, const ci_shared_reader *reader, const cJSON *with,
                                 const member_path *with_path, ci_job *job, naula_refusal *refusal);

void ci_shared_release(ci_shared *shared);

#endif
