#include "ci_resolved.h"

#include <string.h>

#include "cli.h"
#include "naula/json.h"
#include "naula/memory.h"

static const char *const WRITE_FIX = "run naula ci write and commit the file";
static const member_file RESOLVED_FILE = {CI_RESOLVED_NAME, "ci-resolved-invalid",
                                          "run naula ci write, which leaves only run, writes and minutes of jobs with use"};

/** Adds `item` to the object `parent` under `name`, or to the list `parent` for NULL; a failure releases `item`. */
static int attach(cJSON *parent, const char *name, cJSON *item) {
    int attached = item != NULL && (name == NULL ? cJSON_AddItemToArray(parent, item)
                                                 : cJSON_AddItemToObject(parent, name, item));
    if (!attached) {
        cJSON_Delete(item);
    }
    return attached;
}

static int add_texts(cJSON *parent, const char *name, const ci_texts *texts) {
    cJSON *list = texts->count == 0 ? NULL : cJSON_AddArrayToObject(parent, name);
    int made = texts->count == 0 || list != NULL;
    for (size_t index = 0; made && index < texts->count; index++) {
        made = attach(list, NULL, cJSON_CreateString(texts->items[index]));
    }
    return made;
}

static cJSON *word_json(const ci_word *word) {
    if (word->kind == CI_WORD_TEXT) {
        return cJSON_CreateString(word->text);
    }
    cJSON *json = cJSON_CreateObject();
    int made = word->kind == CI_WORD_PROCESSORS
                   ? cJSON_AddStringToObject(json, "given", "processors") != NULL
                   : cJSON_AddStringToObject(json, "source", word->text) != NULL;
    if (!made) {
        cJSON_Delete(json);
    }
    return made ? json : NULL;
}

static cJSON *words_json(const ci_command *command) {
    cJSON *list = cJSON_CreateArray();
    for (size_t index = 0; list != NULL && index < command->word_count; index++) {
        if (!attach(list, NULL, word_json(&command->words[index]))) {
            cJSON_Delete(list);
            return NULL;
        }
    }
    return list;
}

static int add_variables(cJSON *parent, const ci_texts *variables) {
    cJSON *env = variables->count == 0 ? NULL : cJSON_AddObjectToObject(parent, "env");
    int made = variables->count == 0 || env != NULL;
    for (size_t index = 0; made && index < variables->count; index++) {
        char *name = naula_memory_duplicate_text(variables->items[index]);
        char *equals = name == NULL ? NULL : strchr(name, '=');
        if (equals != NULL) {
            *equals = '\0';
        }
        made = equals != NULL && cJSON_AddStringToObject(env, name, equals + 1) != NULL;
        naula_memory_release(name);
    }
    return made;
}

static cJSON *command_json(const ci_command *command) {
    if (command->variables.count == 0 && command->systems.count == 0) {
        return words_json(command);
    }
    cJSON *json = cJSON_CreateObject();
    int made = json != NULL && attach(json, "run", words_json(command)) && add_variables(json, &command->variables) &&
               add_texts(json, "systems", &command->systems);
    if (!made) {
        cJSON_Delete(json);
    }
    return made ? json : NULL;
}

static int add_job(cJSON *jobs, const ci_job *job) {
    cJSON *json = cJSON_AddObjectToObject(jobs, job->name);
    cJSON *run = json != NULL ? cJSON_AddArrayToObject(json, "run") : NULL;
    int made = run != NULL;
    for (size_t index = 0; made && index < job->command_count; index++) {
        made = attach(run, NULL, command_json(&job->commands[index]));
    }
    return made && add_texts(json, "writes", &job->writes) &&
           (job->minutes == 0 || cJSON_AddNumberToObject(json, "minutes", job->minutes) != NULL);
}

static int add_file(cJSON *root, const ci_file *file) {
    int made = root != NULL && cJSON_AddNumberToObject(root, "format", 1) != NULL &&
               cJSON_AddStringToObject(root, "from", file->digest) != NULL;
    cJSON *jobs = made ? cJSON_AddObjectToObject(root, "jobs") : NULL;
    made = jobs != NULL;
    for (size_t index = 0; made && index < file->job_count; index++) {
        made = file->jobs[index].uses == NULL || add_job(jobs, &file->jobs[index]);
    }
    return made;
}

