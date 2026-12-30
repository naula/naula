#ifndef NAULA_CI_FILE_H
#define NAULA_CI_FILE_H

/**
 * ci.json, format 1: which commands of a repo run and when. schema/ci.schema.json states the same file, and
 * test/cli/ci_file_test.c holds the two to each other.
 */

#include <stddef.h>
#include <stdint.h>

#include "naula/status.h"

#define CI_FILE_NAME "ci.json"
#define CI_JOB_NAME_LIMIT 64
#define CI_HOST_NAME_LIMIT 253

/** `items` ends with a NULL past `count`, so a command's words are naula_run's arguments as they stand. */
typedef struct ci_texts {
    char **items;
    size_t count;
} ci_texts;

/** A branch is named by its role alone; which branch that is on a host is not the file's to say. */
typedef struct ci_triggers {
    int push_default;
    int push_development;
    int pull;
    int tag;
    int manual;
    char *schedule;
} ci_triggers;

typedef struct ci_job {
    char *name;
    ci_triggers on;
    ci_texts *commands;
    size_t command_count;
    ci_texts reads;
    ci_texts writes;
} ci_job;

typedef struct ci_file {
    char *naula;
    ci_job *jobs;
    size_t job_count;
} ci_file;

/** Refuses with `ci-file-invalid`, naming the member as `jobs.page.writes[1]`, or with `ci-file-not-json`. */
naula_status ci_file_parse(const uint8_t *bytes, size_t length, ci_file *file, naula_refusal *refusal);

/** The ci.json at the top of `repository`, refused with `ci-file-missing` where there is none. */
naula_status ci_file_read(const char *repository, ci_file *file, naula_refusal *refusal);

/** The job `name`, NULL when the file has none. */
const ci_job *ci_file_job(const ci_file *file, const char *name);

void ci_file_release(ci_file *file);

#endif
