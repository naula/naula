#include "repo_file_naming.h"

#include <string.h>

#include "naula/memory.h"
#include "repo_file_rules.h"

static const char *const NAMING_FIX = "state naming as format 2 does: lowercaseWords and unique as true or false, roles "
                                      "as { topic: word }, every other member a list";
static const char *const WORDS_FIX = "list lowercase words of letters and digits, each once";
static const char *const PREFIXES_FIX = "list lowercase name beginnings of letters, digits, dots, hyphens and "
                                        "underscores, each once";
static const char *const PARTS_FIX = "list project or sub-org names, each once";
static const char *const ROLES_FIX = "map each topic to the word a name carrying it must end in";

#define FLAG(key, bit, field) {key, bit, REPO_FILE_NAMING_FLAG, offsetof(naula_naming, field), 0, NULL}
#define WORDS(key, bit, field, count, matcher)                                                                        \
    {key, bit, REPO_FILE_NAMING_WORDS, offsetof(naula_naming, field), offsetof(naula_naming, count), matcher}

const repo_file_naming_member REPO_FILE_NAMING_MEMBERS[] = {
    FLAG("lowercaseWords", NAULA_NAMING_LOWERCASE_WORDS, lowercase_words),
    {"roles", NAULA_NAMING_ROLES, REPO_FILE_NAMING_ROLES, offsetof(naula_naming, role_topics),
     offsetof(naula_naming, role_count), repo_file_is_name_word},
    WORDS("abbreviations", NAULA_NAMING_ABBREVIATIONS, abbreviations, abbreviation_count, repo_file_is_name_word),
    WORDS("abbreviationEndings", NAULA_NAMING_ABBREVIATION_ENDINGS, abbreviation_endings, abbreviation_ending_count,
          repo_file_is_name_word),
    WORDS("retired", NAULA_NAMING_RETIRED, retired, retired_count, repo_file_is_name_word),
    WORDS("retiredPrefixes", NAULA_NAMING_RETIRED_PREFIXES, retired_prefixes, retired_prefix_count,
          repo_file_is_name_prefix),
    WORDS("sharedNames", NAULA_NAMING_SHARED_NAMES, shared_names, shared_name_count, repo_file_is_name_word),
    FLAG("unique", NAULA_NAMING_UNIQUE, unique),
    WORDS("shared", NAULA_NAMING_SHARED, shared, shared_count, repo_file_is_import_name),
    WORDS("applications", NAULA_NAMING_APPLICATIONS, applications, application_count, repo_file_is_import_name),
};

const size_t REPO_FILE_NAMING_MEMBER_COUNT = sizeof REPO_FILE_NAMING_MEMBERS / sizeof REPO_FILE_NAMING_MEMBERS[0];

static int *flag_at(naula_naming *naming, const repo_file_naming_member *member) {
    return (int *)(void *)((unsigned char *)naming + member->value_offset);
}

static char ***items_at(naula_naming *naming, const repo_file_naming_member *member) {
    return (char ***)(void *)((unsigned char *)naming + member->value_offset);
}

static size_t *count_at(naula_naming *naming, const repo_file_naming_member *member) {
    return (size_t *)(void *)((unsigned char *)naming + member->count_offset);
}

int repo_file_naming_flag(const naula_naming *naming, const repo_file_naming_member *member) {
    return *flag_at((naula_naming *)naming, member);
}

char *const *repo_file_naming_items(const naula_naming *naming, const repo_file_naming_member *member, size_t *count) {
    *count = *count_at((naula_naming *)naming, member);
    return *items_at((naula_naming *)naming, member);
}

const naula_naming *naula_org_naming(const naula_org_declaration *org) {
    if (org == NULL || org->size < offsetof(naula_org_declaration, naming) + sizeof org->naming ||
        org->naming == NULL ||
        org->naming->size < offsetof(naula_naming, application_count) + sizeof org->naming->application_count) {
        return NULL;
    }
    return org->naming;
}

static int is_word_character(char character) {
    return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9');
}

int repo_file_is_name_word(const char *text) {
    size_t length = strlen(text);
    if (length == 0 || length > REPO_FILE_NAME_LENGTH_LIMIT) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!is_word_character(text[index])) {
            return 0;
        }
    }
    return 1;
}

static int is_prefix_character(char character) {
    return is_word_character(character) || character == '.' || character == '_' || character == '-';
}

int repo_file_is_name_prefix(const char *text) {
    size_t length = strlen(text);
    if (length == 0 || length > REPO_FILE_NAME_LENGTH_LIMIT || !is_word_character(text[0])) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!is_prefix_character(text[index])) {
            return 0;
        }
    }
    return 1;
}

static const char *fix_for(const repo_file_naming_member *member) {
    if (member->is_valid == repo_file_is_name_prefix) {
        return PREFIXES_FIX;
    }
    return member->is_valid == repo_file_is_import_name ? PARTS_FIX : WORDS_FIX;
}

