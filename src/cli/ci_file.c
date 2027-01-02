#include "ci_file.h"

#include <string.h>

#include "chain_clone.h"
#include "ci_place.h"
#include "ci_workflows.h"
#include "cli.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "repo_file_internal.h"

#define FORMAT 1
#define JOB_LIMIT 200

static const member_file CI_FILE = {
    CI_FILE_NAME, "ci-file-invalid",
    "remove the member: ci.json holds format, naula, shared and jobs, and a job on, systems, needs, marks, "
    "siblings, history and login with run, writes, minutes and tools, with use and with, or on, needs and marks with does"};

static const char *const FORMAT_FIX = "write \"format\": 1, or run it with a newer naula";
static const char *const NAULA_FIX = "write the full commit of naula that runs the jobs, 40 or 64 lowercase hex";
static const char *const JOBS_FIX = "list each job by its name, for example \"jobs\": { \"test\": { ... } }, here or in .naula/workflows";
static const char *const SHARED_FIX =
    "name each shared workflow with lowercase words joined by single hyphens, for example \"shared\": { \"test\": { ... } }";
static const char *const WITH_FIX = "give a value for each input the workflow asks for, or leave with out";
static const char *const USE_FIX = "write the name of an entry of shared";
static const char *const DOES_FIX = "write \"check\" or \"promote\", or the commands in run";
static const char *const PROMOTE_NEEDS_FIX = "name the jobs that test it in needs";
static const char *const PROMOTE_ON_FIX = "start it on a push to development, by a person, or both";
static const char *const NEED_FIX = "name other jobs of the repo, none of which waits for this one";
static const char *const MARK_FIX = "name a job of one system that has run, and no writes of its own";
static const char *const MARK_NEED_FIX = "name it in needs as well";
static const char *const MARKER_FIX = "take marks out, or give the job writes or \"does\": \"promote\"";
static const char *const MARK_SIBLINGS_FIX = "give this job \"siblings\": true as well";
static const char *const NEED_START_FIX = "let the needed job start on that too, or take it from this one";
static const char *const JOB_NAME_FIX =
    "name it with lowercase words joined by single hyphens, a letter first, at most 64 characters";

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

static naula_status read_used_job(const cJSON *json, const member_path *path, const ci_shared_reader *reader,
                                  const ci_file *file, ci_job *job, naula_refusal *refusal) {
    static const char *const members[] = {"on", "systems", "needs", "marks", "siblings", "history", "login", "use", "with", NULL};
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
        status = repo_file_check_members(with, &with_path, NULL, refusal);
    }
    if (status == NAULA_OK && with != NULL && with->child == NULL) {
        return repo_file_refuse(refusal, &with_path, WITH_FIX, "gives no value");
    }
    if (status == NAULA_OK) {
        job->uses = naula_memory_duplicate_text(shared->name);
        status = job->uses == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    return status == NAULA_OK && reader != NULL
               ? ci_shared_read_work(shared, reader, with, &with_path, job, refusal)
               : status;
}

/** Only what was tested is promoted, and only from the one branch that is. */
static naula_status judge_promotion(const ci_job *job, const member_path *path, naula_refusal *refusal) {
    const ci_triggers *on = &job->on;
    member_path on_path = member_path_child(path, "on");
    if (job->needs.count == 0) {
        return repo_file_refuse(refusal, path, PROMOTE_NEEDS_FIX, "promotes without waiting for a test");
    }
    if (on->push_default || on->push_any || on->pull || on->tag || on->schedule != NULL) {
        return repo_file_refuse(refusal, &on_path, PROMOTE_ON_FIX, "starts a promotion from elsewhere than development");
    }
    return NAULA_OK;
}

static naula_status read_check(const member_path *path, ci_job *job, naula_refusal *refusal) {
    cJSON *work = cJSON_Parse("{\"run\":[[\"naula\",\"check\"]]}");
    naula_status status = work == NULL ? NAULA_OUT_OF_MEMORY : ci_job_read_work(work, path, NULL, job, refusal);
    cJSON_Delete(work);
    return status;
}

