#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "naula/json.h"
#include "naula/memory.h"
#include "repo_file_internal.h"
#include "repo_file_naming.h"
#include "repo_file_rules.h"
#include "windows_name.h"
#include "shape.h"

static const member_file REPO_FILE = {"repo.json", "repo-file-invalid",
                                      "remove the member, or spell it as repo.json format 4 does"};
static const char *const TOPIC_FIX = "list at most " REPO_FILE_TEXT_OF(REPO_FILE_TOPIC_COUNT_LIMIT)
                                     " different topics of lowercase letters, digits and hyphens, "
                                     REPO_FILE_TEXT_OF(REPO_FILE_TOPIC_LENGTH_LIMIT) " characters each";
#define FIX_FIRST(name) "\"" name "\""
#define FIX_NEXT(name) " or \"" name "\""
#define LISTED(name) name,

static const char *const SETTINGS_FIX = "keep settings to visibility (" REPO_FILE_VISIBILITIES(FIX_FIRST, FIX_NEXT)
                                        "), defaultBranch (a name), issues and wiki (true or false)";
static const char *const VISIBILITIES[] = {REPO_FILE_VISIBILITIES(LISTED, LISTED) NULL};

static void path_append(member_path *path, const char *text) {
    size_t used = strlen(path->text);
    size_t length = strlen(text);
    size_t room = sizeof path->text - 1 - used;
    if (length > room) {
        length = room;
    }
    memcpy(path->text + used, text, length);
    path->text[used + length] = '\0';
}

member_path member_path_root(void) {
    return member_path_root_of(&REPO_FILE);
}

member_path member_path_root_of(const member_file *file) {
    member_path path;
    path.file = file;
    path.text[0] = '\0';
    path_append(&path, file->name);
    return path;
}

member_path member_path_child(const member_path *parent, const char *name) {
    member_path path = *parent;
    if (strcmp(parent->text, parent->file->name) == 0) {
        path.text[0] = '\0';
    } else {
        path_append(&path, ".");
    }
    path_append(&path, name);
    return path;
}

member_path member_path_index(const member_path *parent, size_t index) {
    member_path path = *parent;
    char subscript[24];
    snprintf(subscript, sizeof subscript, "[%zu]", index);
    path_append(&path, subscript);
    return path;
}

naula_status repo_file_refuse(naula_refusal *refusal, const member_path *path, const char *fix, const char *format,
                              ...) {
    char reason[768];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(reason, sizeof reason, format, arguments);
    va_end(arguments);
    naula_refuse_on_one_line(refusal, path->file->refusal_code, fix, "%s: %s", path->text, reason);
    return NAULA_REFUSED;
}

static int is_allowed(const char *name, const char *const *allowed) {
    for (size_t index = 0; allowed[index] != NULL; index++) {
        if (strcmp(name, allowed[index]) == 0) {
            return 1;
        }
    }
    return 0;
}

typedef int (*member_test)(const char *name, const void *context);

static int is_listed(const char *name, const void *context) {
    return context == NULL || is_allowed(name, context);
}

static int is_schema_member(const char *name, const void *context) {
    return repo_file_rules_allow_member(context, name);
}

static naula_status check_members_with(const cJSON *object, const member_path *path, member_test is_member,
                                       const void *context, naula_refusal *refusal) {
    if (!cJSON_IsObject(object)) {
        return repo_file_refuse(refusal, path, "write it as a JSON object", "is not an object");
    }
    for (const cJSON *member = object->child; member != NULL; member = member->next) {
        if (cJSON_GetObjectItemCaseSensitive(object, member->string) != member) {
            return repo_file_refuse(refusal, path, "write each member once", "\"%s\" is written twice",
                                    member->string);
        }
        if (!is_member(member->string, context)) {
            return repo_file_refuse(refusal, path, path->file->unknown_member_fix, "\"%s\" is not a member here",
                                    member->string);
        }
    }
    return NAULA_OK;
}

naula_status repo_file_check_members(const cJSON *object, const member_path *path, const char *const *allowed,
                                     naula_refusal *refusal) {
    return check_members_with(object, path, is_listed, allowed, refusal);
}

