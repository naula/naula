#ifndef NAULA_CI_FILE_H
#define NAULA_CI_FILE_H

/**
 * ci.json, format 1: which commands of a repo run and when. schema/ci.schema.json states the same file, and
 * test/cli/ci_file_test.c holds the two to each other. What a job with `use` does stands in ci.resolved.json;
 * jobs run from what ci_graph_read answers, never from ci.json alone.
 */

#include <stddef.h>
#include <stdint.h>

#include "ci_shared.h"

#define CI_FILE_NAME "ci.json"
#define CI_RESOLVED_NAME "ci.resolved.json"

/** What a host adds to the name of a job with `writes` for the job that commits them. */
#define CI_COMMIT_SUFFIX "-commit"

#define CI_DIGEST_SIZE 65

typedef struct ci_file {
    char *naula;
    ci_shared *shared;
    size_t shared_count;
    ci_job *jobs;
    size_t job_count;
    /** sha256 of what ci.json and the workflows beside it say, however they are laid out. */
    char digest[CI_DIGEST_SIZE];
} ci_file;

/**
 * Refuses with `ci-file-invalid`, naming the member as `jobs.page.writes[1]`, or with `ci-file-not-json`. What a job of a
 * shared workflow does is read with `reader`, and left out where that is NULL.
 */
naula_status ci_file_parse(const uint8_t *bytes, size_t length, const ci_shared_reader *reader, ci_file *file,
                           naula_refusal *refusal);

/** The ci.json ci_place_find finds in `repository`, with the jobs of the workflows beside it. */
naula_status ci_file_read(const char *repository, const ci_shared_reader *reader, ci_file *file,
                          naula_refusal *refusal);

/** Whether a job is a shared workflow, so ci.resolved.json says what it does. */
int ci_file_uses_shared(const ci_file *file);

/** The job `name`, NULL when the file has none. */
const ci_job *ci_file_job(const ci_file *file, const char *name);

/** The shared workflow `name`, NULL when the file has none. */
const ci_shared *ci_file_shared(const ci_file *file, const char *name);

/** Refuses a format this naula does not read, which is judged before the members, since a later one may have others. */
naula_status ci_file_judge_format(const cJSON *json, const member_path *root, naula_refusal *refusal);

/**
 * A host runs what a job writes in a second job named after it, so no other may have that name. Judged once it is known what
 * every job writes, as are the jobs whose checks it is marked with; `path` is that of the member `jobs`.
 */
naula_status ci_file_judge_names(const ci_file *file, const member_path *path, naula_refusal *refusal);

void ci_file_release(ci_file *file);

#endif
