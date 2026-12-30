#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "naula/memory.h"
#include "repo_file_internal.h"
#include "repo_file_naming.h"
#include "repo_file_references.h"
#include "repo_file_rules.h"

#define INITIAL_CAPACITY 1024u

typedef struct text_builder {
    char *text;
    size_t length;
    size_t capacity;
    int out_of_memory;
    int is_past_form;
} text_builder;

/** A JSON object or array being written: its entries sit one level deeper than `level`. */
typedef struct container {
    text_builder *builder;
    int level;
    size_t entries;
    char close;
} container;

static void append(text_builder *builder, const char *text, size_t length) {
    if (builder->out_of_memory) {
        return;
    }
    if (builder->length + length + 1 > builder->capacity) {
        size_t capacity = builder->capacity == 0 ? INITIAL_CAPACITY : builder->capacity;
        while (builder->length + length + 1 > capacity) {
            capacity *= 2;
        }
        char *grown = naula_memory_reallocate(builder->text, capacity);
        if (grown == NULL) {
            builder->out_of_memory = 1;
            return;
        }
        builder->text = grown;
        builder->capacity = capacity;
    }
    memcpy(builder->text + builder->length, text, length);
    builder->length += length;
    builder->text[builder->length] = '\0';
}

static void append_text(text_builder *builder, const char *text) {
    append(builder, text, strlen(text));
}

static void append_indent(text_builder *builder, int level) {
    for (int step = 0; step < level; step++) {
        append(builder, "  ", 2);
    }
}

static void append_escaped_character(text_builder *builder, unsigned char character) {
    char escaped[8];
    switch (character) {
    case '"': append_text(builder, "\\\""); return;
    case '\\': append_text(builder, "\\\\"); return;
    case '\b': append_text(builder, "\\b"); return;
    case '\f': append_text(builder, "\\f"); return;
    case '\n': append_text(builder, "\\n"); return;
    case '\r': append_text(builder, "\\r"); return;
    case '\t': append_text(builder, "\\t"); return;
    default:
        snprintf(escaped, sizeof escaped, "\\u%04x", (unsigned)character);
        append_text(builder, escaped);
    }
}

static void append_string(text_builder *builder, const char *text) {
    append(builder, "\"", 1);
    const char *run = text;
    for (const char *character = text; *character != '\0'; character++) {
        unsigned char byte = (unsigned char)*character;
        if (byte < 0x20 || byte == '"' || byte == '\\') {
            append(builder, run, (size_t)(character - run));
            append_escaped_character(builder, byte);
            run = character + 1;
        }
    }
    append_text(builder, run);
    append(builder, "\"", 1);
}

/** As cJSON prints a number: the shortest of 15 or 17 digits that reads back as the same double. */
static void append_number(text_builder *builder, double value) {
    char digits[32];
    snprintf(digits, sizeof digits, "%1.15g", value);
    if (strtod(digits, NULL) != value) {
        snprintf(digits, sizeof digits, "%1.17g", value);
    }
    append_text(builder, digits);
}

static container open_container(text_builder *builder, int level, char open) {
    container opened = {builder, level, 0, open == '{' ? '}' : ']'};
    append(builder, &open, 1);
    return opened;
}

static void next_entry(container *into) {
    append_text(into->builder, into->entries == 0 ? "\n" : ",\n");
    append_indent(into->builder, into->level + 1);
    into->entries++;
}

static void next_key(container *into, const char *key) {
    next_entry(into);
    append_string(into->builder, key);
    append_text(into->builder, ": ");
}

static void close_container(container *into) {
    if (into->entries > 0) {
        append(into->builder, "\n", 1);
        append_indent(into->builder, into->level);
    }
    append(into->builder, &into->close, 1);
}

static void write_text_member(container *into, const char *key, const char *text) {
    if (text != NULL) {
        next_key(into, key);
        append_string(into->builder, text);
    }
}

