#include <ctype.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "naula/id.h"
#include "naula/memory.h"
#include "repo_file_internal.h"
#include "repo_file_rules.h"

static const char *const NAME_FIX = "write the repo's name: letters, digits, dots, hyphens and underscores";
static const char *const IMPORT_NAME_FIX =
    "use lowercase words joined by single hyphens or dots, for example \"config-ledger\" or \"api.http\"";
static const char *const DEFAULTED_IMPORT_NAME_FIX =
    "write the line \"importName\": \"<lowercase words joined by single hyphens or dots>\", or rename the repo to such "
    "a name";
static const char *const ADDRESSES_FIX = "run naula update --addresses in the repo, then commit its repo.json";
static const char *const HOMES_FIX =
    "list where the repo lives, every home equal, as { \"provider\", \"account\" }, { \"provider\": \"web\", "
    "\"domain\" } or { \"url\" }; a local: repo has none";
static const char *const ID_FIX =
    "leave id out, or state git:<hex> of the fork's first own commit, or local:<name> for a repo with no home";
static const char *const DEPENDENCY_FIX = "give each dependency an id with at, or a url, then commit";
static const char *const DEPENDENCY_IMPORT_NAME_FIX =
    "drop importName: naula reads it from the dependency's own repo.json at commit; write path where the dependency "
    "sits elsewhere than siblings/<importName> or its file at commit gives none";
static const char *const REGISTRY_FIX = "name the maven group, for example \"com.spisor\"";
static const char *const STANDARDS_FIX =
    "list each standard the repo owns once as { \"name\": \"<lowercase words>\", \"version\": <current>, "
    "\"oldest\": <oldest accepted> }, whole numbers with 1 <= oldest <= version";
static const char *const REQUIRED_FIX = "write \"required\": true, or leave it out for a standard no org requires";
static const char *const IMPLEMENTS_FIX =
    "list each repo of standards once as { \"id\": \"git:<root of the repo>\", \"at\": [ ... ], \"standards\": [ "
    "{ \"name\", \"version\" } ] }, each name once";
static const char *const IMPLEMENTED_FIX =
    "write { \"name\": \"<a standard the repo owns>\", \"version\": <the version implemented> }, or \"waived\": "
    "\"<why it does not fit, one line of at most 160 characters>\" in place of the version";
static const char *const FORMAT_THREE_FIX = "set \"format\" to 3 and write \"standards\" as a list";
static const char *const NESTED_FIX =
    "list once each the folder below the dependency's siblings that this build needs too, for example [ \"core\" ], or "
    "leave nested out";
static const char *const TASK_ID_FIX = "name the task that ends the pin as its queue writes it, for example \"S-155\"";

int repo_file_is_task_id(const char *text) {
    size_t length = strlen(text);
    if (length == 0 || length > REPO_FILE_TASK_ID_LENGTH_LIMIT || !isalnum((unsigned char)text[0])) {
        return 0;
    }
    for (const char *character = text; *character != '\0'; character++) {
        unsigned char byte = (unsigned char)*character;
        if (byte >= 0x80 || (!isalnum(byte) && strchr("._-", byte) == NULL)) {
            return 0;
        }
    }
    return 1;
}

int repo_file_is_waiver(const char *text) {
    size_t characters = 0;
    for (const char *byte = text; *byte != '\0'; byte++) {
        characters += ((unsigned char)*byte & 0xC0u) != 0x80u;
    }
    return characters > 0 && characters <= REPO_FILE_WAIVER_LENGTH_LIMIT && repo_file_is_one_line(text);
}

int repo_file_is_repo_name(const char *text) {
    return strlen(text) <= REPO_FILE_NAME_LENGTH_LIMIT && repo_file_is_folder_name(text);
}

int repo_file_is_registry(const char *text) {
    if (text[0] == '\0') {
        return 0;
    }
    for (const char *character = text; *character != '\0'; character++) {
        if ((unsigned char)*character <= 0x20 || (unsigned char)*character == 0x7F) {
            return 0;
        }
    }
    return 1;
}

