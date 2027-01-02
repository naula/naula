#include "ci_resolved.h"

#include <string.h>

#include "cli.h"
#include "naula/json.h"
#include "naula/memory.h"

/** The root, `jobs`, a job and its `run` stand around a command. */
#define COMMAND_DEPTH 4

static const char *const WRITE_FIX = "run naula ci write and commit the file";
static const member_file RESOLVED_FILE = {CI_RESOLVED_NAME, "ci-resolved-invalid",
                                          "run naula ci write, which leaves only run, writes, minutes and tools of jobs with use"};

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
    const char *member = word->kind == CI_WORD_PROCESSORS ? "given" : word->kind == CI_WORD_SETTING ? "setting" : "source";
    int made = cJSON_AddStringToObject(json, member, word->kind == CI_WORD_PROCESSORS ? "processors" : word->text) != NULL;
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

/** Adds the object `member` with a text for each `<name>=<text>` of `pairs`, or nothing for none. */
static int add_pairs(cJSON *parent, const char *member, const ci_texts *pairs) {
    cJSON *object = pairs->count == 0 ? NULL : cJSON_AddObjectToObject(parent, member);
    int made = pairs->count == 0 || object != NULL;
    for (size_t index = 0; made && index < pairs->count; index++) {
        char *name = naula_memory_duplicate_text(pairs->items[index]);
        char *equals = name == NULL ? NULL : strchr(name, '=');
        if (equals != NULL) {
            *equals = '\0';
        }
        made = equals != NULL && cJSON_AddStringToObject(object, name, equals + 1) != NULL;
        naula_memory_release(name);
    }
    return made;
}

static cJSON *command_json(const ci_command *command) {
    if (command->variables.count == 0 && command->systems.count == 0) {
        return words_json(command);
    }
    cJSON *json = cJSON_CreateObject();
    int made = json != NULL && attach(json, "run", words_json(command)) && add_pairs(json, "env", &command->variables) &&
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
           (job->minutes == 0 || cJSON_AddNumberToObject(json, "minutes", job->minutes) != NULL) &&
           add_pairs(json, "tools", &job->tools);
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

static char *print_on_one_line(const cJSON *json) {
    char *printed = cJSON_PrintUnformatted(json);
    char *line = printed == NULL ? NULL : naula_memory_duplicate_text(printed);
    cJSON_free(printed);
    return line;
}

/** `text` with the member or item `json` on lines of its own; `text` is released. */
static char *append_child(char *text, const cJSON *json, size_t depth);

/** Each member or item on a line of its own down to a command, which is one line, so a review shows which one changed. */
static char *print_lines(const cJSON *json, size_t depth) {
    if (depth == COMMAND_DEPTH || json->child == NULL) {
        return print_on_one_line(json);
    }
    char *text = naula_memory_duplicate_text(cJSON_IsArray(json) ? "[" : "{");
    for (const cJSON *child = json->child; text != NULL && child != NULL; child = child->next) {
        text = append_child(text, child, depth + 1);
    }
    char *whole = text == NULL ? NULL : cli_format("%s\n%*s%s", text, (int)(2 * depth), "", cJSON_IsArray(json) ? "]" : "}");
    naula_memory_release(text);
    return whole;
}

static char *append_child(char *text, const cJSON *json, size_t depth) {
    char *name = json->string == NULL ? naula_memory_duplicate_text("") : cli_format("\"%s\": ", json->string);
    char *value = print_lines(json, depth);
    char *grown = name == NULL || value == NULL ? NULL
                                                : cli_format("%s\n%*s%s%s%s", text, (int)(2 * depth), "", name, value,
                                                             json->next == NULL ? "" : ",");
    naula_memory_release(value);
    naula_memory_release(name);
    naula_memory_release(text);
    return grown;
}

char *ci_resolved_text(const ci_file *file) {
    cJSON *root = cJSON_CreateObject();
    char *printed = add_file(root, file) ? print_lines(root, 0) : NULL;
    char *text = printed == NULL ? NULL : cli_format("%s\n", printed);
    naula_memory_release(printed);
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
    static const char *const members[] = {"run", "writes", "minutes", "tools", NULL};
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