static void write_value(text_builder *builder, int level, const cJSON *value);

static void write_children(text_builder *builder, int level, const cJSON *value, char open) {
    container children = open_container(builder, level, open);
    for (const cJSON *child = value->child; child != NULL; child = child->next) {
        if (open == '{') {
            next_key(&children, child->string);
        } else {
            next_entry(&children);
        }
        write_value(builder, level + 1, child);
    }
    close_container(&children);
}

static void write_value(text_builder *builder, int level, const cJSON *value) {
    if (cJSON_IsObject(value)) {
        write_children(builder, level, value, '{');
    } else if (cJSON_IsArray(value)) {
        write_children(builder, level, value, '[');
    } else if (cJSON_IsString(value)) {
        append_string(builder, value->valuestring);
    } else if (cJSON_IsNumber(value)) {
        append_number(builder, value->valuedouble);
    } else {
        append_text(builder, cJSON_IsTrue(value) ? "true" : cJSON_IsFalse(value) ? "false" : "null");
    }
}

static void write_text_list(container *into, const char *key, char *const *texts, size_t count) {
    next_key(into, key);
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < count; index++) {
        next_entry(&list);
        append_string(into->builder, texts[index] == NULL ? "" : texts[index]);
    }
    close_container(&list);
}

static void write_home(text_builder *builder, int level, const naula_home *home) {
    container object = open_container(builder, level, '{');
    write_text_member(&object, REPO_FILE_HOME_PROVIDER, home->provider);
    write_text_member(&object, REPO_FILE_HOME_HOST, home->host);
    write_text_member(&object, REPO_FILE_HOME_ACCOUNT, home->account);
    write_text_member(&object, REPO_FILE_HOME_DOMAIN, home->domain);
    write_text_member(&object, REPO_FILE_HOME_URL, home->url);
    close_container(&object);
}

static void write_homes(container *into, const char *key, const naula_home *homes, size_t count) {
    if (count == 0) {
        return;
    }
    next_key(into, key);
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < count; index++) {
        next_entry(&list);
        write_home(into->builder, into->level + 2, &homes[index]);
    }
    close_container(&list);
}

static void place_text(const naula_place *place, char *text, size_t capacity) {
    if (place->kind == NAULA_HOME_WEB) {
        snprintf(text, capacity, "%s:%s", REPO_FILE_WEB_PROVIDER, place->domain == NULL ? "" : place->domain);
    } else if (place->kind == NAULA_HOME_URL) {
        snprintf(text, capacity, "%s", place->url == NULL ? "" : place->url);
    } else if (place->host != NULL) {
        snprintf(text, capacity, "%s@%s:%" PRIu64, place->provider, place->host, place->number);
    } else {
        snprintf(text, capacity, "%s:%" PRIu64, place->provider == NULL ? "" : place->provider, place->number);
    }
}

static void write_place(text_builder *builder, int level, const naula_place *place) {
    char text[2400];
    if (builder->is_past_form) {
        place_text(place, text, sizeof text);
        append_string(builder, text);
        return;
    }
    container object = open_container(builder, level, '{');
    write_text_member(&object, REPO_FILE_HOME_URL, place->url);
    if (place->kind == NAULA_HOME_PROVIDER) {
        place_text(place, text, sizeof text);
        write_text_member(&object, REPO_FILE_PLACE_NUMBER, text);
    }
    write_text_member(&object, REPO_FILE_HOME_DOMAIN, place->domain);
    close_container(&object);
}

static void write_reference_members(container *into, const naula_reference *reference) {
    write_text_member(into, "id", reference->id);
    write_text_member(into, "url", reference->url);
    if (reference->at_count == 0) {
        return;
    }
    next_key(into, "at");
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < reference->at_count; index++) {
        next_entry(&list);
        write_place(into->builder, into->level + 2, &reference->at[index]);
    }
    close_container(&list);
}

