#include "ci_scope.h"

#include <string.h>

#define NAME_LIMIT 64

const ci_scope CI_SCOPE_RESOLVED = {NULL, NULL, 0};

static const char *const INPUT_FIX =
    "name one of the inputs of the file, and only where its kind fits: a word or words among words, commands among "
    "commands, systems for systems, a number for minutes";

int ci_is_name(const char *text) {
    return strlen(text) <= NAME_LIMIT && text[0] >= 'a' && text[0] <= 'z' && strchr(text, '.') == NULL &&
           repo_file_is_import_name(text);
}

int ci_scope_is_shared(const ci_scope *scope) {
    return scope != NULL && scope->shared != NULL;
}

static const ci_input *find_input(const ci_scope *scope, const char *name) {
    for (size_t index = 0; index < scope->count; index++) {
        if (strcmp(scope->inputs[index].name, name) == 0) {
            return &scope->inputs[index];
        }
    }
    return NULL;
}

naula_status ci_scope_find(const ci_scope *scope, const cJSON *json, const member_path *path, unsigned kinds,
                           const ci_input **input, naula_refusal *refusal) {
    static const char *const members[] = {"input", NULL};
    const cJSON *name = cJSON_IsObject(json) ? cJSON_GetObjectItemCaseSensitive(json, "input") : NULL;
    *input = NULL;
    if (!ci_scope_is_shared(scope) || name == NULL) {
        return NAULA_OK;
    }
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const ci_input *found = cJSON_IsString(name) ? find_input(scope, name->valuestring) : NULL;
    if (found == NULL) {
        return repo_file_refuse(refusal, path, INPUT_FIX, "names no input the file declares");
    }
    if ((found->kind & kinds) == 0) {
        return repo_file_refuse(refusal, path, INPUT_FIX, "the input %s is of a kind that cannot stand here", found->name);
    }
    *input = found;
    return NAULA_OK;
}
