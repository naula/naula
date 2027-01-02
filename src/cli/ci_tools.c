#include "ci_tools.h"

#include <stdio.h>
#include <string.h>

#include "ci_tool_pins.h"
#include "cli.h"

#define LONGEST_VERSION 64
#define DEFAULT_SYSTEM "linux-x64"

static const char *const TOOLS_FIX =
    "name each tool with the exact version the job needs, for example \"tools\": { \"node\": \"24.23.0\" }";
static const char *const VERSION_FIX = "write one of the exact versions this naula pins, or pin a newer naula that has yours";
static const char *const SYSTEM_FIX = "write a version pinned for every system of the job, or give that system a job of its own";

int ci_tools_is_version(const char *text) {
    static const char characters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.+_-";
    size_t length = strlen(text);
    return length > 0 && length <= LONGEST_VERSION && text[0] >= '0' && text[0] <= '9' && strspn(text, characters) == length;
}

static void append_name(char *list, size_t size, const char *name) {
    size_t used = strlen(list);
    snprintf(list + used, size - used, "%s%s", used == 0 ? "" : ", ", name);
}

static void list_tools(char *list, size_t size) {
    const char *last = "";
    const ci_tool_pin *pin = NULL;
    for (size_t index = 0; (pin = ci_tool_pin_at(index)) != NULL; index++) {
        if (strcmp(pin->tool, last) != 0) {
            append_name(list, size, pin->tool);
        }
        last = pin->tool;
    }
}

static void list_versions(const char *tool, char *list, size_t size) {
    const char *last = "";
    const ci_tool_pin *pin = NULL;
    for (size_t index = 0; (pin = ci_tool_pin_at(index)) != NULL; index++) {
        if (strcmp(pin->tool, tool) == 0 && strcmp(pin->version, last) != 0) {
            append_name(list, size, pin->version);
            last = pin->version;
        }
    }
}

static naula_status judge_version(const char *tool, const char *version, const member_path *path, naula_refusal *refusal) {
    char known[512] = "";
    list_versions(tool, known, sizeof known);
    if (known[0] == '\0') {
        list_tools(known, sizeof known);
        return repo_file_refuse(refusal, path, TOOLS_FIX, "is no tool naula pins, only %s", known);
    }
    const ci_tool_pin *pin = NULL;
    for (size_t index = 0; (pin = ci_tool_pin_at(index)) != NULL; index++) {
        if (strcmp(pin->tool, tool) == 0 && strcmp(pin->version, version) == 0) {
            return NAULA_OK;
        }
    }
    return repo_file_refuse(refusal, path, VERSION_FIX, "\"%.200s\" is no exact version of %s naula pins, only %s", version,
                            tool, known);
}

static naula_status judge_systems(const char *tool, const char *version, const ci_texts *systems, const member_path *path,
                                  naula_refusal *refusal) {
    size_t count = systems->count == 0 ? 1 : systems->count;
    for (size_t index = 0; index < count; index++) {
        const char *system = systems->count == 0 ? DEFAULT_SYSTEM : systems->items[index];
        if (ci_tool_pin_find(tool, version, system) == NULL) {
            return repo_file_refuse(refusal, path, SYSTEM_FIX, "%s %s is not pinned for %s, which the job runs on", tool,
                                    version, system);
        }
    }
    return NAULA_OK;
}

static naula_status read_tool(const cJSON *json, const member_path *path, const ci_scope *scope, const ci_texts *systems,
                              ci_texts *tools, naula_refusal *refusal) {
    const ci_input *input = NULL;
    naula_status status = ci_scope_find(scope, json, path, CI_INPUT_VERSION, &input, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const cJSON *version = input == NULL ? json : input->value;
    if (!cJSON_IsString(version)) {
        return repo_file_refuse(refusal, path, TOOLS_FIX, "is no text");
    }
    status = judge_version(json->string, version->valuestring, path, refusal);
    if (status == NAULA_OK) {
        status = judge_systems(json->string, version->valuestring, systems, path, refusal);
    }
    return status == NAULA_OK ? ci_texts_append(tools, cli_format("%s=%s", json->string, version->valuestring)) : status;
}

naula_status ci_tools_read(const cJSON *json, const member_path *path, const ci_scope *scope, const ci_texts *systems,
                           ci_texts *tools, naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(json, "tools");
    member_path list_path = member_path_child(path, "tools");
    if (list == NULL) {
        return NAULA_OK;
    }
    naula_status status = repo_file_check_members(list, &list_path, NULL, refusal);
    if (status == NAULA_OK && list->child == NULL) {
        return repo_file_refuse(refusal, &list_path, TOOLS_FIX, "names no tool");
    }
    for (const cJSON *tool = list->child; status == NAULA_OK && tool != NULL; tool = tool->next) {
        member_path tool_path = member_path_child(&list_path, tool->string);
        status = read_tool(tool, &tool_path, scope, systems, tools, refusal);
    }
    return status;
}
