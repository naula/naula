#include "ci_file.h"

#include <string.h>

#include "ci_output.h"
#include "ci_schedule.h"
#include "cli.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "repo_file_internal.h"

#define FORMAT 1
#define DEFAULT_ROLE "default"
#define DEVELOPMENT_ROLE "development"

static const member_file CI_FILE = {
    CI_FILE_NAME, "ci-file-invalid",
    "remove the member: ci.json holds format, naula and jobs, and a job on, run, reads and writes"};

static const char *const FORMAT_FIX = "write \"format\": 1, or run it with a newer naula";
static const char *const NAULA_FIX = "write the full commit of naula that runs the jobs, 40 or 64 lowercase hex";
static const char *const JOBS_FIX = "list each job by its name, for example \"jobs\": { \"test\": { ... } }";
static const char *const JOB_NAME_FIX =
    "name it with lowercase words joined by single hyphens, a letter first, at most 64 characters";
static const char *const ON_FIX = "say what starts the job with at least one of push, pull, tag, schedule and manual";
static const char *const SWITCH_FIX = "write true, or leave it out";
static const char *const PUSH_FIX = "list \"default\", \"development\" or both, never a branch's own name";
static const char *const SCHEDULE_FIX =
    "write minute, hour, day of the month, month and day of the week (0 is Sunday) in numbers and UTC, for example "
    "\"17 5 * * *\"";
static const char *const RUN_FIX =
    "write each command as a list of words, for example \"run\": [[\"tool\", \"make\"]], since no shell reads it";
static const char *const READS_FIX = "list each host once by its lowercase name alone, for example \"api.example.org\"";
static const char *const WRITES_FIX =
    "list each file once by its path in the repo, for example \"page/*.svg\", where * stands for any characters of one "
    "name";
static const char *const PROTECTED_FIX =
    "name the files one by one, none of them ci.json, ci.lua, repo.json, .gitlab-ci.yml or below .github, .forgejo, "
    ".gitea or .git, which say what runs";
static const char *const PULL_FIX = "take pull out, or give the pull request a job of its own without writes";

typedef struct text_rule {
    int (*is_valid)(const char *text);
    const char *fix;
    int once;
} text_rule;

static int is_push_role(const char *text) {
    return strcmp(text, DEFAULT_ROLE) == 0 || strcmp(text, DEVELOPMENT_ROLE) == 0;
}

static int is_lowercase_or_digit(char character) {
    return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9');
}

static int is_letter(char character) {
    return character >= 'a' && character <= 'z';
}

static int is_job_name(const char *text) {
    return strlen(text) <= CI_JOB_NAME_LIMIT && is_letter(text[0]) && strchr(text, '.') == NULL &&
           repo_file_is_import_name(text);
}

static int is_label(const char *label, size_t length) {
    if (length == 0 || label[0] == '-' || label[length - 1] == '-') {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!is_lowercase_or_digit(label[index]) && label[index] != '-') {
            return 0;
        }
    }
    return 1;
}

/** A name of at least two labels whose last starts with a letter, so no address in numbers and no `localhost`. */
static int is_host_name(const char *text) {
    const char *last = strrchr(text, '.');
    if (strlen(text) > CI_HOST_NAME_LIMIT || last == NULL || !is_letter(last[1])) {
        return 0;
    }
    for (const char *dot = strchr(text, '.'); dot != NULL; dot = strchr(text, '.')) {
        if (!is_label(text, (size_t)(dot - text))) {
            return 0;
        }
        text = dot + 1;
    }
    return is_label(text, strlen(text));
}

