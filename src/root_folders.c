#include <stddef.h>
#include <string.h>

#include "cJSON.h"
#include "naula/memory.h"
#include "repo_file_internal.h"
#include "root_file_internal.h"

static const char FOLDERS_FIX[] = "write folders as a list of rules, as in [{\"topic\": \"library\", \"folder\": \"libs\"}]";
static const char ANSWER_FIX[] = "give the rule a folder, a download of true or false, or both";
static const char REPO_FIX[] = "write repo as an object of ids, each with the repo's name beside it, as in "
                               "{\"git:<hex>\": \"app\"}";
static const char TEXT_FIX[] = "write it as a text that is not empty";
static const char FLAG_FIX[] = "write true or false";

static const char *const RULE_MEMBERS[] = {"repo",     "org",    "name",     "language", "topic",
                                           "fork",     "archived", "folder", "download", NULL};

typedef struct rule_member {
    const char *name;
    size_t offset;
} rule_member;

static const rule_member TEXT_MEMBERS[] = {{"org", offsetof(naula_folder_rule, org)},
                                           {"name", offsetof(naula_folder_rule, name)},
                                           {"language", offsetof(naula_folder_rule, language)},
                                           {"topic", offsetof(naula_folder_rule, topic)},
                                           {"folder", offsetof(naula_folder_rule, folder)}};
static const rule_member FLAG_MEMBERS[] = {{"fork", offsetof(naula_folder_rule, fork)},
                                           {"archived", offsetof(naula_folder_rule, archived)},
                                           {"download", offsetof(naula_folder_rule, download)}};

#define TEXT_MEMBER_COUNT (sizeof TEXT_MEMBERS / sizeof TEXT_MEMBERS[0])
#define FLAG_MEMBER_COUNT (sizeof FLAG_MEMBERS / sizeof FLAG_MEMBERS[0])

static char **text_of(naula_folder_rule *rule, const rule_member *member) {
    return (char **)((char *)rule + member->offset);
}

static naula_rule_flag *flag_of(naula_folder_rule *rule, const rule_member *member) {
    return (naula_rule_flag *)((char *)rule + member->offset);
}

static int covers_folders(const naula_root_file *file) {
    return file->size >= offsetof(naula_root_file, folder_count) + sizeof file->folder_count;
}

void naula_folder_rule_release(naula_folder_rule *rule) {
    for (size_t index = 0; index < rule->repo_count; index++) {
        naula_memory_release(rule->repo_ids[index]);
        naula_memory_release(rule->repo_names[index]);
    }
    naula_memory_release(rule->repo_ids);
    naula_memory_release(rule->repo_names);
    for (size_t index = 0; index < TEXT_MEMBER_COUNT; index++) {
        naula_memory_release(*text_of(rule, &TEXT_MEMBERS[index]));
    }
    memset(rule, 0, sizeof *rule);
}

void root_folders_release(naula_root_file *file) {
    if (!covers_folders(file)) {
        return;
    }
    for (size_t index = 0; index < file->folder_count; index++) {
        naula_folder_rule_release(&file->folders[index]);
    }
    naula_memory_release(file->folders);
}