static naula_status read_home(const cJSON *json, const member_path *path, naula_home *home, naula_refusal *refusal) {
    home->size = sizeof *home;
    if (cJSON_IsObject(json)) {
        naula_status checked = repo_file_check_members(json, path, NULL, refusal);
        if (checked != NAULA_OK) {
            return checked;
        }
    }
    naula_refusal inner;
    memset(&inner, 0, sizeof inner);
    inner.size = sizeof inner;
    naula_status status = naula_home_from_json(json, home, &inner);
    if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    return repo_file_refuse(refusal, path, inner.fix != NULL ? inner.fix : HOMES_FIX, "%s", inner.detail);
}

static naula_status read_homes(const cJSON *homes, naula_repo_file *file, naula_refusal *refusal) {
    member_path root = member_path_root();
    member_path path = member_path_child(&root, "homes");
    int count = cJSON_GetArraySize(homes);
    if (!cJSON_IsArray(homes) || count < REPO_FILE_LEAST_HOMES) {
        return repo_file_refuse(refusal, &path, HOMES_FIX, "is not a list of at least one home");
    }
    file->homes = repo_file_allocate_array((size_t)count, sizeof *file->homes);
    if (file->homes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    file->home_count = (size_t)count;
    size_t index = 0;
    for (const cJSON *home = homes->child; home != NULL; home = home->next, index++) {
        member_path home_path = member_path_index(&path, index);
        naula_status status = read_home(home, &home_path, &file->homes[index], refusal);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status refuse_own_id(const char *id, naula_refusal *refusal) {
    member_path root = member_path_root();
    member_path path = member_path_child(&root, "id");
    naula_id parsed;
    memset(&parsed, 0, sizeof parsed);
    parsed.size = sizeof parsed;
    naula_refusal inner;
    memset(&inner, 0, sizeof inner);
    inner.size = sizeof inner;
    naula_status status = naula_id_parse(id, strlen(id), &parsed, &inner);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        return repo_file_refuse(refusal, &path, ID_FIX, "%s", inner.detail);
    }
    naula_id_release(&parsed);
    return repo_file_refuse(refusal, &path, ID_FIX, "names a path inside a repo, not a repo");
}

static naula_status read_own_id(const cJSON *object, naula_repo_file *file, naula_refusal *refusal) {
    member_path root = member_path_root();
    naula_status status = repo_file_read_text(object, &root, "id", repo_file_is_any_text, ID_FIX, &file->id, refusal);
    if (status != NAULA_OK || file->id == NULL || repo_file_is_own_id(file->id)) {
        return status;
    }
    return refuse_own_id(file->id, refusal);
}

static naula_status read_where(const cJSON *object, naula_repo_file *file, naula_refusal *refusal) {
    naula_status status = read_own_id(object, file, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int is_local = file->id != NULL && repo_file_names_local(file->id);
    const cJSON *homes = cJSON_GetObjectItemCaseSensitive(object, "homes");
    member_path root = member_path_root();
    member_path path = member_path_child(&root, "homes");
    if (is_local && homes != NULL) {
        return repo_file_refuse(refusal, &path, HOMES_FIX, "is given for a local: repo, which has none");
    }
    if (is_local || homes == NULL) {
        return NAULA_OK;
    }
    return read_homes(homes, file, refusal);
}

static naula_status read_registries(const cJSON *object, naula_repo_file *file, naula_refusal *refusal) {
    const cJSON *registries = cJSON_GetObjectItemCaseSensitive(object, "registries");
    if (registries == NULL) {
        return NAULA_OK;
    }
    member_path root = member_path_root();
    member_path path = member_path_child(&root, "registries");
    naula_status status = repo_file_check_schema_members(registries, &path, REPO_FILE_REGISTRIES, refusal);
    if (status == NAULA_OK) {
        status = repo_file_read_text(registries, &path, "npm", repo_file_is_npm_scope, REPO_FILE_NPM_SCOPE_FIX,
                                     &file->registry_npm, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(registries, &path, "maven", repo_file_is_registry, REGISTRY_FIX,
                                     &file->registry_maven, refusal);
    }
    return status;
}

static int repeats_one_before(const cJSON *list, const cJSON *item) {
    for (const cJSON *earlier = list->child; earlier != item; earlier = earlier->next) {
        if (cJSON_IsString(earlier) && strcmp(earlier->valuestring, item->valuestring) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status read_nested(const cJSON *json, const member_path *path, naula_dependency *dependency,
                                naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(json, "nested");
    if (list == NULL) {
        return NAULA_OK;
    }
    member_path list_path = member_path_child(path, "nested");
    if (!cJSON_IsArray(list) || list->child == NULL) {
        return repo_file_refuse(refusal, &list_path, NESTED_FIX, "is not a list of at least one name");
    }
    dependency->nested = repo_file_allocate_array((size_t)cJSON_GetArraySize(list), sizeof *dependency->nested);
    if (dependency->nested == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (const cJSON *item = list->child; item != NULL; item = item->next) {
        member_path item_path = member_path_index(&list_path, dependency->nested_count);
        if (!cJSON_IsString(item) || item->valuestring == NULL || !repo_file_is_relative_path(item->valuestring)) {
            return repo_file_refuse(refusal, &item_path, NESTED_FIX, "is not the name of a folder");
        }
        if (repeats_one_before(list, item)) {
            return repo_file_refuse(refusal, &item_path, NESTED_FIX, "repeats a name listed before it");
        }
        dependency->nested[dependency->nested_count] = naula_memory_duplicate_text(item->valuestring);
        if (dependency->nested[dependency->nested_count] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        dependency->nested_count++;
    }
    return NAULA_OK;
}

static naula_status read_dependency(const cJSON *json, const member_path *path, naula_dependency *dependency,
                                    naula_refusal *refusal) {
    dependency->size = sizeof *dependency;
    if (cJSON_IsObject(json) && cJSON_GetObjectItemCaseSensitive(json, "importName") != NULL) {
        member_path import_path = member_path_child(path, "importName");
        return repo_file_refuse(refusal, &import_path, DEPENDENCY_IMPORT_NAME_FIX, "is not a member here");
    }
    naula_status status = repo_file_check_schema_members(json, path, REPO_FILE_DEPENDENCY, refusal);
    if (status == NAULA_OK) {
        status = repo_file_read_reference(json, path, &dependency->reference, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_require(json, path, "commit", DEPENDENCY_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "commit", repo_file_is_commit,
                                     "write the full lowercase commit hash, 40 or 64 hex digits", &dependency->commit,
                                     refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "path", repo_file_is_relative_path,
                                     "write a relative path inside the repo with no . or .. segment, for example "
                                     "\"siblings/kernel\"",
                                     &dependency->path, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "pinned", repo_file_is_task_id, TASK_ID_FIX, &dependency->pinned,
                                     refusal);
    }
    if (status == NAULA_OK) {
        status = read_nested(json, path, dependency, refusal);
    }
    return status;
}

static naula_status read_version(const cJSON *object, const member_path *path, const char *name, const char *fix,
                                 uint32_t *version, naula_refusal *refusal) {
    naula_status status = repo_file_require(object, path, name, fix, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const cJSON *member = cJSON_GetObjectItemCaseSensitive(object, name);
    double value = cJSON_IsNumber(member) ? member->valuedouble : 0;
    if (value != floor(value) || value < 1 || value > REPO_FILE_STANDARD_VERSION_LIMIT) {
        member_path child = member_path_child(path, name);
        return repo_file_refuse(refusal, &child, fix, "is not a whole number from 1 to %d",
                                REPO_FILE_STANDARD_VERSION_LIMIT);
    }
    *version = (uint32_t)value;
    return NAULA_OK;
}

static naula_status read_name(const cJSON *json, const member_path *path, const char *fix, char **name,
                              naula_refusal *refusal) {
    naula_status status = repo_file_require(json, path, "name", fix, refusal);
    return status == NAULA_OK ? repo_file_read_text(json, path, "name", repo_file_is_import_name, fix, name, refusal)
                              : status;
}

static naula_status refuse_repeated_name(const char *name, size_t earlier, size_t index, const member_path *path,
                                         const char *fix, naula_refusal *refusal) {
    if (earlier == index) {
        return NAULA_OK;
    }
    member_path name_path = member_path_child(path, "name");
    return repo_file_refuse(refusal, &name_path, fix, "\"%s\" is named by entry %zu before it", name, earlier);
}

static naula_status read_required(const cJSON *json, const member_path *path, naula_owned_standard *standard,
                                  naula_refusal *refusal) {
    const cJSON *required = cJSON_GetObjectItemCaseSensitive(json, "required");
    if (required == NULL) {
        return NAULA_OK;
    }
    if (!cJSON_IsTrue(required)) {
        member_path required_path = member_path_child(path, "required");
        return repo_file_refuse(refusal, &required_path, REQUIRED_FIX, "is not true");
    }
    standard->required = 1;
    return NAULA_OK;
}

static naula_status read_owned_standard(const cJSON *json, const member_path *path, naula_owned_standard *standard,
                                        naula_refusal *refusal) {
    standard->size = sizeof *standard;
    naula_status status = repo_file_check_schema_members(json, path, REPO_FILE_OWNED_STANDARD, refusal);
    if (status == NAULA_OK) {
        status = read_name(json, path, STANDARDS_FIX, &standard->name, refusal);
    }
    if (status == NAULA_OK) {
        status = read_version(json, path, "version", STANDARDS_FIX, &standard->version, refusal);
    }
    if (status == NAULA_OK) {
        status = read_version(json, path, "oldest", STANDARDS_FIX, &standard->oldest, refusal);
    }
    if (status == NAULA_OK && standard->oldest > standard->version) {
        member_path oldest = member_path_child(path, "oldest");
        return repo_file_refuse(refusal, &oldest, STANDARDS_FIX, "%u is above the version %u", standard->oldest,
                                standard->version);
    }
    if (status == NAULA_OK) {
        status = read_required(json, path, standard, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "retired", repo_file_is_task_id, TASK_ID_FIX, &standard->retired,
                                     refusal);
    }
    return status;
}

static naula_status read_owned_list(const cJSON *list, const member_path *path, naula_owned_standard *standards,
                                    naula_refusal *refusal) {
    size_t index = 0;
    for (const cJSON *entry = list->child; entry != NULL; entry = entry->next, index++) {
        member_path entry_path = member_path_index(path, index);
        naula_status status = read_owned_standard(entry, &entry_path, &standards[index], refusal);
        if (status == NAULA_OK) {
            size_t earlier = repo_file_index_of_text(standards, sizeof *standards, offsetof(naula_owned_standard, name),
                                                     index, standards[index].name);
            status = refuse_repeated_name(standards[index].name, earlier, index, &entry_path, STANDARDS_FIX, refusal);
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status read_owned_standards(const cJSON *object, naula_repo_file *file, naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(object, "standards");
    if (list == NULL) {
        return NAULA_OK;
    }
    member_path root = member_path_root();
    member_path path = member_path_child(&root, "standards");
    int count = cJSON_GetArraySize(list);
    if (!cJSON_IsArray(list) || count < 1) {
        return repo_file_refuse(refusal, &path, STANDARDS_FIX, "is not a list of at least one standard");
    }
    naula_owned_standard *standards = repo_file_allocate_array((size_t)count, sizeof *standards);
    if (standards == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = read_owned_list(list, &path, standards, refusal);
    if (status == NAULA_OK && repo_file_carries_versions(file)) {
        file->standards = standards;
        file->standard_count = (size_t)count;
        return NAULA_OK;
    }
    repo_file_release_owned_standards(standards, (size_t)count);
    return status;
}

static naula_status read_waiver(const cJSON *json, const member_path *path, naula_implemented_standard *item,
                                naula_refusal *refusal) {
    if (cJSON_GetObjectItemCaseSensitive(json, "pinned") != NULL) {
        member_path pinned = member_path_child(path, "pinned");
        return repo_file_refuse(refusal, &pinned, IMPLEMENTED_FIX,
                                "holds back a waived standard, which has no version");
    }
    return repo_file_read_text(json, path, "waived", repo_file_is_waiver, IMPLEMENTED_FIX, &item->waived, refusal);
}

static naula_status read_version_or_waiver(const cJSON *json, const member_path *path,
                                           naula_implemented_standard *item, naula_refusal *refusal) {
    int versioned = cJSON_GetObjectItemCaseSensitive(json, "version") != NULL;
    int waived = cJSON_GetObjectItemCaseSensitive(json, "waived") != NULL;
    if (versioned == waived) {
        return repo_file_refuse(refusal, path, IMPLEMENTED_FIX, versioned ? "states both a version and a waiver"
                                                                          : "states neither a version nor a waiver");
    }
    if (waived) {
        return read_waiver(json, path, item, refusal);
    }
    naula_status status = read_version(json, path, "version", IMPLEMENTED_FIX, &item->version, refusal);
    return status == NAULA_OK
               ? repo_file_read_text(json, path, "pinned", repo_file_is_task_id, TASK_ID_FIX, &item->pinned, refusal)
               : status;
}

static naula_status read_implemented_standard(const cJSON *json, const member_path *path,
                                              naula_implemented_standard *item, naula_refusal *refusal) {
    item->size = sizeof *item;
    naula_status status = repo_file_check_schema_members(json, path, REPO_FILE_IMPLEMENTED_STANDARD, refusal);
    if (status == NAULA_OK) {
        status = read_name(json, path, IMPLEMENTED_FIX, &item->name, refusal);
    }
    return status == NAULA_OK ? read_version_or_waiver(json, path, item, refusal) : status;
}

static naula_status read_implemented_list(const cJSON *json, const member_path *entry_path,
                                          naula_implementation *entry, naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(json, "standards");
    member_path path = member_path_child(entry_path, "standards");
    int count = cJSON_GetArraySize(list);
    if (!cJSON_IsArray(list) || count < 1) {
        return repo_file_refuse(refusal, &path, IMPLEMENTS_FIX, "is not a list of at least one standard");
    }
    entry->standards = repo_file_allocate_array((size_t)count, sizeof *entry->standards);
    if (entry->standards == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    entry->standard_count = (size_t)count;
    size_t index = 0;
    for (const cJSON *item = list->child; item != NULL; item = item->next, index++) {
        member_path item_path = member_path_index(&path, index);
        naula_implemented_standard *items = entry->standards;
        naula_status status = read_implemented_standard(item, &item_path, &items[index], refusal);
        if (status == NAULA_OK) {
            size_t earlier = repo_file_index_of_text(items, sizeof *items, offsetof(naula_implemented_standard, name),
                                                     index, items[index].name);
            status = refuse_repeated_name(items[index].name, earlier, index, &item_path, IMPLEMENTS_FIX, refusal);
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

naula_status repo_file_read_standards_repo(const cJSON *json, const member_path *path, const char *fix,
                                           naula_reference *reference, naula_refusal *refusal) {
    naula_status status = repo_file_require(json, path, "id", fix, refusal);
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(json, "id");
    if (status == NAULA_OK && !(cJSON_IsString(id) && repo_file_is_org_reference_id(id->valuestring))) {
        member_path id_path = member_path_child(path, "id");
        return repo_file_refuse(refusal, &id_path, fix, "names no whole repo by its git id");
    }
    if (status == NAULA_OK) {
        status = repo_file_require(json, path, "at", fix, refusal);
    }
    return status == NAULA_OK ? repo_file_read_reference(json, path, reference, refusal) : status;
}

static naula_status read_implementation(const cJSON *json, const member_path *path, naula_implementation *entry,
                                        naula_refusal *refusal) {
    entry->size = sizeof *entry;
    entry->reference.size = sizeof entry->reference;
    naula_status status = repo_file_check_schema_members(json, path, REPO_FILE_IMPLEMENTATION, refusal);
    if (status == NAULA_OK) {
        status = repo_file_read_standards_repo(json, path, IMPLEMENTS_FIX, &entry->reference, refusal);
    }
    return status == NAULA_OK ? read_implemented_list(json, path, entry, refusal) : status;
}

static naula_status refuse_repeated_repo(const naula_implementation *entries, size_t index, const member_path *path,
                                         naula_refusal *refusal) {
    size_t earlier = repo_file_index_of_text(entries, sizeof *entries, offsetof(naula_implementation, reference.id),
                                             index, entries[index].reference.id);
    if (earlier == index) {
        return NAULA_OK;
    }
    member_path id_path = member_path_child(path, "id");
    return repo_file_refuse(refusal, &id_path, IMPLEMENTS_FIX, "names the repo implements[%zu] names", earlier);
}

static naula_status read_implementation_list(const cJSON *list, const member_path *path,
                                             naula_implementation *entries, naula_refusal *refusal) {
    size_t index = 0;
    for (const cJSON *entry = list->child; entry != NULL; entry = entry->next, index++) {
        member_path entry_path = member_path_index(path, index);
        naula_status status = read_implementation(entry, &entry_path, &entries[index], refusal);
        if (status == NAULA_OK) {
            status = refuse_repeated_repo(entries, index, &entry_path, refusal);
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status read_implementations(const cJSON *object, naula_repo_file *file, naula_refusal *refusal) {
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(object, "implements");
    if (list == NULL) {
        return NAULA_OK;
    }
    member_path root = member_path_root();
    member_path path = member_path_child(&root, "implements");
    int count = cJSON_GetArraySize(list);
    if (!cJSON_IsArray(list) || count < 1) {
        return repo_file_refuse(refusal, &path, IMPLEMENTS_FIX, "is not a list of at least one repo of standards");
    }
    naula_implementation *entries = repo_file_allocate_array((size_t)count, sizeof *entries);
    if (entries == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = read_implementation_list(list, &path, entries, refusal);
    if (status == NAULA_OK && repo_file_carries_versions(file)) {
        file->implementations = entries;
        file->implementation_count = (size_t)count;
        return NAULA_OK;
    }
    repo_file_release_implementations(entries, (size_t)count);
    return status;
}

static naula_status read_dependencies(const cJSON *object, naula_repo_file *file, naula_refusal *refusal) {
    const cJSON *dependencies = cJSON_GetObjectItemCaseSensitive(object, "dependencies");
    if (dependencies == NULL) {
        return NAULA_OK;
    }
    member_path root = member_path_root();
    member_path path = member_path_child(&root, "dependencies");
    int count = cJSON_GetArraySize(dependencies);
    if (!cJSON_IsArray(dependencies)) {
        return repo_file_refuse(refusal, &path, DEPENDENCY_FIX, "is not a list");
    }
    file->dependencies = repo_file_allocate_array((size_t)count, sizeof *file->dependencies);
    if (count > 0 && file->dependencies == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    file->dependency_count = (size_t)count;
    size_t index = 0;
    for (const cJSON *dependency = dependencies->child; dependency != NULL; dependency = dependency->next, index++) {
        member_path dependency_path = member_path_index(&path, index);
        naula_status status = read_dependency(dependency, &dependency_path, &file->dependencies[index], refusal);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status read_membership(const cJSON *org, naula_repo_file *file, naula_refusal *refusal) {
    file->member_of = repo_file_allocate_array(1, sizeof *file->member_of);
    if (file->member_of == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    member_path root = member_path_root();
    member_path path = member_path_child(&root, "org");
    return repo_file_read_membership(org, &path, file->member_of, refusal);
}

static naula_status read_org_member(const cJSON *object, naula_repo_file *file, naula_refusal *refusal) {
    const cJSON *org = cJSON_GetObjectItemCaseSensitive(object, "org");
    if (org == NULL) {
        return NAULA_OK;
    }
    if (cJSON_GetObjectItemCaseSensitive(org, "memberOf") != NULL) {
        return read_membership(org, file, refusal);
    }
    file->org = repo_file_new_org();
    if (file->org == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    member_path root = member_path_root();
    member_path path = member_path_child(&root, "org");
    return repo_file_read_org(org, &path, NULL, file->org, refusal);
}

static int holds_only_finite_numbers(const cJSON *value) {
    if (cJSON_IsNumber(value)) {
        return isfinite(value->valuedouble);
    }
    for (const cJSON *child = value->child; child != NULL; child = child->next) {
        if (!holds_only_finite_numbers(child)) {
            return 0;
        }
    }
    return 1;
}

static naula_status read_access(const cJSON *object, naula_repo_file *file, naula_refusal *refusal) {
    const cJSON *access = cJSON_GetObjectItemCaseSensitive(object, "access");
    if (access == NULL) {
        return NAULA_OK;
    }
    if (!holds_only_finite_numbers(access)) {
        member_path root = member_path_root();
        member_path path = member_path_child(&root, "access");
        return repo_file_refuse(refusal, &path, "write every number within the range a double holds",
                                "holds a number too large to read back");
    }
    file->access = cJSON_Duplicate(access, 1);
    return file->access == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status read_names(const cJSON *object, naula_repo_file *file, naula_refusal *refusal) {
    member_path root = member_path_root();
    naula_status status = repo_file_require(object, &root, "name", NAME_FIX, refusal);
    if (status == NAULA_OK) {
        status = repo_file_read_text(object, &root, "name", repo_file_is_repo_name, NAME_FIX, &file->name, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(object, &root, "importName", repo_file_is_import_name, IMPORT_NAME_FIX,
                                     &file->import_name, refusal);
    }
    if (status == NAULA_OK && file->import_name == NULL && !repo_file_is_import_name(file->name)) {
        member_path path = member_path_child(&root, "name");
        status = repo_file_refuse(refusal, &path, DEFAULTED_IMPORT_NAME_FIX,
                                  "\"%s\" is no import name, and with importName left out the name is the import name",
                                  file->name);
    }
    return status;
}

static int org_names_standards(const cJSON *org) {
    if (!cJSON_IsObject(org)) {
        return 0;
    }
    if (cJSON_GetObjectItemCaseSensitive(org, "standards") != NULL) {
        return 1;
    }
    const cJSON *suborgs = cJSON_GetObjectItemCaseSensitive(org, "suborgs");
    for (const cJSON *suborg = cJSON_IsObject(suborgs) ? suborgs->child : NULL; suborg != NULL; suborg = suborg->next) {
        if (org_names_standards(suborg)) {
            return 1;
        }
    }
    return 0;
}

/** The format 3 member a format 2 file names, NULL for none; `standard` is the one-object shape format 3 replaced. */
static const char *format_three_member(const cJSON *object) {
    static const char *const members[] = {"\"standard\"", "\"standards\"", "\"implements\""};
    static const char *const names[] = {"standard", "standards", "implements"};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        if (cJSON_GetObjectItemCaseSensitive(object, names[index]) != NULL) {
            return members[index];
        }
    }
    return org_names_standards(cJSON_GetObjectItemCaseSensitive(object, "org")) ? "\"standards\" in an org" : NULL;
}

/** How the text and the object form of a place are kept apart: a file holds the one its format has, and no other. */
naula_status repo_file_check_place_forms(const cJSON *value, const member_path *path, int is_past, naula_refusal *refusal) {
    int is_at = cJSON_IsArray(value) && value->string != NULL && strcmp(value->string, "at") == 0;
    naula_status status = NAULA_OK;
    size_t index = 0;
    for (const cJSON *child = value->child; status == NAULA_OK && child != NULL; child = child->next, index++) {
        member_path child_path =
            cJSON_IsArray(value) ? member_path_index(path, index) : member_path_child(path, child->string);
        if (is_at && cJSON_IsString(child) != is_past) {
            return repo_file_refuse(refusal, &child_path, ADDRESSES_FIX, "is %s, and a place of this format is %s",
                                    is_past ? "no text" : "text", is_past ? "text" : "an object with its url");
        }
        status = is_at ? NAULA_OK : repo_file_check_place_forms(child, &child_path, is_past, refusal);
    }
    return status;
}

static naula_status check_places(const cJSON *object, int is_past, naula_refusal *refusal) {
    static const char *const holders[] = {"dependencies", "implements", "org"};
    member_path root = member_path_root();
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < sizeof holders / sizeof holders[0]; index++) {
        const cJSON *holder = cJSON_GetObjectItemCaseSensitive(object, holders[index]);
        member_path path = member_path_child(&root, holders[index]);
        status = holder == NULL ? NAULA_OK : repo_file_check_place_forms(holder, &path, is_past, refusal);
    }
    return status;
}

static naula_status refuse_format(double value, naula_refusal *refusal) {
    if (value == REPO_FILE_OLDEST_FORMAT || value == REPO_FILE_PAST_FORMAT) {
        naula_refuse(refusal, "repo-file-format-past", ADDRESSES_FIX,
                     "repo.json is format %d, whose places have no address git can fetch", (int)value);
        return NAULA_REFUSED;
    }
    naula_refuse(refusal, "repo-file-format", "set \"format\" to " REPO_FILE_TEXT_OF(REPO_FILE_FORMAT),
                 "repo.json does not say \"format\": " REPO_FILE_TEXT_OF(REPO_FILE_FORMAT));
    return NAULA_REFUSED;
}

static naula_status check_format(const cJSON *object, int takes_past, naula_repo_file *file, naula_refusal *refusal) {
    member_path root = member_path_root();
    if (!cJSON_IsObject(object)) {
        return repo_file_refuse(refusal, &root, "write repo.json as one JSON object", "is not an object");
    }
    const cJSON *format = cJSON_GetObjectItemCaseSensitive(object, "format");
    double value = cJSON_IsNumber(format) ? format->valuedouble : 0;
    if (value == 1) {
        naula_refuse(refusal, "repo-file-format-one", "convert it with naula adopt",
                     "repo.json is format 1, which naula no longer reads");
        return NAULA_REFUSED;
    }
    int is_past = value == REPO_FILE_OLDEST_FORMAT || value == REPO_FILE_PAST_FORMAT;
    if (value != REPO_FILE_FORMAT && !(is_past && takes_past)) {
        return refuse_format(value, refusal);
    }
    const char *member = value == REPO_FILE_OLDEST_FORMAT ? format_three_member(object) : NULL;
    if (member != NULL) {
        naula_refuse(refusal, "repo-file-format", FORMAT_THREE_FIX, "repo.json is format 2, which has no %s", member);
        return NAULA_REFUSED;
    }
    file->format = (int)value;
    return check_places(object, is_past, refusal);
}

static naula_status read_file(const cJSON *object, int takes_past, naula_repo_file *file, naula_refusal *refusal) {
    member_path root = member_path_root();
    naula_status status = check_format(object, takes_past, file, refusal);
    if (status == NAULA_OK) {
        status = repo_file_check_schema_members(object, &root, REPO_FILE_TOP, refusal);
    }
    if (status == NAULA_OK) {
        status = read_names(object, file, refusal);
    }
    if (status == NAULA_OK) {
        status = read_where(object, file, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_metadata(object, &file->metadata, refusal);
    }
    if (status == NAULA_OK) {
        status = read_registries(object, file, refusal);
    }
    if (status == NAULA_OK) {
        status = read_owned_standards(object, file, refusal);
    }
    if (status == NAULA_OK) {
        status = read_implementations(object, file, refusal);
    }
    if (status == NAULA_OK) {
        status = read_dependencies(object, file, refusal);
    }
    if (status == NAULA_OK) {
        status = read_org_member(object, file, refusal);
    }
    return status == NAULA_OK ? read_access(object, file, refusal) : status;
}

static naula_status parse_file(const uint8_t *bytes, size_t length, int takes_past, naula_repo_file *file,
                               naula_refusal *refusal) {
    if (!repo_file_size_holds_first_shape(file)) {
        naula_refuse(refusal, "repo-file-invalid", "set size to sizeof(naula_repo_file)",
                     "the repo file struct is smaller than its first shape");
        return NAULA_REFUSED;
    }
    repo_file_start(file);
    cJSON *json = NULL;
    naula_status parsed = repo_file_parse_json(bytes, length, &json, refusal);
    if (parsed != NAULA_OK) {
        return parsed;
    }
    naula_status status = read_file(json, takes_past, file, refusal);
    cJSON_Delete(json);
    if (status != NAULA_OK) {
        naula_repo_file_release(file);
    }
    return status;
}

naula_status naula_repo_file_parse(const uint8_t *bytes, size_t length, naula_repo_file *file,
                                   naula_refusal *refusal) {
    return parse_file(bytes, length, 0, file, refusal);
}

naula_status naula_repo_file_parse_past(const uint8_t *bytes, size_t length, naula_repo_file *file,
                                        naula_refusal *refusal) {
    return parse_file(bytes, length, 1, file, refusal);
}

const char *naula_repo_file_import_name(const naula_repo_file *file) {
    return file->import_name != NULL ? file->import_name : file->name;
}

int repo_file_is_own_id(const char *text) {
    return naula_id_is_valid(text, strlen(text)) && strchr(text, '/') == NULL;
}

int repo_file_names_local(const char *text) {
    return strncmp(text, "local:", 6) == 0;
}

int repo_file_names_git(const char *text) {
    return strncmp(text, "git:", 4) == 0;
}
