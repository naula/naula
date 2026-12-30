#ifndef NAULA_CI_FILE_H
#define NAULA_CI_FILE_H

/**
 * ci.json, format 1: which commands of a repo run and when. schema/ci.schema.json states the same file, and
 * test/cli/ci_file_test.c holds the two to each other. ci.resolved.json holds the same jobs with nothing shared left in
 * them; jobs run from what ci_graph_read answers, never from ci.json alone.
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
    /** sha256 of what ci.json says, however it is laid out; in a resolved form, of the ci.json it was made from. */
    char digest[CI_DIGEST_SIZE];
} ci_file;

/**
 * Refuses with `ci-file-invalid`, naming the member as `jobs.page.writes[1]`, or with `ci-file-not-json`. What a job of a
 * shared workflow does is read with `reader`, and left out where that is NULL.
 */
naula_status ci_file_parse(const uint8_t *bytes, size_t length, const ci_shared_reader *reader, ci_file *file,
                           naula_refusal *refusal);

/** ci.resolved.json as ci_resolved_text writes it, refused with `ci-resolved-invalid`. */
naula_status ci_file_parse_resolved(const uint8_t *bytes, size_t length, ci_file *file, naula_refusal *refusal);

/** The ci.json at the top of `repository`, refused with `ci-file-missing` where there is none. */
naula_status ci_file_read(const char *repository, const ci_shared_reader *reader, ci_file *file,
                          naula_refusal *refusal);

/** Whether a job is a shared workflow, so jobs run from the resolved form. */
int ci_file_uses_shared(const ci_file *file);

/** The job `name`, NULL when the file has none. */
const ci_job *ci_file_job(const ci_file *file, const char *name);

/** The shared workflow `name`, NULL when the file has none. */
const ci_shared *ci_file_shared(const ci_file *file, const char *name);

/** Refuses a format this naula does not read, which is judged before the members, since a later one may have others. */
naula_status ci_file_judge_format(const cJSON *json, const member_path *root, naula_refusal *refusal);

void ci_file_release(ci_file *file);

#endif