static int is_listed(const ci_texts *texts, const char *text) {
    for (size_t index = 0; index < texts->count; index++) {
        if (strcmp(texts->items[index], text) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status read_texts(const cJSON *list, const member_path *path, const text_rule *rule, ci_texts *texts,
                               naula_refusal *refusal) {
    if (!cJSON_IsArray(list) || list->child == NULL) {
        return repo_file_refuse(refusal, path, rule->fix, "is not a list of at least one text");
    }
    texts->items = repo_file_allocate_array((size_t)cJSON_GetArraySize(list) + 1, sizeof *texts->items);
    if (texts->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (const cJSON *item = list->child; item != NULL; item = item->next) {
        member_path item_path = member_path_index(path, texts->count);
        if (!cJSON_IsString(item)) {
            return repo_file_refuse(refusal, &item_path, rule->fix, "is not a text");
        }
        if (!rule->is_valid(item->valuestring)) {
            return repo_file_refuse(refusal, &item_path, rule->fix, "\"%.200s\" is out of shape", item->valuestring);
        }
        if (rule->once && is_listed(texts, item->valuestring)) {
            return repo_file_refuse(refusal, &item_path, rule->fix, "\"%.200s\" is listed twice", item->valuestring);
        }
        texts->items[texts->count] = naula_memory_duplicate_text(item->valuestring);
        if (texts->items[texts->count] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        texts->count++;
    }
    return NAULA_OK;
}

static void release_texts(ci_texts *texts) {
    for (size_t index = 0; index < texts->count; index++) {
        naula_memory_release(texts->items[index]);
    }
    naula_memory_release(texts->items);
}

static naula_status read_optional_texts(const cJSON *job, const member_path *path, const char *name,
                                        const text_rule *rule, ci_texts *texts, naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(job, name);
    member_path list_path = member_path_child(path, name);
    return list == NULL ? NAULA_OK : read_texts(list, &list_path, rule, texts, refusal);
}

static naula_status read_switch(const cJSON *on, const member_path *path, const char *name, int *is_on,
                                naula_refusal *refusal) {
    const cJSON *member = cJSON_GetObjectItemCaseSensitive(on, name);
    if (member != NULL && !cJSON_IsTrue(member)) {
        member_path switch_path = member_path_child(path, name);
        return repo_file_refuse(refusal, &switch_path, SWITCH_FIX, "is not true");
    }
    *is_on = member != NULL;
    return NAULA_OK;
}

static naula_status read_push(const cJSON *on, const member_path *path, ci_triggers *triggers, naula_refusal *refusal) {
    const text_rule rule = {is_push_role, PUSH_FIX, 1};
    ci_texts named = {NULL, 0};
    naula_status status = read_optional_texts(on, path, "push", &rule, &named, refusal);
    triggers->push_default = is_listed(&named, DEFAULT_ROLE);
    triggers->push_development = is_listed(&named, DEVELOPMENT_ROLE);
    release_texts(&named);
    return status;
}

static naula_status read_triggers(const cJSON *on, const member_path *path, ci_triggers *triggers,
                                  naula_refusal *refusal) {
    static const char *const members[] = {"push", "pull", "tag", "schedule", "manual", NULL};
    naula_status status = repo_file_check_members(on, path, members, refusal);
    if (status == NAULA_OK && on->child == NULL) {
        return repo_file_refuse(refusal, path, ON_FIX, "names nothing that starts the job");
    }
    if (status == NAULA_OK) {
        status = read_push(on, path, triggers, refusal);
    }
    if (status == NAULA_OK) {
        status = read_switch(on, path, "pull", &triggers->pull, refusal);
    }
    if (status == NAULA_OK) {
        status = read_switch(on, path, "tag", &triggers->tag, refusal);
    }
    if (status == NAULA_OK) {
        status = read_switch(on, path, "manual", &triggers->manual, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(on, path, "schedule", ci_schedule_is_valid, SCHEDULE_FIX, &triggers->schedule,
                                     refusal);
    }
    return status;
}

static naula_status read_commands(const cJSON *run, const member_path *path, ci_job *job, naula_refusal *refusal) {
    const text_rule rule = {repo_file_is_any_text, RUN_FIX, 0};
    if (!cJSON_IsArray(run) || run->child == NULL) {
        return repo_file_refuse(refusal, path, RUN_FIX, "is not a list of commands");
    }
    job->commands = repo_file_allocate_array((size_t)cJSON_GetArraySize(run), sizeof *job->commands);
    if (job->commands == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (const cJSON *command = run->child; command != NULL; command = command->next) {
        member_path command_path = member_path_index(path, job->command_count);
        ci_texts *words = &job->commands[job->command_count++];
        naula_status status = read_texts(command, &command_path, &rule, words, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        if (words->items[0][0] == '\0') {
            return repo_file_refuse(refusal, &command_path, RUN_FIX, "names no program");
        }
    }
    return NAULA_OK;
}

static naula_status judge_outputs(const ci_job *job, const member_path *path, naula_refusal *refusal) {
    member_path writes = member_path_child(path, "writes");
    for (size_t index = 0; index < job->writes.count; index++) {
        if (ci_output_reaches_protected(job->writes.items[index])) {
            member_path entry = member_path_index(&writes, index);
            return repo_file_refuse(refusal, &entry, PROTECTED_FIX, "\"%.200s\" could name a file no job may write",
                                    job->writes.items[index]);
        }
    }
    if (job->writes.count > 0 && job->on.pull) {
        return repo_file_refuse(refusal, path, PULL_FIX, "writes files and runs on a pull request, whose code is a stranger's");
    }
    return NAULA_OK;
}

static naula_status read_job(const cJSON *json, const member_path *path, ci_job *job, naula_refusal *refusal) {
    static const char *const members[] = {"on", "run", "reads", "writes", NULL};
    const text_rule reads = {is_host_name, READS_FIX, 1};
    const text_rule writes = {ci_output_is_valid, WRITES_FIX, 1};
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status == NAULA_OK) {
        status = repo_file_require(json, path, "on", ON_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_require(json, path, "run", RUN_FIX, refusal);
    }
    if (status == NAULA_OK) {
        member_path on = member_path_child(path, "on");
        status = read_triggers(cJSON_GetObjectItemCaseSensitive(json, "on"), &on, &job->on, refusal);
    }
    if (status == NAULA_OK) {
        member_path run = member_path_child(path, "run");
        status = read_commands(cJSON_GetObjectItemCaseSensitive(json, "run"), &run, job, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional_texts(json, path, "reads", &reads, &job->reads, refusal);
    }
    if (status == NAULA_OK) {
        status = read_optional_texts(json, path, "writes", &writes, &job->writes, refusal);
    }
    return status == NAULA_OK ? judge_outputs(job, path, refusal) : status;
}

static naula_status read_jobs(const cJSON *jobs, const member_path *path, ci_file *file, naula_refusal *refusal) {
    naula_status status = repo_file_check_members(jobs, path, NULL, refusal);
    if (status == NAULA_OK && jobs->child == NULL) {
        return repo_file_refuse(refusal, path, JOBS_FIX, "names no job");
    }
    if (status == NAULA_OK) {
        file->jobs = repo_file_allocate_array((size_t)cJSON_GetArraySize(jobs), sizeof *file->jobs);
        status = file->jobs == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    for (const cJSON *member = jobs->child; status == NAULA_OK && member != NULL; member = member->next) {
        if (!is_job_name(member->string)) {
            return repo_file_refuse(refusal, path, JOB_NAME_FIX, "\"%.200s\" is no name of a job", member->string);
        }
        member_path job_path = member_path_child(path, member->string);
        ci_job *job = &file->jobs[file->job_count++];
        job->name = naula_memory_duplicate_text(member->string);
        status = job->name == NULL ? NAULA_OUT_OF_MEMORY : read_job(member, &job_path, job, refusal);
    }
    return status;
}

/** The format is judged before the members, since a later one may have others. */
static naula_status read_format(const cJSON *json, const member_path *root, naula_refusal *refusal) {
    const cJSON *format = cJSON_IsObject(json) ? cJSON_GetObjectItemCaseSensitive(json, "format") : NULL;
    if (format != NULL && !(cJSON_IsNumber(format) && format->valuedouble == FORMAT)) {
        member_path path = member_path_child(root, "format");
        return repo_file_refuse(refusal, &path, FORMAT_FIX, "is not %d", FORMAT);
    }
    return NAULA_OK;
}

static naula_status read_root(const cJSON *json, ci_file *file, naula_refusal *refusal) {
    static const char *const members[] = {"format", "naula", "jobs", NULL};
    member_path root = member_path_root_of(&CI_FILE);
    naula_status status = read_format(json, &root, refusal);
    if (status == NAULA_OK) {
        status = repo_file_check_members(json, &root, members, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_require(json, &root, "format", FORMAT_FIX, refusal);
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
    if (status == NAULA_OK) {
        member_path jobs = member_path_child(&root, "jobs");
        status = read_jobs(cJSON_GetObjectItemCaseSensitive(json, "jobs"), &jobs, file, refusal);
    }
    return status;
}

naula_status ci_file_parse(const uint8_t *bytes, size_t length, ci_file *file, naula_refusal *refusal) {
    memset(file, 0, sizeof *file);
    cJSON *json = NULL;
    const char *reason = NULL;
    naula_status status = naula_json_parse(bytes, length, &json, &reason);
    if (status == NAULA_MALFORMED) {
        naula_refuse(refusal, "ci-file-not-json", "write ci.json as one JSON object in UTF-8", "ci.json %s", reason);
    }
    if (status == NAULA_OK) {
        status = read_root(json, file, refusal);
    }
    cJSON_Delete(json);
    if (status != NAULA_OK) {
        ci_file_release(file);
    }
    return status;
}

naula_status ci_file_read(const char *repository, ci_file *file, naula_refusal *refusal) {
    memset(file, 0, sizeof *file);
    char *path = cli_join(repository, CI_FILE_NAME);
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, &bytes, &length, refusal);
    if (status == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "ci-file-missing", "write one there, or name another folder with --repo",
                     "%s holds no ci.json", repository);
        status = NAULA_REFUSED;
    } else if (status == NAULA_OK) {
        status = ci_file_parse(bytes, length, file, refusal);
    }
    naula_memory_release(bytes);
    naula_memory_release(path);
    return status;
}

const ci_job *ci_file_job(const ci_file *file, const char *name) {
    for (size_t index = 0; index < file->job_count; index++) {
        if (strcmp(file->jobs[index].name, name) == 0) {
            return &file->jobs[index];
        }
    }
    return NULL;
}

static void release_job(ci_job *job) {
    naula_memory_release(job->name);
    naula_memory_release(job->on.schedule);
    for (size_t index = 0; index < job->command_count; index++) {
        release_texts(&job->commands[index]);
    }
    naula_memory_release(job->commands);
    release_texts(&job->reads);
    release_texts(&job->writes);
}

void ci_file_release(ci_file *file) {
    for (size_t index = 0; index < file->job_count; index++) {
        release_job(&file->jobs[index]);
    }
    naula_memory_release(file->jobs);
    naula_memory_release(file->naula);
    memset(file, 0, sizeof *file);
}