static void write_reference(text_builder *builder, int level, const naula_reference *reference) {
    container object = open_container(builder, level, '{');
    write_reference_members(&object, reference);
    close_container(&object);
}

static void write_settings(container *into, const cJSON *settings) {
    static const char *const order[] = {"visibility", "defaultBranch", "issues", "wiki"};
    if (settings == NULL) {
        return;
    }
    next_key(into, "settings");
    container object = open_container(into->builder, into->level + 1, '{');
    for (size_t index = 0; index < sizeof order / sizeof order[0]; index++) {
        const cJSON *setting = cJSON_GetObjectItemCaseSensitive(settings, order[index]);
        if (setting != NULL) {
            next_key(&object, order[index]);
            write_value(into->builder, into->level + 2, setting);
        }
    }
    close_container(&object);
}

static void write_metadata(container *into, const naula_metadata *metadata) {
    if ((metadata->present & NAULA_METADATA_DESCRIPTION) != 0) {
        write_text_member(into, "description", metadata->description);
    }
    if ((metadata->present & NAULA_METADATA_TOPICS) != 0) {
        write_text_list(into, "topics", metadata->topics, metadata->topic_count);
    }
    if ((metadata->present & NAULA_METADATA_HOMEPAGE) != 0) {
        write_text_member(into, "homepage", metadata->homepage);
    }
    if ((metadata->present & NAULA_METADATA_SETTINGS) != 0) {
        write_settings(into, metadata->settings);
    }
}

static void write_registries(container *into, const char *npm, const char *maven) {
    if (npm == NULL && maven == NULL) {
        return;
    }
    next_key(into, "registries");
    container object = open_container(into->builder, into->level + 1, '{');
    write_text_member(&object, "npm", npm);
    write_text_member(&object, "maven", maven);
    close_container(&object);
}

static void write_nested(container *into, const naula_dependency *dependency) {
    size_t count = 0;
    char *const *nested = naula_dependency_nested(dependency, &count);
    if (count > 0) {
        write_text_list(into, "nested", nested, count);
    }
}

static void write_dependencies(container *into, const naula_repo_file *file) {
    if (file->dependency_count == 0) {
        return;
    }
    next_key(into, "dependencies");
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < file->dependency_count; index++) {
        const naula_dependency *dependency = &file->dependencies[index];
        next_entry(&list);
        container object = open_container(into->builder, into->level + 2, '{');
        write_reference_members(&object, &dependency->reference);
        write_text_member(&object, "commit", dependency->commit);
        write_text_member(&object, "path", dependency->path);
        write_nested(&object, dependency);
        write_text_member(&object, "pinned", naula_dependency_pinned(dependency));
        close_container(&object);
    }
    close_container(&list);
}

static void write_whole_number(container *into, const char *key, uint32_t value) {
    char digits[16];
    snprintf(digits, sizeof digits, "%" PRIu32, value);
    next_key(into, key);
    append_text(into->builder, digits);
}

static void write_owned_standards(container *into, const naula_repo_file *file) {
    size_t count = 0;
    const naula_owned_standard *standards = naula_repo_file_standards(file, &count);
    if (count == 0) {
        return;
    }
    next_key(into, "standards");
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < count; index++) {
        next_entry(&list);
        container object = open_container(into->builder, into->level + 2, '{');
        write_text_member(&object, "name", standards[index].name);
        write_whole_number(&object, "version", standards[index].version);
        write_whole_number(&object, "oldest", standards[index].oldest);
        if (standards[index].required) {
            next_key(&object, "required");
            append_text(into->builder, "true");
        }
        write_text_member(&object, "retired", standards[index].retired);
        close_container(&object);
    }
    close_container(&list);
}

static void write_implemented_standards(container *into, const naula_implementation *entry) {
    next_key(into, "standards");
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < entry->standard_count; index++) {
        const naula_implemented_standard *item = &entry->standards[index];
        next_entry(&list);
        container object = open_container(into->builder, into->level + 2, '{');
        write_text_member(&object, "name", item->name);
        if (item->waived == NULL) {
            write_whole_number(&object, "version", item->version);
        }
        write_text_member(&object, "pinned", item->pinned);
        write_text_member(&object, "waived", item->waived);
        close_container(&object);
    }
    close_container(&list);
}

