#include "ci_output.h"

#include <stddef.h>
#include <string.h>

#include "repo_file_internal.h"
#include "repo_file_rules.h"

static const char *const PROTECTED_FILES[] = {"ci.json", "ci.resolved.json", "repo.json", ".gitlab-ci.yml", NULL};
static const char *const PROTECTED_FOLDERS[] = {".github", ".forgejo", ".gitea", ".git", NULL};

static char lowercase(char character) {
    return character >= 'A' && character <= 'Z' ? (char)(character - 'A' + 'a') : character;
}

static int is_same(char left, char right, int ignores_case) {
    return left == right || (ignores_case && lowercase(left) == lowercase(right));
}

/**
 * Whether the first `length` characters of `entry` name all of `text`.
 *
 * @implNote Only the last star is tried again: a star never passes a `/`, so an earlier one can win nothing back.
 */
static int matches(const char *entry, size_t length, const char *text, int ignores_case) {
    const char *end = entry + length;
    const char *star = NULL;
    const char *taken = NULL;
    while (*text != '\0') {
        if (entry < end && *entry == '*') {
            star = ++entry;
            taken = text;
        } else if (entry < end && is_same(*entry, *text, ignores_case)) {
            entry++;
            text++;
        } else if (star != NULL && *taken != '/') {
            entry = star;
            text = ++taken;
        } else {
            return 0;
        }
    }
    while (entry < end && *entry == '*') {
        entry++;
    }
    return entry == end;
}

int ci_output_is_valid(const char *entry) {
    char path[REPO_FILE_PATH_LENGTH_LIMIT + 1];
    size_t length = strlen(entry);
    if (length >= sizeof path || strstr(entry, "**") != NULL) {
        return 0;
    }
    for (size_t index = 0; index <= length; index++) {
        path[index] = entry[index] == '*' ? 'x' : entry[index];
    }
    return repo_file_is_relative_path(path);
}

int ci_output_has_star(const char *entry) {
    return strchr(entry, '*') != NULL;
}

int ci_output_reaches_protected(const char *entry) {
    for (size_t index = 0; PROTECTED_FILES[index] != NULL; index++) {
        if (matches(entry, strlen(entry), PROTECTED_FILES[index], 1)) {
            return 1;
        }
    }
    for (size_t index = 0; PROTECTED_FOLDERS[index] != NULL; index++) {
        if (matches(entry, strcspn(entry, "/"), PROTECTED_FOLDERS[index], 1)) {
            return 1;
        }
    }
    return 0;
}

int ci_output_names(const char *entry, const char *path) {
    return matches(entry, strlen(entry), path, 0);
}
