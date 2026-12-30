#include "ci_resolved.h"

#include <string.h>

#include "cli.h"
#include "naula/memory.h"

#define LINE_WIDTH 118
#define INDENT 2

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
                   : cJSON_AddStringToObject(json, "source", word->text) != NULL &&
                         cJSON_AddStringToObject(json, "shared", word->shared) != NULL;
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

static int add_push(cJSON *on, const ci_triggers *triggers) {
    if (!triggers->push_default && !triggers->push_development) {
        return 1;
    }
    cJSON *push = cJSON_AddArrayToObject(on, "push");
    return push != NULL && (!triggers->push_default || attach(push, NULL, cJSON_CreateString("default"))) &&
           (!triggers->push_development || attach(push, NULL, cJSON_CreateString("development")));
}

static int add_switch(cJSON *on, const char *name, int is_on) {
    return !is_on || cJSON_AddTrueToObject(on, name) != NULL;
}

static int add_triggers(cJSON *job, const ci_triggers *triggers) {
    cJSON *on = cJSON_AddObjectToObject(job, "on");
    return on != NULL && add_push(on, triggers) && add_switch(on, "pull", triggers->pull) &&
           add_switch(on, "tag", triggers->tag) &&
           (triggers->schedule == NULL || cJSON_AddStringToObject(on, "schedule", triggers->schedule) != NULL) &&
           add_switch(on, "manual", triggers->manual);
}

static int add_job(cJSON *jobs, const ci_job *job) {
    cJSON *json = cJSON_AddObjectToObject(jobs, job->name);
    cJSON *run = json != NULL && add_triggers(json, &job->on) ? cJSON_AddArrayToObject(json, "run") : NULL;
    int made = run != NULL;
    for (size_t index = 0; made && index < job->command_count; index++) {
        made = attach(run, NULL, command_json(&job->commands[index]));
    }
    return made && add_texts(json, "writes", &job->writes) &&
           (job->minutes == 0 || cJSON_AddNumberToObject(json, "minutes", job->minutes) != NULL);
}

static int add_places(cJSON *entry, const naula_reference *reference) {
    cJSON *at = cJSON_AddArrayToObject(entry, "at");
    int made = at != NULL;
    for (size_t index = 0; made && index < reference->at_count; index++) {
        char *place = naula_place_text(&reference->at[index]);
        made = place != NULL && attach(at, NULL, cJSON_CreateString(place));
        naula_memory_release(place);
    }
    return made;
}

static int add_shared(cJSON *root, const ci_file *file) {
    cJSON *shared = file->shared_count == 0 ? NULL : cJSON_AddObjectToObject(root, "shared");
    int made = file->shared_count == 0 || shared != NULL;
    for (size_t index = 0; made && index < file->shared_count; index++) {
        const ci_shared *each = &file->shared[index];
        cJSON *entry = cJSON_AddObjectToObject(shared, each->name);
        made = entry != NULL && cJSON_AddStringToObject(entry, "id", each->reference.id) != NULL &&
               add_places(entry, &each->reference) && cJSON_AddStringToObject(entry, "commit", each->commit) != NULL &&
               cJSON_AddStringToObject(entry, "path", each->path) != NULL;
    }
    return made;
}

static int add_file(cJSON *root, const ci_file *file) {
    int made = root != NULL && cJSON_AddNumberToObject(root, "format", 1) != NULL &&
               cJSON_AddStringToObject(root, "from", file->digest) != NULL &&
               cJSON_AddStringToObject(root, "naula", file->naula) != NULL && add_shared(root, file);
    cJSON *jobs = made ? cJSON_AddObjectToObject(root, "jobs") : NULL;
    made = jobs != NULL;
    for (size_t index = 0; made && index < file->job_count; index++) {
        made = add_job(jobs, &file->jobs[index]);
    }
    return made;
}

static char *print_on_one_line(const cJSON *json) {
    char *printed = cJSON_PrintUnformatted(json);
    char *line = printed == NULL ? NULL : naula_memory_duplicate_text(printed);
    cJSON_free(printed);
    return line;
}

/** Appends the member or item `json` on lines of its own; `text` is replaced, and released where memory ran out. */
static char *append_child(char *text, const cJSON *json, size_t indent);

/**
 * `json` on one line where that fits behind `indent` spaces, else each member or item on lines of its own. A member's
 * name is one this file's reader accepts, so nothing in it needs an escape.
 */
static char *print_wrapped(const cJSON *json, size_t indent) {
    char *line = print_on_one_line(json);
    if (line == NULL || json->child == NULL || strlen(line) + indent <= LINE_WIDTH) {
        return line;
    }
    naula_memory_release(line);
    char *text = naula_memory_duplicate_text(cJSON_IsArray(json) ? "[" : "{");
    for (const cJSON *child = json->child; text != NULL && child != NULL; child = child->next) {
        text = append_child(text, child, indent + INDENT);
    }
    char *whole = text == NULL ? NULL
                               : cli_format("%s\n%*s%s", text, (int)indent, "", cJSON_IsArray(json) ? "]" : "}");
    naula_memory_release(text);
    return whole;
}

static char *append_child(char *text, const cJSON *json, size_t indent) {
    char *value = print_wrapped(json, indent);
    char *name = json->string == NULL ? naula_memory_duplicate_text("") : cli_format("\"%s\": ", json->string);
    char *grown = value == NULL || name == NULL
                      ? NULL
                      : cli_format("%s\n%*s%s%s%s", text, (int)indent, "", name, value, json->next == NULL ? "" : ",");
    naula_memory_release(name);
    naula_memory_release(value);
    naula_memory_release(text);
    return grown;
}

char *ci_resolved_text(const ci_file *file) {
    cJSON *root = cJSON_CreateObject();
    char *printed = add_file(root, file) ? print_wrapped(root, 0) : NULL;
    char *text = printed == NULL ? NULL : cli_format("%s\n", printed);
    naula_memory_release(printed);
    cJSON_Delete(root);
    return text;
}