static void write_implementations(container *into, const naula_repo_file *file) {
    size_t count = 0;
    const naula_implementation *entries = naula_repo_file_implementations(file, &count);
    if (count == 0) {
        return;
    }
    next_key(into, "implements");
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < count; index++) {
        next_entry(&list);
        container object = open_container(into->builder, into->level + 2, '{');
        write_reference_members(&object, &entries[index].reference);
        write_implemented_standards(&object, &entries[index]);
        close_container(&object);
    }
    close_container(&list);
}

static void write_org(text_builder *builder, int level, const naula_org_declaration *org, int is_suborg);

static void write_projects(container *into, const naula_org_declaration *org) {
    if (org->project_count == 0) {
        return;
    }
    next_key(into, "projects");
    container object = open_container(into->builder, into->level + 1, '{');
    for (size_t index = 0; index < org->project_count; index++) {
        write_text_member(&object, org->project_names[index], org->project_descriptions[index]);
    }
    close_container(&object);
}

static void write_suborgs(container *into, const naula_org_declaration *org) {
    if (org->suborg_count == 0) {
        return;
    }
    next_key(into, "suborgs");
    container object = open_container(into->builder, into->level + 1, '{');
    for (size_t index = 0; index < org->suborg_count; index++) {
        next_key(&object, org->suborgs[index].name == NULL ? "" : org->suborgs[index].name);
        write_org(into->builder, into->level + 2, &org->suborgs[index], 1);
    }
    close_container(&object);
}

static void write_hold(container *into, const naula_org_declaration *org) {
    if (org->hold_count == 0) {
        return;
    }
    next_key(into, "hold");
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < org->hold_count; index++) {
        next_entry(&list);
        write_reference(into->builder, into->level + 2, &org->hold[index]);
    }
    close_container(&list);
}

static void write_standards_repos(container *into, const naula_org_declaration *org) {
    size_t count = 0;
    const naula_reference *repos = naula_org_standards(org, &count);
    if (count == 0) {
        return;
    }
    next_key(into, "standards");
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < count; index++) {
        next_entry(&list);
        write_reference(into->builder, into->level + 2, &repos[index]);
    }
    close_container(&list);
}

static void write_roles(container *into, const naula_naming *naming) {
    container object = open_container(into->builder, into->level + 1, '{');
    for (size_t index = 0; index < naming->role_count; index++) {
        write_text_member(&object, naming->role_topics[index], naming->role_words[index]);
    }
    close_container(&object);
}

static void write_naming(container *into, const naula_naming *naming) {
    if (naming == NULL) {
        return;
    }
    next_key(into, "naming");
    container object = open_container(into->builder, into->level + 1, '{');
    for (size_t index = 0; index < REPO_FILE_NAMING_MEMBER_COUNT; index++) {
        const repo_file_naming_member *member = &REPO_FILE_NAMING_MEMBERS[index];
        if ((naming->stated & member->bit) == 0) {
            continue;
        }
        if (member->kind == REPO_FILE_NAMING_FLAG) {
            next_key(&object, member->key);
            append_text(into->builder, repo_file_naming_flag(naming, member) ? "true" : "false");
        } else if (member->kind == REPO_FILE_NAMING_ROLES) {
            next_key(&object, member->key);
            write_roles(&object, naming);
        } else {
            size_t count = 0;
            char *const *items = repo_file_naming_items(naming, member, &count);
            write_text_list(&object, member->key, items, count);
        }
    }
    close_container(&object);
}