static int is_listed_before(const cJSON *list, const cJSON *item) {
    for (const cJSON *earlier = list->child; earlier != item; earlier = earlier->next) {
        if (strcmp(earlier->valuestring, item->valuestring) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status read_words(const cJSON *list, const member_path *path, const repo_file_naming_member *member,
                               naula_naming *naming, naula_refusal *refusal) {
    const char *fix = fix_for(member);
    if (!cJSON_IsArray(list)) {
        return repo_file_refuse(refusal, path, fix, "is not a list");
    }
    size_t count = (size_t)cJSON_GetArraySize(list);
    char **items = repo_file_allocate_array(count, sizeof *items);
    if (count > 0 && items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *items_at(naming, member) = items;
    *count_at(naming, member) = count;
    size_t index = 0;
    for (const cJSON *item = list->child; item != NULL; item = item->next, index++) {
        member_path item_path = member_path_index(path, index);
        if (!cJSON_IsString(item) || item->valuestring == NULL || !member->is_valid(item->valuestring)) {
            return repo_file_refuse(refusal, &item_path, fix, "is out of shape");
        }
        if (is_listed_before(list, item)) {
            return repo_file_refuse(refusal, &item_path, fix, "repeats an entry listed before it");
        }
        items[index] = naula_memory_duplicate_text(item->valuestring);
        if (items[index] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

static naula_status read_roles(const cJSON *roles, const member_path *path, naula_naming *naming,
                               naula_refusal *refusal) {
    naula_status status = repo_file_check_members(roles, path, NULL, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t count = (size_t)cJSON_GetArraySize(roles);
    naming->role_topics = repo_file_allocate_array(count, sizeof *naming->role_topics);
    naming->role_words = repo_file_allocate_array(count, sizeof *naming->role_words);
    if (count > 0 && (naming->role_topics == NULL || naming->role_words == NULL)) {
        return NAULA_OUT_OF_MEMORY;
    }
    naming->role_count = count;
    size_t index = 0;
    for (const cJSON *role = roles->child; role != NULL; role = role->next, index++) {
        member_path role_path = member_path_child(path, role->string);
        if (!repo_file_is_topic(role->string) || !cJSON_IsString(role) || role->valuestring == NULL ||
            !repo_file_is_name_word(role->valuestring)) {
            return repo_file_refuse(refusal, &role_path, ROLES_FIX, "is out of shape");
        }
        naming->role_topics[index] = naula_memory_duplicate_text(role->string);
        naming->role_words[index] = naula_memory_duplicate_text(role->valuestring);
        if (naming->role_topics[index] == NULL || naming->role_words[index] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

static naula_status read_member(const cJSON *value, const member_path *path, const repo_file_naming_member *member,
                                naula_naming *naming, naula_refusal *refusal) {
    naming->stated |= member->bit;
    if (member->kind == REPO_FILE_NAMING_FLAG) {
        if (!cJSON_IsBool(value)) {
            return repo_file_refuse(refusal, path, NAMING_FIX, "is not true or false");
        }
        *flag_at(naming, member) = cJSON_IsTrue(value);
        return NAULA_OK;
    }
    if (member->kind == REPO_FILE_NAMING_ROLES) {
        return read_roles(value, path, naming, refusal);
    }
    return read_words(value, path, member, naming, refusal);
}

naula_status repo_file_read_naming(const cJSON *json, const member_path *path, naula_org_declaration *org,
                                   naula_refusal *refusal) {
    naula_status status = repo_file_check_schema_members(json, path, REPO_FILE_NAMING, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    org->naming = repo_file_allocate_array(1, sizeof *org->naming);
    if (org->naming == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    org->naming->size = sizeof *org->naming;
    for (size_t index = 0; index < REPO_FILE_NAMING_MEMBER_COUNT && status == NAULA_OK; index++) {
        const repo_file_naming_member *member = &REPO_FILE_NAMING_MEMBERS[index];
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(json, member->key);
        if (value != NULL) {
            member_path child = member_path_child(path, member->key);
            status = read_member(value, &child, member, org->naming, refusal);
        }
    }
    return status;
}

static void release_texts(char **texts, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(texts[index]);
    }
    naula_memory_release(texts);
}

void repo_file_release_naming(naula_naming *naming) {
    if (naming == NULL) {
        return;
    }
    for (size_t index = 0; index < REPO_FILE_NAMING_MEMBER_COUNT; index++) {
        const repo_file_naming_member *member = &REPO_FILE_NAMING_MEMBERS[index];
        if (member->kind != REPO_FILE_NAMING_FLAG) {
            release_texts(*items_at(naming, member), *count_at(naming, member));
        }
    }
    release_texts(naming->role_words, naming->role_count);
    naula_memory_release(naming);
}
