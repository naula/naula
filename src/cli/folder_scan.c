#include "folder_scan.h"

#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "download/sha256.h"
#include "naula/memory.h"
#include "parallel.h"
#include "windows_name.h"

#define GIT_IGNORE_FILE ".gitignore"
/** The walk calls itself once a level, so this bounds the stack it takes. */
#define LEVEL_LIMIT 1000

typedef struct folder_walk {
    const char *folder;
    const folder_tracked *tracked;
    ignore_rules *rules;
    int learns;
    folder_scan *scan;
    naula_refusal *refusal;
} folder_walk;

/** A folder the walk is in: its path with a `/` at its end or "" for the top, and the ignore list its files are asked from. */
typedef struct walked_folder {
    const char *path;
    size_t list;
    int is_ignored;
    size_t level;
} walked_folder;

/** What became of reading one file. */
typedef struct reading {
    naula_status status;
    unsigned long error;
} reading;

typedef struct file_round {
    const char *folder;
    folder_scan *scan;
    reading *readings;
} file_round;

static int folded(char character) {
    return (unsigned char)(character >= 'A' && character <= 'Z' ? character - 'A' + 'a' : character);
}

/** Compares up to `length` characters; a text that ended comes first. */
static int compare_paths(const char *left, const char *right, size_t length, int ignores_case) {
    for (size_t index = 0; index < length; index++) {
        int left_character = ignores_case ? folded(left[index]) : (unsigned char)left[index];
        int right_character = ignores_case ? folded(right[index]) : (unsigned char)right[index];
        if (left_character != right_character || left_character == 0) {
            return left_character - right_character;
        }
    }
    return 0;
}

static int compare_exact(const void *left, const void *right) {
    return strcmp(*(const char *const *)left, *(const char *const *)right);
}

static int compare_folded(const void *left, const void *right) {
    return compare_paths(*(const char *const *)left, *(const char *const *)right, (size_t)-1, 1);
}

void folder_tracked_sort(folder_tracked *tracked) {
    if (tracked->count > 1) {
        qsort(tracked->paths, tracked->count, sizeof *tracked->paths,
              tracked->ignores_case ? compare_folded : compare_exact);
    }
}

/** Whether git tracks a path whose first `length` characters are those of `path`. */
static int is_tracked(const folder_tracked *tracked, const char *path, size_t length) {
    size_t from = 0;
    size_t to = tracked->count;
    while (from < to) {
        size_t middle = from + (to - from) / 2;
        int order = compare_paths(tracked->paths[middle], path, length, tracked->ignores_case);
        if (order == 0) {
            return 1;
        }
        if (order < 0) {
            from = middle + 1;
        } else {
            to = middle;
        }
    }
    return 0;
}

static naula_status refuse_unreadable(const char *path, unsigned long error, naula_refusal *refusal) {
    char why[256];
    disk_error_text(error, why, sizeof why);
    naula_refuse_on_one_line(refusal, "ci-file-unreadable", "let naula read it, or let .gitignore name it",
                             "cannot read %.600s, so no change in it could be seen: %s", path[0] == '\0' ? "the repo" : path, why);
    return NAULA_REFUSED;
}

/** Refuses a file the folder listed and nothing answers for. */
static naula_status refuse_missing(const char *path, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-file-unreadable", "run it again once no other program changes the repo",
                             "%.600s was listed and then not found, so no change in it could be seen", path);
    return NAULA_REFUSED;
}

/** Windows opens another file by some names, or none; elsewhere every name stands for itself. */
static int opens_by_its_name(const char *name) {
#if defined(_WIN32)
    return windows_name_is_safe(name, strlen(name));
#else
    (void)name;
    return 1;
#endif
}

static naula_status refuse_deep(const char *path, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-folder-too-deep", "remove it, or let .gitignore name a folder above it",
                             "a folder lies more than %d levels down: %.200s...", LEVEL_LIMIT, path);
    return NAULA_REFUSED;
}

static folder_file *append_file(folder_scan *scan) {
    if (scan->count == scan->capacity) {
        size_t capacity = scan->capacity == 0 ? 256 : scan->capacity * 2;
        folder_file *files = naula_memory_reallocate(scan->files, capacity * sizeof *files);
        if (files == NULL) {
            return NULL;
        }
        scan->files = files;
        scan->capacity = capacity;
    }
    folder_file *file = &scan->files[scan->count++];
    memset(file, 0, sizeof *file);
    return file;
}

static naula_status hash_link(const char *whole, uint8_t *digest, unsigned long *error) {
    char *target = NULL;
    download_sha256 hash;
    naula_status status = disk_link_target(whole, &target, error);
    if (status == NAULA_OK) {
        download_sha256_start(&hash);
        download_sha256_add(&hash, (const uint8_t *)target, strlen(target));
        download_sha256_finish(&hash, digest);
    }
    naula_memory_release(target);
    return status;
}