char *ci_resolved_text(const ci_file *file) {
    cJSON *root = cJSON_CreateObject();
    char *printed = add_file(root, file) ? cJSON_Print(root) : NULL;
    char *text = printed == NULL ? NULL : cli_format("%s\n", printed);
    cJSON_free(printed);
    cJSON_Delete(root);
    return text;
}

static naula_status read_from(const cJSON *json, const member_path *root, const ci_file *file, naula_refusal *refusal) {
    const cJSON *from = cJSON_GetObjectItemCaseSensitive(json, "from");
    naula_status status = repo_file_require(json, root, "from", WRITE_FIX, refusal);
    if (status == NAULA_OK && !(cJSON_IsString(from) && strcmp(from->valuestring, file->digest) == 0)) {
        naula_refuse_on_one_line(refusal, "ci-resolved-stale", WRITE_FIX, "ci.json has changed since %s was made from it",
                                 CI_RESOLVED_NAME);
        return NAULA_REFUSED;
    }
    return status;
}

static naula_status read_job(const cJSON *jobs, const member_path *path, ci_job *job, naula_refusal *refusal) {
    static const char *const members[] = {"run", "writes", "minutes", NULL};
    static const ci_scope scope = {NULL, 0};
    const cJSON *json = cJSON_GetObjectItemCaseSensitive(jobs, job->name);
    member_path job_path = member_path_child(path, job->name);
    naula_status status = repo_file_require(jobs, path, job->name, WRITE_FIX, refusal);
    if (status == NAULA_OK) {
        status = repo_file_check_members(json, &job_path, members, refusal);
    }
    return status == NAULA_OK ? ci_job_read_work(json, &job_path, &scope, job, refusal) : status;
}

static naula_status read_jobs(const cJSON *jobs, const member_path *path, ci_file *file, naula_refusal *refusal) {
    naula_status status = repo_file_check_members(jobs, path, NULL, refusal);
    for (const cJSON *member = jobs->child; status == NAULA_OK && member != NULL; member = member->next) {
        const ci_job *job = ci_file_job(file, member->string);
        if (job == NULL || job->uses == NULL) {
            return repo_file_refuse(refusal, path, WRITE_FIX, "\"%.200s\" is no job with use in ci.json", member->string);
        }
    }
    for (size_t index = 0; status == NAULA_OK && index < file->job_count; index++) {
        if (file->jobs[index].uses != NULL) {
            status = read_job(jobs, path, &file->jobs[index], refusal);
        }
    }
    return status == NAULA_OK ? ci_file_judge_names(file, path, refusal) : status;
}

static naula_status read_root(const cJSON *json, ci_file *file, naula_refusal *refusal) {
    static const char *const members[] = {"format", "from", "jobs", NULL};
    member_path root = member_path_root_of(&RESOLVED_FILE);
    member_path jobs = member_path_child(&root, "jobs");
    naula_status status = ci_file_judge_format(json, &root, refusal);
    if (status == NAULA_OK) {
        status = repo_file_check_members(json, &root, members, refusal);
    }
    if (status == NAULA_OK) {
        status = read_from(json, &root, file, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_require(json, &root, "jobs", WRITE_FIX, refusal);
    }
    return status == NAULA_OK ? read_jobs(cJSON_GetObjectItemCaseSensitive(json, "jobs"), &jobs, file, refusal) : status;
}

naula_status ci_resolved_read(const uint8_t *bytes, size_t length, ci_file *file, naula_refusal *refusal) {
    cJSON *json = NULL;
    const char *reason = NULL;
    naula_status status = naula_json_parse(bytes, length, &json, &reason);
    if (status == NAULA_MALFORMED) {
        naula_refuse_on_one_line(refusal, RESOLVED_FILE.refusal_code, WRITE_FIX, "%s %s", CI_RESOLVED_NAME, reason);
    }
    if (status == NAULA_OK) {
        status = read_root(json, file, refusal);
    }
    cJSON_Delete(json);
    return status;
}
