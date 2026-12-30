#include "ci_command.h"

#include <string.h>

#include "cli.h"
#include "naula/memory.h"

const char *const CI_RUN_FIX =
    "write each command as a list of words, for example \"run\": [[\"tool\", \"make\"]], since no shell reads it";
static const char *const VARIABLES_FIX =
    "write each variable once with its text, for example \"env\": { \"MODE\": \"fast\" }, its name of letters, digits and "
    "underscores and never PATH";
static const char *const SYSTEMS_FIX =
    "list each system once: linux-x64, linux-arm64, windows-x64, windows-arm64, macos-x64 or macos-arm64";

static const char *const SYSTEMS[] = {"linux-x64",     "linux-arm64", "windows-x64",
                                      "windows-arm64", "macos-x64",   "macos-arm64"};

#if defined(_WIN32)
#define SYSTEM_HERE "windows"
#elif defined(__APPLE__)
#define SYSTEM_HERE "macos"
#elif defined(__linux__)
#define SYSTEM_HERE "linux"
#else
#define SYSTEM_HERE "other"
#endif

#if defined(_M_X64) || defined(__x86_64__)
#define MACHINE_HERE "x64"
#elif defined(_M_ARM64) || defined(__aarch64__)
#define MACHINE_HERE "arm64"
#else
#define MACHINE_HERE "other"
#endif

const char *ci_system_here(void) {
    return SYSTEM_HERE "-" MACHINE_HERE;
}

static int is_system(const char *text) {
    for (size_t index = 0; index < sizeof SYSTEMS / sizeof SYSTEMS[0]; index++) {
        if (strcmp(text, SYSTEMS[index]) == 0) {
            return 1;
        }
    }
    return 0;
}

static char lowercase(char character) {
    return character >= 'A' && character <= 'Z' ? (char)(character - 'A' + 'a') : character;
}

/** Whether both name one variable to a system that takes a name in any case of letters; each may have a value behind. */
static int is_same_name_in_any_case(const char *left, const char *right) {
    while (*left != '\0' && *left != '=' && lowercase(*left) == lowercase(*right)) {
        left++;
        right++;
    }
    return (*left == '\0' || *left == '=') && (*right == '\0' || *right == '=');
}

int ci_variable_is(const char *variable, const char *name) {
#if defined(_WIN32)
    return is_same_name_in_any_case(variable, name);
#else
    size_t length = strlen(name);
    return strncmp(variable, name, length) == 0 && variable[length] == '=';
#endif
}

static int is_variable_name(const char *text) {
    static const char *const allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789";
    return text[0] != '\0' && !(text[0] >= '0' && text[0] <= '9') && strspn(text, allowed) == strlen(text) &&
           !is_same_name_in_any_case(text, "PATH");
}

static int is_set_before(const ci_texts *variables, const char *name) {
    for (size_t index = 0; index < variables->count; index++) {
        if (is_same_name_in_any_case(variables->items[index], name)) {
            return 1;
        }
    }
    return 0;
}

static naula_status read_variables(const cJSON *env, const member_path *path, ci_texts *variables,
                                   naula_refusal *refusal) {
    if (!cJSON_IsObject(env) || env->child == NULL) {
        return repo_file_refuse(refusal, path, VARIABLES_FIX, "is not an object of at least one variable");
    }
    variables->items = repo_file_allocate_array((size_t)cJSON_GetArraySize(env) + 1, sizeof *variables->items);
    if (variables->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (const cJSON *variable = env->child; variable != NULL; variable = variable->next) {
        if (!is_variable_name(variable->string)) {
            return repo_file_refuse(refusal, path, VARIABLES_FIX, "\"%.200s\" is no variable a command can be given",
                                    variable->string);
        }
        if (is_set_before(variables, variable->string)) {
            return repo_file_refuse(refusal, path, VARIABLES_FIX, "\"%.200s\" is set twice, which Windows takes for one",
                                    variable->string);
        }
        if (!cJSON_IsString(variable)) {
            member_path variable_path = member_path_child(path, variable->string);
            return repo_file_refuse(refusal, &variable_path, VARIABLES_FIX, "is not a text");
        }
        variables->items[variables->count] = cli_format("%s=%s", variable->string, variable->valuestring);
        if (variables->items[variables->count] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        variables->count++;
    }
    return NAULA_OK;
}

static naula_status read_words(const cJSON *json, const member_path *path, ci_texts *words, naula_refusal *refusal) {
    const ci_text_rule rule = {repo_file_is_any_text, CI_RUN_FIX, 0};
    naula_status status = ci_texts_read(json, path, &rule, words, refusal);
    if (status == NAULA_OK && words->items[0][0] == '\0') {
        return repo_file_refuse(refusal, path, CI_RUN_FIX, "names no program");
    }
    return status;
}

static naula_status read_object(const cJSON *json, const member_path *path, ci_command *command,
                                naula_refusal *refusal) {
    static const char *const members[] = {"run", "env", "systems", NULL};
    const ci_text_rule systems = {is_system, SYSTEMS_FIX, 1};
    const cJSON *env = cJSON_GetObjectItemCaseSensitive(json, "env");
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status == NAULA_OK) {
        status = repo_file_require(json, path, "run", CI_RUN_FIX, refusal);
    }
    if (status == NAULA_OK) {
        member_path run_path = member_path_child(path, "run");
        status = read_words(cJSON_GetObjectItemCaseSensitive(json, "run"), &run_path, &command->words, refusal);
    }
    if (status == NAULA_OK && env != NULL) {
        member_path env_path = member_path_child(path, "env");
        status = read_variables(env, &env_path, &command->variables, refusal);
    }
    return status == NAULA_OK ? ci_texts_read_member(json, path, "systems", &systems, &command->systems, refusal)
                              : status;
}

naula_status ci_command_read(const cJSON *json, const member_path *path, ci_command *command, naula_refusal *refusal) {
    return cJSON_IsObject(json) ? read_object(json, path, command, refusal)
                                : read_words(json, path, &command->words, refusal);
}

void ci_command_release(ci_command *command) {
    ci_texts_release(&command->words);
    ci_texts_release(&command->variables);
    ci_texts_release(&command->systems);
}

int ci_command_runs_on(const ci_command *command, const char *system) {
    return command->systems.count == 0 || ci_texts_hold(&command->systems, system);
}
