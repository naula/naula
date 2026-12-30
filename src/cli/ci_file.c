#include "ci_file.h"

#include <string.h>

#include "chain_clone.h"
#include "cli.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "repo_file_internal.h"

#define FORMAT 1
#define JOB_LIMIT 200

static const member_file CI_FILE = {
    CI_FILE_NAME, "ci-file-invalid",
    "remove the member: ci.json holds format, naula, shared and jobs, and a job on with run, writes and minutes or with use "
    "and with"};
static const member_file RESOLVED_FILE = {CI_RESOLVED_NAME, "ci-resolved-invalid", "run naula ci write, which makes the file"};

static const char *const FORMAT_FIX = "write \"format\": 1, or run it with a newer naula";
static const char *const NAULA_FIX = "write the full commit of naula that runs the jobs, 40 or 64 lowercase hex";
static const char *const JOBS_FIX = "list each job by its name, for example \"jobs\": { \"test\": { ... } }";
static const char *const SHARED_FIX =
    "name each shared workflow with lowercase words joined by single hyphens, for example \"shared\": { \"test\": { ... } }";
static const char *const USE_FIX = "write the name of an entry of shared";
static const char *const FROM_FIX = "run naula ci write, which makes the file";
static const char *const JOB_NAME_FIX =
    "name it with lowercase words joined by single hyphens, a letter first, at most 64 characters";

/** What a file is read as; `is_resolved` for the one naula makes. */
typedef struct file_reading {
    const ci_shared_reader *reader;
    int is_resolved;
} file_reading;

const ci_shared *ci_file_shared(const ci_file *file, const char *name) {
    for (size_t index = 0; index < file->shared_count; index++) {
        if (strcmp(file->shared[index].name, name) == 0) {
            return &file->shared[index];
        }
    }
    return NULL;
}