/** The ids first, then the accounts: the canonical order, whatever order the file listed them in. */
static void write_incoming(container *into, const naula_org_declaration *org) {
    size_t id_count = 0;
    size_t account_count = 0;
    char *const *ids = naula_org_incoming(org, &id_count);
    const naula_home *accounts = naula_org_incoming_accounts(org, &account_count);
    if (id_count + account_count == 0) {
        return;
    }
    next_key(into, "incoming");
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < id_count; index++) {
        next_entry(&list);
        append_string(into->builder, ids[index]);
    }
    for (size_t index = 0; index < account_count; index++) {
        next_entry(&list);
        write_home(into->builder, into->level + 2, &accounts[index]);
    }
    close_container(&list);
}

/** An entry's `account` is written only where the file stated it, so a defaulted one stays unwritten. */
static void write_accounts(container *into, const naula_org_declaration *org) {
    if (org->account_count == 0) {
        return;
    }
    size_t placement_count = 0;
    const naula_placement *placements = naula_org_placements(org, &placement_count);
    next_key(into, "accounts");
    container list = open_container(into->builder, into->level + 1, '[');
    for (size_t index = 0; index < org->account_count; index++) {
        const naula_home *account = &org->accounts[index];
        int stated = index >= placement_count || placements[index].account_stated;
        next_entry(&list);
        container object = open_container(into->builder, into->level + 2, '{');
        write_text_member(&object, REPO_FILE_HOME_PROVIDER, account->provider);
        write_text_member(&object, REPO_FILE_HOME_HOST, account->host);
        write_text_member(&object, REPO_FILE_HOME_ACCOUNT, stated ? account->account : NULL);
        write_text_member(&object, "in", index < placement_count && placements[index].in_parent ? "parent" : NULL);
        uint32_t rename = index < placement_count ? placements[index].rename : NAULA_PLACEMENT_RENAME_DEFAULT;
        write_text_member(&object, "rename",
                          rename == NAULA_PLACEMENT_RENAME_ACCOUNT    ? "account"
                          : rename == NAULA_PLACEMENT_RENAME_TRANSFER ? "transfer"
                                                                      : NULL);
        close_container(&object);
    }
    close_container(&list);
}

static void write_rules(container *into, const naula_org_declaration *org) {
    const naula_reference *repo = naula_org_rules_repo(org);
    if (repo == NULL) {
        write_text_member(into, "rules", org->rules);
        return;
    }
    next_key(into, "rules");
    container object = open_container(into->builder, into->level + 1, '{');
    next_key(&object, "repo");
    write_reference(into->builder, into->level + 2, repo);
    write_text_member(&object, "path", org->rules);
    close_container(&object);
}

static void write_org(text_builder *builder, int level, const naula_org_declaration *org, int is_suborg) {
    container object = open_container(builder, level, '{');
    if (!is_suborg) {
        write_text_member(&object, "name", org->name);
    }
    if (org->parent != NULL) {
        next_key(&object, "parent");
        write_reference(builder, level + 1, org->parent);
    }
    write_accounts(&object, org);
    write_registries(&object, naula_org_registry_npm(org), naula_org_registry_maven(org));
    write_rules(&object, org);
    write_projects(&object, org);
    write_naming(&object, naula_org_naming(org));
    write_standards_repos(&object, org);
    write_text_member(&object, "adoption", naula_org_adoption_required(org) ? "required" : NULL);
    int visibility = naula_org_visibility(org);
    write_text_member(&object, "visibility",
                      visibility == NAULA_ORG_VISIBILITY_PUBLIC    ? "public"
                      : visibility == NAULA_ORG_VISIBILITY_PRIVATE ? "private"
                                                                   : NULL);
    size_t resource_count = 0;
    char *const *resources = naula_org_resources(org, &resource_count);
    if (resource_count > 0) {
        write_text_list(&object, "resources", resources, resource_count);
    }
    write_incoming(&object, org);
    size_t member_count = 0;
    char *const *members = naula_org_members(org, &member_count);
    if (member_count > 0) {
        write_text_list(&object, "members", members, member_count);
    }
    write_suborgs(&object, org);
    write_hold(&object, org);
    close_container(&object);
}

