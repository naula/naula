#include "ci_output.h"

#include <stddef.h>
#include <string.h>

#include "naula/provider.h"
#include "repo_file_internal.h"
#include "repo_file_rules.h"

/** GitLab's file stands here as long as no provider of its own names it. */
static const char *const PROTECTED[] = {".naula", "ci.json", "ci.resolved.json", "repo.json", ".git", ".gitlab-ci.yml", NULL};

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

/** Whether `entry` could name one of `names` at the top of the repo, or anything below one. */
static int reaches_one_of(const char *entry, const char *const *names) {
    for (size_t index = 0; names[index] != NULL; index++) {
        if (matches(entry, strcspn(entry, "/"), names[index], 1)) {
            return 1;
        }
    }
    return 0;
}

int ci_output_reaches_protected(const char *entry) {
    int reaches = reaches_one_of(entry, PROTECTED);
    for (size_t index = 0; !reaches && naula_provider_built_in(index) != NULL; index++) {
        reaches = reaches_one_of(entry, naula_provider_ci_protected(naula_provider_built_in(index)));
    }
    return reaches;
}

int ci_output_is_plain_path(const char *path) {
    return strchr(path, '*') == NULL && ci_output_is_valid(path);
}

int ci_output_names(const char *entry, const char *path) {
    return ci_output_is_plain_path(path) && matches(entry, strlen(entry), path, 0);
}
