#include <stddef.h>
#include <string.h>

#include "cJSON.h"
#include "layout_internal.h"
#include "naula/memory.h"
#include "root_file_internal.h"

#define SHA256_HEX_LENGTH 64u

static const char DECISIONS_FIX[] = "write each decision as a list of objects with script, sha256 and optionally settings "
                                    "and from, as in {\"category\": [{\"script\": \"category-list\", "
                                    "\"sha256\": \"...\"}]}";
static const char SCRIPT_FIX[] = "name the script without its folder and its .lua, as in \"category-list\" for "
                                 ".naula/category-list.lua";
static const char SHA256_FIX[] = "write the sha256 of the script's file in 64 lowercase hex digits";
static const char SOURCE_FIX[] = "write from as the repo the script was copied from: its id, at, commit and path";

static const char *const DECISION_MEMBERS[] = {"category", "download", NULL};
static const char *const SCRIPT_MEMBERS[] = {"script", "sha256", "settings", "from", NULL};
static const char *const SOURCE_MEMBERS[] = {"id", "at", "commit", "path", NULL};

static int covers_decisions(const naula_root_file *file) {
    return file->size >= offsetof(naula_root_file, download_count) + sizeof file->download_count;
}

static int is_script_name(const char *text) {
    return text[0] != '.' && repo_file_is_folder_name(text);
}

static int is_sha256(const char *text) {
    return strlen(text) == SHA256_HEX_LENGTH && strspn(text, "0123456789abcdef") == SHA256_HEX_LENGTH;
}

static void release_scripts(naula_decision_script *scripts, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(scripts[index].script);
        naula_memory_release(scripts[index].sha256);
        naula_memory_release(scripts[index].settings);
        naula_memory_release(scripts[index].from_commit);
        naula_memory_release(scripts[index].from_path);
        repo_file_release_reference(&scripts[index].from);
    }
    naula_memory_release(scripts);
}

void root_decisions_release(naula_root_file *file) {
    if (covers_decisions(file)) {
        release_scripts(file->category, file->category_count);
        release_scripts(file->download, file->download_count);
    }
}

