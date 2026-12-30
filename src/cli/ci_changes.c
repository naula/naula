#include "ci_changes.h"

#include <string.h>

#include "chain_clone.h"
#include "cli.h"
#include "naula/git.h"
#include "naula/memory.h"

#define LOCK_DIGITS 16
#define LINK_LIMIT 8

/**
 * What git answers to `arguments`, the line end after it taken off, and "" where it has no answer.
 *
 * @implNote An earlier job in this checkout may have named a program there, so none is asked.
 */
static naula_status ask_git(const char *repository, const char *const *arguments, naula_run_result *result,
                            naula_refusal *refusal) {
    const char *command[16] = {"-c", "core.fsmonitor=false", "-c", "core.hooksPath=/dev/null"};
    size_t count = 4;
    for (size_t index = 0; arguments[index] != NULL && count < 15; index++) {
        command[count++] = arguments[index];
    }
    command[count] = NULL;
    naula_status status = naula_git_run(repository, command, NULL, 0, result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result->exit_code == 1) {
        result->output_length = 0;
        result->output[0] = '\0';
    } else if (result->exit_code != 0) {
        cli_git_refusal(arguments, result, refusal);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    size_t length = result->output_length;
    length -= length > 0 && result->output[length - 1] == '\n';
    length -= length > 0 && result->output[length - 1] == '\r';
    result->output[length] = '\0';
    result->output_length = length;
    return NAULA_OK;
}

static naula_status refuse_below_the_top(const char *repository, naula_refusal *refusal) {
    const char *arguments[] = {"rev-parse", "--show-prefix", NULL};
    naula_run_result result;
    naula_status status = ask_git(repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.output[0] != '\0') {
        naula_refuse_on_one_line(refusal, "ci-not-at-the-top", "move ci.json to the top of the repo, which its paths start at",
                                 "%s lies below the top of its checkout", repository);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

static naula_status refuse_lock(const char *cache, unsigned long error, naula_refusal *refusal) {
    char why[256];
    disk_error_text(error, why, sizeof why);
    naula_refuse_on_one_line(refusal, "cache-unwritable", "check the cache folder is writable", "cannot lock %s: %s", cache, why);
    return NAULA_REFUSED;
}

static naula_status lock_in(const char *cache, const char *key, ci_changes *changes, naula_refusal *refusal) {
    char hex[LOCK_DIGITS + 1];
    int is_busy = 0;
    unsigned long error = 0;
    chain_clone_hash(key, LOCK_DIGITS, hex);
    char *name = cli_format("ci-%s.lock", hex);
    naula_status status = name == NULL ? NAULA_OUT_OF_MEMORY : cli_make_folders(cache, refusal);
    if (status == NAULA_OK) {
        status = disk_lock_try(cache, name, &is_busy, &changes->lock, &error);
        if (status == NAULA_REFUSED && is_busy) {
            naula_refuse_on_one_line(refusal, "ci-busy", "wait until that run has ended",
                                     "another naula ci run compares the files of %s", changes->repository);
        } else if (status == NAULA_REFUSED) {
            status = refuse_lock(cache, error, refusal);
        }
    }
    naula_memory_release(name);
    return status;
}

/** One run a checkout: two at once would each be told what the other changed. */
static naula_status take_lock(ci_changes *changes, naula_refusal *refusal) {
    char *key = NULL;
    char *cache = cli_cache_directory();
    naula_status status = cli_root_key(changes->repository, &key, refusal);
    if (status == NAULA_OK && cache == NULL) {
        naula_refuse_on_one_line(refusal, "no-cache-folder", "set NAULA_CACHE to a folder naula may keep its cache in",
                                 "no cache folder could be found for this user");
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = lock_in(cache, key, changes, refusal);
    }
    naula_memory_release(cache);
    naula_memory_release(key);
    return status;
}

static int is_whole_path(const char *path) {
    return path[0] == '/' || path[0] == '\\' || (path[0] != '\0' && path[1] == ':');
}

static char *path_from(const char *folder, const char *path) {
    return is_whole_path(path) ? naula_memory_duplicate_text(path) : cli_join(folder, path);
}

/** Puts in place of `*path`, while it names a link, where that points: a person may keep the file elsewhere. */
static naula_status follow_links(char **path) {
    unsigned long error = 0;
    for (int links = 0; links < LINK_LIMIT; links++) {
        disk_kind kind = DISK_MISSING;
        char *target = NULL;
        if (disk_kind_of(*path, &kind, &error) != NAULA_OK || kind != DISK_LINK) {
            return NAULA_OK;
        }
        naula_status status = disk_link_target(*path, &target, &error);
        char *folder = status == NAULA_OK ? cli_format("%s/..", *path) : NULL;
        char *parent = folder == NULL ? NULL : cli_absolute_path(folder);
        char *next = parent == NULL ? NULL : path_from(parent, target);
        naula_memory_release(folder);
        naula_memory_release(parent);
        naula_memory_release(target);
        if (next == NULL) {
            return status == NAULA_REFUSED ? NAULA_OK : NAULA_OUT_OF_MEMORY;
        }
        naula_memory_release(*path);
        *path = next;
    }
    return NAULA_OK;
}

/** Adds the rules of the file git names in answer to `arguments`; what is no file says nothing. */
static naula_status add_rules(ci_changes *changes, const char *const *arguments, naula_refusal *refusal) {
    naula_run_result named;
    uint8_t *text = NULL;
    size_t length = 0;
    unsigned long error = 0;
    size_t outer = ignore_rules_list_of(&changes->rules, "", IGNORE_NO_LIST);
    naula_status status = ask_git(changes->repository, arguments, &named, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *path = path_from(changes->repository, named.output);
    naula_run_result_release(&named);
    status = path == NULL ? NAULA_OUT_OF_MEMORY : follow_links(&path);
    if (status == NAULA_OK) {
        status = disk_file_read(path, &text, &length, &error);
    }
    naula_memory_release(path);
    if (status == NAULA_OK) {
        status = ignore_rules_add(&changes->rules, "", (const char *)text, length, outer, &outer);
    }
    naula_memory_release(text);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/** Where git looks for the person's rules when no setting names a file; "" where they have no folder of their own. */
static char *usual_rules(void) {
    static const char *const FOLDERS[][2] = {{"XDG_CONFIG_HOME", "git/ignore"},
                                             {"HOME", ".config/git/ignore"},
                                             {"USERPROFILE", ".config/git/ignore"}};
    for (size_t index = 0; index < sizeof FOLDERS / sizeof FOLDERS[0]; index++) {
        char *folder = cli_environment(FOLDERS[index][0]);
        if (folder != NULL) {
            char *path = cli_join(folder, FOLDERS[index][1]);
            naula_memory_release(folder);
            return path;
        }
    }
    return naula_memory_duplicate_text("");
}

/** The person's own rules and those of this checkout; git asks the second first, so they are added last. */
static naula_status read_rules(ci_changes *changes, naula_refusal *refusal) {
    char *usual = usual_rules();
    if (usual == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *of_the_person[] = {"config", "--type=path", "--default", usual, "--get", "core.excludesFile", NULL};
    const char *of_the_checkout[] = {"rev-parse", "--git-path", "info/exclude", NULL};
    naula_status status = add_rules(changes, of_the_person, refusal);
    if (status == NAULA_OK) {
        status = add_rules(changes, of_the_checkout, refusal);
    }
    naula_memory_release(usual);
    return status;
}

static naula_status read_case(ci_changes *changes, naula_refusal *refusal) {
    const char *arguments[] = {"config", "--type=bool", "--get", "core.ignoreCase", NULL};
    naula_run_result result;
    naula_status status = ask_git(changes->repository, arguments, &result, refusal);
    if (status == NAULA_OK) {
        changes->rules.ignores_case = strcmp(result.output, "true") == 0;
        changes->tracked.ignores_case = changes->rules.ignores_case;
        naula_run_result_release(&result);
    }
    return status;
}

static naula_status read_tracked(ci_changes *changes, naula_refusal *refusal) {
    const char *arguments[] = {"ls-files", "-z", "--cached", NULL};
    naula_run_result result;
    naula_status status = naula_git_run(changes->repository, arguments, NULL, 0, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        naula_run_result_release(&result);
        return NAULA_REFUSED;
    }
    changes->listed = result.output;
    size_t length = result.output_length;
    result.output = NULL;
    naula_run_result_release(&result);
    size_t count = 0;
    for (size_t index = 0; index < length; index++) {
        count += changes->listed[index] == '\0';
    }
    changes->tracked.paths = naula_memory_allocate((count + 1) * sizeof *changes->tracked.paths);
    if (changes->tracked.paths == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *path = changes->listed;
    for (; changes->tracked.count < count; path += strlen(path) + 1) {
        changes->tracked.paths[changes->tracked.count++] = path;
    }
    folder_tracked_sort(&changes->tracked);
    return NAULA_OK;
}

naula_status ci_changes_start(const char *repository, ci_changes *changes, naula_refusal *refusal) {
    memset(changes, 0, sizeof *changes);
    changes->repository = repository;
    naula_status status = refuse_below_the_top(repository, refusal);
    if (status == NAULA_OK) {
        status = take_lock(changes, refusal);
    }
    if (status == NAULA_OK) {
        status = read_case(changes, refusal);
    }
    if (status == NAULA_OK) {
        status = read_rules(changes, refusal);
    }
    if (status == NAULA_OK) {
        status = read_tracked(changes, refusal);
    }
    return status == NAULA_OK
               ? folder_scan_take(repository, &changes->tracked, &changes->rules, 1, &changes->before, refusal)
               : status;
}

/** Which of the two next files comes first in the order of paths: below 0 the one before the job, 0 both, above 0 the other. */
static int compare_next(const folder_scan *before, size_t old, const folder_scan *after, size_t new) {
    if (old == before->count || new == after->count) {
        return old == before->count ? 1 : -1;
    }
    return strcmp(before->files[old].path, after->files[new].path);
}

/** Writes the paths that differ behind each other, or where `paths` is NULL only counts what they need. */
static size_t write_differences(const folder_scan *before, const folder_scan *after, char *paths) {
    size_t length = 0;
    for (size_t old = 0, new = 0; old < before->count || new < after->count;) {
        int order = compare_next(before, old, after, new);
        const char *path = order > 0 ? after->files[new].path : before->files[old].path;
        if (order != 0 || !folder_file_is_same(&before->files[old], &after->files[new])) {
            size_t needed = strlen(path) + 1;
            if (paths != NULL) {
                memcpy(paths + length, path, needed);
            }
            length += needed;
        }
        old += order <= 0;
        new += order >= 0;
    }
    return length;
}

naula_status ci_changes_paths(ci_changes *changes, char **paths, size_t *length, naula_refusal *refusal) {
    *paths = NULL;
    *length = 0;
    naula_status status =
        folder_scan_take(changes->repository, &changes->tracked, &changes->rules, 0, &changes->after, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t needed = write_differences(&changes->before, &changes->after, NULL);
    *paths = naula_memory_allocate(needed + 1);
    if (*paths == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *length = write_differences(&changes->before, &changes->after, *paths);
    return NAULA_OK;
}

int ci_changes_ignored(const ci_changes *changes, const char *path) {
    return folder_scan_file(&changes->after, path) == NULL;
}

void ci_changes_end(ci_changes *changes) {
    disk_lock_release(changes->lock);
    folder_scan_release(&changes->before);
    folder_scan_release(&changes->after);
    ignore_rules_release(&changes->rules);
    naula_memory_release(changes->tracked.paths);
    naula_memory_release(changes->listed);
    memset(changes, 0, sizeof *changes);
}
