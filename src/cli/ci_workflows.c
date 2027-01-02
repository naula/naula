#include "ci_workflows.h"

#include <string.h>

#include "ci_disk.h"
#include "cli.h"
#include "disk.h"
#include "naula/json.h"
#include "naula/memory.h"

static const char *const FILE_FIX = "let it hold only jobs, for example { \"jobs\": { \"test\": { ... } } }, in a file named <name>.json";

static naula_status refuse_file(const char *name, const char *reason, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-workflow-invalid", FILE_FIX, CI_WORKFLOWS_FOLDER "/%s %s", name, reason);
    return NAULA_REFUSED;
}

static int is_workflow_name(const char *name) {
    size_t length = strlen(name);
    return length > 5 && strcmp(name + length - 5, ".json") == 0;
}

static naula_status read_json(const char *folder, const char *name, cJSON **json, naula_refusal *refusal) {
    char *path = cli_format("%s/%s", folder, name);
    uint8_t *bytes = NULL;
    size_t length = 0;
    const char *reason = NULL;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, &bytes, &length, refusal);
    if (status == NAULA_OK) {
        status = naula_json_parse(bytes, length, json, &reason);
    }
    naula_memory_release(bytes);
    naula_memory_release(path);
    return status == NAULA_MALFORMED ? refuse_file(name, reason, refusal) : status;
}

static int holds_only_jobs(const cJSON *json) {
    const cJSON *jobs = cJSON_IsObject(json) ? json->child : NULL;
    return jobs != NULL && jobs->next == NULL && strcmp(jobs->string, "jobs") == 0 && cJSON_IsObject(jobs) &&
           jobs->child != NULL;
}

static naula_status move_jobs(const char *name, cJSON *from, cJSON *to, naula_refusal *refusal) {
    while (from->child != NULL) {
        cJSON *job = cJSON_DetachItemViaPointer(from, from->child);
        if (cJSON_GetObjectItemCaseSensitive(to, job->string) != NULL) {
            naula_refuse_on_one_line(refusal, "ci-job-twice", "give each job of the repo a name of its own",
                                     CI_WORKFLOWS_FOLDER "/%s holds the job %.200s, which another file or this one holds too",
                                     name, job->string);
            cJSON_Delete(job);
            return NAULA_REFUSED;
        }
        cJSON_AddItemToArray(to, job);
    }
    return NAULA_OK;
}

static naula_status join_file(const char *folder, const char *name, cJSON *jobs, naula_refusal *refusal) {
    cJSON *json = NULL;
    if (!is_workflow_name(name)) {
        return refuse_file(name, "is no file of jobs", refusal);
    }
    naula_status status = read_json(folder, name, &json, refusal);
    if (status == NAULA_OK) {
        status = holds_only_jobs(json) ? move_jobs(name, json->child, jobs, refusal)
                                       : refuse_file(name, "holds no jobs, or more than them", refusal);
    }
    cJSON_Delete(json);
    return status;
}

/** The jobs of ci.json, made where it has none; NULL where it is no object or its jobs are none, which its reader refuses. */
static cJSON *jobs_of(cJSON *root) {
    cJSON *jobs = cJSON_GetObjectItemCaseSensitive(root, "jobs");
    if (jobs == NULL && cJSON_IsObject(root)) {
        jobs = cJSON_AddObjectToObject(root, "jobs");
    }
    return cJSON_IsObject(jobs) ? jobs : NULL;
}

naula_status ci_workflows_join(const char *folder, cJSON *root, naula_refusal *refusal) {
    char **names = NULL;
    size_t count = 0;
    char *below = cli_format("%s/" CI_WORKFLOWS_FOLDER, folder);
    if (below == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = cli_exists(below) ? ci_disk_names(below, &names, &count, refusal) : NAULA_OK;
    cJSON *jobs = status == NAULA_OK && count > 0 ? jobs_of(root) : NULL;
    for (size_t index = 0; jobs != NULL && status == NAULA_OK && index < count; index++) {
        status = join_file(below, names[index], jobs, refusal);
    }
    disk_names_release(names, count);
    naula_memory_release(below);
    return status;
}