static naula_status read_repo(const cJSON *json, const member_path *path, naula_folder_rule *rule, size_t index,
                              naula_refusal *refusal) {
    if (!repo_file_is_own_id(json->string) || !repo_file_names_git(json->string)) {
        return repo_file_refuse(refusal, path, REPO_FIX, "names \"%s\", which is no git: id", json->string);
    }
    if (!cJSON_IsString(json)) {
        return repo_file_refuse(refusal, path, REPO_FIX, "has no name beside %s", json->string);
    }
    rule->repo_count = index + 1;
    rule->repo_ids[index] = naula_memory_duplicate_text(json->string);
    rule->repo_names[index] = naula_memory_duplicate_text(json->valuestring);
    return rule->repo_ids[index] == NULL || rule->repo_names[index] == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status read_repos(const cJSON *json, const member_path *path, naula_folder_rule *rule,
                               naula_refusal *refusal) {
    if (json == NULL) {
        return NAULA_OK;
    }
    size_t count = cJSON_IsObject(json) ? (size_t)cJSON_GetArraySize(json) : 0;
    if (count == 0) {
        return repo_file_refuse(refusal, path, REPO_FIX, "names no repo");
    }
    rule->repo_ids = repo_file_allocate_array(count, sizeof *rule->repo_ids);
    rule->repo_names = repo_file_allocate_array(count, sizeof *rule->repo_names);
    naula_status status = rule->repo_ids == NULL || rule->repo_names == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    size_t index = 0;
    for (const cJSON *item = json->child; status == NAULA_OK && item != NULL; item = item->next) {
        status = read_repo(item, path, rule, index++, refusal);
    }
    return status;
}

static naula_status read_text(const cJSON *json, const member_path *path, char **out, naula_refusal *refusal) {
    if (json == NULL) {
        return NAULA_OK;
    }
    if (!cJSON_IsString(json) || json->valuestring[0] == '\0') {
        return repo_file_refuse(refusal, path, TEXT_FIX, "is not a text");
    }
    *out = naula_memory_duplicate_text(json->valuestring);
    return *out == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status read_flag(const cJSON *json, const member_path *path, naula_rule_flag *out, naula_refusal *refusal) {
    if (json == NULL) {
        return NAULA_OK;
    }
    if (!cJSON_IsBool(json)) {
        return repo_file_refuse(refusal, path, FLAG_FIX, "is neither true nor false");
    }
    *out = cJSON_IsTrue(json) ? NAULA_RULE_YES : NAULA_RULE_NO;
    return NAULA_OK;
}

static naula_status read_rule(const cJSON *json, const member_path *path, naula_folder_rule *rule,
                              naula_refusal *refusal) {
    naula_status status = repo_file_check_members(json, path, RULE_MEMBERS, refusal);
    if (status == NAULA_OK) {
        member_path child = member_path_child(path, "repo");
        status = read_repos(cJSON_GetObjectItemCaseSensitive(json, "repo"), &child, rule, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < TEXT_MEMBER_COUNT; index++) {
        const rule_member *member = &TEXT_MEMBERS[index];
        member_path child = member_path_child(path, member->name);
        status = read_text(cJSON_GetObjectItemCaseSensitive(json, member->name), &child, text_of(rule, member), refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < FLAG_MEMBER_COUNT; index++) {
        const rule_member *member = &FLAG_MEMBERS[index];
        member_path child = member_path_child(path, member->name);
        status = read_flag(cJSON_GetObjectItemCaseSensitive(json, member->name), &child, flag_of(rule, member), refusal);
    }
    if (status == NAULA_OK && rule->folder == NULL && rule->download == NAULA_RULE_SILENT) {
        return repo_file_refuse(refusal, path, ANSWER_FIX, "answers neither folder nor download");
    }
    return status;
}

naula_status root_folders_read(const cJSON *json, const member_path *path, naula_root_file *file,
                               naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(json, "folders");
    if (list == NULL || !covers_folders(file)) {
        return NAULA_OK;
    }
    member_path list_path = member_path_child(path, "folders");
    if (!cJSON_IsArray(list)) {
        return repo_file_refuse(refusal, &list_path, FOLDERS_FIX, "is not an array");
    }
    size_t count = (size_t)cJSON_GetArraySize(list);
    file->folders = repo_file_allocate_array(count, sizeof *file->folders);
    if (count > 0 && file->folders == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = NAULA_OK;
    for (const cJSON *item = list->child; status == NAULA_OK && item != NULL; item = item->next) {
        member_path child = member_path_index(&list_path, file->folder_count);
        status = read_rule(item, &child, &file->folders[file->folder_count++], refusal);
    }
    return status;
}

static int add_repos(cJSON *json, const naula_folder_rule *rule) {
    cJSON *repos = rule->repo_count == 0 ? NULL : cJSON_AddObjectToObject(json, "repo");
    int built = rule->repo_count == 0 || repos != NULL;
    for (size_t index = 0; built && index < rule->repo_count; index++) {
        built = cJSON_AddStringToObject(repos, rule->repo_ids[index], rule->repo_names[index]) != NULL;
    }
    return built;
}

static int add_rule(cJSON *list, naula_folder_rule *rule) {
    cJSON *json = cJSON_CreateObject();
    if (json == NULL || !cJSON_AddItemToArray(list, json)) {
        cJSON_Delete(json);
        return 0;
    }
    int built = add_repos(json, rule);
    for (size_t index = 0; built && index < TEXT_MEMBER_COUNT; index++) {
        const char *text = *text_of(rule, &TEXT_MEMBERS[index]);
        built = text == NULL || cJSON_AddStringToObject(json, TEXT_MEMBERS[index].name, text) != NULL;
    }
    for (size_t index = 0; built && index < FLAG_MEMBER_COUNT; index++) {
        naula_rule_flag flag = *flag_of(rule, &FLAG_MEMBERS[index]);
        built = flag == NAULA_RULE_SILENT ||
                cJSON_AddBoolToObject(json, FLAG_MEMBERS[index].name, flag == NAULA_RULE_YES) != NULL;
    }
    return built;
}

int root_folders_add(cJSON *json, const naula_root_file *file) {
    if (!covers_folders(file) || file->folder_count == 0) {
        return 1;
    }
    cJSON *list = cJSON_AddArrayToObject(json, "folders");
    int built = list != NULL;
    for (size_t index = 0; built && index < file->folder_count; index++) {
        built = add_rule(list, &file->folders[index]);
    }
    return built;
}