static naula_status read_shared(const cJSON *shared, const member_path *path, ci_file *file, naula_refusal *refusal) {
    naula_status status = repo_file_check_members(shared, path, NULL, refusal);
    if (status == NAULA_OK && shared->child == NULL) {
        return repo_file_refuse(refusal, path, SHARED_FIX, "names no shared workflow");
    }
    if (status == NAULA_OK) {
        file->shared = repo_file_allocate_array((size_t)cJSON_GetArraySize(shared), sizeof *file->shared);
        status = file->shared == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    for (const cJSON *member = shared->child; status == NAULA_OK && member != NULL; member = member->next) {
        if (!ci_is_name(member->string)) {
            return repo_file_refuse(refusal, path, SHARED_FIX, "\"%.200s\" is no name of a shared workflow",
                                    member->string);
        }
        member_path entry_path = member_path_child(path, member->string);
        ci_shared *entry = &file->shared[file->shared_count++];
        entry->name = naula_memory_duplicate_text(member->string);
        status = entry->name == NULL ? NAULA_OUT_OF_MEMORY : ci_shared_read_entry(member, &entry_path, entry, refusal);
    }
    return status;
}

static naula_status read_used_job(const cJSON *json, const member_path *path, const file_reading *reading,
                                  const ci_file *file, ci_job *job, naula_refusal *refusal) {
    static const char *const members[] = {"on", "use", "with", NULL};
    const cJSON *use = cJSON_GetObjectItemCaseSensitive(json, "use");
    const cJSON *with = cJSON_GetObjectItemCaseSensitive(json, "with");
    member_path use_path = member_path_child(path, "use");
    member_path with_path = member_path_child(path, "with");
    naula_status status = repo_file_check_members(json, path, members, refusal);
    const ci_shared *shared = cJSON_IsString(use) ? ci_file_shared(file, use->valuestring) : NULL;
    if (status == NAULA_OK && shared == NULL) {
        return repo_file_refuse(refusal, &use_path, USE_FIX, "names no shared workflow of the file");
    }
    if (status == NAULA_OK) {
        status = ci_job_read_triggers(json, path, job, refusal);
    }
    if (status == NAULA_OK && with != NULL) {
        status = ci_shared_check_values(with, &with_path, refusal);
    }
    if (status == NAULA_OK) {
        job->uses = naula_memory_duplicate_text(shared->name);
        status = job->uses == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    return status == NAULA_OK && reading->reader != NULL
               ? ci_shared_read_work(shared, reading->reader, with, &with_path, job, refusal)
               : status;
}

/** The shared workflow a source names must be in the file, since the source is fetched by its entry. */
static naula_status judge_sources(const ci_file *file, const ci_job *job, const member_path *path,
                                  naula_refusal *refusal) {
    for (size_t index = 0; index < job->command_count; index++) {
        const ci_command *command = &job->commands[index];
        for (size_t word = 0; word < command->word_count; word++) {
            if (command->words[word].kind == CI_WORD_SOURCE &&
                ci_file_shared(file, command->words[word].shared) == NULL) {
                return repo_file_refuse(refusal, path, FROM_FIX, "takes a source of %.200s, which shared does not name",
                                        command->words[word].shared);
            }
        }
    }
    return NAULA_OK;
}

static naula_status read_job(const cJSON *json, const member_path *path, const file_reading *reading,
                             const ci_file *file, ci_job *job, naula_refusal *refusal) {
    static const char *const members[] = {"on", "run", "writes", "minutes", NULL};
    if (!reading->is_resolved && cJSON_IsObject(json) && cJSON_GetObjectItemCaseSensitive(json, "use") != NULL) {
        return read_used_job(json, path, reading, file, job, refusal);
    }
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status == NAULA_OK) {
        status = ci_job_read_triggers(json, path, job, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_job_read_work(json, path, reading->is_resolved ? &CI_SCOPE_RESOLVED : NULL, job, refusal);
    }
    return status == NAULA_OK ? judge_sources(file, job, path, refusal) : status;
}

static naula_status read_jobs(const cJSON *jobs, const member_path *path, const file_reading *reading, ci_file *file,
                              naula_refusal *refusal) {
    naula_status status = repo_file_check_members(jobs, path, NULL, refusal);
    if (status == NAULA_OK && jobs->child == NULL) {
        return repo_file_refuse(refusal, path, JOBS_FIX, "names no job");
    }
    if (status == NAULA_OK && cJSON_GetArraySize(jobs) > JOB_LIMIT) {
        return repo_file_refuse(refusal, path, JOBS_FIX, "names more than %d jobs", JOB_LIMIT);
    }
    if (status == NAULA_OK) {
        file->jobs = repo_file_allocate_array((size_t)cJSON_GetArraySize(jobs), sizeof *file->jobs);
        status = file->jobs == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    for (const cJSON *member = jobs->child; status == NAULA_OK && member != NULL; member = member->next) {
        if (!ci_is_name(member->string)) {
            return repo_file_refuse(refusal, path, JOB_NAME_FIX, "\"%.200s\" is no name of a job", member->string);
        }
        member_path job_path = member_path_child(path, member->string);
        ci_job *job = &file->jobs[file->job_count++];
        job->name = naula_memory_duplicate_text(member->string);
        status = job->name == NULL ? NAULA_OUT_OF_MEMORY : read_job(member, &job_path, reading, file, job, refusal);
    }
    return status;
}

/** A host runs what a job writes in a second job named after it, so no other may have that name. */
static naula_status judge_names(const ci_file *file, const member_path *path, naula_refusal *refusal) {
    for (size_t index = 0; index < file->job_count; index++) {
        const char *name = file->jobs[index].name;
        size_t length = strlen(name);
        for (size_t other = 0; other < file->job_count; other++) {
            const ci_job *writer = &file->jobs[other];
            size_t stem = strlen(writer->name);
            if (writer->writes.count > 0 && length == stem + strlen(CI_COMMIT_SUFFIX) &&
                strncmp(name, writer->name, stem) == 0 && strcmp(name + stem, CI_COMMIT_SUFFIX) == 0) {
                return repo_file_refuse(refusal, path, "give it another name",
                                        "\"%s\" is the name of the job that commits what %s writes", name, writer->name);
            }
        }
    }
    return NAULA_OK;
}

naula_status ci_file_judge_format(const cJSON *json, const member_path *root, naula_refusal *refusal) {
    const cJSON *format = cJSON_IsObject(json) ? cJSON_GetObjectItemCaseSensitive(json, "format") : NULL;
    member_path path = member_path_child(root, "format");
    if (cJSON_IsObject(json) && format == NULL) {
        return repo_file_refuse(refusal, &path, FORMAT_FIX, "is missing");
    }
    if (format != NULL && !(cJSON_IsNumber(format) && format->valuedouble == FORMAT)) {
        return repo_file_refuse(refusal, &path, FORMAT_FIX, "is not %d", FORMAT);
    }
    return NAULA_OK;
}

static int is_digest(const char *text) {
    return strlen(text) == CI_DIGEST_SIZE - 1 && repo_file_is_commit(text);
}

/** A resolved form says which ci.json it was made from; ci.json itself is hashed as cJSON prints it. */
static naula_status read_digest(const cJSON *json, const member_path *root, const file_reading *reading, ci_file *file,
                                naula_refusal *refusal) {
    if (reading->is_resolved) {
        char *from = NULL;
        naula_status status = repo_file_require(json, root, "from", FROM_FIX, refusal);
        if (status == NAULA_OK) {
            status = repo_file_read_text(json, root, "from", is_digest, FROM_FIX, &from, refusal);
        }
        if (status == NAULA_OK) {
            memcpy(file->digest, from, CI_DIGEST_SIZE);
        }
        naula_memory_release(from);
        return status;
    }
    char *printed = cJSON_PrintUnformatted(json);
    if (printed == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    chain_clone_hash(printed, CI_DIGEST_SIZE - 1, file->digest);
    cJSON_free(printed);
    return NAULA_OK;
}

static naula_status read_root(const cJSON *json, const file_reading *reading, ci_file *file, naula_refusal *refusal) {
    static const char *const members[] = {"format", "naula", "shared", "jobs", NULL};
    static const char *const resolved_members[] = {"format", "from", "naula", "shared", "jobs", NULL};
    const cJSON *shared = cJSON_GetObjectItemCaseSensitive(json, "shared");
    member_path root = member_path_root_of(reading->is_resolved ? &RESOLVED_FILE : &CI_FILE);
    member_path shared_path = member_path_child(&root, "shared");
    member_path jobs = member_path_child(&root, "jobs");
    naula_status status = ci_file_judge_format(json, &root, refusal);
    if (status == NAULA_OK) {
        status = repo_file_check_members(json, &root, reading->is_resolved ? resolved_members : members, refusal);
    }
    if (status == NAULA_OK) {
        status = read_digest(json, &root, reading, file, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_require(json, &root, "naula", NAULA_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_require(json, &root, "jobs", JOBS_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, &root, "naula", repo_file_is_commit, NAULA_FIX, &file->naula, refusal);
    }
    if (status == NAULA_OK && shared != NULL) {
        status = read_shared(shared, &shared_path, file, refusal);
    }
    if (status == NAULA_OK) {
        status = read_jobs(cJSON_GetObjectItemCaseSensitive(json, "jobs"), &jobs, reading, file, refusal);
    }
    return status == NAULA_OK ? judge_names(file, &jobs, refusal) : status;
}

static naula_status parse(const uint8_t *bytes, size_t length, const file_reading *reading, ci_file *file,
                          naula_refusal *refusal) {
    memset(file, 0, sizeof *file);
    cJSON *json = NULL;
    const char *reason = NULL;
    naula_status status = naula_json_parse(bytes, length, &json, &reason);
    if (status == NAULA_MALFORMED && reading->is_resolved) {
        naula_refuse_on_one_line(refusal, RESOLVED_FILE.refusal_code, FROM_FIX, "ci.resolved.json %s", reason);
    } else if (status == NAULA_MALFORMED) {
        naula_refuse_on_one_line(refusal, "ci-file-not-json", "write ci.json as one JSON object in UTF-8", "ci.json %s", reason);
    }
    if (status == NAULA_OK) {
        status = read_root(json, reading, file, refusal);
    }
    cJSON_Delete(json);
    if (status != NAULA_OK) {
        ci_file_release(file);
    }
    return status;
}

naula_status ci_file_parse(const uint8_t *bytes, size_t length, const ci_shared_reader *reader, ci_file *file,
                           naula_refusal *refusal) {
    const file_reading reading = {reader, 0};
    return parse(bytes, length, &reading, file, refusal);
}

naula_status ci_file_parse_resolved(const uint8_t *bytes, size_t length, ci_file *file, naula_refusal *refusal) {
    const file_reading reading = {NULL, 1};
    return parse(bytes, length, &reading, file, refusal);
}

naula_status ci_file_read(const char *repository, const ci_shared_reader *reader, ci_file *file,
                          naula_refusal *refusal) {
    memset(file, 0, sizeof *file);
    char *path = cli_join(repository, CI_FILE_NAME);
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, &bytes, &length, refusal);
    if (status == NAULA_NOT_FOUND) {
        naula_refuse_on_one_line(refusal, "ci-file-missing", "write one there, or name another folder with --repo",
                                 "%s holds no ci.json", repository);
        status = NAULA_REFUSED;
    } else if (status == NAULA_OK) {
        status = ci_file_parse(bytes, length, reader, file, refusal);
    }
    naula_memory_release(bytes);
    naula_memory_release(path);
    return status;
}

int ci_file_uses_shared(const ci_file *file) {
    for (size_t index = 0; index < file->job_count; index++) {
        if (file->jobs[index].uses != NULL) {
            return 1;
        }
    }
    return 0;
}

const ci_job *ci_file_job(const ci_file *file, const char *name) {
    for (size_t index = 0; index < file->job_count; index++) {
        if (strcmp(file->jobs[index].name, name) == 0) {
            return &file->jobs[index];
        }
    }
    return NULL;
}

void ci_file_release(ci_file *file) {
    for (size_t index = 0; index < file->job_count; index++) {
        ci_job_release(&file->jobs[index]);
    }
    naula_memory_release(file->jobs);
    for (size_t index = 0; index < file->shared_count; index++) {
        ci_shared_release(&file->shared[index]);
    }
    naula_memory_release(file->shared);
    naula_memory_release(file->naula);
    memset(file, 0, sizeof *file);
}