static void write_membership(text_builder *builder, int level, const naula_reference *member_of) {
    container object = open_container(builder, level, '{');
    next_key(&object, "memberOf");
    write_reference(builder, level + 1, member_of);
    close_container(&object);
}

static void write_file(text_builder *builder, const naula_repo_file *file) {
    container object = open_container(builder, 0, '{');
    write_whole_number(&object, "format", builder->is_past_form ? REPO_FILE_PAST_FORMAT : REPO_FILE_FORMAT);
    write_text_member(&object, "name", file->name);
    write_text_member(&object, "importName", file->import_name);
    write_homes(&object, "homes", file->homes, file->home_count);
    write_text_member(&object, "id", file->id);
    write_metadata(&object, &file->metadata);
    write_registries(&object, file->registry_npm, file->registry_maven);
    write_owned_standards(&object, file);
    write_implementations(&object, file);
    write_dependencies(&object, file);
    if (file->org != NULL) {
        next_key(&object, "org");
        write_org(builder, 1, file->org, 0);
    }
    if (file->member_of != NULL) {
        next_key(&object, "org");
        write_membership(builder, 1, file->member_of);
    }
    if (file->access != NULL) {
        next_key(&object, "access");
        write_value(builder, 1, file->access);
    }
    close_container(&object);
    append(builder, "\n", 1);
}

/** Reading the text back is what keeps the writer from ever emitting a file the parser refuses. */
static naula_status check_written(const text_builder *builder) {
    naula_repo_file reread;
    memset(&reread, 0, sizeof reread);
    reread.size = sizeof reread;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    naula_status status = naula_repo_file_parse_past((const uint8_t *)builder->text, builder->length, &reread, &refusal);
    naula_repo_file_release(&reread);
    if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    return NAULA_MALFORMED;
}

static int implementation_is_writable(const naula_implementation *entry) {
    if (entry->standards == NULL || entry->standard_count == 0) {
        return 0;
    }
    for (size_t index = 0; index < entry->standard_count; index++) {
        if (entry->standards[index].waived != NULL && entry->standards[index].pinned != NULL) {
            return 0;
        }
    }
    return 1;
}

/** A struct the parser could never have answered: an org beside a `memberOf`, or an `implements` entry out of shape. */
static int is_writable(const naula_repo_file *file) {
    if (!repo_file_size_holds_first_shape(file) || (file->org != NULL && file->member_of != NULL)) {
        return 0;
    }
    size_t count = 0;
    const naula_implementation *entries = naula_repo_file_implementations(file, &count);
    for (size_t index = 0; index < count; index++) {
        if (!implementation_is_writable(&entries[index])) {
            return 0;
        }
    }
    return 1;
}

/** A visitor that ends its walk at a reference with a place no address is known of. */
static naula_status find_no_address(void *context, const char *member, naula_reference *reference) {
    (void)context;
    (void)member;
    for (size_t index = 0; index < reference->at_count; index++) {
        if (reference->at[index].url == NULL) {
            return NAULA_NOT_FOUND;
        }
    }
    return NAULA_OK;
}

naula_status naula_repo_file_write(const naula_repo_file *file, char **json, size_t *length) {
    *json = NULL;
    *length = 0;
    if (!is_writable(file)) {
        return NAULA_REFUSED;
    }
    int is_past_form = repo_file_each_reference(file, find_no_address, NULL) == NAULA_NOT_FOUND;
    text_builder builder = {NULL, 0, 0, 0, is_past_form};
    write_file(&builder, file);
    naula_status status = builder.out_of_memory ? NAULA_OUT_OF_MEMORY : check_written(&builder);
    if (status != NAULA_OK) {
        naula_memory_release(builder.text);
        return status;
    }
    *json = builder.text;
    *length = builder.length;
    return NAULA_OK;
}
