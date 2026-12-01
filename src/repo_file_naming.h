#ifndef NAULA_REPO_FILE_NAMING_H
#define NAULA_REPO_FILE_NAMING_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "naula/repo_file.h"
#include "repo_file_internal.h"

typedef enum repo_file_naming_kind {
    REPO_FILE_NAMING_FLAG = 1,
    REPO_FILE_NAMING_WORDS = 2,
    REPO_FILE_NAMING_ROLES = 3
} repo_file_naming_kind;

/**
 * One member of `naming`, in the order the writer writes them. A flag lives in the `int` at `value_offset`; a list in
 * the `char **` there with its count at `count_offset`; the roles' words are `role_words`, beside their topics.
 */
typedef struct repo_file_naming_member {
    const char *key;
    uint32_t bit;
    repo_file_naming_kind kind;
    size_t value_offset;
    size_t count_offset;
    int (*is_valid)(const char *text);
} repo_file_naming_member;

extern const repo_file_naming_member REPO_FILE_NAMING_MEMBERS[];
extern const size_t REPO_FILE_NAMING_MEMBER_COUNT;

int repo_file_naming_flag(const naula_naming *naming, const repo_file_naming_member *member);
char *const *repo_file_naming_items(const naula_naming *naming, const repo_file_naming_member *member, size_t *count);

naula_status repo_file_read_naming(const cJSON *json, const member_path *path, naula_org_declaration *org,
                                   naula_refusal *refusal);
void repo_file_release_naming(naula_naming *naming);

#endif