static naula_status read_source(const cJSON *json, const member_path *path, naula_decision_script *script,
                                naula_refusal *refusal) {
    script->from.size = sizeof script->from;
    naula_status status = repo_file_check_members(json, path, SOURCE_MEMBERS, refusal);
    for (size_t index = 0; status == NAULA_OK && SOURCE_MEMBERS[index] != NULL; index++) {
        status = repo_file_require(json, path, SOURCE_MEMBERS[index], SOURCE_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_reference(json, path, &script->from, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "commit", repo_file_is_commit, SOURCE_FIX, &script->from_commit, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "path", repo_file_is_relative_path, SOURCE_FIX, &script->from_path,
                                     refusal);
    }
    return status;
}

static naula_status read_settings(const cJSON *json, const member_path *path, naula_decision_script *script,
                                  naula_refusal *refusal) {
    if (!cJSON_IsObject(json)) {
        return repo_file_refuse(refusal, path, DECISIONS_FIX, "is not an object");
    }
    char *text = cJSON_PrintUnformatted(json);
    script->settings = text == NULL ? NULL : naula_memory_duplicate_text(text);
    cJSON_free(text);
    return script->settings == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status read_script(const cJSON *json, const member_path *path, naula_decision_script *script,
                                naula_refusal *refusal) {
    naula_status status = repo_file_check_members(json, path, SCRIPT_MEMBERS, refusal);
    if (status == NAULA_OK) {
        status = repo_file_require(json, path, "script", SCRIPT_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_require(json, path, "sha256", SHA256_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "script", is_script_name, SCRIPT_FIX, &script->script, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "sha256", is_sha256, SHA256_FIX, &script->sha256, refusal);
    }
    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(json, "settings");
    if (status == NAULA_OK && settings != NULL) {
        member_path child = member_path_child(path, "settings");
        status = read_settings(settings, &child, script, refusal);
    }
    const cJSON *source = cJSON_GetObjectItemCaseSensitive(json, "from");
    if (status == NAULA_OK && source != NULL) {
        member_path child = member_path_child(path, "from");
        status = read_source(source, &child, script, refusal);
    }
    return status;
}

static naula_status refuse_repeated(const naula_decision_script *scripts, size_t index, const member_path *path,
                                    naula_refusal *refusal) {
    for (size_t earlier = 0; earlier < index; earlier++) {
        if (layout_same_name(scripts[earlier].script, scripts[index].script)) {
            return repo_file_refuse(refusal, path, "name each script once in a decision", "names the script %s again",
                                    scripts[index].script);
        }
    }
    return NAULA_OK;
}

static naula_status read_decision(const cJSON *json, const member_path *path, const char *name,
                                  naula_decision_script **scripts, size_t *read, naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(json, name);
    member_path list_path = member_path_child(path, name);
    if (list != NULL && !cJSON_IsArray(list)) {
        return repo_file_refuse(refusal, &list_path, DECISIONS_FIX, "is not an array");
    }
    size_t count = list == NULL ? 0 : (size_t)cJSON_GetArraySize(list);
    *scripts = repo_file_allocate_array(count, sizeof **scripts);
    if (count > 0 && *scripts == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = NAULA_OK;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, list) {
        member_path child = member_path_index(&list_path, *read);
        status = read_script(item, &child, &(*scripts)[*read], refusal);
        ++*read;
        if (status == NAULA_OK) {
            status = refuse_repeated(*scripts, *read - 1, &child, refusal);
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

naula_status root_decisions_read(const cJSON *json, const member_path *path, naula_root_file *file,
                                 naula_refusal *refusal) {
    const cJSON *decisions = cJSON_GetObjectItemCaseSensitive(json, "decisions");
    if (decisions == NULL || !covers_decisions(file)) {
        return NAULA_OK;
    }
    member_path child = member_path_child(path, "decisions");
    naula_status status = repo_file_check_members(decisions, &child, DECISION_MEMBERS, refusal);
    if (status == NAULA_OK) {
        status = read_decision(decisions, &child, "category", &file->category, &file->category_count, refusal);
    }
    if (status == NAULA_OK) {
        status = read_decision(decisions, &child, "download", &file->download, &file->download_count, refusal);
    }
    return status;
}

/** Adds `item`, which `parent` owns from then on, or releases it; 0 where there is none or memory ran out. */
static int add_owned(cJSON *parent, const char *name, cJSON *item) {
    int added = item != NULL &&
                (name == NULL ? cJSON_AddItemToArray(parent, item) : cJSON_AddItemToObject(parent, name, item));
    if (!added) {
        cJSON_Delete(item);
    }
    return added;
}

static int add_source(cJSON *json, const naula_decision_script *script) {
    cJSON *source = root_file_reference_json(&script->from);
    int built = source != NULL && cJSON_AddStringToObject(source, "commit", script->from_commit) != NULL &&
                cJSON_AddStringToObject(source, "path", script->from_path) != NULL;
    if (!built) {
        cJSON_Delete(source);
        return 0;
    }
    return add_owned(json, "from", source);
}

static cJSON *script_json(const naula_decision_script *script) {
    cJSON *json = cJSON_CreateObject();
    int built = json != NULL && cJSON_AddStringToObject(json, "script", script->script) != NULL &&
                cJSON_AddStringToObject(json, "sha256", script->sha256) != NULL &&
                (script->settings == NULL || add_owned(json, "settings", cJSON_Parse(script->settings))) &&
                (script->from.id == NULL || add_source(json, script));
    if (!built) {
        cJSON_Delete(json);
        return NULL;
    }
    return json;
}

static int add_decision(cJSON *json, const char *name, const naula_decision_script *scripts, size_t count) {
    cJSON *list = count == 0 ? NULL : cJSON_AddArrayToObject(json, name);
    int built = count == 0 || list != NULL;
    for (size_t index = 0; built && index < count; index++) {
        built = add_owned(list, NULL, script_json(&scripts[index]));
    }
    return built;
}

int root_decisions_add(cJSON *json, const naula_root_file *file) {
    if (!covers_decisions(file) || file->category_count + file->download_count == 0) {
        return 1;
    }
    cJSON *decisions = cJSON_AddObjectToObject(json, "decisions");
    return decisions != NULL && add_decision(decisions, "category", file->category, file->category_count) &&
           add_decision(decisions, "download", file->download, file->download_count);
}