static naula_status read_own_job(const cJSON *json, const member_path *path, ci_job *job, naula_refusal *refusal) {
    static const char *const members[] = {"on", "needs", "marks", "does", NULL};
    const cJSON *does = cJSON_GetObjectItemCaseSensitive(json, "does");
    const char *what = cJSON_IsString(does) ? does->valuestring : "";
    member_path does_path = member_path_child(path, "does");
    naula_status status = repo_file_check_members(json, path, members, refusal);
    job->checks = strcmp(what, "check") == 0;
    job->promotes = strcmp(what, "promote") == 0;
    if (status == NAULA_OK && !job->checks && !job->promotes) {
        return repo_file_refuse(refusal, &does_path, DOES_FIX, "is nothing naula does as a job");
    }
    if (status == NAULA_OK) {
        status = ci_job_read_triggers(json, path, job, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    return job->promotes ? judge_promotion(job, path, refusal) : read_check(path, job, refusal);
}

static naula_status read_job(const cJSON *json, const member_path *path, const ci_shared_reader *reader,
                             const ci_file *file, ci_job *job, naula_refusal *refusal) {
    static const char *const members[] = {"on",      "systems", "needs",   "siblings", "history",
                                          "login",   "marks",   "run",     "writes",   "minutes", "tools", NULL};
    if (cJSON_IsObject(json) && cJSON_GetObjectItemCaseSensitive(json, "use") != NULL) {
        return read_used_job(json, path, reader, file, job, refusal);
    }
    if (cJSON_IsObject(json) && cJSON_GetObjectItemCaseSensitive(json, "does") != NULL) {
        return read_own_job(json, path, job, refusal);
    }
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status == NAULA_OK) {
        status = ci_job_read_triggers(json, path, job, refusal);
    }
    return status == NAULA_OK ? ci_job_read_work(json, path, NULL, job, refusal) : status;
}

static naula_status read_jobs(const cJSON *jobs, const member_path *path, const ci_shared_reader *reader,
                              ci_file *file, naula_refusal *refusal) {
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
        status = job->name == NULL ? NAULA_OUT_OF_MEMORY : read_job(member, &job_path, reader, file, job, refusal);
    }
    return status;
}

static int are_settled(const ci_file *file, const ci_job *job, const int *settled) {
    for (size_t index = 0; index < job->needs.count; index++) {
        if (!settled[ci_file_job(file, job->needs.items[index]) - file->jobs]) {
            return 0;
        }
    }
    return 1;
}

static const ci_job *unsettled_need(const ci_file *file, const ci_job *job, const int *settled) {
    for (size_t index = 0; index < job->needs.count; index++) {
        const ci_job *needed = ci_file_job(file, job->needs.items[index]);
        if (!settled[needed - file->jobs]) {
            return needed;
        }
    }
    return NULL;
}

/** A job that waits for itself, through what it needs, NULL where none does. Every need is a job of the file by now. */
static const ci_job *find_circle(const ci_file *file) {
    int settled[JOB_LIMIT] = {0};
    size_t left = file->job_count;
    for (size_t before = left + 1; left < before;) {
        before = left;
        for (size_t index = 0; index < file->job_count; index++) {
            if (!settled[index] && are_settled(file, &file->jobs[index], settled)) {
                settled[index] = 1;
                left--;
            }
        }
    }
    const ci_job *job = NULL;
    for (size_t index = 0; left > 0 && job == NULL; index++) {
        job = settled[index] ? NULL : &file->jobs[index];
    }
    for (size_t step = 0; job != NULL && step < file->job_count; step++) {
        job = unsettled_need(file, job, settled);
    }
    return job;
}

static naula_status judge_need(const ci_file *file, const ci_job *job, const char *name, const member_path *path,
                               naula_refusal *refusal) {
    const ci_job *needed = ci_file_job(file, name);
    if (needed == NULL) {
        return repo_file_refuse(refusal, path, NEED_FIX, "\"%s\" is no job of the file", name);
    }
    const char *start = ci_job_start_lacking(job, needed);
    if (start != NULL) {
        return repo_file_refuse(refusal, path, NEED_START_FIX, "%s starts %s and not %s, so %s would never run then", start,
                                job->name, name, job->name);
    }
    return NAULA_OK;
}

/** A job waits only for jobs the same start brings, and none waits for itself. */
static naula_status judge_needs(const ci_file *file, const member_path *path, naula_refusal *refusal) {
    for (size_t index = 0; index < file->job_count; index++) {
        const ci_job *job = &file->jobs[index];
        member_path job_path = member_path_child(path, job->name);
        member_path needs = member_path_child(&job_path, "needs");
        for (size_t need = 0; need < job->needs.count; need++) {
            member_path entry = member_path_index(&needs, need);
            naula_status status = judge_need(file, job, job->needs.items[need], &entry, refusal);
            if (status != NAULA_OK) {
                return status;
            }
        }
    }
    const ci_job *circle = find_circle(file);
    if (circle != NULL) {
        member_path job_path = member_path_child(path, circle->name);
        member_path needs = member_path_child(&job_path, "needs");
        return repo_file_refuse(refusal, &needs, NEED_FIX, "leads back to %s", circle->name);
    }
    return NAULA_OK;
}

/** What a job writes is judged by the marked one before it is committed; what is promoted was judged in the same run. */
static naula_status judge_mark(const ci_file *file, const ci_job *job, const char *name, const member_path *path,
                               naula_refusal *refusal) {
    const ci_job *marked = ci_file_job(file, name);
    if (marked == NULL) {
        return repo_file_refuse(refusal, path, MARK_FIX, "\"%s\" is no job of the file", name);
    }
    if (marked == job || marked->writes.count > 0 || marked->promotes || marked->checks || marked->systems.count > 1) {
        return repo_file_refuse(refusal, path, MARK_FIX, "%s is no check a commit can be marked with", name);
    }
    if (job->promotes && !ci_texts_hold(&job->needs, name)) {
        return repo_file_refuse(refusal, path, MARK_NEED_FIX, "%s has not judged what is promoted", name);
    }
    if (!job->promotes && marked->has_siblings && !job->has_siblings) {
        return repo_file_refuse(refusal, path, MARK_SIBLINGS_FIX, "%s needs the dependencies, and %s has none placed", name,
                                job->name);
    }
    return NAULA_OK;
}

