#include "ci_command.h"

#include <string.h>

#include "cli.h"
#include "naula/memory.h"

const char *const CI_RUN_FIX =
    "write each command as a list of words, for example \"run\": [[\"tool\", \"make\"]], since no shell reads it";
static const char *const WORD_FIX =
    "write a word as a text, { \"source\": <path or .> }, { \"given\": \"processors\" }, { \"setting\": <NAME> } or "
    "{ \"input\": <name> }";
static const char *const SETTING_FIX = "name it with up to 64 capital letters, digits and underscores, a letter first";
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

static naula_status read_variable(const cJSON *variable, const member_path *path, const ci_scope *scope,
                                  ci_texts *variables, naula_refusal *refusal) {
    const ci_input *input = NULL;
    if (!is_variable_name(variable->string)) {
        return repo_file_refuse(refusal, path, VARIABLES_FIX, "\"%.200s\" is no variable a command can be given",
                                variable->string);
    }
    if (is_set_before(variables, variable->string)) {
        return repo_file_refuse(refusal, path, VARIABLES_FIX, "\"%.200s\" is set twice, which Windows takes for one",
                                variable->string);
    }
    member_path variable_path = member_path_child(path, variable->string);
    naula_status status = ci_scope_find(scope, variable, &variable_path, CI_INPUT_WORD, &input, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const cJSON *value = input == NULL ? variable : input->value;
    if (!cJSON_IsString(value)) {
        return repo_file_refuse(refusal, &variable_path, VARIABLES_FIX, "is not a text");
    }
    return ci_texts_append(variables, cli_format("%s=%s", variable->string, value->valuestring));
}

static naula_status read_variables(const cJSON *env, const member_path *path, const ci_scope *scope,
                                   ci_texts *variables, naula_refusal *refusal) {
    if (!cJSON_IsObject(env) || env->child == NULL) {
        return repo_file_refuse(refusal, path, VARIABLES_FIX, "is not an object of at least one variable");
    }
    naula_status status = NAULA_OK;
    for (const cJSON *variable = env->child; status == NAULA_OK && variable != NULL; variable = variable->next) {
        status = read_variable(variable, path, scope, variables, refusal);
    }
    return status;
}

/** `text` is copied, NULL where the kind has none. */
static naula_status append_word(ci_command *command, ci_word_kind kind, const char *text) {
    ci_word *grown = naula_memory_reallocate(command->words, (command->word_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    command->words = grown;
    ci_word *word = &grown[command->word_count++];
    word->kind = kind;
    word->text = text == NULL ? NULL : naula_memory_duplicate_text(text);
    return text != NULL && word->text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status read_plain_word(const cJSON *json, const member_path *path, ci_command *command,
                                    naula_refusal *refusal) {
    return cJSON_IsString(json) ? append_word(command, CI_WORD_TEXT, json->valuestring)
                                : repo_file_refuse(refusal, path, CI_RUN_FIX, "is not a text");
}

static naula_status read_input_words(const ci_input *input, ci_command *command, naula_refusal *refusal) {
    if (input->kind == CI_INPUT_WORD) {
        return read_plain_word(input->value, &input->path, command, refusal);
    }
    naula_status status = NAULA_OK;
    for (const cJSON *word = input->value->child; status == NAULA_OK && word != NULL; word = word->next) {
        status = read_plain_word(word, &input->path, command, refusal);
    }
    return status;
}

static naula_status read_source(const cJSON *json, const member_path *path, ci_command *command,
                                naula_refusal *refusal) {
    static const char *const members[] = {"source", NULL};
    const cJSON *source = cJSON_GetObjectItemCaseSensitive(json, "source");
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (!cJSON_IsString(source) ||
        (strcmp(source->valuestring, ".") != 0 && !repo_file_is_relative_path(source->valuestring))) {
        return repo_file_refuse(refusal, path, WORD_FIX, "names no path below the checkout of the shared workflow");
    }
    return append_word(command, CI_WORD_SOURCE, source->valuestring);
}

static naula_status read_given(const cJSON *json, const member_path *path, ci_command *command,
                               naula_refusal *refusal) {
    static const char *const members[] = {"given", NULL};
    const cJSON *given = cJSON_GetObjectItemCaseSensitive(json, "given");
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status == NAULA_OK && !(cJSON_IsString(given) && strcmp(given->valuestring, "processors") == 0)) {
        return repo_file_refuse(refusal, path, WORD_FIX, "names nothing that is given");
    }
    return status == NAULA_OK ? append_word(command, CI_WORD_PROCESSORS, NULL) : status;
}

static int is_setting_name(const char *text) {
    static const char *const allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789";
    size_t length = strlen(text);
    return length > 0 && length <= 64 && text[0] >= 'A' && text[0] <= 'Z' && strspn(text, allowed) == length;
}

static naula_status read_setting(const cJSON *json, const member_path *path, ci_command *command,
                                 naula_refusal *refusal) {
    static const char *const members[] = {"setting", NULL};
    const cJSON *setting = cJSON_GetObjectItemCaseSensitive(json, "setting");
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status == NAULA_OK && !(cJSON_IsString(setting) && is_setting_name(setting->valuestring))) {
        return repo_file_refuse(refusal, path, SETTING_FIX, "names no setting");
    }
    return status == NAULA_OK ? append_word(command, CI_WORD_SETTING, setting->valuestring) : status;
}

static naula_status read_word(const cJSON *json, const member_path *path, const ci_scope *scope, ci_command *command,
                              naula_refusal *refusal) {
    const ci_input *input = NULL;
    if (scope == NULL || !cJSON_IsObject(json)) {
        return read_plain_word(json, path, command, refusal);
    }
    naula_status status = ci_scope_find(scope, json, path, CI_INPUT_WORD | CI_INPUT_WORDS, &input, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (input != NULL) {
        return read_input_words(input, command, refusal);
    }
    if (cJSON_GetObjectItemCaseSensitive(json, "setting") != NULL) {
        return read_setting(json, path, command, refusal);
    }
    return cJSON_GetObjectItemCaseSensitive(json, "given") != NULL ? read_given(json, path, command, refusal)
                                                                  : read_source(json, path, command, refusal);
}

static naula_status read_words(const cJSON *json, const member_path *path, const ci_scope *scope, ci_command *command,
                               naula_refusal *refusal) {
    if (!cJSON_IsArray(json) || json->child == NULL) {
        return repo_file_refuse(refusal, path, CI_RUN_FIX, "is not a list of at least one word");
    }
    naula_status status = NAULA_OK;
    size_t index = 0;
    for (const cJSON *word = json->child; status == NAULA_OK && word != NULL; word = word->next) {
        member_path word_path = member_path_index(path, index++);
        status = read_word(word, &word_path, scope, command, refusal);
    }
    int has_program = command->word_count > 0 && command->words[0].text != NULL && command->words[0].text[0] != '\0';
    return status == NAULA_OK && !has_program ? repo_file_refuse(refusal, path, CI_RUN_FIX, "names no program") : status;
}

naula_status ci_systems_read(const cJSON *json, const member_path *path, const ci_scope *scope, ci_texts *systems,
                             naula_refusal *refusal) {
    const ci_text_rule rule = {is_system, SYSTEMS_FIX, 1, CI_INPUT_SYSTEMS, 0};
    return ci_texts_read(json, path, &rule, scope, systems, refusal);
}

static naula_status read_object(const cJSON *json, const member_path *path, const ci_scope *scope, ci_command *command,
                                naula_refusal *refusal) {
    static const char *const members[] = {"run", "env", "systems", NULL};
    const cJSON *env = cJSON_GetObjectItemCaseSensitive(json, "env");
    const cJSON *systems = cJSON_GetObjectItemCaseSensitive(json, "systems");
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status == NAULA_OK) {
        status = repo_file_require(json, path, "run", CI_RUN_FIX, refusal);
    }
    if (status == NAULA_OK) {
        member_path run_path = member_path_child(path, "run");
        status = read_words(cJSON_GetObjectItemCaseSensitive(json, "run"), &run_path, scope, command, refusal);
    }
    if (status == NAULA_OK && env != NULL) {
        member_path env_path = member_path_child(path, "env");
        status = read_variables(env, &env_path, scope, &command->variables, refusal);
    }
    if (status == NAULA_OK && systems != NULL) {
        member_path systems_path = member_path_child(path, "systems");
        status = ci_systems_read(systems, &systems_path, scope, &command->systems, refusal);
    }
    return status;
}

naula_status ci_command_read(const cJSON *json, const member_path *path, const ci_scope *scope, ci_command *command,
                             naula_refusal *refusal) {
    return cJSON_IsObject(json) ? read_object(json, path, scope, command, refusal)
                                : read_words(json, path, scope, command, refusal);
}

void ci_command_release(ci_command *command) {
    for (size_t index = 0; index < command->word_count; index++) {
        naula_memory_release(command->words[index].text);
    }
    naula_memory_release(command->words);
    ci_texts_release(&command->variables);
    ci_texts_release(&command->systems);
    memset(command, 0, sizeof *command);
}

int ci_command_runs_on(const ci_command *command, const char *system) {
    return command->systems.count == 0 || ci_texts_hold(&command->systems, system);
}