static naula_status add_file(folder_scan *scan, const char *path, disk_kind kind) {
    folder_file *file = append_file(scan);
    if (file == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    file->kind = kind;
    file->path = naula_memory_duplicate_text(path);
    return file->path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status walk_folder(const folder_walk *walk, const walked_folder *folder);

static naula_status walk_below(const folder_walk *walk, const walked_folder *outer, const char *path, int is_ignored) {
    char *inner = cli_format("%s/", path);
    if (inner == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const walked_folder folder = {inner, outer->list, is_ignored, outer->level + 1};
    naula_status status = NAULA_OK;
    if (!is_ignored || is_tracked(walk->tracked, inner, strlen(inner))) {
        status = folder.level > LEVEL_LIMIT ? refuse_deep(path, walk->refusal) : walk_folder(walk, &folder);
    }
    naula_memory_release(inner);
    return status;
}

/** Whether git tracks `path` as a file, or a file below it where it is a folder. */
static naula_status find_tracked(const folder_tracked *tracked, const char *path, int *found) {
    char *inner = cli_format("%s/", path);
    if (inner == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *found = is_tracked(tracked, path, strlen(path) + 1) || is_tracked(tracked, inner, strlen(inner));
    naula_memory_release(inner);
    return NAULA_OK;
}

/** An ignored one is passed over; since it cannot be asked for its kind, the rules must ignore a file and a folder there. */
static naula_status judge_strange_name(const folder_walk *walk, const walked_folder *folder, const char *path) {
    int is_ignored = folder->is_ignored || (ignore_rules_ignore(walk->rules, folder->list, path, 0) &&
                                            ignore_rules_ignore(walk->rules, folder->list, path, 1));
    int counts = 1;
    naula_status status = is_ignored ? find_tracked(walk->tracked, path, &counts) : NAULA_OK;
    if (status != NAULA_OK || !counts) {
        return status;
    }
    naula_refuse_on_one_line(walk->refusal, "ci-name-unsafe",
                             "let git ignore it, or rename or remove it by a path that starts with \\\\?\\",
                             "Windows opens no file by the name of %.600s, so no change in it could be seen", path);
    return NAULA_REFUSED;
}

static naula_status walk_entry(const folder_walk *walk, const walked_folder *folder, const char *name, const char *path,
                               const char *whole) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    int is_git = compare_paths(name, ".git", (size_t)-1, walk->rules->ignores_case) == 0;
    if (is_git && folder->path[0] == '\0') {
        return NAULA_OK;
    }
    if (!opens_by_its_name(name)) {
        return judge_strange_name(walk, folder, path);
    }
    naula_status status = disk_kind_of(whole, &kind, &error);
    if (status != NAULA_OK) {
        return status == NAULA_REFUSED ? refuse_unreadable(path, error, walk->refusal) : status;
    }
    if (kind == DISK_MISSING) {
        return refuse_missing(path, walk->refusal);
    }
    int is_ignored =
        folder->is_ignored || ignore_rules_ignore(walk->rules, folder->list, path, kind == DISK_FOLDER);
    if (kind == DISK_FOLDER && !is_git) {
        return walk_below(walk, folder, path, is_ignored);
    }
    int counts = !is_ignored || is_tracked(walk->tracked, path, strlen(path) + 1);
    return counts ? add_file(walk->scan, path, kind) : NAULA_OK;
}

/** The ignore list for what lies in `folder`; one that git would not read, a link among them, says nothing. */
static naula_status find_list(const folder_walk *walk, const walked_folder *folder, size_t *list) {
    uint8_t *text = NULL;
    size_t length = 0;
    unsigned long error = 0;
    *list = folder->list;
    if (folder->is_ignored) {
        return NAULA_OK;
    }
    if (!walk->learns) {
        *list = ignore_rules_list_of(walk->rules, folder->path, folder->list);
        return NAULA_OK;
    }
    char *path = cli_format("%s/%s" GIT_IGNORE_FILE, walk->folder, folder->path);
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_file_read(path, &text, &length, &error);
    naula_memory_release(path);
    if (status == NAULA_OK) {
        status = ignore_rules_add(walk->rules, folder->path, (const char *)text, length, folder->list, list);
    } else if (status != NAULA_OUT_OF_MEMORY) {
        status = NAULA_OK;
    }
    naula_memory_release(text);
    return status;
}

static naula_status walk_names(const folder_walk *walk, const walked_folder *folder, char **names, size_t count) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        char *path = cli_format("%s%s", folder->path, names[index]);
        char *whole = path == NULL ? NULL : cli_join(walk->folder, path);
        status = whole == NULL ? NAULA_OUT_OF_MEMORY : walk_entry(walk, folder, names[index], path, whole);
        naula_memory_release(whole);
        naula_memory_release(path);
    }
    return status;
}

/** The folder on the disk, without a `/` at its end. */
static char *folder_of(const folder_walk *walk, const walked_folder *folder) {
    char *whole = cli_format("%s/%s", walk->folder, folder->path);
    if (whole != NULL) {
        whole[strlen(whole) - 1] = '\0';
    }
    return whole;
}

static naula_status walk_folder(const folder_walk *walk, const walked_folder *folder) {
    walked_folder inner = *folder;
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    char *whole = folder_of(walk, folder);
    naula_status status = whole == NULL ? NAULA_OUT_OF_MEMORY : disk_names(whole, &names, &count, &error);
    naula_memory_release(whole);
    if (status == NAULA_REFUSED) {
        return refuse_unreadable(folder->path, error, walk->refusal);
    }
    if (status == NAULA_OK) {
        status = find_list(walk, folder, &inner.list);
    }
    if (status == NAULA_OK) {
        status = walk_names(walk, &inner, names, count);
    }
    disk_names_release(names, count);
    return status;
}

static int compare_files(const void *left, const void *right) {
    return strcmp(((const folder_file *)left)->path, ((const folder_file *)right)->path);
}

static void read_file(void *context, size_t index) {
    file_round *round = context;
    folder_file *file = &round->scan->files[index];
    reading *became = &round->readings[index];
    char *whole = cli_join(round->folder, file->path);
    if (whole == NULL) {
        became->status = NAULA_OUT_OF_MEMORY;
    } else if (file->kind == DISK_FILE) {
        became->status = disk_file_hash(whole, file->digest, &file->is_executable, &became->error);
    } else if (file->kind == DISK_LINK) {
        became->status = hash_link(whole, file->digest, &became->error);
    }
    naula_memory_release(whole);
}

static naula_status judge_reading(const char *path, const reading *became, naula_refusal *refusal) {
    switch (became->status) {
        case NAULA_REFUSED:
            return refuse_unreadable(path, became->error, refusal);
        case NAULA_NOT_FOUND:
            return refuse_missing(path, refusal);
        default:
            return became->status;
    }
}

static naula_status read_files(const char *folder, folder_scan *scan, size_t workers, naula_refusal *refusal) {
    file_round round = {folder, scan, naula_memory_allocate((scan->count + 1) * sizeof *round.readings)};
    naula_status status = NAULA_OK;
    if (round.readings == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(round.readings, 0, (scan->count + 1) * sizeof *round.readings);
    cli_for_each(scan->count, workers, read_file, &round);
    for (size_t index = 0; status == NAULA_OK && index < scan->count; index++) {
        status = judge_reading(scan->files[index].path, &round.readings[index], refusal);
    }
    naula_memory_release(round.readings);
    return status;
}

naula_status folder_scan_take(const char *folder, const folder_tracked *tracked, ignore_rules *rules, int learns,
                              size_t workers, folder_scan *scan, naula_refusal *refusal) {
    const folder_walk walk = {folder, tracked, rules, learns, scan, refusal};
    const walked_folder top = {"", ignore_rules_list_of(rules, "", IGNORE_NO_LIST), 0, 0};
    memset(scan, 0, sizeof *scan);
    naula_status status = walk_folder(&walk, &top);
    if (status == NAULA_OK && scan->count > 1) {
        qsort(scan->files, scan->count, sizeof *scan->files, compare_files);
    }
    if (status == NAULA_OK) {
        status = read_files(folder, scan, workers, refusal);
    }
    return status;
}

const folder_file *folder_scan_file(const folder_scan *scan, const char *path) {
    size_t from = 0;
    size_t to = scan->count;
    while (from < to) {
        size_t middle = from + (to - from) / 2;
        int order = strcmp(scan->files[middle].path, path);
        if (order == 0) {
            return &scan->files[middle];
        }
        if (order < 0) {
            from = middle + 1;
        } else {
            to = middle;
        }
    }
    return NULL;
}

int folder_file_is_same(const folder_file *left, const folder_file *right) {
    return left->kind == right->kind && left->is_executable == right->is_executable &&
           memcmp(left->digest, right->digest, sizeof left->digest) == 0;
}

void folder_scan_release(folder_scan *scan) {
    for (size_t index = 0; index < scan->count; index++) {
        naula_memory_release(scan->files[index].path);
    }
    naula_memory_release(scan->files);
    memset(scan, 0, sizeof *scan);
}