static int is_still_unread(const ci_job *job) {
    return job->uses != NULL && job->command_count == 0;
}

static naula_status judge_marks(const ci_file *file, const member_path *path, naula_refusal *refusal) {
    for (size_t index = 0; index < file->job_count; index++) {
        const ci_job *job = &file->jobs[index];
        member_path job_path = member_path_child(path, job->name);
        member_path marks = member_path_child(&job_path, "marks");
        if (job->marks.count > 0 && job->writes.count == 0 && !job->promotes && !is_still_unread(job)) {
            return repo_file_refuse(refusal, &marks, MARKER_FIX, "marks a commit, and the job makes none");
        }
        for (size_t mark = 0; mark < job->marks.count; mark++) {
            member_path entry = member_path_index(&marks, mark);
            naula_status status = judge_mark(file, job, job->marks.items[mark], &entry, refusal);
            if (status != NAULA_OK) {
                return status;
            }
        }
    }
    return NAULA_OK;
}

naula_status ci_file_judge_names(const ci_file *file, const member_path *path, naula_refusal *refusal) {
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
    return judge_marks(file, path, refusal);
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

static naula_status take_digest(const cJSON *json, ci_file *file) {
    char *printed = cJSON_PrintUnformatted(json);
    if (printed == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    chain_clone_hash(printed, CI_DIGEST_SIZE - 1, file->digest);
    cJSON_free(printed);
    return NAULA_OK;
}

static naula_status read_root(const cJSON *json, const ci_shared_reader *reader, ci_file *file, naula_refusal *refusal) {
    static const char *const members[] = {"format", "naula", "shared", "jobs", NULL};
    const cJSON *shared = cJSON_GetObjectItemCaseSensitive(json, "shared");
    member_path root = member_path_root_of(&CI_FILE);
    member_path shared_path = member_path_child(&root, "shared");
    member_path jobs = member_path_child(&root, "jobs");
    naula_status status = ci_file_judge_format(json, &root, refusal);
    if (status == NAULA_OK) {
        status = repo_file_check_members(json, &root, members, refusal);
    }
    if (status == NAULA_OK) {
        status = take_digest(json, file);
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
        status = read_jobs(cJSON_GetObjectItemCaseSensitive(json, "jobs"), &jobs, reader, file, refusal);
    }
    if (status == NAULA_OK) {
        status = judge_needs(file, &jobs, refusal);
    }
    return status == NAULA_OK ? ci_file_judge_names(file, &jobs, refusal) : status;
}

/** `folder` holds the workflows beside the file, NULL for a file that stands alone. */
static naula_status parse_with(const uint8_t *bytes, size_t length, const char *folder, const ci_shared_reader *reader,
                               ci_file *file, naula_refusal *refusal) {
    memset(file, 0, sizeof *file);
    cJSON *json = NULL;
    const char *reason = NULL;
    naula_status status = naula_json_parse(bytes, length, &json, &reason);
    if (status == NAULA_MALFORMED) {
        naula_refuse_on_one_line(refusal, "ci-file-not-json", "write ci.json as one JSON object in UTF-8", "ci.json %s", reason);
    }
    if (status == NAULA_OK && folder != NULL) {
        status = ci_workflows_join(folder, json, refusal);
    }
    if (status == NAULA_OK) {
        status = read_root(json, reader, file, refusal);
    }
    cJSON_Delete(json);
    if (status != NAULA_OK) {
        ci_file_release(file);
    }
    return status;
}

naula_status ci_file_parse(const uint8_t *bytes, size_t length, const ci_shared_reader *reader, ci_file *file,
                           naula_refusal *refusal) {
    return parse_with(bytes, length, NULL, reader, file, refusal);
}

naula_status ci_file_read(const char *repository, const ci_shared_reader *reader, ci_file *file,
                          naula_refusal *refusal) {
    memset(file, 0, sizeof *file);
    const char *folder = NULL;
    naula_status status = ci_place_find(repository, &folder, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *path = cli_format("%s/%s" CI_FILE_NAME, repository, folder);
    uint8_t *bytes = NULL;
    size_t length = 0;
    char *beside = folder[0] == '\0' ? NULL : cli_format("%s/" CI_FOLDER, repository);
    status = path == NULL || (beside == NULL && folder[0] != '\0') ? NAULA_OUT_OF_MEMORY
                                                                   : cli_read_file(path, &bytes, &length, refusal);
    if (status == NAULA_OK) {
        status = parse_with(bytes, length, beside, reader, file, refusal);
    }
    naula_memory_release(beside);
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