naula_status repo_file_check_schema_members(const cJSON *object, const member_path *path, const char *location,
                                            naula_refusal *refusal) {
    return check_members_with(object, path, is_schema_member, location, refusal);
}

naula_status repo_file_read_text(const cJSON *object, const member_path *path, const char *name,
                                 int (*is_valid)(const char *text), const char *fix, char **out,
                                 naula_refusal *refusal) {
    const cJSON *member = cJSON_GetObjectItemCaseSensitive(object, name);
    if (member == NULL) {
        return NAULA_OK;
    }
    member_path child = member_path_child(path, name);
    if (!cJSON_IsString(member) || member->valuestring == NULL) {
        return repo_file_refuse(refusal, &child, fix, "is not a string");
    }
    if (!is_valid(member->valuestring)) {
        return repo_file_refuse(refusal, &child, fix, "\"%.200s\" is out of shape", member->valuestring);
    }
    *out = naula_memory_duplicate_text(member->valuestring);
    return *out == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

naula_status repo_file_require(const cJSON *object, const member_path *path, const char *name, const char *fix,
                               naula_refusal *refusal) {
    if (cJSON_GetObjectItemCaseSensitive(object, name) != NULL) {
        return NAULA_OK;
    }
    member_path child = member_path_child(path, name);
    return repo_file_refuse(refusal, &child, fix, "is missing");
}

static int is_lowercase_or_digit(char character) {
    return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9');
}

int repo_file_is_import_name(const char *text) {
    size_t length = strlen(text);
    if (!repo_file_is_folder_name(text)) {
        return 0;
    }
    if (length == 0 || !is_lowercase_or_digit(text[0]) || !is_lowercase_or_digit(text[length - 1])) {
        return 0;
    }
    for (size_t index = 1; index < length; index++) {
        int is_joiner = text[index] == '-' || text[index] == '.';
        if (!is_lowercase_or_digit(text[index]) && !(is_joiner && is_lowercase_or_digit(text[index + 1]))) {
            return 0;
        }
    }
    return 1;
}

int repo_file_is_commit(const char *text) {
    size_t length = strlen(text);
    if (length != REPO_FILE_SHORT_HASH_DIGITS && length != REPO_FILE_LONG_HASH_DIGITS) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!((text[index] >= '0' && text[index] <= '9') || (text[index] >= 'a' && text[index] <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

static int is_path_character(char character) {
    return is_lowercase_or_digit(character) || (character >= 'A' && character <= 'Z') || character == '.' ||
           character == '_' || character == '-';
}

static int is_named(const char *segment, size_t length, const char *name) {
    if (length != strlen(name)) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        char character = segment[index] >= 'A' && segment[index] <= 'Z' ? (char)(segment[index] - 'A' + 'a')
                                                                          : segment[index];
        if (character != name[index]) {
            return 0;
        }
    }
    return 1;
}

static int is_path_segment(const char *segment, size_t length) {
    if (length == 0 || is_named(segment, length, ".git") || !windows_name_is_safe(segment, length)) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!is_path_character(segment[index])) {
            return 0;
        }
    }
    return 1;
}

int repo_file_is_folder_name(const char *text) {
    return is_path_segment(text, strlen(text));
}

int repo_file_is_relative_path(const char *text) {
    size_t length = strlen(text);
    if (length == 0 || length > REPO_FILE_PATH_LENGTH_LIMIT) {
        return 0;
    }
    const char *segment = text;
    for (const char *slash = strchr(segment, '/'); slash != NULL; slash = strchr(segment, '/')) {
        if (!is_path_segment(segment, (size_t)(slash - segment))) {
            return 0;
        }
        segment = slash + 1;
    }
    return is_path_segment(segment, strlen(segment));
}

int repo_file_is_any_text(const char *text) {
    (void)text;
    return 1;
}

int repo_file_is_branch(const char *text) {
    return text[0] != '\0';
}

void *repo_file_allocate_array(size_t count, size_t element_size) {
    if (count == 0 || count > SIZE_MAX / element_size) {
        return NULL;
    }
    void *block = naula_memory_allocate(count * element_size);
    if (block != NULL) {
        memset(block, 0, count * element_size);
    }
    return block;
}

int repo_file_is_npm_scope(const char *text) {
    if (!is_lowercase_or_digit(text[0])) {
        return 0;
    }
    for (const char *character = text + 1; *character != '\0'; character++) {
        if (!is_lowercase_or_digit(*character) && *character != '.' && *character != '_' && *character != '-') {
            return 0;
        }
    }
    return 1;
}

int repo_file_is_topic(const char *text) {
    size_t length = strlen(text);
    if (length == 0 || length > REPO_FILE_TOPIC_LENGTH_LIMIT || !is_lowercase_or_digit(text[0])) {
        return 0;
    }
    for (size_t index = 1; index < length; index++) {
        if (!is_lowercase_or_digit(text[index]) && text[index] != '-') {
            return 0;
        }
    }
    return 1;
}

/**
 * Whether topic repeats one before it in the list. A host keeps each topic once (Gitea drops a repeat and answers
 * 204), so a file that repeats one would differ from its host on every sync and be written back for ever.
 */
static int is_listed_before(const cJSON *topics, const cJSON *topic) {
    for (const cJSON *earlier = topics->child; earlier != topic; earlier = earlier->next) {
        if (strcmp(earlier->valuestring, topic->valuestring) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status read_topics(const cJSON *topics, const member_path *path, naula_metadata *metadata,
                                naula_refusal *refusal) {
    int count = cJSON_GetArraySize(topics);
    if (!cJSON_IsArray(topics) || count > REPO_FILE_TOPIC_COUNT_LIMIT) {
        return repo_file_refuse(refusal, path, TOPIC_FIX, "is not a list of at most %d topics",
                                REPO_FILE_TOPIC_COUNT_LIMIT);
    }
    metadata->present |= NAULA_METADATA_TOPICS;
    metadata->topics = repo_file_allocate_array((size_t)count, sizeof *metadata->topics);
    if (count > 0 && metadata->topics == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    metadata->topic_count = (size_t)count;
    size_t index = 0;
    for (const cJSON *topic = topics->child; topic != NULL; topic = topic->next, index++) {
        member_path topic_path = member_path_index(path, index);
        if (!cJSON_IsString(topic) || topic->valuestring == NULL || !repo_file_is_topic(topic->valuestring)) {
            return repo_file_refuse(refusal, &topic_path, TOPIC_FIX, "is not a topic");
        }
        if (is_listed_before(topics, topic)) {
            return repo_file_refuse(refusal, &topic_path, TOPIC_FIX, "repeats a topic listed before it");
        }
        metadata->topics[index] = naula_memory_duplicate_text(topic->valuestring);
        if (metadata->topics[index] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

static int is_setting_valid(const cJSON *setting) {
    if (strcmp(setting->string, "visibility") == 0) {
        return cJSON_IsString(setting) && is_allowed(setting->valuestring, VISIBILITIES);
    }
    if (strcmp(setting->string, "defaultBranch") == 0) {
        return cJSON_IsString(setting) && repo_file_is_branch(setting->valuestring);
    }
    return cJSON_IsBool(setting);
}

static naula_status read_settings(const cJSON *settings, const member_path *path, naula_metadata *metadata,
                                  naula_refusal *refusal) {
    naula_status status = repo_file_check_schema_members(settings, path, REPO_FILE_SETTINGS, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (const cJSON *setting = settings->child; setting != NULL; setting = setting->next) {
        if (!is_setting_valid(setting)) {
            member_path setting_path = member_path_child(path, setting->string);
            return repo_file_refuse(refusal, &setting_path, SETTINGS_FIX, "is out of shape");
        }
    }
    metadata->present |= NAULA_METADATA_SETTINGS;
    metadata->settings = cJSON_Duplicate(settings, 1);
    return metadata->settings == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

naula_status repo_file_read_metadata(const cJSON *object, naula_metadata *metadata, naula_refusal *refusal) {
    member_path root = member_path_root();
    naula_status status = repo_file_read_text(object, &root, "description", repo_file_is_any_text,
                                              "write one short sentence", &metadata->description, refusal);
    if (status == NAULA_OK) {
        status = repo_file_read_text(object, &root, "homepage", repo_file_is_any_text,
                                     "write a full address, for example \"https://example.org\"", &metadata->homepage,
                                     refusal);
    }
    metadata->present |= (metadata->description != NULL ? NAULA_METADATA_DESCRIPTION : 0u) |
                         (metadata->homepage != NULL ? NAULA_METADATA_HOMEPAGE : 0u);
    const cJSON *topics = cJSON_GetObjectItemCaseSensitive(object, "topics");
    if (status == NAULA_OK && topics != NULL) {
        member_path path = member_path_child(&root, "topics");
        status = read_topics(topics, &path, metadata, refusal);
    }
    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(object, "settings");
    if (status == NAULA_OK && settings != NULL) {
        member_path path = member_path_child(&root, "settings");
        status = read_settings(settings, &path, metadata, refusal);
    }
    return status;
}

void repo_file_release_reference(naula_reference *reference) {
    naula_memory_release(reference->id);
    naula_memory_release(reference->url);
    for (size_t index = 0; index < reference->at_count; index++) {
        naula_place_release(&reference->at[index]);
    }
    naula_memory_release(reference->at);
    memset(reference, 0, sizeof *reference);
    reference->size = sizeof *reference;
}

static int carries_standards(const naula_org_declaration *org) {
    return org != NULL && org->size >= offsetof(naula_org_declaration, standard_count) + sizeof org->standard_count;
}

static void release_org_members(naula_org_declaration *org) {
    naula_memory_release(org->name);
    if (org->parent != NULL) {
        repo_file_release_reference(org->parent);
        naula_memory_release(org->parent);
    }
    for (size_t index = 0; index < org->account_count; index++) {
        naula_home_release(&org->accounts[index]);
    }
    naula_memory_release(org->accounts);
    naula_memory_release(org->rules);
    for (size_t index = 0; index < org->project_count; index++) {
        naula_memory_release(org->project_names[index]);
        naula_memory_release(org->project_descriptions[index]);
    }
    naula_memory_release(org->project_names);
    naula_memory_release(org->project_descriptions);
    for (size_t index = 0; index < org->suborg_count; index++) {
        release_org_members(&org->suborgs[index]);
    }
    naula_memory_release(org->suborgs);
    for (size_t index = 0; index < org->hold_count; index++) {
        repo_file_release_reference(&org->hold[index]);
    }
    naula_memory_release(org->hold);
    if (org->size >= offsetof(naula_org_declaration, naming) + sizeof org->naming) {
        repo_file_release_naming(org->naming);
    }
    if (org->size >= offsetof(naula_org_declaration, incoming_count) + sizeof org->incoming_count) {
        for (size_t index = 0; index < org->incoming_count; index++) {
            naula_memory_release(org->incoming[index]);
        }
        naula_memory_release(org->incoming);
    }
    if (org->size >= offsetof(naula_org_declaration, incoming_account_count) + sizeof org->incoming_account_count) {
        for (size_t index = 0; index < org->incoming_account_count; index++) {
            naula_home_release(&org->incoming_accounts[index]);
        }
        naula_memory_release(org->incoming_accounts);
    }
    if (org->size >= offsetof(naula_org_declaration, resource_count) + sizeof org->resource_count) {
        for (size_t index = 0; index < org->resource_count; index++) {
            naula_memory_release(org->resources[index]);
        }
        naula_memory_release(org->resources);
    }
    if (org->size >= offsetof(naula_org_declaration, rules_repo) + sizeof org->rules_repo) {
        naula_memory_release(org->placements);
        naula_memory_release(org->registry_npm);
        naula_memory_release(org->registry_maven);
        if (org->rules_repo != NULL) {
            repo_file_release_reference(org->rules_repo);
            naula_memory_release(org->rules_repo);
        }
    }
    if (org->size >= offsetof(naula_org_declaration, member_count) + sizeof org->member_count) {
        for (size_t index = 0; index < org->member_count; index++) {
            naula_memory_release(org->members[index]);
        }
        naula_memory_release(org->members);
    }
    if (carries_standards(org)) {
        for (size_t index = 0; index < org->standard_count; index++) {
            repo_file_release_reference(&org->standards[index]);
        }
        naula_memory_release(org->standards);
    }
}

static int carries_appended_members(const naula_org_declaration *org) {
    return org != NULL && org->size >= offsetof(naula_org_declaration, rules_repo) + sizeof org->rules_repo;
}

const naula_placement *naula_org_placements(const naula_org_declaration *org, size_t *count) {
    *count = carries_appended_members(org) ? org->placement_count : 0;
    return *count == 0 ? NULL : org->placements;
}

const char *naula_org_registry_npm(const naula_org_declaration *org) {
    return carries_appended_members(org) ? org->registry_npm : NULL;
}

const char *naula_org_registry_maven(const naula_org_declaration *org) {
    return carries_appended_members(org) ? org->registry_maven : NULL;
}

const naula_reference *naula_org_rules_repo(const naula_org_declaration *org) {
    return carries_appended_members(org) ? org->rules_repo : NULL;
}

char *const *naula_org_members(const naula_org_declaration *org, size_t *count) {
    int carries = org != NULL && org->size >= offsetof(naula_org_declaration, member_count) + sizeof org->member_count;
    *count = carries ? org->member_count : 0;
    return *count == 0 ? NULL : org->members;
}

const naula_reference *naula_org_standards(const naula_org_declaration *org, size_t *count) {
    *count = carries_standards(org) ? org->standard_count : 0;
    return *count == 0 ? NULL : org->standards;
}

int naula_org_adoption_required(const naula_org_declaration *org) {
    return org != NULL &&
           org->size >= offsetof(naula_org_declaration, adoption_required) + sizeof org->adoption_required &&
           org->adoption_required;
}

int naula_org_repo_names_are_products(const naula_org_declaration *org) {
    return org != NULL &&
           org->size >= offsetof(naula_org_declaration, repo_names_are_products) + sizeof org->repo_names_are_products &&
           org->repo_names_are_products;
}

char *const *naula_org_incoming(const naula_org_declaration *org, size_t *count) {
    *count = 0;
    if (org == NULL || org->size < offsetof(naula_org_declaration, incoming_count) + sizeof org->incoming_count) {
        return NULL;
    }
    *count = org->incoming_count;
    return org->incoming;
}

const naula_home *naula_org_incoming_accounts(const naula_org_declaration *org, size_t *count) {
    *count = 0;
    if (org == NULL ||
        org->size < offsetof(naula_org_declaration, incoming_account_count) + sizeof org->incoming_account_count) {
        return NULL;
    }
    *count = org->incoming_account_count;
    return org->incoming_accounts;
}

int naula_org_visibility(const naula_org_declaration *org) {
    return org != NULL && org->size >= offsetof(naula_org_declaration, visibility) + sizeof org->visibility
               ? org->visibility
               : NAULA_ORG_VISIBILITY_UNSTATED;
}

char *const *naula_org_resources(const naula_org_declaration *org, size_t *count) {
    *count = 0;
    if (org == NULL || org->size < offsetof(naula_org_declaration, resource_count) + sizeof org->resource_count) {
        return NULL;
    }
    *count = org->resource_count;
    return org->resources;
}

int naula_org_is_resource(const naula_org_declaration *org, const char *name) {
    size_t count = 0;
    char *const *resources = naula_org_resources(org, &count);
    for (size_t index = 0; index < count; index++) {
        if (strcmp(resources[index], name) == 0) {
            return 1;
        }
    }
    return 0;
}

void repo_file_release_org(naula_org_declaration *org) {
    if (org != NULL) {
        release_org_members(org);
        naula_memory_release(org);
    }
}

naula_org_declaration *repo_file_new_org(void) {
    naula_org_declaration *org = repo_file_allocate_array(1, sizeof *org);
    if (org != NULL) {
        org->size = sizeof *org;
    }
    return org;
}

void repo_file_start(naula_repo_file *file) {
    naula_shape_clear(file, sizeof *file);
    file->metadata.size = sizeof file->metadata;
}

int repo_file_size_holds_first_shape(const naula_repo_file *file) {
    return file->size >= offsetof(naula_repo_file, member_of) + sizeof file->member_of;
}

size_t repo_file_index_of_text(const void *items, size_t stride, size_t offset, size_t count, const char *text) {
    const char *bytes = items;
    for (size_t index = 0; index < count; index++) {
        const char *candidate = NULL;
        memcpy(&candidate, bytes + index * stride + offset, sizeof candidate);
        if (candidate != NULL && strcmp(candidate, text) == 0) {
            return index;
        }
    }
    return count;
}

int repo_file_carries_versions(const naula_repo_file *file) {
    return file->size >= offsetof(naula_repo_file, implementation_count) + sizeof file->implementation_count;
}

const naula_owned_standard *naula_repo_file_standards(const naula_repo_file *file, size_t *count) {
    *count = repo_file_carries_versions(file) ? file->standard_count : 0;
    return *count == 0 ? NULL : file->standards;
}

const naula_implementation *naula_repo_file_implementations(const naula_repo_file *file, size_t *count) {
    *count = repo_file_carries_versions(file) ? file->implementation_count : 0;
    return *count == 0 ? NULL : file->implementations;
}

static int carries_pinned(const naula_dependency *dependency) {
    return dependency->size >= offsetof(naula_dependency, pinned) + sizeof dependency->pinned;
}

const char *naula_dependency_pinned(const naula_dependency *dependency) {
    return carries_pinned(dependency) ? dependency->pinned : NULL;
}

static int carries_nested(const naula_dependency *dependency) {
    return dependency->size >= offsetof(naula_dependency, nested_count) + sizeof dependency->nested_count;
}

/** The list itself goes even when its first name was refused and none is held. */
static void release_nested(naula_dependency *dependency) {
    for (size_t index = 0; index < dependency->nested_count; index++) {
        naula_memory_release(dependency->nested[index]);
    }
    naula_memory_release(dependency->nested);
}

char *const *naula_dependency_nested(const naula_dependency *dependency, size_t *count) {
    *count = carries_nested(dependency) ? dependency->nested_count : 0;
    return *count == 0 ? NULL : dependency->nested;
}

void naula_repo_file_release(naula_repo_file *file) {
    naula_memory_release(file->name);
    naula_memory_release(file->import_name);
    for (size_t index = 0; index < file->home_count; index++) {
        naula_home_release(&file->homes[index]);
    }
    naula_memory_release(file->homes);
    naula_memory_release(file->id);
    naula_metadata_release(&file->metadata);
    naula_memory_release(file->registry_npm);
    naula_memory_release(file->registry_maven);
    for (size_t index = 0; index < file->dependency_count; index++) {
        repo_file_release_reference(&file->dependencies[index].reference);
        naula_memory_release(file->dependencies[index].commit);
        naula_memory_release(file->dependencies[index].path);
        if (carries_pinned(&file->dependencies[index])) {
            naula_memory_release(file->dependencies[index].pinned);
        }
        if (carries_nested(&file->dependencies[index])) {
            release_nested(&file->dependencies[index]);
        }
    }
    naula_memory_release(file->dependencies);
    repo_file_release_org(file->org);
    cJSON_Delete(file->access);
    if (file->member_of != NULL) {
        repo_file_release_reference(file->member_of);
        naula_memory_release(file->member_of);
    }
    if (repo_file_carries_versions(file)) {
        repo_file_release_owned_standards(file->standards, file->standard_count);
        repo_file_release_implementations(file->implementations, file->implementation_count);
    }
    repo_file_start(file);
}

void repo_file_release_owned_standards(naula_owned_standard *standards, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(standards[index].name);
        naula_memory_release(standards[index].retired);
    }
    naula_memory_release(standards);
}

static void release_implemented_standards(naula_implemented_standard *standards, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(standards[index].name);
        naula_memory_release(standards[index].pinned);
        naula_memory_release(standards[index].waived);
    }
    naula_memory_release(standards);
}

void repo_file_release_implementations(naula_implementation *entries, size_t count) {
    for (size_t index = 0; index < count; index++) {
        repo_file_release_reference(&entries[index].reference);
        release_implemented_standards(entries[index].standards, entries[index].standard_count);
    }
    naula_memory_release(entries);
}

naula_status repo_file_parse_json(const uint8_t *bytes, size_t length, cJSON **json, naula_refusal *refusal) {
    const char *reason = NULL;
    naula_status status = naula_json_parse(bytes, length, json, &reason);
    if (status == NAULA_MALFORMED) {
        naula_refuse_on_one_line(refusal, "repo-file-not-json", "write repo.json as one JSON object in UTF-8", "repo.json %s",
                                 reason);
    }
    return status;
}
