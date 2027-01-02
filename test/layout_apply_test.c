#ifdef _WIN32
#include <windows.h>
#include <winternl.h>
#else
#define _POSIX_C_SOURCE 200809L
#ifdef __linux__
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "check.h"
#include "disk.h"
#ifdef __linux__
#include "disk_posix_internal.h"
#endif
#include "layout_apply_internal.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "naula/layout_apply.h"
#include "naula/memory.h"

#define PATH_SIZE 1024
#define HEX "aaaaaaaaaaaa"

static char base[PATH_SIZE];
static char root[PATH_SIZE];
static char banks[PATH_SIZE];

/** Joins its NULL-terminated parts into `out`, and stops the test rather than cut a path short. */
static void compose(char *out, ...) {
    va_list parts;
    va_start(parts, out);
    size_t length = 0;
    for (const char *part = va_arg(parts, const char *); part != NULL; part = va_arg(parts, const char *)) {
        size_t part_length = strlen(part);
        if (length + part_length >= PATH_SIZE) {
            fprintf(stderr, "a test path passes %d bytes\n", PATH_SIZE);
            abort();
        }
        memmove(out + length, part, part_length);
        length += part_length;
    }
    out[length] = '\0';
    va_end(parts);
}

static const char *at(const char *relative) {
    static char paths[16][PATH_SIZE];
    static size_t next;
    char *path = paths[next++ % 16];
    compose(path, root, "/", relative, NULL);
    return path;
}

static int is_inside_base(const char *path) {
    return strncmp(path, base, strlen(base)) == 0 && strstr(path, "..") == NULL;
}

/** The path as the system takes it: Windows takes one past MAX_PATH only in its extended form, with `\\` alone. */
static const char *reachable(const char *path) {
#ifdef _WIN32
    static char forms[4][PATH_SIZE + 8];
    static size_t next;
    if (strlen(path) + 16 < MAX_PATH) {
        return path;
    }
    char *form = forms[next++ % 4];
    snprintf(form, sizeof forms[0], "\\\\?\\%s", path);
    for (char *character = form; *character != '\0'; character++) {
        *character = *character == '/' ? '\\' : *character;
    }
    return form;
#else
    return path;
#endif
}

/** 0 missing, 1 folder, 2 file, 3 link or other reparse point; never follows a link. */
static int kind_at(const char *path) {
#ifdef _WIN32
    DWORD attributes = GetFileAttributesA(reachable(path));
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return 0;
    }
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        return 3;
    }
    return attributes & FILE_ATTRIBUTE_DIRECTORY ? 1 : 2;
#else
    struct stat found;
    if (lstat(path, &found) != 0) {
        return 0;
    }
    if (S_ISLNK(found.st_mode)) {
        return 3;
    }
    return S_ISDIR(found.st_mode) ? 1 : 2;
#endif
}

#ifndef _WIN32
/** Whether both names open one entry, never following a link: a file system Windows backs opens its aliases. */
static int is_same_entry(const char *path, const char *other) {
    struct stat found;
    struct stat other_found;
    return lstat(path, &found) == 0 && lstat(other, &other_found) == 0 && found.st_dev == other_found.st_dev &&
           found.st_ino == other_found.st_ino;
}
#endif

typedef struct names {
    char **items;
    size_t count;
} names;

static int compare_names(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

static names list_names(const char *folder) {
    names found = {NULL, 0};
    size_t capacity = 0;
#ifdef _WIN32
    char pattern[PATH_SIZE];
    compose(pattern, folder, "/*", NULL);
    WIN32_FIND_DATAA entry;
    HANDLE search = FindFirstFileA(reachable(pattern), &entry);
    if (search == INVALID_HANDLE_VALUE) {
        return found;
    }
    do {
        const char *name = entry.cFileName;
#else
    DIR *listing = opendir(folder);
    if (listing == NULL) {
        return found;
    }
    struct dirent *entry;
    while ((entry = readdir(listing)) != NULL) {
        const char *name = entry->d_name;
#endif
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        if (found.count == capacity) {
            capacity = capacity == 0 ? 8 : capacity * 2;
            found.items = realloc(found.items, capacity * sizeof *found.items);
        }
        size_t length = strlen(name);
        found.items[found.count] = malloc(length + 1);
        memcpy(found.items[found.count], name, length + 1);
        found.count++;
#ifdef _WIN32
    } while (FindNextFileA(search, &entry));
    FindClose(search);
#else
    }
    closedir(listing);
#endif
    if (found.count > 1) {
        qsort(found.items, found.count, sizeof *found.items, compare_names);
    }
    return found;
}

static void release_names(names *found) {
    for (size_t index = 0; index < found->count; index++) {
        free(found->items[index]);
    }
    free(found->items);
}

/** The test's own removal, which never enters a link and refuses anything outside the test's folder. */
static void remove_tree(const char *path) {
    if (!is_inside_base(path)) {
        fprintf(stderr, "refusing to remove %s outside %s\n", path, base);
        abort();
    }
    int kind = kind_at(path);
    if (kind == 1) {
        names found = list_names(path);
        for (size_t index = 0; index < found.count; index++) {
            char child[PATH_SIZE];
            compose(child, path, "/", found.items[index], NULL);
            remove_tree(child);
        }
        release_names(&found);
    }
#ifdef _WIN32
    DWORD attributes = GetFileAttributesA(reachable(path));
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        RemoveDirectoryA(reachable(path));
    } else {
        SetFileAttributesA(reachable(path), FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(reachable(path));
    }
#else
    if (kind == 1) {
        rmdir(path);
    } else if (kind != 0) {
        unlink(path);
    }
#endif
}

static void make_folder(const char *path) {
#ifdef _WIN32
    CreateDirectoryA(reachable(path), NULL);
#else
    mkdir(path, 0777);
#endif
}

static void write_text(const char *path, const char *text) {
    FILE *file = fopen(reachable(path), "wb");
    if (file == NULL) {
        fprintf(stderr, "cannot write %s\n", path);
        check_failures++;
        return;
    }
    fwrite(text, 1, strlen(text), file);
    fclose(file);
}

static char *read_text(const char *path) {
    FILE *file = fopen(reachable(path), "rb");
    if (file == NULL) {
        return NULL;
    }
    size_t capacity = 4096;
    size_t length = 0;
    char *text = malloc(capacity);
    for (;;) {
        size_t got = fread(text + length, 1, capacity - length - 1, file);
        length += got;
        if (got == 0) {
            break;
        }
        if (length + 1 == capacity) {
            capacity *= 2;
            text = realloc(text, capacity);
        }
    }
    fclose(file);
    text[length] = '\0';
    return text;
}

static int file_holds(const char *path, const char *expected) {
    char *text = read_text(path);
    int holds = text != NULL && strcmp(text, expected) == 0;
    free(text);
    return holds;
}

/** The folder holding `path`, into `parent`, and its last name, for a call that takes a root and a path below it. */
static const char *split_at_parent(const char *path, char *parent) {
    const char *slash = strrchr(path, '/');
    size_t length = slash == NULL ? 0 : (size_t)(slash - path);
    memcpy(parent, path, length);
    parent[length] = '\0';
    return slash == NULL ? path : slash + 1;
}

static int link_made(const char *path, const char *target) {
    char parent[PATH_SIZE];
    const char *name = split_at_parent(path, parent);
    unsigned long error = 0;
    return disk_link_make(parent, name, target, DISK_FOR_PLAN_STEP, &error) == NAULA_OK;
}

static void make_link(const char *path, const char *target) {
    if (!link_made(path, target)) {
        fprintf(stderr, "cannot link %s to %s\n", path, target);
        check_failures++;
    }
}

static void unlink_link(const char *path) {
    char parent[PATH_SIZE];
    const char *name = split_at_parent(path, parent);
    unsigned long error = 0;
    if (disk_link_remove(parent, name, DISK_FOR_PLAN_STEP, &error) != NAULA_OK) {
        fprintf(stderr, "cannot remove the link %s: %lu\n", path, error);
        check_failures++;
    }
}

static int links_to(const char *path, const char *target) {
    char *found = NULL;
    unsigned long error = 0;
    if (kind_at(path) != 3 || disk_link_target(path, &found, &error) != NAULA_OK) {
        return 0;
    }
    int same = apply_same_target(found, target);
    naula_memory_release(found);
    return same;
}

static disk_removal_refusal removal_reason;

/** The removal of a whole folder naula uses on folders of its own cache alone. */
static naula_status remove_below(const char *below) {
    unsigned long error = 0;
    removal_reason = DISK_REMOVAL_REFUSED;
    return disk_tree_remove(root, below, &removal_reason, &error);
}

static int removal_refused(naula_status status, disk_removal_refusal wanted) {
    if (status == NAULA_REFUSED && removal_reason == wanted) {
        return 1;
    }
    fprintf(stderr, "the removal answered %d for reason %d, expected reason %d\n", (int)status, (int)removal_reason,
            (int)wanted);
    return 0;
}

/** A folder holding `.git`, so the applier reads it as a checkout. */
static void make_checkout(const char *path, const char *marker) {
    char child[PATH_SIZE];
    make_folder(path);
    compose(child, path, "/.git", NULL);
    make_folder(child);
    compose(child, path, "/.git/HEAD", NULL);
    write_text(child, "ref: refs/heads/development\n");
    compose(child, path, "/README.md", NULL);
    write_text(child, marker);
}

static void fresh(const char *name) {
    compose(root, base, "/", name, "/root", NULL);
    compose(banks, base, "/", name, "/banks", NULL);
    char folder[PATH_SIZE];
    compose(folder, base, "/", name, NULL);
    remove_tree(folder);
    make_folder(base);
    make_folder(folder);
    make_folder(root);
    make_folder(banks);
}

static void finish(const char *name) {
    char folder[PATH_SIZE];
    compose(folder, base, "/", name, NULL);
    remove_tree(folder);
}

#define MAX_STEPS 16

typedef struct plan_text {
    naula_layout_step steps[MAX_STEPS];
    char paths[MAX_STEPS][PATH_SIZE];
    char targets[MAX_STEPS][PATH_SIZE];
    naula_layout_plan plan;
} plan_text;

static plan_text plans;

static void plan_start(void) {
    memset(&plans, 0, sizeof plans);
    plans.plan.size = sizeof plans.plan;
    plans.plan.steps = plans.steps;
}

static void plan_add(naula_layout_step_kind kind, const char *path, const char *target, const char *content) {
    size_t index = plans.plan.step_count++;
    naula_layout_step *step = &plans.steps[index];
    step->size = sizeof *step;
    step->kind = kind;
    if (path != NULL) {
        compose(plans.paths[index], path, NULL);
        step->path = plans.paths[index];
    }
    if (target != NULL) {
        compose(plans.targets[index], target, NULL);
        step->target = plans.targets[index];
    }
    step->content = (char *)content;
}

static naula_apply_options options_for(const char *memory_banks) {
    naula_apply_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.root = root;
    options.memory_banks = memory_banks;
    return options;
}

static naula_refusal refusal;

static naula_status apply_plan(void) {
    naula_apply_options options = options_for(banks);
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return naula_layout_apply(&plans.plan, &options, &refusal);
}

static int refused_with(naula_status status, const char *code) {
    if (status == NAULA_REFUSED && strcmp(refusal.code, code) == 0) {
        return 1;
    }
    fprintf(stderr, "expected a refusal %s, got status %d code %s: %s\n", code, (int)status, refusal.code,
            refusal.detail);
    return 0;
}

static void record_link(const char *path, const char *target) {
    link_record record = {NULL, 0};
    naula_refusal ignored;
    ignored.size = sizeof ignored;
    CHECK(apply_check_root(root, 1, &ignored) == NAULA_OK);
    CHECK(link_record_read(root, &record, &ignored) == NAULA_OK);
    CHECK(link_record_put(root, &record, path, target, &ignored) == NAULA_OK);
    link_record_release(&record);
}

static int is_recorded(const char *path, const char *target) {
    link_record record = {NULL, 0};
    naula_refusal ignored;
    ignored.size = sizeof ignored;
    if (link_record_read(root, &record, &ignored) != NAULA_OK) {
        return 0;
    }
    const naula_layout_link *found = link_record_find(&record, path);
    int recorded = found != NULL && (target == NULL || apply_same_target(found->target, target));
    link_record_release(&record);
    return recorded;
}

static char *unfinished_journal(void) {
    char *journal_file = NULL;
    naula_refusal ignored;
    ignored.size = sizeof ignored;
    return naula_journal_unfinished(root, &journal_file, &ignored) == NAULA_OK ? journal_file : NULL;
}

static naula_status resume(const char *journal_file) {
    naula_apply_options options = options_for(banks);
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return naula_journal_resume(journal_file, &options, &refusal);
}

static unsigned long own_process_id(void) {
#ifdef _WIN32
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

/** A process id no process holds: past Linux's largest pid, and one Windows answers as invalid. */
#define GONE_PROCESS_ID 2147480000ul

static void write_lock(unsigned long process_id) {
    char text[32];
    snprintf(text, sizeof text, "%lu\n", process_id);
    make_folder(at(".naula-journal"));
    write_text(at(".naula-journal/lock"), text);
}

/** A crash leaves the lock behind; the person resuming removes it, as the stale lock's fix says. */
static void after_a_simulated_crash(void) {
    naula_apply_test_stop_at(0);
    CHECK(kind_at(at(".naula-journal/lock")) == 2);
    remove_tree(at(".naula-journal/lock"));
}

static void append_snapshot(char **text, size_t *length, size_t *capacity, const char *line) {
    size_t line_length = strlen(line);
    while (*length + line_length + 1 > *capacity) {
        *capacity = *capacity == 0 ? 4096 : *capacity * 2;
        *text = realloc(*text, *capacity);
    }
    memcpy(*text + *length, line, line_length + 1);
    *length += line_length;
}

/** Every path under `folder`, what it is, a file's bytes and a link's target, journals left out. */
static void snapshot_into(const char *folder, const char *shown, char **text, size_t *length, size_t *capacity) {
    names found = list_names(folder);
    for (size_t index = 0; index < found.count; index++) {
        const char *name = found.items[index];
        size_t name_length = strlen(name);
        if (name_length > 6 && strcmp(name + name_length - 6, ".jsonl") == 0) {
            continue;
        }
        char child[PATH_SIZE];
        char child_shown[PATH_SIZE];
        compose(child, folder, "/", name, NULL);
        compose(child_shown, shown, "/", name, NULL);
        int kind = kind_at(child);
        if (kind == 3) {
            char *target = NULL;
            unsigned long error = 0;
            disk_link_target(child, &target, &error);
            append_snapshot(text, length, capacity, "link ");
            append_snapshot(text, length, capacity, child_shown);
            append_snapshot(text, length, capacity, " -> ");
            append_snapshot(text, length, capacity, target == NULL ? "?" : target);
            append_snapshot(text, length, capacity, "\n");
            naula_memory_release(target);
        } else if (kind == 2) {
            char *bytes = read_text(child);
            append_snapshot(text, length, capacity, "file ");
            append_snapshot(text, length, capacity, child_shown);
            append_snapshot(text, length, capacity, " = ");
            append_snapshot(text, length, capacity, bytes == NULL ? "?" : bytes);
            append_snapshot(text, length, capacity, "\n");
            free(bytes);
        } else if (kind == 1) {
            append_snapshot(text, length, capacity, "folder ");
            append_snapshot(text, length, capacity, child_shown);
            append_snapshot(text, length, capacity, "\n");
            snapshot_into(child, child_shown, text, length, capacity);
        }
    }
    release_names(&found);
}

static char *snapshot(const char *name) {
    char folder[PATH_SIZE];
    compose(folder, base, "/", name, NULL);
    char *text = NULL;
    size_t length = 0;
    size_t capacity = 0;
    append_snapshot(&text, &length, &capacity, "");
    snapshot_into(folder, "", &text, &length, &capacity);
    return text;
}

static void memory_bank_key_matches_the_measured_form(void) {
    char key[256];
    naula_memory_bank_key("F:\\Documents\\GitHub\\spisor", key, sizeof key);
    check_text(key, "F--Documents-GitHub-spisor", "windows path");
    naula_memory_bank_key("F:/Documents/GitHub/spisor/repos/0123456789ab", key, sizeof key);
    check_text(key, "F--Documents-GitHub-spisor-repos-0123456789ab", "forward slashes");
    naula_memory_bank_key("/home/finn/root/org", key, sizeof key);
    check_text(key, "-home-finn-root-org", "posix path");
    naula_memory_bank_key("F:\\Documents", key, 5);
    check_text(key, "", "a key that does not fit is never cut short");
    naula_memory_bank_key("C:\\Users\\finn\\AppData\\Local\\Temp\\naula_key.probe+x", key, sizeof key);
    check_text(key, "C--Users-finn-AppData-Local-Temp-naula-key-probe-x", "measured with Claude Code 2.1.332");
    naula_memory_bank_key("C:\\Users\\finn\\.claude\\verbrauch", key, sizeof key);
    check_text(key, "C--Users-finn--claude-verbrauch", "measured with Claude Code 2.1.332");
    naula_memory_bank_key("c:/a_b", key, sizeof key);
    check_text(key, "c--a-b", "an underscore, and the drive letter keeps its case");
    naula_memory_bank_key("/a.b", key, sizeof key);
    check_text(key, "-a-b", "a dot");
    naula_memory_bank_key("/a+b", key, sizeof key);
    check_text(key, "-a-b", "a plus");
    naula_memory_bank_key("/a b", key, sizeof key);
    check_text(key, "-a-b", "a space");
    naula_memory_bank_key("/a\xc3\xbc" "b", key, sizeof key);
    check_text(key, "-a-b", "a two-byte character is one UTF-16 unit");
    naula_memory_bank_key("/a\xe2\x82\xac" "b", key, sizeof key);
    check_text(key, "-a-b", "a three-byte character is one UTF-16 unit");
    naula_memory_bank_key("/a\xf0\x9f\x98\x80" "b", key, sizeof key);
    check_text(key, "-a--b", "a four-byte character is two UTF-16 units");
    naula_memory_bank_key("/a\xff" "z", key, sizeof key);
    check_text(key, "-a-z", "a byte that is not UTF-8");
}

/**
 * Past 200 units Claude Code keeps the first 200, then `-` and a base 36 hash of the path. The first vector is the
 * folder Claude Code 2.1.332 made for a probe run on 2026-11-27; the others are its bundled hash function evaluated
 * independently, one over a character past U+FFFF.
 */
static void a_long_memory_bank_key_ends_in_claude_codes_hash(void) {
    char path[512];
    char key[512];
    char expected[512];
    compose(path, "C:\\Users\\finn\\AppData\\Local\\Temp\\claude\\e1cb3709954c7f49\\a9c280f0-bdb8-4a46-86bc-81d337debcf1"
                  "\\scratchpad\\keyprobe\\naula_long_key_probe.",
            NULL);
    size_t length = strlen(path);
    memset(path + length, 'x', 90);
    path[length + 90] = '\0';
    compose(expected, "C--Users-finn-AppData-Local-Temp-claude-e1cb3709954c7f49-a9c280f0-bdb8-4a46-86bc-81d337debcf1-"
                      "scratchpad-keyprobe-naula-long-key-probe-",
            NULL);
    length = strlen(expected);
    memset(expected + length, 'x', 200 - length);
    compose(expected + 200, "-i1xwsc", NULL);
    naula_memory_bank_key(path, key, sizeof key);
    check_text(key, expected, "measured with Claude Code 2.1.332");

    memset(path, 'a', 201);
    path[0] = '/';
    path[201] = '\0';
    memset(expected, 'a', 200);
    expected[0] = '-';
    compose(expected + 200, "-b6ymvl", NULL);
    naula_memory_bank_key(path, key, sizeof key);
    check_text(key, expected, "201 units");
    path[200] = '\0';
    naula_memory_bank_key(path, key, sizeof key);
    expected[200] = '\0';
    check_text(key, expected, "200 units keep no hash");

    memset(path, 'b', 198);
    path[0] = '/';
    compose(path + 198, "\xf0\x9f\x98\x80" "c", NULL);
    memset(expected, 'b', 200);
    expected[0] = '-';
    expected[198] = '-';
    expected[199] = '-';
    compose(expected + 200, "-79yvtf", NULL);
    naula_memory_bank_key(path, key, sizeof key);
    check_text(key, expected, "a character past U+FFFF is two units, hashed as its surrogates");
    naula_memory_bank_key(path, key, 207);
    check_text(key, "", "a long key that does not fit is never cut short");
}

static void apply_makes_folders_links_and_files(void) {
    fresh("makes");
    make_checkout(at("old"), "checkout");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("spisor"), NULL, NULL);
    plan_add(NAULA_MAKE_FOLDER, at("spisor/repos"), NULL, NULL);
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("spisor/repos/" HEX), NULL);
    plan_add(NAULA_MAKE_FOLDER, at("spisor/shared"), NULL, NULL);
    plan_add(NAULA_WRITE_FILE, at("spisor/CLAUDE.md"), NULL, "@docs/RULES.md\n");
    plan_add(NAULA_MAKE_LINK, at("spisor/shared/library"), at("spisor/repos/" HEX), NULL);
    plan_add(NAULA_REPORT, at("spisor/x"), NULL, "a note");
    CHECK(apply_plan() == NAULA_OK);
    CHECK(kind_at(at("old")) == 0);
    CHECK(file_holds(at("spisor/repos/" HEX "/README.md"), "checkout"));
    CHECK(file_holds(at("spisor/CLAUDE.md"), "@docs/RULES.md\n"));
    CHECK(links_to(at("spisor/shared/library"), at("spisor/repos/" HEX)));
    CHECK(file_holds(at("spisor/shared/library/README.md"), "checkout"));
    CHECK(is_recorded(at("spisor/shared/library"), at("spisor/repos/" HEX)));
    CHECK(unfinished_journal() == NULL);
    finish("makes");
}

static void applying_a_plan_twice_changes_nothing(void) {
    fresh("twice");
    make_checkout(at("old"), "checkout");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("repos"), NULL, NULL);
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("repos/" HEX), NULL);
    plan_add(NAULA_WRITE_FILE, at("CLAUDE.md"), NULL, "@docs/RULES.md\n");
    plan_add(NAULA_MAKE_LINK, at("docs"), at("repos/" HEX), NULL);
    CHECK(apply_plan() == NAULA_OK);
    char *first = snapshot("twice");
    CHECK(apply_plan() == NAULA_OK);
    char *second = snapshot("twice");
    CHECK(strcmp(first, second) == 0);
    free(first);
    free(second);
    finish("twice");
}

static char *last_line(const char *path) {
    char *text = read_text(path);
    if (text == NULL) {
        return NULL;
    }
    size_t length = strlen(text);
    while (length > 0 && text[length - 1] == '\n') {
        text[--length] = '\0';
    }
    char *newline = strrchr(text, '\n');
    char *line = newline == NULL ? text : newline + 1;
    size_t line_length = strlen(line);
    char *copy = malloc(line_length + 1);
    memcpy(copy, line, line_length + 1);
    free(text);
    return copy;
}

static void apply_writes_the_journal_before_each_step(void) {
    fresh("before");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("spisor"), NULL, NULL);
    naula_apply_test_stop_at(2);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    char *journal_file = unfinished_journal();
    CHECK(journal_file != NULL);
    CHECK(kind_at(at("spisor")) == 0);
    char *line = journal_file == NULL ? NULL : last_line(journal_file);
    CHECK(line != NULL && strcmp(line, "{\"step\":0,\"state\":\"intended\"}") == 0);
    free(line);
    naula_memory_release(journal_file);

    fresh("before");
    naula_apply_test_stop_at(3);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    journal_file = unfinished_journal();
    CHECK(kind_at(at("spisor")) == 1);
    line = journal_file == NULL ? NULL : last_line(journal_file);
    CHECK(line != NULL && strcmp(line, "{\"step\":0,\"state\":\"intended\"}") == 0);
    free(line);
    CHECK(resume(journal_file) == NAULA_OK);
    line = journal_file == NULL ? NULL : last_line(journal_file);
    CHECK(line != NULL && strcmp(line, "{\"state\":\"finished\"}") == 0);
    free(line);
    naula_memory_release(journal_file);
    finish("before");
}

static char *only_journal(void);

static void apply_stops_at_a_held_folder_and_resumes(void) {
#ifdef _WIN32
    fresh("held");
    make_checkout(at("old"), "held checkout");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("repos"), NULL, NULL);
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("repos/" HEX), NULL);
    plan_add(NAULA_MAKE_LINK, at("name"), at("repos/" HEX), NULL);
    HANDLE held = CreateFileA(at("old/README.md"), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(refused_with(apply_plan(), "folder-held"));
    CHECK(strstr(refusal.detail, "old") != NULL);
    CHECK(kind_at(at("old")) == 1);
    CHECK(kind_at(at("repos")) == 1);
    CHECK(kind_at(at("repos/" HEX)) == 0);
    CHECK(kind_at(at("name")) == 0);
    CloseHandle(held);
    CHECK(unfinished_journal() == NULL);
    char *journal_file = only_journal();
    CHECK(journal_file != NULL);
    CHECK(refused_with(resume(journal_file), "journal-stopped"));
    CHECK(kind_at(at("old")) == 1);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(kind_at(at("old")) == 0);
    CHECK(file_holds(at("repos/" HEX "/README.md"), "held checkout"));
    CHECK(links_to(at("name"), at("repos/" HEX)));
    CHECK(unfinished_journal() == NULL);
    free(journal_file);
    finish("held");
#else
    printf("apply_stops_at_a_held_folder_and_resumes: skipped, a held folder still renames on POSIX\n");
#endif
}

static const char *bank_of(const char *real_path) {
    static char paths[4][PATH_SIZE];
    static size_t next;
    char key[PATH_SIZE];
    naula_memory_bank_key(real_path, key, sizeof key);
    char *path = paths[next++ % 4];
    compose(path, banks, "/", key, NULL);
    return path;
}

static void apply_renames_the_memory_bank_of_a_moved_checkout(void) {
    fresh("bank");
    make_checkout(at("old"), "checkout");
    char old_bank[PATH_SIZE];
    char memory[PATH_SIZE];
    compose(old_bank, bank_of(at("old")), NULL);
    make_folder(old_bank);
    compose(memory, old_bank, "/MEMORY.md", NULL);
    write_text(memory, "remembered");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("repos"), NULL, NULL);
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("repos/" HEX), NULL);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(kind_at(old_bank) == 0);
    char moved[PATH_SIZE];
    compose(moved, bank_of(at("repos/" HEX)), "/MEMORY.md", NULL);
    CHECK(file_holds(moved, "remembered"));
    finish("bank");
}

static void apply_refuses_an_existing_memory_bank_target(void) {
    fresh("bank-taken");
    make_checkout(at("old"), "checkout");
    char old_bank[PATH_SIZE];
    char new_bank[PATH_SIZE];
    compose(old_bank, bank_of(at("old")), NULL);
    compose(new_bank, bank_of(at("repos/" HEX)), NULL);
    make_folder(old_bank);
    make_folder(new_bank);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("repos"), NULL, NULL);
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("repos/" HEX), NULL);
    CHECK(refused_with(apply_plan(), "memory-bank-exists"));
    CHECK(kind_at(at("old")) == 1);
    CHECK(kind_at(at("repos/" HEX)) == 0);
    CHECK(kind_at(old_bank) == 1);
    CHECK(kind_at(new_bank) == 1);
    finish("bank-taken");
}

/** A checkout moved with its bank, the run stopped between the two at `stop_at` when it is not 0, then resumed. */
static void move_with_its_bank(const char *from, const char *to, unsigned long stop_at) {
    char old_bank[PATH_SIZE];
    char memory[PATH_SIZE];
    compose(old_bank, bank_of(from), NULL);
    make_folder(old_bank);
    compose(memory, old_bank, "/MEMORY.md", NULL);
    write_text(memory, "remembered");
    plan_start();
    plan_add(NAULA_MOVE_CHECKOUT, from, to, NULL);
    naula_apply_test_stop_at(stop_at);
    naula_status status = apply_plan();
    if (stop_at != 0) {
        CHECK(refused_with(status, "test-stopped"));
        after_a_simulated_crash();
        CHECK(kind_at(to) == 1);
        CHECK(kind_at(old_bank) == 1);
        char *journal_file = unfinished_journal();
        CHECK(journal_file != NULL);
        status = journal_file == NULL ? NAULA_REFUSED : resume(journal_file);
        naula_memory_release(journal_file);
    }
    if (status != NAULA_OK) {
        fprintf(stderr, "moving %s with its bank: %s %s\n", from, refusal.code, refusal.detail);
    }
    CHECK(status == NAULA_OK);
    CHECK(kind_at(from) == 0);
    CHECK(kind_at(old_bank) == 0);
    compose(memory, bank_of(to), "/MEMORY.md", NULL);
    CHECK(file_holds(memory, "remembered"));
}

/**
 * The memory banks folder is the user's Claude Code's, outside the root, and may be a link, as a symlinked
 * ~/.claude/projects is: it is followed once to its real folder, so the bank moves with its checkout, on a run and on
 * a resume after a crash between the two.
 */
static void a_memory_banks_folder_that_is_a_link_moves_each_bank(void) {
    fresh("bank-link");
    char real_banks[PATH_SIZE];
    compose(real_banks, base, "/bank-link/real-banks", NULL);
    make_folder(real_banks);
    remove_tree(banks);
    make_link(banks, real_banks);
    make_folder(at("repos"));
    make_checkout(at("old"), "checkout");
    make_checkout(at("second"), "second checkout");
    move_with_its_bank(at("old"), at("repos/" HEX), 0);
    move_with_its_bank(at("second"), at("repos/bbbbbbbbbbbb"), 3);
    CHECK(kind_at(banks) == 3);
    unlink_link(banks);
    finish("bank-link");
}

static void removing_a_link_leaves_its_target_intact(void) {
    fresh("unlink");
    make_folder(at("repos"));
    make_checkout(at("repos/" HEX), "kept");
    make_link(at("name"), at("repos/" HEX));
    record_link(at("name"), at("repos/" HEX));
    plan_start();
    plan_add(NAULA_REMOVE_LINK, at("name"), at("repos/" HEX), NULL);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(kind_at(at("name")) == 0);
    CHECK(file_holds(at("repos/" HEX "/README.md"), "kept"));
    CHECK(file_holds(at("repos/" HEX "/.git/HEAD"), "ref: refs/heads/development\n"));
    CHECK(!is_recorded(at("name"), NULL));
    finish("unlink");
}

/** The scene of an emptied folder in another: `apps/web` holds one link, `apps` that folder, and `file` in it or NULL. */
static void plan_emptied_folders(const char *file) {
    make_folder(at("repos"));
    make_folder(at("repos/" HEX));
    make_folder(at("apps"));
    make_folder(at("apps/web"));
    make_link(at("apps/web/name"), at("repos/" HEX));
    record_link(at("apps/web/name"), at("repos/" HEX));
    if (file != NULL) {
        write_text(at(file), "a person's");
    }
    plan_start();
    plan_add(NAULA_REMOVE_LINK, at("apps/web/name"), at("repos/" HEX), NULL);
    plan_add(NAULA_REMOVE_FOLDER, at("apps/web"), NULL, NULL);
    plan_add(NAULA_REMOVE_FOLDER, at("apps"), NULL, NULL);
    plan_add(NAULA_REMOVE_FOLDER, at("missing"), NULL, NULL);
}

static size_t reported_steps;

static void count_reports(void *context, const naula_layout_step *step, naula_status status) {
    (void)context;
    (void)step;
    reported_steps += status == NAULA_OK;
}

/** A dry run and the run after it, each telling the steps that change something. */
static void expect_told_and_done(size_t wanted) {
    for (int is_dry = 1; is_dry >= 0; is_dry--) {
        naula_apply_options options = options_for(banks);
        options.dry_run = is_dry;
        options.report = count_reports;
        reported_steps = 0;
        CHECK(naula_layout_apply(&plans.plan, &options, &refusal) == NAULA_OK);
        if (reported_steps != wanted) {
            fprintf(stderr, "%s told %zu steps, not %zu\n", is_dry ? "the dry run" : "the run", reported_steps, wanted);
            check_failures++;
        }
        CHECK(kind_at(at("apps/web/name")) == (is_dry ? 3 : 0));
    }
}

static void an_emptied_folder_is_removed_and_one_holding_anything_stays(void) {
    fresh("emptied");
    plan_emptied_folders(NULL);
    expect_told_and_done(3);
    CHECK(kind_at(at("apps")) == 0);
    fresh("emptied");
    plan_emptied_folders("apps/notes.txt");
    expect_told_and_done(2);
    CHECK(kind_at(at("apps/web")) == 0 && file_holds(at("apps/notes.txt"), "a person's"));
    fresh("emptied");
    plan_emptied_folders("apps/web/notes.txt");
    expect_told_and_done(1);
    CHECK(file_holds(at("apps/web/notes.txt"), "a person's"));
    finish("emptied");
}

static void remove_folder_leaves_a_link_and_a_file_alone(void) {
    fresh("remove-folder-other");
    make_folder(at("target"));
    make_link(at("link"), at("target"));
    write_text(at("file"), "kept");
    plan_start();
    plan_add(NAULA_REMOVE_FOLDER, at("link"), NULL, NULL);
    plan_add(NAULA_REMOVE_FOLDER, at("file"), NULL, NULL);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(links_to(at("link"), at("target")) && file_holds(at("file"), "kept"));
    plan_start();
    plan_add(NAULA_REMOVE_FOLDER, at("link/inner"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "through-link"));
    finish("remove-folder-other");
}

static void remove_link_refuses_a_folder(void) {
    fresh("unlink-folder");
    make_folder(at("name"));
    write_text(at("name/work.txt"), "work");
    make_folder(at("target"));
    record_link(at("name"), at("target"));
    plan_start();
    plan_add(NAULA_REMOVE_LINK, at("name"), at("target"), NULL);
    CHECK(refused_with(apply_plan(), "not-a-link"));
    CHECK(file_holds(at("name/work.txt"), "work"));
    finish("unlink-folder");
}

static void remove_link_refuses_a_link_to_another_target(void) {
    fresh("unlink-other");
    make_folder(at("a"));
    make_folder(at("b"));
    write_text(at("a/file.txt"), "a");
    make_link(at("name"), at("a"));
    record_link(at("name"), at("a"));
    plan_start();
    plan_add(NAULA_REMOVE_LINK, at("name"), at("b"), NULL);
    CHECK(refused_with(apply_plan(), "link-target-changed"));
    CHECK(links_to(at("name"), at("a")));

    unlink_link(at("name"));
    make_link(at("name"), at("b"));
    CHECK(refused_with(apply_plan(), "link-unrecorded"));
    CHECK(links_to(at("name"), at("b")));
    CHECK(file_holds(at("a/file.txt"), "a"));
    finish("unlink-other");
}

static void removing_a_clone_never_follows_a_link_inside_it(void) {
    fresh("clone-inner");
    make_folder(at("sibling"));
    make_folder(at("sibling/deep"));
    write_text(at("sibling/one.txt"), "one");
    write_text(at("sibling/deep/two.txt"), "two");
    make_checkout(at("clone"), "archived");
    make_folder(at("clone/sub"));
    write_text(at("clone/sub/file.txt"), "inside");
    make_link(at("clone/inner"), at("sibling"));
    make_link(at("clone/sub/deeper"), at("sibling/deep"));
    char *sibling_before = snapshot("clone-inner/root/sibling");
    CHECK(remove_below("clone") == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    char *sibling_after = snapshot("clone-inner/root/sibling");
    CHECK(strcmp(sibling_before, sibling_after) == 0);
    CHECK(file_holds(at("sibling/one.txt"), "one"));
    CHECK(file_holds(at("sibling/deep/two.txt"), "two"));
    free(sibling_before);
    free(sibling_after);
    finish("clone-inner");
}

typedef struct moves_told {
    unsigned forth;
    unsigned back;
    int refuses;
} moves_told;

static naula_status tell_of_move(void *context, const char *from, const char *to, naula_refusal *why) {
    moves_told *told = context;
    if (strcmp(from, at("new")) == 0) {
        told->back++;
        CHECK(kind_at(at("old")) == 1 && kind_at(at("new")) == 0);
        return NAULA_OK;
    }
    told->forth++;
    CHECK(strcmp(from, at("old")) == 0 && strcmp(to, at("new")) == 0);
    CHECK(kind_at(at("old")) == 0 && kind_at(at("new")) == 1);
    if (told->refuses) {
        naula_refuse(why, "not-mended", "mend it", "what led to the old place is not mended");
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static naula_apply_options start_told_move(const char *name, moves_told *told) {
    fresh(name);
    make_checkout(at("old"), "checkout");
    make_folder(bank_of(at("old")));
    plan_start();
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("new"), NULL);
    naula_apply_options options = options_for(banks);
    options.moved = tell_of_move;
    options.context = told;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return options;
}

/** Killed before its caller mended what led to the old place, the step is not done: the next run has it mended. */
static void a_move_is_done_once_its_caller_mended_what_led_there(void) {
    moves_told told = {0, 0, 0};
    naula_apply_options options = start_told_move("move-mended", &told);
    unsigned long stop = 1;
    naula_status status = NAULA_REFUSED;
    char *journal_file = NULL;
    for (; stop < 16 && !(journal_file != NULL && kind_at(at("new")) == 1); stop++) {
        if (stop > 1) {
            naula_memory_release(journal_file);
            finish("move-mended");
            options = start_told_move("move-mended", &told);
        }
        naula_apply_test_stop_at(stop);
        status = naula_layout_apply(&plans.plan, &options, &refusal);
        CHECK(refused_with(status, "test-stopped"));
        after_a_simulated_crash();
        journal_file = unfinished_journal();
    }
    CHECK(told.forth == 0);
    CHECK(journal_file != NULL && naula_journal_resume(journal_file, &options, &refusal) == NAULA_OK);
    CHECK(told.forth == 1 && told.back == 0);
    naula_memory_release(journal_file);
    finish("move-mended");
}

/** Refused, the checkout and its memory bank are where they were, and no journal is left to finish. */
static void a_move_its_caller_refuses_is_taken_back(void) {
    moves_told told = {0, 0, 1};
    naula_apply_options options = start_told_move("move-refused", &told);
    naula_apply_test_stop_at(0);
    CHECK(refused_with(naula_layout_apply(&plans.plan, &options, &refusal), "not-mended"));
    CHECK(told.forth == 1 && told.back == 1);
    CHECK(kind_at(at("old")) == 1 && kind_at(at("new")) == 0);
    CHECK(kind_at(bank_of(at("old"))) == 1 && kind_at(bank_of(at("new"))) == 0);
    char *journal_file = unfinished_journal();
    CHECK(journal_file == NULL);
    naula_memory_release(journal_file);
    told.refuses = 0;
    CHECK(naula_layout_apply(&plans.plan, &options, &refusal) == NAULA_OK);
    CHECK(kind_at(at("new")) == 1 && kind_at(bank_of(at("new"))) == 1);
    finish("move-refused");
}

static void a_step_through_a_link_below_the_root_is_refused(void) {
    fresh("through");
    make_folder(at("real"));
    make_folder(at("real/repos"));
    make_link(at("via"), at("real"));
    make_checkout(at("old"), "checkout");
    make_folder(at("repos"));
    make_checkout(at("repos/" HEX), "linked");

    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("via/new"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "through-link"));
    CHECK(kind_at(at("real/new")) == 0);

    plan_start();
    plan_add(NAULA_WRITE_FILE, at("via/CLAUDE.md"), NULL, "@docs/RULES.md\n");
    CHECK(refused_with(apply_plan(), "through-link"));
    CHECK(kind_at(at("real/CLAUDE.md")) == 0);

    plan_start();
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("via/repos/" HEX), NULL);
    CHECK(refused_with(apply_plan(), "through-link"));
    CHECK(kind_at(at("old")) == 1);
    CHECK(kind_at(at("real/repos/" HEX)) == 0);

    plan_start();
    plan_add(NAULA_MAKE_LINK, at("name"), at("via/repos"), NULL);
    CHECK(refused_with(apply_plan(), "through-link"));
    CHECK(kind_at(at("name")) == 0);

    plan_start();
    plan_add(NAULA_MAKE_LINK, at("via/name"), at("repos/" HEX), NULL);
    CHECK(refused_with(apply_plan(), "through-link"));
    CHECK(kind_at(at("real/name")) == 0);
    finish("through");
}

static void make_link_replaces_only_a_link(void) {
    fresh("relink");
    make_folder(at("repos"));
    make_checkout(at("repos/" HEX), "new");
    make_checkout(at("repos/bbbbbbbbbbbb"), "old");

    make_folder(at("folder"));
    write_text(at("folder/work.txt"), "work");
    write_text(at("file"), "a file");
    make_link(at("foreign"), at("repos/bbbbbbbbbbbb"));
    make_link(at("recorded"), at("repos/bbbbbbbbbbbb"));
    record_link(at("recorded"), at("repos/bbbbbbbbbbbb"));

    plan_start();
    plan_add(NAULA_MAKE_LINK, at("folder"), at("repos/" HEX), NULL);
    CHECK(refused_with(apply_plan(), "path-occupied"));
    CHECK(file_holds(at("folder/work.txt"), "work"));

    plan_start();
    plan_add(NAULA_MAKE_LINK, at("file"), at("repos/" HEX), NULL);
    CHECK(refused_with(apply_plan(), "path-occupied"));
    CHECK(file_holds(at("file"), "a file"));

    plan_start();
    plan_add(NAULA_MAKE_LINK, at("foreign"), at("repos/" HEX), NULL);
    CHECK(refused_with(apply_plan(), "path-occupied"));
    CHECK(links_to(at("foreign"), at("repos/bbbbbbbbbbbb")));
    CHECK(!is_recorded(at("foreign"), NULL));

    plan_start();
    plan_add(NAULA_MAKE_LINK, at("recorded"), at("repos/" HEX), NULL);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(links_to(at("recorded"), at("repos/" HEX)));
    CHECK(is_recorded(at("recorded"), at("repos/" HEX)));
    CHECK(file_holds(at("repos/bbbbbbbbbbbb/README.md"), "old"));
    finish("relink");
}

static void the_record_holds_a_link_only_once_it_is_made_and_until_it_is_removed(void) {
    fresh("record");
    make_folder(at("repos"));
    make_checkout(at("repos/" HEX), "checkout");
    plan_start();
    plan_add(NAULA_MAKE_LINK, at("name"), at("repos/" HEX), NULL);
    naula_apply_test_stop_at(2);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    CHECK(kind_at(at("name")) == 0);
    CHECK(!is_recorded(at("name"), NULL));

    fresh("record");
    make_folder(at("repos"));
    make_checkout(at("repos/" HEX), "checkout");
    naula_apply_test_stop_at(4);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    CHECK(links_to(at("name"), at("repos/" HEX)));
    CHECK(!is_recorded(at("name"), NULL));
    char *journal_file = unfinished_journal();
    CHECK(resume(journal_file) == NAULA_OK);
    naula_memory_release(journal_file);
    CHECK(is_recorded(at("name"), at("repos/" HEX)));

    plan_start();
    plan_add(NAULA_MAKE_LINK, at("missing"), at("repos/cccccccccccc"), NULL);
    CHECK(refused_with(apply_plan(), "target-missing"));
    CHECK(!is_recorded(at("missing"), NULL));

    plan_start();
    plan_add(NAULA_REMOVE_LINK, at("name"), at("repos/" HEX), NULL);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(!is_recorded(at("name"), NULL));
    finish("record");
}

static void the_record_is_refused_when_it_or_the_root_is_a_link(void) {
    fresh("record-link");
    char real_root[PATH_SIZE];
    compose(real_root, root, NULL);
    char linked_root[PATH_SIZE];
    compose(linked_root, base, "/record-link/linked", NULL);
    make_link(linked_root, real_root);
    compose(root, linked_root, NULL);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "root-is-link"));
    naula_layout_links scanned;
    CHECK(naula_layout_links_scan(root, &scanned, &refusal) == NAULA_REFUSED);
    compose(root, real_root, NULL);
    CHECK(kind_at(at("org")) == 0);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);

    char elsewhere[PATH_SIZE];
    compose(elsewhere, base, "/record-link/elsewhere", NULL);
    make_folder(elsewhere);
    make_link(at(".naula-journal"), elsewhere);
    CHECK(refused_with(apply_plan(), "record-is-link"));
    CHECK(naula_layout_links_scan(root, &scanned, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "record-is-link", "a journal folder that is a link");
    unlink_link(at(".naula-journal"));

    make_folder(at(".naula-journal"));
    make_link(at(".naula-journal/links.json"), elsewhere);
    CHECK(refused_with(apply_plan(), "record-is-link"));
    CHECK(naula_layout_links_scan(root, &scanned, &refusal) == NAULA_REFUSED);
    unlink_link(at(".naula-journal/links.json"));
    CHECK(kind_at(at("org")) == 0);

    make_link(at(".naula.json"), elsewhere);
    naula_root_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    CHECK(naula_root_file_read(root, &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "record-is-link", "a root file that is a link");
    finish("record-link");
}

static const naula_layout_link *scanned_at(const naula_layout_links *links, const char *path) {
    for (size_t index = 0; index < links->count; index++) {
        if (apply_same_path(links->links[index].path, path)) {
            return &links->links[index];
        }
    }
    return NULL;
}

static void a_scanned_link_is_made_by_naula_only_while_it_points_at_the_recorded_target(void) {
    fresh("scan");
    make_folder(at("repos"));
    make_checkout(at("repos/" HEX), "one");
    make_checkout(at("repos/bbbbbbbbbbbb"), "two");
    make_link(at("repos/" HEX "/inside"), at("repos/bbbbbbbbbbbb"));
    make_folder(at("tools"));
    plan_start();
    plan_add(NAULA_MAKE_LINK, at("tools/naula"), at("repos/" HEX), NULL);
    CHECK(apply_plan() == NAULA_OK);
    make_link(at("tools/hand"), at("repos/" HEX));

    naula_layout_links scanned;
    CHECK(naula_layout_links_scan(root, &scanned, &refusal) == NAULA_OK);
    const naula_layout_link *made = scanned_at(&scanned, at("tools/naula"));
    const naula_layout_link *hand = scanned_at(&scanned, at("tools/hand"));
    CHECK(made != NULL && made->made_by_naula == 1);
    CHECK(made != NULL && apply_same_target(made->target, at("repos/" HEX)));
    CHECK(hand != NULL && hand->made_by_naula == 0);
    CHECK(scanned_at(&scanned, at("repos/" HEX "/inside")) == NULL);
    CHECK(scanned.count == 2);
    naula_layout_links_release(&scanned);

    unlink_link(at("tools/naula"));
    make_link(at("tools/naula"), at("repos/bbbbbbbbbbbb"));
    CHECK(naula_layout_links_scan(root, &scanned, &refusal) == NAULA_OK);
    made = scanned_at(&scanned, at("tools/naula"));
    CHECK(made != NULL && made->made_by_naula == 0);
    naula_layout_links_release(&scanned);
    finish("scan");
}

static int a_journal_holds(const char *first, const char *second) {
    char folder[PATH_SIZE];
    compose(folder, root, "/.naula-journal", NULL);
    names found = list_names(folder);
    int holds = 0;
    for (size_t index = 0; index < found.count && !holds; index++) {
        char path[PATH_SIZE];
        compose(path, folder, "/", found.items[index], NULL);
        char *text = read_text(path);
        holds = text != NULL && strstr(text, first) != NULL && strstr(text, second) != NULL;
        free(text);
    }
    release_names(&found);
    return holds;
}

static void a_vanished_recorded_link_is_forgotten_by_the_scan(void) {
    fresh("vanished");
    make_folder(at("repos"));
    make_checkout(at("repos/" HEX), "one");
    make_folder(at("tools"));
    plan_start();
    plan_add(NAULA_MAKE_LINK, at("tools/naula"), at("repos/" HEX), NULL);
    CHECK(apply_plan() == NAULA_OK);
    unlink_link(at("tools/naula"));
    CHECK(is_recorded(at("tools/naula"), NULL));

    naula_layout_links scanned;
    CHECK(naula_layout_links_scan(root, &scanned, &refusal) == NAULA_OK);
    CHECK(scanned.count == 0);
    naula_layout_links_release(&scanned);
    CHECK(!is_recorded(at("tools/naula"), NULL));
    CHECK(a_journal_holds("\"state\":\"forgotten\"", at("tools/naula")));
    CHECK(kind_at(at(".naula-journal/lock")) == 0);

    make_link(at("tools/naula"), at("repos/" HEX));
    CHECK(naula_layout_links_scan(root, &scanned, &refusal) == NAULA_OK);
    const naula_layout_link *hand = scanned_at(&scanned, at("tools/naula"));
    CHECK(hand != NULL && hand->made_by_naula == 0);
    naula_layout_links_release(&scanned);
    finish("vanished");
}

static int hex_digit(char character) {
    return character >= 'a' ? character - 'a' + 10 : character - '0';
}

static char *previous_in_journal(const char *journal_file) {
    char *text = read_text(journal_file);
    char *found = NULL;
    for (char *line = text; line != NULL && *line != '\0' && found == NULL;) {
        char *end = strchr(line, '\n');
        size_t length = end == NULL ? strlen(line) : (size_t)(end - line);
        cJSON *json = NULL;
        const char *reason = NULL;
        if (naula_json_parse((const uint8_t *)line, length, &json, &reason) == NAULA_OK) {
            const cJSON *previous = cJSON_GetObjectItemCaseSensitive(json, "previous");
            if (cJSON_IsString(previous)) {
                size_t hex_length = strlen(previous->valuestring);
                found = malloc(hex_length / 2 + 1);
                for (size_t index = 0; index < hex_length / 2; index++) {
                    found[index] = (char)(hex_digit(previous->valuestring[index * 2]) * 16 +
                                          hex_digit(previous->valuestring[index * 2 + 1]));
                }
                found[hex_length / 2] = '\0';
            }
        }
        cJSON_Delete(json);
        line = end == NULL ? NULL : end + 1;
    }
    free(text);
    return found;
}

static char *only_journal(void) {
    char folder[PATH_SIZE];
    compose(folder, root, "/.naula-journal", NULL);
    names found = list_names(folder);
    char *path = NULL;
    for (size_t index = 0; index < found.count; index++) {
        size_t length = strlen(found.items[index]);
        if (length > 6 && strcmp(found.items[index] + length - 6, ".jsonl") == 0) {
            path = malloc(PATH_SIZE);
            compose(path, folder, "/", found.items[index], NULL);
        }
    }
    release_names(&found);
    return path;
}

static naula_status apply_rules_text(const char *text, int is_dry) {
    naula_apply_options options = options_for(banks);
    options.dry_run = is_dry;
    plan_start();
    plan_add(NAULA_WRITE_FILE, at("CLAUDE.md"), NULL, text);
    return naula_layout_apply(&plans.plan, &options, &refusal);
}

static void a_text_naula_wrote_is_replaced_and_kept_in_the_journal(void) {
    fresh("overwrite");
    CHECK(apply_rules_text("@old/RULES.md\n", 0) == NAULA_OK);
    CHECK(apply_rules_text("@docs/RULES.md\n", 0) == NAULA_OK);
    CHECK(file_holds(at("CLAUDE.md"), "@docs/RULES.md\n"));
    char *journal_file = only_journal();
    char *previous = journal_file == NULL ? NULL : previous_in_journal(journal_file);
    CHECK(previous != NULL && strcmp(previous, "@old/RULES.md\n") == 0);
    free(previous);
    free(journal_file);
    finish("overwrite");
}

static void a_text_somebody_wrote_is_never_replaced(void) {
    static const char *const OWN_TEXTS[] = {"hand written\nrules kept here\n", "@my/RULES.md\n", "",
                                            "@old/RULES.md\nmore\n"};
    for (size_t index = 0; index < sizeof OWN_TEXTS / sizeof OWN_TEXTS[0]; index++) {
        fresh("own-text");
        CHECK(apply_rules_text("@old/RULES.md\n", 0) == NAULA_OK);
        write_text(at("CLAUDE.md"), OWN_TEXTS[index]);
        for (int is_dry = 1; is_dry >= 0; is_dry--) {
            CHECK(refused_with(apply_rules_text("@docs/RULES.md\n", is_dry), "file-edited"));
            CHECK(strstr(refusal.detail, "CLAUDE.md") != NULL);
        }
        CHECK(file_holds(at("CLAUDE.md"), OWN_TEXTS[index]));
        CHECK(unfinished_journal() == NULL);
        finish("own-text");
    }
}

/** An org folder all is taken out of: a clone that moves and the import; with `text` in place of the import. */
static void plan_a_left_folder(const char *text) {
    fresh("left-folder");
    make_folder(at("left"));
    make_folder(at("left/repos"));
    make_folder(at("repos"));
    make_checkout(at("left/repos/" HEX), "checkout");
    write_text(at("left/CLAUDE.md"), text);
    make_folder(at("apps"));
    make_folder(at("apps/web"));
    make_link(at("apps/web/name"), at("repos"));
    record_link(at("apps/web/name"), at("repos"));
    plan_start();
    plan_add(NAULA_REMOVE_LINK, at("apps/web/name"), at("repos"), NULL);
    plan_add(NAULA_MOVE_CHECKOUT, at("left/repos/" HEX), at("repos/" HEX), NULL);
    plan_add(NAULA_REMOVE_FILE, at("left/CLAUDE.md"), NULL, "@docs/RULES.md\n");
    plan_add(NAULA_REMOVE_FOLDER, at("left/repos"), NULL, NULL);
    plan_add(NAULA_REMOVE_FOLDER, at("left"), NULL, NULL);
}

static void a_file_is_removed_only_while_it_holds_what_the_plan_names(void) {
    plan_a_left_folder("@docs/RULES.md\n");
    expect_told_and_done(5);
    CHECK(kind_at(at("left")) == 0);
    plan_a_left_folder("edited\n");
    expect_told_and_done(3);
    CHECK(file_holds(at("left/CLAUDE.md"), "edited\n") && kind_at(at("left/repos")) == 0);
    plan_start();
    plan_add(NAULA_REMOVE_FILE, at("left/CLAUDE.md"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    finish("left-folder");
}

static void a_write_through_a_link_at_the_file_is_refused(void) {
    fresh("file-link");
    make_folder(at("elsewhere"));
    make_link(at("CLAUDE.md"), at("elsewhere"));
    plan_start();
    plan_add(NAULA_WRITE_FILE, at("CLAUDE.md"), NULL, "@docs/RULES.md\n");
    CHECK(refused_with(apply_plan(), "through-link"));
    CHECK(links_to(at("CLAUDE.md"), at("elsewhere")));
    finish("file-link");
}

static void a_step_outside_the_root_or_on_naulas_files_is_refused(void) {
    fresh("outside");
    char outside[PATH_SIZE];
    compose(outside, base, "/outside/elsewhere", NULL);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, outside, NULL, NULL);
    CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    CHECK(kind_at(outside) == 0);
    plan_start();
    plan_add(NAULA_WRITE_FILE, at(".naula-journal/links.json"), NULL, "{\"links\":[]}");
    CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, root, NULL, NULL);
    CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("a/../b"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    CHECK(kind_at(at(".naula-journal")) == 0);
    finish("outside");
}

static void dry_run_changes_nothing(void) {
    fresh("dry");
    make_checkout(at("old"), "checkout");
    char *before = snapshot("dry");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("repos"), NULL, NULL);
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("repos/" HEX), NULL);
    plan_add(NAULA_WRITE_FILE, at("CLAUDE.md"), NULL, "new");
    plan_add(NAULA_MAKE_LINK, at("docs"), at("repos/" HEX), NULL);
    naula_apply_options options = options_for(banks);
    options.dry_run = 1;
    options.report = count_reports;
    reported_steps = 0;
    CHECK(naula_layout_apply(&plans.plan, &options, &refusal) == NAULA_OK);
    CHECK(reported_steps == 4);
    char *after = snapshot("dry");
    CHECK(strcmp(before, after) == 0);
    CHECK(kind_at(at(".naula-journal")) == 0);
    free(before);
    free(after);
    finish("dry");
}

static naula_place place(uint64_t number) {
    naula_place made;
    memset(&made, 0, sizeof made);
    made.size = sizeof made;
    made.kind = NAULA_HOME_PROVIDER;
    made.provider = "github";
    made.number = number;
    return made;
}

/** A root file holding `extra` orgs, read into a struct of the first shape, is answered within it. */
static void expect_first_shape_read_within(const char *folder) {
    size_t first = offsetof(naula_root_file, extra_count) + sizeof ((naula_root_file *)0)->extra_count;
    size_t guard = sizeof(naula_root_file) - first + 64;
    unsigned char *block = malloc(first + guard);
    CHECK(block != NULL);
    if (block == NULL) {
        return;
    }
    memset(block, 0, first);
    memset(block + first, 0xAB, guard);
    naula_root_file *file = (naula_root_file *)block;
    file->size = (uint32_t)first;
    CHECK(naula_root_file_read(folder, file, &refusal) == NAULA_OK);
    CHECK(file->size == first && file->extra_count == 2);
    naula_root_file_release(file);
    size_t written = 0;
    for (size_t index = first; index < first + guard; index++) {
        written += block[index] != 0xAB;
    }
    if (written != 0) {
        fprintf(stderr, "a first-shape root file had %zu bytes touched past its end\n", written);
        check_failures++;
    }
    free(block);
}

static void root_file_round_trips(void) {
    fresh("root-file");
    naula_place top_place = place(1472199689);
    naula_place added_places[] = {place(7), place(8)};
    naula_place extra_place = place(42);
    naula_reference added[2];
    memset(added, 0, sizeof added);
    added[0].size = sizeof added[0];
    added[0].id = "git:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    added[0].at = &added_places[0];
    added[0].at_count = 2;
    added[1].size = sizeof added[1];
    added[1].url = "https://example.com/org/docs.git";
    naula_reference extra[2];
    memset(extra, 0, sizeof extra);
    extra[0].size = sizeof extra[0];
    extra[0].id = "git:cccccccccccccccccccccccccccccccccccccccc";
    extra[0].at = &extra_place;
    extra[0].at_count = 1;
    extra[1].size = sizeof extra[1];
    extra[1].url = "https://example.com/fork.git";
    char *dropped[] = {"pinaxis"};
    char *extra_orgs[] = {"slimefun", NULL};
    naula_root_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    file.top.size = sizeof file.top;
    file.top.id = "git:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    file.top.at = &top_place;
    file.top.at_count = 1;
    file.added = added;
    file.added_count = 2;
    file.dropped = dropped;
    file.dropped_count = 1;
    file.extra = extra;
    file.extra_count = 2;
    file.extra_orgs = extra_orgs;

    naula_root_file read;
    memset(&read, 0, sizeof read);
    read.size = sizeof read;
    CHECK(naula_root_file_read(root, &read, &refusal) == NAULA_NOT_FOUND);
    CHECK(naula_root_file_write(root, &file, &refusal) == NAULA_OK);
    char *first = read_text(at(".naula.json"));
    CHECK(naula_root_file_read(root, &read, &refusal) == NAULA_OK);
    check_text(read.top.id, file.top.id, "top id");
    CHECK(read.top.at_count == 1 && read.top.at[0].number == 1472199689);
    CHECK(read.added_count == 2);
    CHECK(read.added_count == 2 && read.added[0].at_count == 2 && read.added[0].at[1].number == 8);
    CHECK(read.added_count == 2 && read.added[1].url != NULL &&
          strcmp(read.added[1].url, "https://example.com/org/docs.git") == 0);
    CHECK(read.dropped_count == 1 && strcmp(read.dropped[0], "pinaxis") == 0);
    CHECK(read.extra_count == 2 && read.extra_orgs[0] != NULL && strcmp(read.extra_orgs[0], "slimefun") == 0);
    CHECK(read.extra_count == 2 && read.extra_orgs[1] == NULL);
    CHECK(naula_root_file_write(root, &read, &refusal) == NAULA_OK);
    char *second = read_text(at(".naula.json"));
    CHECK(first != NULL && second != NULL && strcmp(first, second) == 0);
    expect_first_shape_read_within(root);
    naula_root_file_release(&read);
    free(first);
    free(second);

    file.size = (uint32_t)(offsetof(naula_root_file, extra_count) + sizeof file.extra_count);
    CHECK(naula_root_file_write(root, &file, &refusal) == NAULA_OK);
    char *first_shape = read_text(at(".naula.json"));
    if (first_shape == NULL || strstr(first_shape, "slimefun") != NULL) {
        fprintf(stderr, "a root file of the first shape was read past its end: %s\n", first_shape);
        check_failures++;
    }
    free(first_shape);

    write_text(at(".naula.json"), "{\"top\":{\"id\":\"git:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"at\":[\"github:1\"]},"
                                  "\"claims\":[]}");
    CHECK(naula_root_file_read(root, &read, &refusal) == NAULA_REFUSED);
    finish("root-file");
}

static void root_file_keeps_quiet(void) {
    fresh("root-file-quiet");
    write_text(at(".naula.json"), "{\"top\":{\"id\":\"git:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"at\":[\"github:1\"]},\"quiet\":[\"intisy/archived\",\".backup\",\"old things\"]}");
    naula_root_file read;
    memset(&read, 0, sizeof read);
    read.size = sizeof read;
    CHECK(naula_root_file_read(root, &read, &refusal) == NAULA_OK);
    CHECK(read.quiet_count == 3);
    CHECK(naula_root_file_write(root, &read, &refusal) == NAULA_OK);
    naula_root_file_release(&read);
    CHECK(naula_root_file_read(root, &read, &refusal) == NAULA_OK);
    CHECK(read.quiet_count == 3);
    if (read.quiet_count == 3) {
        check_text(read.quiet[0], "intisy/archived", "the first quiet folder");
        check_text(read.quiet[1], ".backup", "the second quiet folder");
        check_text(read.quiet[2], "old things", "a quiet folder with a space");
    }
    naula_root_file_release(&read);
    read.size = (uint32_t)(offsetof(naula_root_file, extra_orgs) + sizeof read.extra_orgs);
    CHECK(naula_root_file_read(root, &read, &refusal) == NAULA_OK);
    CHECK(read.quiet == NULL && read.quiet_count == 0);
    naula_root_file_release(&read);
    finish("root-file-quiet");
}

static void root_file_refuses_a_quiet_outside_the_root(void) {
    fresh("root-file-quiet-refused");
    const char *refused[] = {"\"\"",        "\"/a\"",   "\"C:/a\"", "\"../a\"", "\"a/../b\"",
                             "\"a//b\"", "\"a\\\\b\"", "\"a/\"",   "\".\"",    "1"};
    for (size_t index = 0; index < sizeof refused / sizeof refused[0]; index++) {
        char text[256];
        snprintf(text, sizeof text, "{\"quiet\":[%s]}", refused[index]);
        write_text(at(".naula.json"), text);
        char **quiet = NULL;
        size_t count = 0;
        if (!refused_with(naula_root_quiet_read(root, &quiet, &count, &refusal), "repo-file-invalid")) {
            fprintf(stderr, "quiet %s was not refused as repo-file-invalid\n", refused[index]);
            check_failures++;
        }
        naula_root_quiet_release(quiet, count);
    }
    finish("root-file-quiet-refused");
}

static void quiet_alone_is_read_only_as_quiet(void) {
    fresh("root-file-quiet-alone");
    char **quiet = NULL;
    size_t count = 7;
    CHECK(naula_root_quiet_read(root, &quiet, &count, &refusal) == NAULA_OK);
    CHECK(quiet == NULL && count == 0);
    write_text(at(".naula.json"), "{\"quiet\":[\"a\"]}");
    CHECK(naula_root_quiet_read(root, &quiet, &count, &refusal) == NAULA_OK);
    CHECK(count == 1 && quiet != NULL && strcmp(quiet[0], "a") == 0);
    naula_root_quiet_release(quiet, count);
    naula_root_file read;
    memset(&read, 0, sizeof read);
    read.size = sizeof read;
    CHECK(refused_with(naula_root_file_read(root, &read, &refusal), "no-top-org"));
    CHECK(refusal.fix != NULL && strstr(refusal.fix, "naula init") != NULL);
    write_text(at(".naula.json"), "{}");
    CHECK(refused_with(naula_root_file_read(root, &read, &refusal), "repo-file-invalid"));
    CHECK(refused_with(naula_root_quiet_read(root, &quiet, &count, &refusal), "repo-file-invalid"));
    finish("root-file-quiet-alone");
}

#define TOP "\"top\":{\"id\":\"git:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"at\":[\"github:1\"]}"
#define FIRST_ID "git:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"

static void write_rules(const char *rules) {
    char text[2048];
    snprintf(text, sizeof text, "{" TOP ",\"folders\":%s}", rules);
    write_text(at(".naula.json"), text);
}

static naula_root_file unread_root_file(void) {
    naula_root_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    return file;
}

static void root_file_keeps_the_folder_rules(void) {
    fresh("root-file-folders");
    write_rules("[{\"repo\":{\"" FIRST_ID "\":\"rootflow\"},\"folder\":\"apps\"},"
                "{\"org\":\"acme\",\"name\":\"*-plugin\",\"language\":\"C\",\"topic\":\"library\",\"fork\":true,"
                "\"archived\":false,\"folder\":\"libs/c\",\"download\":false}]");
    naula_root_file file = unread_root_file();
    CHECK(naula_root_file_read(root, &file, &refusal) == NAULA_OK);
    CHECK(naula_root_file_write(root, &file, &refusal) == NAULA_OK);
    naula_root_file_release(&file);
    CHECK(naula_root_file_read(root, &file, &refusal) == NAULA_OK);
    CHECK(file.folder_count == 2);
    if (file.folder_count == 2) {
        const naula_folder_rule *list = &file.folders[0];
        const naula_folder_rule *rule = &file.folders[1];
        CHECK(list->repo_count == 1 && strcmp(list->repo_ids[0], FIRST_ID) == 0);
        CHECK(list->repo_count == 1 && strcmp(list->repo_names[0], "rootflow") == 0);
        check_text(list->folder, "apps", "the folder of the list");
        CHECK(list->download == NAULA_RULE_SILENT && list->org == NULL && list->fork == NAULA_RULE_SILENT);
        check_text(rule->org, "acme", "the org");
        check_text(rule->name, "*-plugin", "the name");
        check_text(rule->language, "C", "the language");
        check_text(rule->topic, "library", "the topic");
        check_text(rule->folder, "libs/c", "the folder");
        CHECK(rule->fork == NAULA_RULE_YES && rule->archived == NAULA_RULE_NO && rule->download == NAULA_RULE_NO);
    }
    naula_root_file_release(&file);
    file.size = (uint32_t)(offsetof(naula_root_file, quiet_count) + sizeof file.quiet_count);
    CHECK(naula_root_file_read(root, &file, &refusal) == NAULA_OK);
    CHECK(file.folders == NULL && file.folder_count == 0);
    naula_root_file_release(&file);
    finish("root-file-folders");
}

static void root_file_refuses_a_rule_it_cannot_follow(void) {
    static const char *const refused[] = {"{}",
                                          "[1]",
                                          "[{}]",
                                          "[{\"topic\":\"library\"}]",
                                          "[{\"folder\":\"\"}]",
                                          "[{\"folder\":true}]",
                                          "[{\"folder\":\"a\",\"topics\":\"library\"}]",
                                          "[{\"folder\":\"a\",\"topic\":[\"library\"]}]",
                                          "[{\"folder\":\"a\",\"fork\":\"yes\"}]",
                                          "[{\"download\":0}]",
                                          "[{\"folder\":\"a\",\"repo\":{}}]",
                                          "[{\"folder\":\"a\",\"repo\":[\"" FIRST_ID "\"]}]",
                                          "[{\"folder\":\"a\",\"repo\":{\"rootflow\":\"" FIRST_ID "\"}}]",
                                          "[{\"folder\":\"a\",\"repo\":{\"" FIRST_ID "\":1}}]"};
    fresh("root-file-folders-refused");
    for (size_t index = 0; index < sizeof refused / sizeof refused[0]; index++) {
        naula_root_file file = unread_root_file();
        write_rules(refused[index]);
        if (!refused_with(naula_root_file_read(root, &file, &refusal), "repo-file-invalid")) {
            fprintf(stderr, "folders %s was not refused as repo-file-invalid\n", refused[index]);
            check_failures++;
        }
    }
    finish("root-file-folders-refused");
}

static void root_file_with_rules_survives_every_failed_allocation(void) {
    fresh("root-file-folders-memory");
    write_rules("[{\"repo\":{\"" FIRST_ID "\":\"rootflow\"},\"topic\":\"library\",\"folder\":\"apps\"}]");
    naula_status status = NAULA_OUT_OF_MEMORY;
    uint64_t before = naula_memory_live_blocks();
    for (uint64_t attempt = 1; status == NAULA_OUT_OF_MEMORY; attempt++) {
        naula_root_file file = unread_root_file();
        naula_memory_fail_at(attempt);
        status = naula_root_file_read(root, &file, &refusal);
        if (status == NAULA_OK) {
            status = naula_root_file_write(root, &file, &refusal);
        }
        naula_memory_fail_at(0);
        naula_root_file_release(&file);
        CHECK(naula_memory_live_blocks() == before);
    }
    CHECK(status == NAULA_OK);
    finish("root-file-folders-memory");
}

/**
 * A CLAUDE.md an earlier run wrote, with its journal. The run is made once and its files are put back after that, since
 * the scene is laid out for every boundary and allocation and each run waits for the disk.
 */
static void leave_an_earlier_run(void) {
    static char journal_file[PATH_SIZE];
    static char *journal = NULL;
    if (journal == NULL) {
        CHECK(apply_rules_text("@old/RULES.md\n", 0) == NAULA_OK);
        char *found = only_journal();
        CHECK(found != NULL);
        compose(journal_file, found, NULL);
        journal = read_text(found);
        free(found);
        return;
    }
    make_folder(at(".naula-journal"));
    write_text(journal_file, journal);
    write_text(at("CLAUDE.md"), "@old/RULES.md\n");
}

/** Everything a resumed run must converge on: a link and its folder removed, a move with its bank, a file, links. */
static void lay_out_the_crash_scene(void) {
    fresh("crash");
    make_checkout(at("old"), "moved checkout");
    make_folder(at("target-x"));
    make_folder(at("emptied"));
    make_link(at("emptied/stale"), at("target-x"));
    record_link(at("emptied/stale"), at("target-x"));
    leave_an_earlier_run();
    char bank[PATH_SIZE];
    compose(bank, bank_of(at("old")), NULL);
    make_folder(bank);
    char memory[PATH_SIZE];
    compose(memory, bank, "/MEMORY.md", NULL);
    write_text(memory, "remembered");
    make_link(at("other"), at("target-x"));
    record_link(at("other"), at("target-x"));
    write_text(at("left.md"), "@docs/RULES.md\n");
    plan_start();
    plan_add(NAULA_REMOVE_LINK, at("emptied/stale"), at("target-x"), NULL);
    plan_add(NAULA_REMOVE_FOLDER, at("emptied"), NULL, NULL);
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    plan_add(NAULA_MAKE_FOLDER, at("org/repos"), NULL, NULL);
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("org/repos/" HEX), NULL);
    plan_add(NAULA_WRITE_FILE, at("CLAUDE.md"), NULL, "@docs/RULES.md\n");
    plan_add(NAULA_MAKE_LINK, at("org/name"), at("org/repos/" HEX), NULL);
    plan_add(NAULA_MAKE_LINK, at("other"), at("org/repos/" HEX), NULL);
    plan_add(NAULA_REMOVE_FILE, at("left.md"), NULL, "@docs/RULES.md\n");
    plan_add(NAULA_REPORT, at("org/x"), NULL, "a note");
}

static void a_resume_after_a_crash_at_every_boundary_converges(void) {
    lay_out_the_crash_scene();
    naula_apply_test_stop_at(0);
    CHECK(apply_plan() == NAULA_OK);
    unsigned long boundaries = naula_apply_test_boundaries();
    char *expected = snapshot("crash");
    CHECK(strstr(expected, "link /root/org/name") != NULL);
    CHECK(strstr(expected, "/root/emptied") == NULL && strstr(expected, "left.md") == NULL);
    CHECK(boundaries > 20);
    for (unsigned long stop = 1; stop <= boundaries; stop++) {
        lay_out_the_crash_scene();
        naula_apply_test_stop_at(stop);
        naula_status stopped = apply_plan();
        after_a_simulated_crash();
        if (!refused_with(stopped, "test-stopped")) {
            check_failures++;
            continue;
        }
        char *journal_file = unfinished_journal();
        if (journal_file != NULL) {
            naula_status resumed = resume(journal_file);
            if (resumed != NAULA_OK) {
                fprintf(stderr, "resume after boundary %lu: %s %s\n", stop, refusal.code, refusal.detail);
                check_failures++;
            }
            naula_memory_release(journal_file);
        }
        char *converged = snapshot("crash");
        if (strcmp(converged, expected) != 0) {
            fprintf(stderr, "after a crash at boundary %lu the disk differs:\n%s\nexpected:\n%s\n", stop, converged,
                    expected);
            check_failures++;
        }
        CHECK(unfinished_journal() == NULL);
        free(converged);
    }
    free(expected);
    finish("crash");
}

/**
 * Fails each allocation of a run in turn. A failed run leaves no block live and the disk either untouched or
 * journalled, so the next run, a resume when the journal is unfinished, converges on the uninterrupted layout. An
 * allocation failing while the lock is released leaves the lock naming this process, which the next run reports.
 */
static void survives_every_allocation_failure(void) {
    lay_out_the_crash_scene();
    naula_memory_fail_at(0);
    CHECK(apply_plan() == NAULA_OK);
    uint64_t attempts = naula_memory_attempts();
    char *expected = snapshot("crash");
    CHECK(attempts > 100);
    for (uint64_t failing = 1; failing <= attempts; failing++) {
        lay_out_the_crash_scene();
        uint64_t live_before = naula_memory_live_blocks();
        naula_memory_fail_at(failing);
        naula_status status = apply_plan();
        naula_memory_fail_at(0);
        if (naula_memory_live_blocks() != live_before) {
            fprintf(stderr, "allocation %llu failed: %llu blocks left live\n", (unsigned long long)failing,
                    (unsigned long long)(naula_memory_live_blocks() - live_before));
            check_failures++;
        }
        if (status != NAULA_OUT_OF_MEMORY) {
            fprintf(stderr, "allocation %llu failed: status %d %s %s\n", (unsigned long long)failing, (int)status,
                    refusal.code, refusal.detail);
            check_failures++;
            continue;
        }
        if (kind_at(at(".naula-journal/lock")) != 0) {
            char held[32];
            snprintf(held, sizeof held, "%lu\n", own_process_id());
            CHECK(file_holds(at(".naula-journal/lock"), held));
            remove_tree(at(".naula-journal/lock"));
        }
        char *journal_file = unfinished_journal();
        naula_status converged = journal_file != NULL ? resume(journal_file) : apply_plan();
        naula_memory_release(journal_file);
        if (converged != NAULA_OK) {
            fprintf(stderr, "after allocation %llu failed the next run answered %d %s %s\n",
                    (unsigned long long)failing, (int)converged, refusal.code, refusal.detail);
            check_failures++;
        }
        char *state = snapshot("crash");
        if (strcmp(state, expected) != 0) {
            fprintf(stderr, "after allocation %llu failed the disk differs:\n%s\n", (unsigned long long)failing,
                    state);
            check_failures++;
        }
        free(state);
    }
    free(expected);
    finish("crash");
}

static void a_journal_elsewhere_or_for_another_root_is_refused(void) {
    fresh("journal-place");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    naula_apply_test_stop_at(2);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    char *journal_file = unfinished_journal();
    char *text = journal_file == NULL ? NULL : read_text(journal_file);
    char copy[PATH_SIZE];
    compose(copy, base, "/journal-place/copy.jsonl", NULL);
    if (text != NULL) {
        write_text(copy, text);
    }
    CHECK(refused_with(resume(copy), "journal-elsewhere"));
    CHECK(kind_at(at("org")) == 0);
    free(text);
    naula_memory_release(journal_file);
    finish("journal-place");
}

static void a_root_another_naula_holds_is_refused(void) {
    fresh("locked");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    naula_apply_test_stop_at(2);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    naula_apply_test_stop_at(0);
    char *journal_file = unfinished_journal();
    CHECK(journal_file != NULL);
    char held[32];
    snprintf(held, sizeof held, "%lu\n", own_process_id());
    CHECK(file_holds(at(".naula-journal/lock"), held));
    CHECK(refused_with(apply_plan(), "root-locked"));
    CHECK(refused_with(resume(journal_file), "root-locked"));
    CHECK(kind_at(at("org")) == 0);
    CHECK(file_holds(at(".naula-journal/lock"), held));
    remove_tree(at(".naula-journal/lock"));
    CHECK(resume(journal_file) == NAULA_OK);
    CHECK(kind_at(at("org")) == 1);
    CHECK(kind_at(at(".naula-journal/lock")) == 0);
    naula_memory_release(journal_file);

    plan_start();
    plan_add(NAULA_MAKE_LINK, at("name"), at("missing"), NULL);
    CHECK(refused_with(apply_plan(), "target-missing"));
    CHECK(kind_at(at(".naula-journal/lock")) == 0);
    finish("locked");
}

static void a_stale_lock_beside_an_unfinished_journal_is_never_taken(void) {
    fresh("stale-lock");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    naula_apply_test_stop_at(2);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    char *journal_file = unfinished_journal();
    write_lock(GONE_PROCESS_ID);
    CHECK(refused_with(apply_plan(), "stale-lock"));
    CHECK(strstr(refusal.detail, "2147480000") != NULL);
    CHECK(refusal.fix != NULL && strstr(refusal.fix, "remove") != NULL);
    CHECK(refused_with(resume(journal_file), "stale-lock"));
    CHECK(file_holds(at(".naula-journal/lock"), "2147480000\n"));
    CHECK(kind_at(at("org")) == 0);

    remove_tree(at(".naula-journal/lock"));
    make_folder(at("elsewhere"));
    make_link(at(".naula-journal/lock"), at("elsewhere"));
    CHECK(refused_with(apply_plan(), "record-is-link"));
    CHECK(refused_with(resume(journal_file), "record-is-link"));
    CHECK(kind_at(at("org")) == 0);
    naula_memory_release(journal_file);
    finish("stale-lock");
}

static void a_second_apply_waits_for_an_unfinished_journal(void) {
    fresh("unfinished");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    naula_apply_test_stop_at(3);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    char *journal_file = unfinished_journal();
    CHECK(journal_file != NULL);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("other"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "journal-unfinished"));
    CHECK(refusal.fix != NULL && strstr(refusal.fix, "naula sync") != NULL);
    CHECK(journal_file != NULL && strstr(refusal.detail, journal_file) != NULL);
    CHECK(kind_at(at("other")) == 0);
    CHECK(kind_at(at(".naula-journal/lock")) == 0);
    CHECK(resume(journal_file) == NAULA_OK);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(kind_at(at("other")) == 1);
    naula_memory_release(journal_file);
    finish("unfinished");
}

static void a_run_refused_before_any_change_leaves_nothing_to_resume(void) {
    fresh("stopped-clean");
    make_folder(at("repos"));
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    plan_add(NAULA_MAKE_LINK, at("name"), at("repos/" HEX), NULL);
    CHECK(refused_with(apply_plan(), "target-missing"));
    CHECK(unfinished_journal() == NULL);
    make_checkout(at("repos/" HEX), "now there");
    CHECK(apply_plan() == NAULA_OK);
    CHECK(links_to(at("name"), at("repos/" HEX)));
    finish("stopped-clean");
}

#define SWAP_ROUNDS 8

/**
 * A folder of the root moved aside and a link to a folder outside the root put in its place, once, the moment a disk
 * call reaches `point` with `trigger` as its name, or as its name's start when `prefix` is set.
 */
typedef struct folder_swap {
    char folder[PATH_SIZE];
    char moved_to[PATH_SIZE];
    char outside[PATH_SIZE];
    char trigger[PATH_SIZE];
    disk_test_point point;
    int prefix;
    int tried;
    int swapped_in;
} folder_swap;

static void swap_folder_for_link(disk_test_point point, const char *name, void *context) {
    folder_swap *swap = context;
    size_t length = strlen(swap->trigger);
    int matches = swap->prefix ? strncmp(name, swap->trigger, length) == 0 : strcmp(name, swap->trigger) == 0;
    if (swap->tried || point != swap->point || !matches) {
        return;
    }
    swap->tried = 1;
#ifdef _WIN32
    int moved = MoveFileA(swap->folder, swap->moved_to) != 0;
#else
    int moved = rename(swap->folder, swap->moved_to) == 0;
#endif
    swap->swapped_in = moved && link_made(swap->folder, swap->outside);
}

static void prepare_swap(folder_swap *swap, const char *folder, const char *moved_to, const char *outside,
                         disk_test_point point, const char *trigger, int prefix) {
    memset(swap, 0, sizeof *swap);
    compose(swap->folder, folder, NULL);
    compose(swap->moved_to, moved_to, NULL);
    compose(swap->outside, outside, NULL);
    compose(swap->trigger, trigger, NULL);
    swap->point = point;
    swap->prefix = prefix;
}

/**
 * Another process renames a subfolder of the clone away after the removal judged it a real folder and before it opens
 * it, and puts a link to a folder outside the root in its place. The outside folder must come through byte for byte,
 * whether the removal then finishes or refuses.
 */
static void removing_a_clone_never_follows_a_folder_swapped_for_a_link_while_it_runs(void) {
    char outside[PATH_SIZE];
    char keep[PATH_SIZE];
    char moved_to[PATH_SIZE];
    compose(outside, base, "/swap-outside", NULL);
    compose(keep, outside, "/keep.txt", NULL);
    remove_tree(outside);
    make_folder(outside);
    write_text(keep, "must survive");
    char *before = snapshot("swap-outside");
    fresh("swap");
    make_checkout(at("victim"), "victim");
    make_folder(at("victim/z"));
    write_text(at("victim/z/z.txt"), "z");
    compose(moved_to, base, "/swap/z-moved", NULL);
    folder_swap swap;
    prepare_swap(&swap, at("victim/z"), moved_to, outside, DISK_TEST_BEFORE_ENTRY_OPEN, "z", 0);
    naula_disk_test_hook(swap_folder_for_link, &swap);
    naula_status status = remove_below("victim");
    naula_disk_test_hook(NULL, NULL);
    CHECK(swap.swapped_in);
    CHECK(status == NAULA_OK || status == NAULA_REFUSED);
    char *after = snapshot("swap-outside");
    if (strcmp(before, after) != 0) {
        fprintf(stderr, "the folder outside the root changed:\n%s\n", after);
        check_failures++;
    }
    free(after);
    free(before);
    if (kind_at(at("victim/z")) == 3) {
        unlink_link(at("victim/z"));
    }
    finish("swap");
    remove_tree(outside);
}

typedef enum swapped_change {
    CHANGE_FOLDER_MAKE,
    CHANGE_FILE_REPLACE,
    CHANGE_LINK_MAKE,
    CHANGE_LINK_REMOVE,
    CHANGE_MOVE_FROM,
    CHANGE_MOVE_TO,
    CHANGE_OWNED_FILE,
    CHANGE_APPENDER,
    CHANGE_FILE_REMOVE,
    CHANGE_FILE_REMOVE_IF_HOLDING,
    CHANGE_COUNT
} swapped_change;

static const char *const CHANGE_NAMES[CHANGE_COUNT] = {"folder make", "file replace", "link make",
                                                       "link remove", "move from",    "move to",
                                                       "owned file",  "appender",     "file remove",
                                                       "file remove if holding"};

static naula_status make_change(swapped_change change, unsigned long *error) {
    int held = 0;
    int holding = 0;
    int exists = 0;
    disk_owned_file *owned = NULL;
    disk_appender *appender = NULL;
    naula_status status = NAULA_OK;
    switch (change) {
    case CHANGE_OWNED_FILE:
        status = disk_owned_file_create(root, "org/lock", (const uint8_t *)"1\n", 2, &exists, &owned, error);
        disk_owned_file_abandon(owned);
        return status;
    case CHANGE_APPENDER:
        status = disk_appender_open(root, "org/journal.txt", 1, &appender, error);
        disk_appender_close(appender);
        return status;
    case CHANGE_FOLDER_MAKE:
        return disk_folder_make(root, "org/made", DISK_FOR_PLAN_STEP, error);
    case CHANGE_FILE_REPLACE:
        return disk_file_replace(root, "org/file.txt", (const uint8_t *)"new", 3, DISK_FOR_PLAN_STEP, error);
    case CHANGE_LINK_MAKE:
        return disk_link_make(root, "org/made-link", at("repos"), DISK_FOR_PLAN_STEP, error);
    case CHANGE_LINK_REMOVE:
        return disk_link_remove(root, "org/link", DISK_FOR_PLAN_STEP, error);
    case CHANGE_FILE_REMOVE:
        return disk_file_remove(root, "org/file.txt", DISK_FOR_PLAN_STEP, error);
    case CHANGE_FILE_REMOVE_IF_HOLDING:
        return disk_file_remove_if_holding(root, "org/file.txt", (const uint8_t *)"old", 3, DISK_FOR_PLAN_STEP,
                                           &holding, error);
    case CHANGE_MOVE_FROM:
        return disk_move(root, "org/clone", "moved", DISK_FOR_PLAN_STEP, &held, error);
    default:
        return disk_move(root, "clone", "org/moved", DISK_FOR_PLAN_STEP, &held, error);
    }
}

/** What both `org` and the outside folder hold, so a change followed through the link shows in the outside one. */
static void lay_out_an_org(const char *folder) {
    char path[PATH_SIZE];
    make_folder(folder);
    compose(path, folder, "/clone", NULL);
    make_checkout(path, "clone");
    compose(path, folder, "/file.txt", NULL);
    write_text(path, "old");
    compose(path, folder, "/link", NULL);
    make_link(path, at("repos"));
}

/**
 * Every call that changes the disk walks from the root and acts by name in the folder it opened, so a folder above
 * the path swapped for a link after the caller checked it, the moment before the call walks, is refused, never
 * followed: nothing outside the root changes.
 */
static void every_change_refuses_a_folder_above_it_swapped_for_a_link(void) {
    char outside[PATH_SIZE];
    char moved_to[PATH_SIZE];
    for (int change = 0; change < CHANGE_COUNT; change++) {
        fresh("swap-change");
        make_folder(at("repos"));
        compose(outside, base, "/swap-change/outside-org", NULL);
        compose(moved_to, base, "/swap-change/org-moved", NULL);
        lay_out_an_org(outside);
        lay_out_an_org(at("org"));
        make_checkout(at("clone"), "inside");
        char *before = snapshot("swap-change/outside-org");
        folder_swap swap;
        prepare_swap(&swap, at("org"), moved_to, outside, DISK_TEST_BEFORE_WALK, "org/", 1);
        naula_disk_test_hook(swap_folder_for_link, &swap);
        unsigned long error = 0;
        naula_status status = make_change((swapped_change)change, &error);
        naula_disk_test_hook(NULL, NULL);
        char *after = snapshot("swap-change/outside-org");
        if (!swap.swapped_in || status != NAULA_REFUSED || strcmp(before, after) != 0 ||
            kind_at(at("moved")) != 0) {
            fprintf(stderr, "%s through a swapped link: swapped %d, status %d, outside now:\n%s\n",
                    CHANGE_NAMES[change], swap.swapped_in, (int)status, after);
            check_failures++;
        }
        free(before);
        free(after);
        if (kind_at(at("org")) == 3) {
            unlink_link(at("org"));
        }
        char link[PATH_SIZE];
        compose(link, outside, "/link", NULL);
        if (kind_at(link) == 3) {
            unlink_link(link);
        }
        compose(link, moved_to, "/link", NULL);
        if (kind_at(link) == 3) {
            unlink_link(link);
        }
        finish("swap-change");
    }
}

/** Removing a file removes a regular file and refuses a link to one, a folder, and a name with nothing there. */
static void removing_a_file_removes_only_a_regular_file(void) {
    fresh("file-remove");
    write_text(at("plain.txt"), "plain");
    write_text(at("target.txt"), "target");
    make_folder(at("folder"));
    make_link(at("folder-link"), at("folder"));
    unsigned long error = 0;
    CHECK(disk_file_remove(root, "plain.txt", DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    CHECK(kind_at(at("plain.txt")) == 0);
    CHECK(disk_file_remove(root, "folder", DISK_FOR_PLAN_STEP, &error) == NAULA_REFUSED);
    CHECK(kind_at(at("folder")) == 1);
    CHECK(disk_file_remove(root, "folder-link", DISK_FOR_PLAN_STEP, &error) == NAULA_REFUSED);
    CHECK(kind_at(at("folder-link")) == 3);
    CHECK(disk_file_remove(root, "missing.txt", DISK_FOR_PLAN_STEP, &error) == NAULA_NOT_FOUND);
    CHECK(kind_at(at("target.txt")) == 2);
    unlink_link(at("folder-link"));
    finish("file-remove");
}

/** A folder that is empty when naula looks may hold a clone a moment later, so the system itself refuses the rest. */
static void removing_a_folder_removes_only_an_empty_one(void) {
    fresh("folder-remove");
    make_folder(at("empty"));
    make_checkout(at("clone"), "work");
    make_folder(at("target"));
    make_link(at("link"), at("target"));
    write_text(at("file.txt"), "a file");
    unsigned long error = 0;
    CHECK(disk_folder_remove(root, "empty", DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    CHECK(kind_at(at("empty")) == 0);
    CHECK(disk_folder_remove(root, "clone", DISK_FOR_PLAN_STEP, &error) == NAULA_REFUSED);
    CHECK(file_holds(at("clone/README.md"), "work"));
    CHECK(disk_folder_remove(root, "link", DISK_FOR_PLAN_STEP, &error) == NAULA_REFUSED);
    CHECK(links_to(at("link"), at("target")));
    CHECK(disk_folder_remove(root, "file.txt", DISK_FOR_PLAN_STEP, &error) == NAULA_REFUSED);
    CHECK(file_holds(at("file.txt"), "a file"));
    unlink_link(at("link"));
    finish("folder-remove");
}

#define OLD_JOURNAL ".naula-journal/0000000001-20260101T000000Z.jsonl"

/** A journal of one step 6, which was the removal of a clone, ending with the lines `ending`. */
static void write_old_removal(const char *ending) {
    char text[PATH_SIZE * 2];
    make_folder(at(".naula-journal"));
    snprintf(text, sizeof text,
             "{\"journal\":1,\"root\":\"%s\",\"steps\":1}\n{\"step\":0,\"state\":\"planned\",\"kind\":6,\"path\":\"%s\"}\n"
             "{\"step\":0,\"state\":\"intended\"}\n%s",
             root, at("clone"), ending);
    write_text(at(OLD_JOURNAL), text);
}

static void a_step_that_removed_a_clone_is_refused(void) {
    fresh("old-removal");
    make_checkout(at("clone"), "work");
    plan_start();
    plan_add((naula_layout_step_kind)6, at("clone"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    write_old_removal("");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "journal-step-retired"));
    CHECK(strstr(refusal.detail, "0000000001-20260101T000000Z.jsonl") != NULL);
    CHECK(strstr(refusal.fix, "move the journal out of .naula-journal") != NULL);
    CHECK(strstr(refusal.fix, "naula sync") == NULL);
    CHECK(refused_with(resume(at(OLD_JOURNAL)), "journal-step-retired"));
    CHECK(file_holds(at("clone/README.md"), "work"));
    CHECK(kind_at(at("org")) == 0);
    finish("old-removal");
}

/** A root an earlier naula finished removing a clone in, or stopped cleanly before it, is laid out like any other. */
static void an_ended_journal_that_removed_a_clone_stops_nothing(void) {
    static const char *const endings[] = {"{\"step\":0,\"state\":\"done\"}\n{\"state\":\"finished\"}\n",
                                          "{\"step\":0,\"state\":\"refused\",\"code\":\"folder-held\"}\n{\"state\":\"stopped\"}\n"};
    for (size_t index = 0; index < 2; index++) {
        fresh("ended-removal");
        make_checkout(at("clone"), "work");
        write_old_removal(endings[index]);
        CHECK(unfinished_journal() == NULL);
        plan_start();
        plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
        CHECK(apply_plan() == NAULA_OK);
        CHECK(kind_at(at("org")) == 1);
        naula_status resumed = resume(at(OLD_JOURNAL));
        CHECK(index == 0 ? resumed == NAULA_OK : refused_with(resumed, "journal-stopped"));
        CHECK(file_holds(at("clone/README.md"), "work"));
        finish("ended-removal");
    }
}

/**
 * Removing a file while it holds given bytes removes it only when it holds exactly them, never one that holds more,
 * less or other bytes, and refuses a link to such a file and a folder.
 */
static void removing_a_file_holding_bytes_removes_only_an_exact_match(void) {
    fresh("file-remove-if");
    const char *const kept[] = {"other.txt", "longer.txt", "shorter.txt"};
    write_text(at("exact.txt"), "@docs/RULES.md\n");
    write_text(at("other.txt"), "@docs/OTHER.md\n");
    write_text(at("longer.txt"), "@docs/RULES.md\n\n");
    write_text(at("shorter.txt"), "@docs/RULES.md");
    make_folder(at("folder"));
    make_link(at("folder-link"), at("folder"));
    const uint8_t *generated = (const uint8_t *)"@docs/RULES.md\n";
    size_t length = strlen("@docs/RULES.md\n");
    unsigned long error = 0;
    int holding = 0;
    CHECK(disk_file_remove_if_holding(root, "exact.txt", generated, length, DISK_FOR_PLAN_STEP, &holding, &error) ==
          NAULA_OK);
    CHECK(holding && kind_at(at("exact.txt")) == 0);
    for (size_t index = 0; index < sizeof kept / sizeof kept[0]; index++) {
        holding = 1;
        CHECK(disk_file_remove_if_holding(root, kept[index], generated, length, DISK_FOR_PLAN_STEP, &holding,
                                          &error) == NAULA_OK);
        CHECK(!holding && kind_at(at(kept[index])) == 2);
    }
    CHECK(disk_file_remove_if_holding(root, "folder", generated, length, DISK_FOR_PLAN_STEP, &holding, &error) ==
          NAULA_REFUSED);
    CHECK(kind_at(at("folder")) == 1);
    CHECK(disk_file_remove_if_holding(root, "folder-link", generated, length, DISK_FOR_PLAN_STEP, &holding,
                                      &error) == NAULA_REFUSED);
    CHECK(kind_at(at("folder-link")) == 3);
    CHECK(disk_file_remove_if_holding(root, "missing.txt", generated, length, DISK_FOR_PLAN_STEP, &holding,
                                      &error) == NAULA_NOT_FOUND);
    unlink_link(at("folder-link"));
    finish("file-remove-if");
}

static void a_resumed_move_refused_after_its_checkout_moved_stays_unfinished(void) {
    fresh("resume-moved");
    make_folder(at("repos"));
    make_checkout(at("old"), "checkout");
    char old_bank[PATH_SIZE];
    char new_bank[PATH_SIZE];
    compose(old_bank, bank_of(at("old")), NULL);
    compose(new_bank, bank_of(at("repos/" HEX)), NULL);
    make_folder(old_bank);
    plan_start();
    plan_add(NAULA_MOVE_CHECKOUT, at("old"), at("repos/" HEX), NULL);
    naula_apply_test_stop_at(3);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    CHECK(kind_at(at("old")) == 0);
    CHECK(kind_at(at("repos/" HEX)) == 1);
    CHECK(kind_at(old_bank) == 1);
    make_folder(new_bank);
    char *journal_file = unfinished_journal();
    CHECK(journal_file != NULL);
    CHECK(refused_with(resume(journal_file), "memory-bank-exists"));
    char *still = unfinished_journal();
    CHECK(still != NULL);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("other"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "journal-unfinished"));
    remove_tree(new_bank);
    CHECK(journal_file != NULL && resume(journal_file) == NAULA_OK);
    CHECK(kind_at(old_bank) == 0);
    CHECK(kind_at(new_bank) == 1);
    naula_memory_release(journal_file);
    naula_memory_release(still);
    finish("resume-moved");
}

static void a_resumed_link_replacement_refused_after_the_old_link_went_stays_unfinished(void) {
    fresh("resume-relink");
    make_folder(at("repos"));
    make_checkout(at("repos/old"), "old");
    make_checkout(at("repos/new"), "new");
    make_link(at("name"), at("repos/old"));
    record_link(at("name"), at("repos/old"));
    plan_start();
    plan_add(NAULA_MAKE_LINK, at("name"), at("repos/new"), NULL);
    naula_apply_test_stop_at(3);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    CHECK(kind_at(at("name")) == 0);
    remove_tree(at("repos/new"));
    char *journal_file = unfinished_journal();
    CHECK(journal_file != NULL);
    CHECK(refused_with(resume(journal_file), "target-missing"));
    char *still = unfinished_journal();
    CHECK(still != NULL);
    naula_memory_release(journal_file);
    naula_memory_release(still);
    finish("resume-relink");
}

static void a_stopped_journal_is_never_resumed(void) {
    fresh("resume-stopped");
    make_folder(at("repos"));
    make_checkout(at("keep"), "work the newer layout keeps");
    plan_start();
    plan_add(NAULA_MAKE_LINK, at("name"), at("repos/" HEX), NULL);
    plan_add(NAULA_MOVE_CHECKOUT, at("keep"), at("repos/bbbbbbbbbbbb"), NULL);
    CHECK(refused_with(apply_plan(), "target-missing"));
    CHECK(unfinished_journal() == NULL);
    char *journal_file = only_journal();
    CHECK(journal_file != NULL);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    CHECK(apply_plan() == NAULA_OK);
    make_checkout(at("repos/" HEX), "later");
    CHECK(journal_file != NULL && refused_with(resume(journal_file), "journal-stopped"));
    CHECK(file_holds(at("keep/README.md"), "work the newer layout keeps"));
    CHECK(kind_at(at("name")) == 0);
    free(journal_file);
    finish("resume-stopped");
}

static void a_journal_a_newer_one_follows_is_never_resumed(void) {
    fresh("resume-superseded");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    naula_apply_test_stop_at(2);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    char *journal_file = unfinished_journal();
    CHECK(journal_file != NULL);
    record_link(at("gone"), at("org"));
    naula_layout_links scanned;
    CHECK(refused_with(naula_layout_links_scan(root, &scanned, &refusal), "journal-unfinished"));
    naula_layout_links_release(&scanned);
    CHECK(is_recorded(at("gone"), NULL));
    char newer[PATH_SIZE * 2];
    snprintf(newer, sizeof newer, "{\"journal\":1,\"root\":\"%s\",\"steps\":0}\n{\"state\":\"finished\"}\n", root);
    write_text(at(".naula-journal/9999999999-20261127T000000Z.jsonl"), newer);
    CHECK(journal_file != NULL && refused_with(resume(journal_file), "journal-superseded"));
    CHECK(strstr(refusal.detail, "9999999999-20261127T000000Z.jsonl") != NULL);
    CHECK(kind_at(at("org")) == 0);
    naula_memory_release(journal_file);
    finish("resume-superseded");
}

static void a_journal_torn_inside_its_opening_append_reads_as_stopped(void) {
    fresh("torn-opening");
    make_folder(at(".naula-journal"));
    char text[PATH_SIZE * 2];
    snprintf(text, sizeof text,
             "{\"journal\":1,\"root\":\"%s\",\"steps\":2}\n{\"step\":0,\"state\":\"planned\",\"kind\":1,\"path\":\"%s\"}"
             "\n{\"step\":1,\"sta",
             root, at("org"));
    write_text(at(".naula-journal/0000000001-20260101T000000Z.jsonl"), text);
    CHECK(unfinished_journal() == NULL);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(kind_at(at("org")) == 1);
    CHECK(refused_with(resume(at(".naula-journal/0000000001-20260101T000000Z.jsonl")), "journal-stopped"));
    finish("torn-opening");
}

static void set_read_only_folder(const char *path, int read_only) {
#ifdef _WIN32
    SetFileAttributesA(path, read_only ? FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_DIRECTORY);
#else
    chmod(path, read_only ? 0555 : 0755);
#endif
}

static void a_clone_holding_a_read_only_folder_is_removed(void) {
    fresh("read-only-folder");
    make_checkout(at("clone"), "clone");
    make_folder(at("clone/ro"));
    write_text(at("clone/ro/inside.txt"), "inside");
    set_read_only_folder(at("clone/ro"), 1);
    naula_status status = remove_below("clone");
    if (status != NAULA_OK) {
        fprintf(stderr, "removing a clone with a read-only folder: reason %d\n", (int)removal_reason);
    }
    CHECK(status == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    if (kind_at(at("clone/ro")) == 1) {
        set_read_only_folder(at("clone/ro"), 0);
    }
    finish("read-only-folder");
}

static void removing_a_clone_leaves_a_hard_linked_read_only_file_read_only(void) {
#ifdef _WIN32
    fresh("hard-link");
    char outside[PATH_SIZE];
    compose(outside, base, "/hard-link/object", NULL);
    write_text(outside, "object");
    SetFileAttributesA(outside, FILE_ATTRIBUTE_READONLY);
    make_checkout(at("clone"), "clone");
    make_folder(at("clone/.git/objects"));
    CHECK(CreateHardLinkA(at("clone/.git/objects/object"), outside, NULL));
    CHECK(remove_below("clone") == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    CHECK(GetFileAttributesA(outside) & FILE_ATTRIBUTE_READONLY);
    CHECK(file_holds(outside, "object"));
    SetFileAttributesA(outside, FILE_ATTRIBUTE_NORMAL);
    finish("hard-link");
#else
    printf("removing_a_clone_leaves_a_hard_linked_read_only_file_read_only: skipped, POSIX unlinks without touching "
           "the mode\n");
#endif
}

/** Another program reading a file without sharing reads still lets it be deleted, so the removal must not read it. */
static void a_file_held_without_read_sharing_is_removed(void) {
#ifdef _WIN32
    fresh("held-unshared");
    make_checkout(at("clone"), "clone");
    write_text(at("clone/held.txt"), "held");
    HANDLE held = CreateFileA(at("clone/held.txt"), GENERIC_READ, FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    naula_status status = remove_below("clone");
    if (status != NAULA_OK) {
        fprintf(stderr, "removing a clone holding a file read without sharing: reason %d\n", (int)removal_reason);
    }
    CHECK(status == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    if (held != INVALID_HANDLE_VALUE) {
        CloseHandle(held);
    }
    finish("held-unshared");
#else
    printf("a_file_held_without_read_sharing_is_removed: skipped, POSIX has no sharing modes\n");
#endif
}

#ifdef _WIN32
static void refused_as_input(const char *relative) {
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at(relative), NULL, NULL);
    if (!refused_with(apply_plan(), "apply-input-invalid")) {
        fprintf(stderr, "  for %s\n", relative);
        check_failures++;
    }
}
#endif

/** Windows opens these as naula's own files; elsewhere they are ordinary names. */
static void a_step_naming_naulas_files_by_an_alias_is_refused_on_windows(void) {
    fresh("alias");
    make_folder(at(".naula-journal"));
#ifdef _WIN32
    plan_start();
    plan_add(NAULA_WRITE_FILE, at(".naula-journal./links.json"), NULL, "{\"links\":[]}");
    CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    CHECK(kind_at(at(".naula-journal/links.json")) == 0);
    refused_as_input(".naula-journal /org");
    refused_as_input(".naula.json.");
    refused_as_input("NAULA-~1/org");
    refused_as_input("naula~2.jso");
    refused_as_input("NAU~1");
    refused_as_input("NA1B2C~1");
#else
    int aliased = is_same_entry(at("NAULA-~1"), at(".naula-journal"));
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("NAULA-~1"), NULL, NULL);
    if (aliased) {
        printf("a_step_naming_naulas_files_by_an_alias_is_refused_on_windows: this file system opens Windows' "
               "aliases\n");
        CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    } else {
        CHECK(apply_plan() == NAULA_OK);
        CHECK(kind_at(at("NAULA-~1")) == 1);
    }
#endif
    finish("alias");
}

/** A tilde is an ordinary name everywhere when it cannot stand for naula's own files. */
static void a_name_with_a_tilde_moves_on_every_platform(void) {
    fresh("tilde");
    make_folder(at("repos"));
    make_checkout(at("work~old"), "kept");
    make_folder(at("notes~1"));
    plan_start();
    plan_add(NAULA_MOVE_CHECKOUT, at("work~old"), at("repos/" HEX), NULL);
    plan_add(NAULA_MAKE_LINK, at("repos/a~b"), at("repos/" HEX), NULL);
    plan_add(NAULA_MAKE_FOLDER, at("notes~1/inner"), NULL, NULL);
    naula_status status = apply_plan();
    if (status != NAULA_OK) {
        fprintf(stderr, "a tilde: %s %s\n", refusal.code, refusal.detail);
    }
    CHECK(status == NAULA_OK);
    CHECK(file_holds(at("repos/" HEX "/README.md"), "kept"));
    CHECK(links_to(at("repos/a~b"), at("repos/" HEX)));
    CHECK(kind_at(at("notes~1/inner")) == 1);
    unlink_link(at("repos/a~b"));
    finish("tilde");
}

static const char *const NAMES_WINDOWS_OPENS_AS_ANOTHER[] = {
    "clone.", "clone ", "CON", "con.txt", "Nul", "aux .log", "PRN.tar.gz", "COM1", "lpt9.md", "COM\xc2\xb9",
    "lpt\xc2\xb3.txt", "CONIN$", "conout$.x", NULL};

/**
 * A name Windows drops a trailing dot or space from, or opens as a device, is refused on every platform before any
 * change, so a plan that applies on one system applies on every one; and on Windows the disk refuses it itself, since
 * NTFS would make it literally where Win32 opens something else by it.
 */
static void a_name_windows_opens_as_another_is_refused_everywhere(void) {
    fresh("windows-names");
    make_folder(at("org"));
    for (size_t index = 0; NAMES_WINDOWS_OPENS_AS_ANOTHER[index] != NULL; index++) {
        const char *name = NAMES_WINDOWS_OPENS_AS_ANOTHER[index];
        char path[PATH_SIZE];
        compose(path, "org/", name, "/inner", NULL);
        plan_start();
        plan_add(NAULA_MAKE_FOLDER, at(path), NULL, NULL);
        if (!refused_with(apply_plan(), "apply-input-invalid")) {
            fprintf(stderr, "  for the name %s\n", name);
            check_failures++;
        }
#ifdef _WIN32
        unsigned long error = 0;
        compose(path, "org/", name, NULL);
        if (disk_folder_make(root, path, DISK_FOR_PLAN_STEP, &error) != NAULA_REFUSED || error != ERROR_INVALID_NAME) {
            fprintf(stderr, "the disk made the folder %s: %lu\n", name, error);
            check_failures++;
        }
#endif
    }
    names found = list_names(at("org"));
    CHECK(found.count == 0);
    release_names(&found);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org/console.d"), NULL, NULL);
    plan_add(NAULA_MAKE_FOLDER, at("org/com10"), NULL, NULL);
    plan_add(NAULA_MAKE_FOLDER, at("org/a.b"), NULL, NULL);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(kind_at(at("org/console.d")) == 1 && kind_at(at("org/com10")) == 1 && kind_at(at("org/a.b")) == 1);
    finish("windows-names");
}

/** A clean path has no trailing separator, so a step whose path ends in one is refused before any change. */
static void a_path_with_a_trailing_separator_is_refused_as_input(void) {
    fresh("trailing");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org/"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    CHECK(kind_at(at("org")) == 0);
    CHECK(unfinished_journal() == NULL);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    plan_add(NAULA_MAKE_LINK, at("name"), at("org/"), NULL);
    CHECK(refused_with(apply_plan(), "apply-input-invalid"));
    CHECK(kind_at(at("org")) == 0);
    finish("trailing");
}

/**
 * The clock went back: a finished journal carries a stamp far in the future, and a later run crashes. Its journal
 * takes the next sequence, so it is the one unfinished and the one resumed.
 */
static void a_journal_stamped_in_the_future_never_blocks_a_resume(void) {
    fresh("clock-back");
    make_folder(at(".naula-journal"));
    char future[PATH_SIZE * 2];
    snprintf(future, sizeof future, "{\"journal\":1,\"root\":\"%s\",\"steps\":0}\n{\"state\":\"finished\"}\n", root);
    write_text(at(".naula-journal/0000000001-99991231T235959Z.jsonl"), future);
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    naula_apply_test_stop_at(2);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    char *journal_file = unfinished_journal();
    CHECK(journal_file != NULL && strstr(journal_file, "0000000002-") != NULL);
    CHECK(journal_file != NULL && resume(journal_file) == NAULA_OK);
    CHECK(kind_at(at("org")) == 1);
    CHECK(unfinished_journal() == NULL);
    naula_memory_release(journal_file);
    finish("clock-back");
}

static void write_finished_journal(const char *name) {
    char text[PATH_SIZE * 2];
    char path[PATH_SIZE];
    snprintf(text, sizeof text, "{\"journal\":1,\"root\":\"%s\",\"steps\":0}\n{\"state\":\"finished\"}\n", root);
    compose(path, at(".naula-journal/"), name, NULL);
    make_folder(at(".naula-journal"));
    write_text(path, text);
}

static size_t journal_count(void) {
    names found = list_names(at(".naula-journal"));
    size_t count = 0;
    for (size_t index = 0; index < found.count; index++) {
        count += strstr(found.items[index], ".jsonl") != NULL;
    }
    release_names(&found);
    return count;
}

/**
 * A journal holding the largest sequence a name can carry leaves none for the next run, which is refused rather than
 * named past what any listing reads; and a longer sequence, which no listing can order, refuses every run and every
 * search for an unfinished journal until it is moved.
 */
static void a_journal_sequence_past_the_largest_refuses_the_run(void) {
    fresh("sequence-edge");
    write_finished_journal("9999999999999999999-20260101T000000Z.jsonl");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("second"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "journal-sequence-exhausted"));
    CHECK(strstr(refusal.detail, "9999999999999999999-20260101T000000Z.jsonl") != NULL);
    CHECK(kind_at(at("second")) == 0);
    CHECK(journal_count() == 1);
    CHECK(kind_at(at(".naula-journal/lock")) == 0);
    remove_tree(at(".naula-journal/9999999999999999999-20260101T000000Z.jsonl"));
    write_finished_journal("10000000000000000000-20260101T000000Z.jsonl");
    CHECK(refused_with(apply_plan(), "journal-sequence-invalid"));
    CHECK(kind_at(at("second")) == 0);
    char *journal_file = NULL;
    CHECK(refused_with(naula_journal_unfinished(root, &journal_file, &refusal), "journal-sequence-invalid"));
    CHECK(journal_file == NULL);
    remove_tree(at(".naula-journal/10000000000000000000-20260101T000000Z.jsonl"));
    write_finished_journal("1-20260101T000000Z.jsonl");
    CHECK(refused_with(apply_plan(), "journal-sequence-invalid"));
    finish("sequence-edge");
}

/**
 * A copied journal carries its original's sequence, so neither can be read as the newer: the search for an unfinished
 * journal, a resume of either and a new run all refuse, naming both, and nothing more is changed.
 */
static void two_journals_of_one_sequence_refuse_the_run_and_the_resume(void) {
    fresh("sequence-twice");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("a"), NULL, NULL);
    plan_add(NAULA_MAKE_FOLDER, at("b"), NULL, NULL);
    naula_apply_test_stop_at(4);
    CHECK(refused_with(apply_plan(), "test-stopped"));
    after_a_simulated_crash();
    char *journal_file = unfinished_journal();
    CHECK(journal_file != NULL);
    char *text = journal_file == NULL ? NULL : read_text(journal_file);
    const char *own_name = journal_file == NULL ? "(none)" : strrchr(journal_file, '/') + 1;
    char copy[PATH_SIZE];
    compose(copy, at(".naula-journal/0000000001-20000101T000000Z.jsonl"), NULL);
    write_text(copy, text == NULL ? "" : text);
    char *found = NULL;
    CHECK(refused_with(naula_journal_unfinished(root, &found, &refusal), "journal-sequence-duplicate"));
    CHECK(found == NULL);
    CHECK(strstr(refusal.detail, own_name) != NULL);
    CHECK(strstr(refusal.detail, "0000000001-20000101T000000Z.jsonl") != NULL);
    CHECK(journal_file != NULL && refused_with(resume(journal_file), "journal-sequence-duplicate"));
    CHECK(refused_with(resume(copy), "journal-sequence-duplicate"));
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("other"), NULL, NULL);
    CHECK(refused_with(apply_plan(), "journal-sequence-duplicate"));
    CHECK(kind_at(at("b")) == 0);
    CHECK(kind_at(at("other")) == 0);
    CHECK(journal_count() == 2);
    free(text);
    naula_memory_release(journal_file);
    finish("sequence-twice");
}

static naula_status aliases_checked(void) {
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return apply_check_aliases(root, &plans.plan, &refusal);
}

/** The identity check alone, past the rule on names: naula's own files by their own names, and an ordinary folder. */
static void a_step_into_naulas_files_is_refused_by_their_identity(void) {
    fresh("identity");
    make_folder(at(".naula-journal"));
    write_text(at(".naula.json"), "{}");
    make_folder(at("org"));
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at(".naula-journal/x"), NULL, NULL);
    CHECK(refused_with(aliases_checked(), "apply-input-invalid"));
    plan_start();
    plan_add(NAULA_MOVE_CHECKOUT, at("org/a"), at(".naula.json/b"), NULL);
    CHECK(refused_with(aliases_checked(), "apply-input-invalid"));
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org/x"), NULL, NULL);
    plan_add(NAULA_MAKE_FOLDER, at("missing/x"), NULL, NULL);
    plan_add(NAULA_REPORT, NULL, NULL, NULL);
    CHECK(aliases_checked() == NAULA_OK);
    finish("identity");
}

/**
 * The 8.3 aliases Windows makes for `.naula-journal` and `.naula.json` once enough names collide, read back from the
 * volume: a step through either is refused by the rule on names and by the identity check alone.
 */
static void an_alias_windows_generates_for_naulas_files_is_refused(void) {
#ifdef _WIN32
    fresh("generated-alias");
    static const char *const colliding[] = {".naula-journalA", ".naula-journalB", ".naula-journalC", ".naula-journalD",
                                            ".naula-journalE", ".naula-journalF", ".naula-journalG", ".naula-journal",
                                            ".naula.jsonA",    ".naula.jsonB",    ".naula.jsonC",    ".naula.jsonD",
                                            ".naula.jsonE",    ".naula.jsonF",    ".naula.json"};
    for (size_t index = 0; index < sizeof colliding / sizeof colliding[0]; index++) {
        make_folder(at(colliding[index]));
    }
    static const char *const own[] = {".naula-journal", ".naula.json"};
    int aliases = 0;
    for (size_t index = 0; index < 2; index++) {
        char short_path[PATH_SIZE];
        DWORD got = GetShortPathNameA(at(own[index]), short_path, sizeof short_path);
        const char *alias = got == 0 || got >= sizeof short_path ? NULL : strrchr(short_path, '\\');
        alias = alias == NULL ? strrchr(short_path, '/') : alias;
        if (got == 0 || alias == NULL || _stricmp(alias + 1, own[index]) == 0) {
            continue;
        }
        aliases++;
        char step_path[PATH_SIZE];
        compose(step_path, root, "/", alias + 1, "/x", NULL);
        printf("an_alias_windows_generates_for_naulas_files_is_refused: %s is %s\n", own[index], alias + 1);
        plan_start();
        plan_add(NAULA_MAKE_FOLDER, step_path, NULL, NULL);
        CHECK(refused_with(apply_plan(), "apply-input-invalid"));
        CHECK(refused_with(aliases_checked(), "apply-input-invalid"));
        char made[PATH_SIZE];
        compose(made, at(own[index]), "/x", NULL);
        CHECK(kind_at(made) == 0);
    }
    if (aliases == 0) {
        printf("an_alias_windows_generates_for_naulas_files_is_refused: skipped, the volume makes no 8.3 names\n");
    } else {
        CHECK(aliases == 2);
    }
    finish("generated-alias");
#else
    printf("an_alias_windows_generates_for_naulas_files_is_refused: skipped, only Windows makes 8.3 aliases\n");
#endif
}

#define REFILL_WRITERS 3
#define REFILL_SECONDS 20
#define REFILL_FILES 100
#define REFILL_NAMES 10

typedef struct refill_race {
    char folder[PATH_SIZE];
    volatile int removal_returned;
} refill_race;

typedef struct refill_writer {
    refill_race *race;
    int number;
} refill_writer;

/** A file the writer holds open for a moment must not read as one another process holds against the removal. */
static void create_letting_others_delete(const char *path) {
#ifdef _WIN32
    HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
#else
    int file = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (file >= 0) {
        close(file);
    }
#endif
}

/**
 * Puts back the writer's few files as fast as the removal takes them, until it returns or the time is up, so a
 * removal that never stops still ends. A fixed set of names keeps every pass short on any file system; new names at
 * full speed outgrow a slow removal, whose first pass then outlasts the writers.
 */
static void keep_refilling(refill_writer *writer) {
    time_t deadline = time(NULL) + REFILL_SECONDS;
    for (long made = 0; !writer->race->removal_returned && time(NULL) < deadline; made++) {
        char path[PATH_SIZE + 64];
        snprintf(path, sizeof path, "%s/w%d-%02ld", writer->race->folder, writer->number, made % REFILL_NAMES);
        if (kind_at(path) == 0) {
            create_letting_others_delete(path);
        }
    }
}

#ifdef _WIN32
static DWORD WINAPI refill_thread(LPVOID context) {
    keep_refilling(context);
    return 0;
}
#else
static void *refill_thread(void *context) {
    keep_refilling(context);
    return NULL;
}
#endif

static naula_status remove_clone_while_refilling(refill_race *race) {
    refill_writer writers[REFILL_WRITERS];
#ifdef _WIN32
    HANDLE threads[REFILL_WRITERS];
    for (int index = 0; index < REFILL_WRITERS; index++) {
        writers[index].race = race;
        writers[index].number = index;
        threads[index] = CreateThread(NULL, 0, refill_thread, &writers[index], 0, NULL);
    }
    naula_status status = remove_below("clone");
    race->removal_returned = 1;
    WaitForMultipleObjects(REFILL_WRITERS, threads, TRUE, INFINITE);
    for (int index = 0; index < REFILL_WRITERS; index++) {
        CloseHandle(threads[index]);
    }
#else
    pthread_t threads[REFILL_WRITERS];
    for (int index = 0; index < REFILL_WRITERS; index++) {
        writers[index].race = race;
        writers[index].number = index;
        pthread_create(&threads[index], NULL, refill_thread, &writers[index]);
    }
    naula_status status = remove_below("clone");
    race->removal_returned = 1;
    for (int index = 0; index < REFILL_WRITERS; index++) {
        pthread_join(threads[index], NULL);
    }
#endif
    return status;
}

#define REFILL_ROUNDS 10

/**
 * One removal raced by the writers: 1 when it stopped as `folder-refills` and its resume then finished, 0 when it won
 * the race outright because the writers left the folder empty for a whole listing, which a scheduler can do.
 */
static int refill_round(int round) {
    fresh("refill");
    make_checkout(at("clone"), "clone");
    make_folder(at("clone/refill"));
    for (int index = 0; index < REFILL_FILES; index++) {
        char name[64];
        snprintf(name, sizeof name, "clone/refill/f%05d", index);
        write_text(at(name), "x");
    }
    refill_race race;
    memset(&race, 0, sizeof race);
    compose(race.folder, at("clone/refill"), NULL);
    time_t started = time(NULL);
    naula_status status = remove_clone_while_refilling(&race);
    long elapsed = (long)(time(NULL) - started);
    printf("a_folder_that_keeps_refilling_is_never_chased: round %d answered %d for reason %d after %ld s\n", round,
           (int)status, (int)removal_reason, elapsed);
    CHECK(elapsed < REFILL_SECONDS / 2);
    int stopped = status == NAULA_REFUSED && removal_reason == DISK_REMOVAL_REFILLED;
    CHECK(stopped || status == NAULA_OK);
    if (stopped) {
        CHECK(kind_at(at("clone/refill")) == 1);
        CHECK(remove_below("clone") == NAULA_OK);
    }
    CHECK(kind_at(at("clone")) == 0);
    finish("refill");
    return stopped;
}

/**
 * Other programs keep writing into a folder of the clone while it is removed. The removal stops as
 * DISK_REMOVAL_REFILLED, or wins because a scheduler left the folder empty for a whole listing; it never
 * chases the writers until their time is up. That it does stop is proved without a race by
 * a_folder_refilled_with_new_subfolders_stops_well_before_its_writers.
 */
static void a_folder_that_keeps_refilling_is_never_chased(void) {
    int stopped = 0;
    for (int round = 0; round < REFILL_ROUNDS && !stopped; round++) {
        stopped = refill_round(round);
    }
}

static long long clock_milliseconds(void) {
#ifdef _WIN32
    return (long long)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

#define SUBFOLDER_REFILL_LIMIT (DISK_REMOVAL_REFILL_PASSES * 8)

/** The folder a removal empties, refilled with one new subfolder each time the removal enters one of them. */
typedef struct subfolder_refill {
    char folder[PATH_SIZE];
    int made;
} subfolder_refill;

/**
 * Makes one new subfolder as the removal enters each, so every listing after the first finds exactly one, whatever
 * the machine's speed. It stops well past the bound, so a removal that never stops still ends.
 */
static void make_one_more_subfolder(disk_test_point point, const char *name, void *context) {
    subfolder_refill *refill = context;
    if (point != DISK_TEST_BEFORE_ENTRY_OPEN || strncmp(name, "sub-", 4) != 0 ||
        refill->made >= SUBFOLDER_REFILL_LIMIT) {
        return;
    }
    char path[PATH_SIZE + 32];
    snprintf(path, sizeof path, "%s/sub-%04d", refill->folder, ++refill->made);
    make_folder(path);
}

/**
 * Another program makes a new subfolder in a folder of the clone each time the removal enters one. Each is entered
 * and removed, and the folder's listing is carried on after it rather than read again, so the folder is refilled only
 * between whole listings: the removal stops as refilled once DISK_REMOVAL_REFILL_PASSES of them found one,
 * long before the program would stop, and its resume finishes once it has.
 */
static void a_folder_refilled_with_new_subfolders_stops_well_before_its_writers(void) {
    fresh("refill-folders");
    make_checkout(at("clone"), "clone");
    make_folder(at("clone/refill"));
    for (int index = 0; index < 50; index++) {
        char name[64];
        snprintf(name, sizeof name, "clone/refill/f%03d", index);
        write_text(at(name), "x");
    }
    make_folder(at("clone/refill/sub-0000"));
    subfolder_refill refill;
    memset(&refill, 0, sizeof refill);
    compose(refill.folder, at("clone/refill"), NULL);
    naula_disk_test_hook(make_one_more_subfolder, &refill);
    naula_status status = remove_below("clone");
    naula_disk_test_hook(NULL, NULL);
    printf("a_folder_refilled_with_new_subfolders_stops_well_before_its_writers: answered %d for reason %d after %d "
           "subfolders\n",
           (int)status, (int)removal_reason, refill.made);
    CHECK(removal_refused(status, DISK_REMOVAL_REFILLED));
    CHECK(refill.made <= DISK_REMOVAL_REFILL_PASSES);
    CHECK(kind_at(at("clone/refill")) == 1);
    CHECK(remove_below("clone") == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    finish("refill-folders");
}

#define WIDE_SUBFOLDERS 4000

/**
 * Each folder's listing is read once and carried on after each subfolder, so the removal reads each name a bounded
 * number of times; listing the folder again after every subfolder would read about WIDE_SUBFOLDERS squared over two.
 */
static void a_wide_folder_is_removed_in_linear_work(void) {
    fresh("wide");
    make_checkout(at("clone"), "wide");
    for (int index = 0; index < WIDE_SUBFOLDERS; index++) {
        char name[64];
        snprintf(name, sizeof name, "clone/d%06d", index);
        make_folder(at(name));
    }
    size_t listed_before = naula_disk_test_names_listed();
    long long started = clock_milliseconds();
    naula_status status = remove_below("clone");
    long long took = clock_milliseconds() - started;
    size_t listed = naula_disk_test_names_listed() - listed_before;
    printf("a_wide_folder_is_removed_in_linear_work: %d subfolders removed in %lld ms, %zu names listed: %d, reason %d\n",
           WIDE_SUBFOLDERS, took, listed, (int)status, (int)removal_reason);
    CHECK(status == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    CHECK(listed <= 2 * WIDE_SUBFOLDERS + 64);
    finish("wide");
}

#ifdef __linux__
static int mount_on(const char *mount_arguments, const char *folder) {
    char command[PATH_SIZE * 3];
    snprintf(command, sizeof command, "mount %s '%s' 2>/dev/null", mount_arguments, folder);
    return system(command) == 0;
}

static void unmount(const char *folder) {
    char command[PATH_SIZE * 2];
    snprintf(command, sizeof command, "umount -l '%s' 2>/dev/null", folder);
    if (system(command) != 0) {
        fprintf(stderr, "cannot unmount %s\n", folder);
        check_failures++;
    }
}

/** A bind mount shares its file system's device, so only its mount tells it apart; tmpfs is another device as well. */
static void a_file_system_mounted_inside_a_clone_is_never_entered(void) {
    fresh("mount");
    char outside[PATH_SIZE];
    char keep[PATH_SIZE];
    char bind_arguments[PATH_SIZE * 2];
    compose(outside, base, "/mount/outside", NULL);
    compose(keep, outside, "/keep.txt", NULL);
    make_folder(outside);
    write_text(keep, "must survive");
    char *before = snapshot("mount/outside");
    make_checkout(at("clone"), "clone");
    make_folder(at("clone/mnt"));
    snprintf(bind_arguments, sizeof bind_arguments, "--bind '%s'", outside);
    if (!mount_on(bind_arguments, at("clone/mnt"))) {
        printf("a_file_system_mounted_inside_a_clone_is_never_entered: skipped, mounting needs root and "
               "CAP_SYS_ADMIN\n");
        free(before);
        finish("mount");
        return;
    }
    CHECK(removal_refused(remove_below("clone"), DISK_REMOVAL_MOUNT_INSIDE));
    unmount(at("clone/mnt"));
    char *after = snapshot("mount/outside");
    CHECK(strcmp(before, after) == 0);
    CHECK(file_holds(keep, "must survive"));
    if (mount_on("-t tmpfs tmpfs", at("clone/mnt"))) {
        write_text(at("clone/mnt/on-tmpfs.txt"), "tmpfs");
        CHECK(removal_refused(remove_below("clone"), DISK_REMOVAL_MOUNT_INSIDE));
        CHECK(file_holds(at("clone/mnt/on-tmpfs.txt"), "tmpfs"));
        unmount(at("clone/mnt"));
    }
    CHECK(remove_below("clone") == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    CHECK(file_holds(keep, "must survive"));
    free(before);
    free(after);
    finish("mount");
}

/**
 * The clone's own folder is a mount point, a bind mount of a checkout outside the root and then a tmpfs holding one:
 * nothing is removed, and once it is unmounted the resume removes the folder beneath.
 */
static void a_clone_that_is_itself_a_mount_point_is_never_emptied(void) {
    fresh("mount-at");
    char outside[PATH_SIZE];
    char bind_arguments[PATH_SIZE * 2];
    compose(outside, base, "/mount-at/outside", NULL);
    make_checkout(outside, "outside checkout");
    char *before = snapshot("mount-at/outside");
    make_checkout(at("clone"), "beneath");
    snprintf(bind_arguments, sizeof bind_arguments, "--bind '%s'", outside);
    if (!mount_on(bind_arguments, at("clone"))) {
        printf("a_clone_that_is_itself_a_mount_point_is_never_emptied: skipped, mounting needs root and "
               "CAP_SYS_ADMIN\n");
        free(before);
        finish("mount-at");
        return;
    }
    CHECK(removal_refused(remove_below("clone"), DISK_REMOVAL_MOUNT_INSIDE));
    unmount(at("clone"));
    char *after = snapshot("mount-at/outside");
    CHECK(strcmp(before, after) == 0);
    if (mount_on("-t tmpfs tmpfs", at("clone"))) {
        make_folder(at("clone/.git"));
        write_text(at("clone/on-tmpfs.txt"), "tmpfs");
        CHECK(removal_refused(remove_below("clone"), DISK_REMOVAL_MOUNT_INSIDE));
        CHECK(kind_at(at("clone/.git")) == 1);
        CHECK(file_holds(at("clone/on-tmpfs.txt"), "tmpfs"));
        unmount(at("clone"));
    }
    CHECK(file_holds(at("clone/README.md"), "beneath"));
    CHECK(remove_below("clone") == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    free(after);
    after = snapshot("mount-at/outside");
    CHECK(strcmp(before, after) == 0);
    free(before);
    free(after);
    finish("mount-at");
}

/** A file bind-mounted from outside shares the clone's device, so only its mount tells it apart from the clone's. */
static void a_file_bind_mounted_inside_a_clone_is_never_removed(void) {
    fresh("mount-file");
    char outside[PATH_SIZE];
    char bind_arguments[PATH_SIZE * 2];
    compose(outside, base, "/mount-file/outside.txt", NULL);
    write_text(outside, "must survive");
    make_checkout(at("clone"), "clone");
    write_text(at("clone/target.txt"), "placeholder");
    snprintf(bind_arguments, sizeof bind_arguments, "--bind '%s'", outside);
    if (!mount_on(bind_arguments, at("clone/target.txt"))) {
        printf("a_file_bind_mounted_inside_a_clone_is_never_removed: skipped, mounting needs root and CAP_SYS_ADMIN\n");
        finish("mount-file");
        return;
    }
    CHECK(removal_refused(remove_below("clone"), DISK_REMOVAL_MOUNT_INSIDE));
    CHECK(file_holds(at("clone/target.txt"), "must survive"));
    unmount(at("clone/target.txt"));
    CHECK(file_holds(outside, "must survive"));
    CHECK(remove_below("clone") == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    CHECK(file_holds(outside, "must survive"));
    finish("mount-file");
}

/**
 * Linux before 5.8 has no mount id in statx; the one a file handle carries tells every mount apart there as well. A
 * test folder on a file system that names no file by handle, as overlayfs without nfs_export, cannot show it.
 */
static int names_files_by_handle(const char *path) {
    _Alignas(struct file_handle) unsigned char room[sizeof(struct file_handle) + MAX_HANDLE_SZ];
    struct file_handle *handle = (struct file_handle *)room;
    handle->handle_bytes = MAX_HANDLE_SZ;
    int mount_id = 0;
    return name_to_handle_at(AT_FDCWD, path, handle, &mount_id, 0) == 0;
}

static void mounts_inside_a_clone_are_told_apart_without_statx(void) {
    if (!names_files_by_handle(base)) {
        printf("mounts_inside_a_clone_are_told_apart_without_statx: skipped, the test folder's file system names no "
               "file by handle\n");
        return;
    }
    fresh("by-handle");
    make_checkout(at("clone"), "clone");
    naula_disk_test_mount_ids(0, 1);
    naula_status status = remove_below("clone");
    if (status != NAULA_OK) {
        fprintf(stderr, "removing a clone by file handle mount ids: reason %d\n", (int)removal_reason);
    }
    CHECK(status == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    finish("by-handle");
    a_file_system_mounted_inside_a_clone_is_never_entered();
    a_clone_that_is_itself_a_mount_point_is_never_emptied();
    a_file_bind_mounted_inside_a_clone_is_never_removed();
    naula_disk_test_mount_ids(1, 1);
}

/** Where neither gives a mount id, a bind mount cannot be told from the clone, so nothing of the clone is removed. */
static void a_clone_whose_mounts_cannot_be_told_apart_is_refused(void) {
    fresh("unverifiable");
    make_checkout(at("clone"), "clone");
    naula_disk_test_mount_ids(0, 0);
    naula_status status = remove_below("clone");
    naula_disk_test_mount_ids(1, 1);
    CHECK(removal_refused(status, DISK_REMOVAL_MOUNT_UNVERIFIABLE));
    CHECK(file_holds(at("clone/README.md"), "clone"));
    CHECK(kind_at(at("clone/.git/HEAD")) == 2);
    CHECK(remove_below("clone") == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    finish("unverifiable");
}
#elif defined(_WIN32)
/**
 * A volume mount point is a reparse point of the junction's own tag, and making one needs an elevated process, so
 * the junction stands in for it: it is removed itself and never entered.
 */
static void a_file_system_mounted_inside_a_clone_is_never_entered(void) {
    fresh("mount");
    char outside[PATH_SIZE];
    compose(outside, base, "/mount/outside", NULL);
    make_folder(outside);
    char keep[PATH_SIZE];
    compose(keep, outside, "/keep.txt", NULL);
    write_text(keep, "must survive");
    char *before = snapshot("mount/outside");
    make_checkout(at("clone"), "clone");
    make_link(at("clone/mnt"), outside);
    WIN32_FIND_DATAA entry;
    HANDLE search = FindFirstFileA(at("clone/mnt"), &entry);
    CHECK(search != INVALID_HANDLE_VALUE);
    if (search != INVALID_HANDLE_VALUE) {
        CHECK((entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
        CHECK(entry.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT);
        FindClose(search);
    }
    CHECK(remove_below("clone") == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    char *after = snapshot("mount/outside");
    CHECK(strcmp(before, after) == 0);
    free(before);
    free(after);
    finish("mount");
}
#else
static void a_file_system_mounted_inside_a_clone_is_never_entered(void) {
    printf("a_file_system_mounted_inside_a_clone_is_never_entered: skipped, mounting needs an elevated process here\n");
}
#endif

/** An outside copy of `org/clone`, for a link that stands in for `org` to point at. */
static void lay_out_an_outside_org(const char *outside) {
    char path[PATH_SIZE];
    remove_tree(outside);
    make_folder(outside);
    compose(path, outside, "/clone", NULL);
    make_checkout(path, "outside");
    compose(path, outside, "/clone/keep.txt", NULL);
    write_text(path, "must survive");
}

static void removing_a_clone_refuses_a_folder_above_it_that_is_a_link(void) {
    fresh("above");
    char outside[PATH_SIZE];
    compose(outside, base, "/above/outside-org", NULL);
    lay_out_an_outside_org(outside);
    char *before = snapshot("above/outside-org");
    make_link(at("org"), outside);
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    CHECK(disk_tree_remove(root, "org/clone", &reason, &error) == NAULA_REFUSED);
    char *after = snapshot("above/outside-org");
    CHECK(strcmp(before, after) == 0);
    free(before);
    free(after);
    unlink_link(at("org"));
    finish("above");
}

#ifdef __linux__
/**
 * A folder above the clone under the root is a mount: a bind mount of a folder outside the root, which shares the
 * root's device, or a tmpfs, which does not. Either way the clone below it is not the root's to remove.
 */
static void a_mount_above_the_clone_stops_the_removal(void) {
    for (int by_bind = 0; by_bind < 2; by_bind++) {
        fresh("mount-above");
        char outside[PATH_SIZE];
        char keep[PATH_SIZE];
        char arguments[PATH_SIZE * 2];
        compose(outside, base, "/mount-above/outside-org", NULL);
        lay_out_an_outside_org(outside);
        make_folder(at("org"));
        if (by_bind) {
            snprintf(arguments, sizeof arguments, "--bind '%s'", outside);
        } else {
            snprintf(arguments, sizeof arguments, "-t tmpfs tmpfs");
        }
        if (!mount_on(arguments, at("org"))) {
            printf("a_mount_above_the_clone_stops_the_removal: skipped, this process cannot mount\n");
            finish("mount-above");
            return;
        }
        if (!by_bind) {
            make_checkout(at("org/clone"), "on tmpfs");
            write_text(at("org/clone/keep.txt"), "must survive");
        }
        compose(keep, at("org/clone/keep.txt"), NULL);
        CHECK(removal_refused(remove_below("org/clone"), DISK_REMOVAL_MOUNT_INSIDE));
        CHECK(file_holds(keep, "must survive"));
        CHECK(kind_at(at("org/clone/.git/HEAD")) == 2);
        unmount(at("org"));
        finish("mount-above");
    }
}

/** Takes away the link lay_out_an_org made in `folder`, which the test's own removal never enters. */
static void unlink_an_org(const char *folder) {
    char link[PATH_SIZE];
    compose(link, folder, "/link", NULL);
    if (kind_at(link) == 3) {
        unlink_link(link);
    }
}

/**
 * `org` under the root is a bind mount of a folder outside it, which shares the root's device: every call that changes
 * the disk below it is refused as a mount, and so is the applier's move of a checkout inside it, so nothing outside
 * changes.
 */
static void every_change_refuses_a_mount_above_it(void) {
    char outside[PATH_SIZE];
    char arguments[PATH_SIZE * 2];
    for (int change = 0; change <= CHANGE_COUNT; change++) {
        fresh("mount-change");
        make_folder(at("repos"));
        compose(outside, base, "/mount-change/outside-org", NULL);
        lay_out_an_org(outside);
        lay_out_an_org(at("org"));
        make_checkout(at("clone"), "inside");
        char *before = snapshot("mount-change/outside-org");
        snprintf(arguments, sizeof arguments, "--bind '%s'", outside);
        if (!mount_on(arguments, at("org"))) {
            printf("every_change_refuses_a_mount_above_it: skipped, this process cannot mount\n");
            free(before);
            unlink_an_org(outside);
            unlink_an_org(at("org"));
            finish("mount-change");
            return;
        }
        unsigned long error = 0;
        naula_status status = NAULA_REFUSED;
        int is_mount = 0;
        if (change < CHANGE_COUNT) {
            status = make_change((swapped_change)change, &error);
            is_mount = disk_error_is_mount(error);
        } else {
            plan_start();
            plan_add(NAULA_MOVE_CHECKOUT, at("org/clone"), at("org/moved"), NULL);
            status = apply_plan();
            is_mount = status == NAULA_REFUSED && strcmp(refusal.code, "mount-inside") == 0;
        }
        unmount(at("org"));
        char *after = snapshot("mount-change/outside-org");
        const char *name = change < CHANGE_COUNT ? CHANGE_NAMES[change] : "the applier's move";
        if (status != NAULA_REFUSED || !is_mount || strcmp(before, after) != 0 || kind_at(at("moved")) != 0) {
            fprintf(stderr, "%s through a bind mount: status %d, error %lu, %s, outside now:\n%s\n", name, (int)status,
                    error, refusal.code, after);
            check_failures++;
        }
        free(before);
        free(after);
        unlink_an_org(outside);
        unlink_an_org(at("org"));
        finish("mount-change");
    }
}

static const char *const UNVERIFIABLE_CHANGE_NAMES[] = {"the move", "the link made", "the file written"};

/**
 * Where no mount id can be read, a bind mount over `org` of a folder outside the root shares the root's device, so its
 * device cannot tell it apart: a plan's move, link and file write below it each stop with `mount-unverifiable`, and
 * naula's own files at the root, judged by the root itself, still take the lock and the journal that report it.
 */
static void a_plan_change_below_a_mount_it_cannot_tell_apart_is_refused(void) {
    char outside[PATH_SIZE];
    char arguments[PATH_SIZE * 2];
    for (int change = 0; change < 3; change++) {
        fresh("mount-unverifiable");
        make_folder(at("repos"));
        compose(outside, base, "/mount-unverifiable/outside-org", NULL);
        lay_out_an_org(outside);
        lay_out_an_org(at("org"));
        char *before = snapshot("mount-unverifiable/outside-org");
        snprintf(arguments, sizeof arguments, "--bind '%s'", outside);
        if (!mount_on(arguments, at("org"))) {
            printf("a_plan_change_below_a_mount_it_cannot_tell_apart_is_refused: skipped, this process cannot mount\n");
            free(before);
            unlink_an_org(outside);
            unlink_an_org(at("org"));
            finish("mount-unverifiable");
            return;
        }
        plan_start();
        if (change == 0) {
            plan_add(NAULA_MOVE_CHECKOUT, at("org/clone"), at("org/moved"), NULL);
        } else if (change == 1) {
            plan_add(NAULA_MAKE_LINK, at("org/made-link"), at("repos"), NULL);
        } else {
            plan_add(NAULA_WRITE_FILE, at("org/new.txt"), NULL, "new");
        }
        naula_disk_test_mount_ids(0, 0);
        naula_status status = apply_plan();
        naula_disk_test_mount_ids(1, 1);
        unmount(at("org"));
        char *after = snapshot("mount-unverifiable/outside-org");
        if (!refused_with(status, "mount-unverifiable") || strcmp(before, after) != 0) {
            fprintf(stderr, "%s through a bind mount it cannot tell apart, outside now:\n%s\n",
                    UNVERIFIABLE_CHANGE_NAMES[change], after);
            check_failures++;
        }
        free(before);
        free(after);
        unlink_an_org(outside);
        unlink_an_org(at("org"));
        finish("mount-unverifiable");
    }
}

/** A file system that does not support a call naula makes is a failed change with the system's text, not a mount. */
static void a_change_the_system_does_not_support_is_refused_as_a_change(void) {
    fresh("unsupported");
    make_folder(at("org"));
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org/made"), NULL, NULL);
    naula_disk_test_fail_folder_make("made", ENOTSUP);
    naula_status status = apply_plan();
    naula_disk_test_fail_folder_make(NULL, 0);
    char system_text[64];
    snprintf(system_text, sizeof system_text, "(errno %d)", ENOTSUP);
    CHECK(refused_with(status, "change-refused"));
    CHECK(strstr(refusal.detail, system_text) != NULL);
    CHECK(kind_at(at("org/made")) == 0);
    finish("unsupported");
}
#endif

#ifndef _WIN32
/** The FIFO that stands in for the file the applier found, put there the moment before it is read. */
typedef struct fifo_swap {
    char path[PATH_SIZE];
    int swapped_in;
} fifo_swap;

static void swap_file_for_fifo(disk_test_point point, const char *name, void *context) {
    fifo_swap *swap = context;
    if (point == DISK_TEST_BEFORE_FILE_OPEN && !swap->swapped_in && strcmp(name, swap->path) == 0) {
        swap->swapped_in = unlink(swap->path) == 0 && mkfifo(swap->path, 0666) == 0;
    }
}

/** Reading a FIFO with no writer waits for ever, so the alarm turns a read that waits into a failed run. */
static void a_fifo_swapped_in_for_a_file_is_refused_without_waiting(void) {
    fresh("fifo");
    write_text(at("CLAUDE.md"), "hand written\n");
    fifo_swap swap;
    memset(&swap, 0, sizeof swap);
    compose(swap.path, at("CLAUDE.md"), NULL);
    plan_start();
    plan_add(NAULA_WRITE_FILE, at("CLAUDE.md"), NULL, "@docs/RULES.md\n");
    naula_disk_test_hook(swap_file_for_fifo, &swap);
    alarm(60);
    naula_status status = apply_plan();
    alarm(0);
    naula_disk_test_hook(NULL, NULL);
    CHECK(swap.swapped_in);
    CHECK(refused_with(status, "path-unreadable"));
    finish("fifo");
}
#else
static void a_fifo_swapped_in_for_a_file_is_refused_without_waiting(void) {
    printf("a_fifo_swapped_in_for_a_file_is_refused_without_waiting: skipped, Windows has no FIFO in a folder\n");
}
#endif

typedef struct above_race {
    volatile int has_started;
    char org[PATH_SIZE];
    char moved[PATH_SIZE];
    char outside[PATH_SIZE];
    unsigned long delay;
    volatile int removal_returned;
    int swapped_in;
} above_race;

static void tell_of_the_start(disk_test_point point, const char *name, void *context) {
    (void)point;
    (void)name;
    ((above_race *)context)->has_started = 1;
}

static void swap_above_once_the_run_starts(above_race *race) {
    while (!race->has_started && !race->removal_returned) {
    }
    for (volatile unsigned long spin = 0; spin < race->delay; spin++) {
    }
#ifdef _WIN32
    int moved = MoveFileA(race->org, race->moved) != 0;
#else
    int moved = rename(race->org, race->moved) == 0;
#endif
    if (moved) {
        race->swapped_in = link_made(race->org, race->outside);
    }
}

#ifdef _WIN32
static DWORD WINAPI above_thread(LPVOID context) {
    swap_above_once_the_run_starts(context);
    return 0;
}
#else
static void *above_thread(void *context) {
    swap_above_once_the_run_starts(context);
    return NULL;
}
#endif

/** Best effort: the folder above the clone is swapped for a link while the run checks and removes it. */
static void removing_a_clone_never_follows_a_folder_above_it_swapped_for_a_link(void) {
    char outside[PATH_SIZE];
    compose(outside, base, "/above-race-outside", NULL);
    lay_out_an_outside_org(outside);
    char *before = snapshot("above-race-outside");
    int swaps = 0;
    for (unsigned long round = 0; round < SWAP_ROUNDS; round++) {
        fresh("above-race");
        make_folder(at("org"));
        make_checkout(at("org/clone"), "inside");
        for (int index = 0; index < 200; index++) {
            char name[64];
            snprintf(name, sizeof name, "org/clone/f%04d.txt", index);
            write_text(at(name), "x");
        }
        above_race race;
        memset(&race, 0, sizeof race);
        compose(race.org, at("org"), NULL);
        compose(race.moved, base, "/above-race/org-moved", NULL);
        compose(race.outside, outside, NULL);
        race.delay = round * 20000ul;
        naula_disk_test_hook(tell_of_the_start, &race);
#ifdef _WIN32
        HANDLE thread = CreateThread(NULL, 0, above_thread, &race, 0, NULL);
        naula_status status = remove_below("org/clone");
        race.removal_returned = 1;
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
#else
        pthread_t thread;
        pthread_create(&thread, NULL, above_thread, &race);
        naula_status status = remove_below("org/clone");
        race.removal_returned = 1;
        pthread_join(thread, NULL);
#endif
        naula_disk_test_hook(NULL, NULL);
        CHECK(status == NAULA_OK || status == NAULA_REFUSED);
        char *after = snapshot("above-race-outside");
        if (strcmp(before, after) != 0) {
            fprintf(stderr, "round %lu: the folder outside the root changed:\n%s\n", round, after);
            check_failures++;
        }
        free(after);
        swaps += race.swapped_in;
        if (kind_at(at("org")) == 3) {
            unlink_link(at("org"));
        }
        finish("above-race");
    }
    printf("removing_a_clone_never_follows_a_folder_above_it_swapped_for_a_link: %d of %d rounds swapped\n", swaps,
           SWAP_ROUNDS);
    free(before);
    remove_tree(outside);
}

#ifdef _WIN32
typedef HANDLE folder_handle;
#define NO_FOLDER INVALID_HANDLE_VALUE

typedef LONG(NTAPI *test_nt_create_file)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER,
                                         ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);

#define DEEP_ACCESS (FILE_LIST_DIRECTORY | FILE_ADD_SUBDIRECTORY | FILE_TRAVERSE | SYNCHRONIZE)
#define DEEP_SHARE (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)

static folder_handle open_folder_handle(const char *path) {
    return CreateFileA(path, DEEP_ACCESS, DEEP_SHARE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

static void close_folder_handle(folder_handle folder) {
    CloseHandle(folder);
}

/** Makes `d` in `parent` relative to its handle, so no path length limits how deep a test goes, and opens it. */
static folder_handle open_deeper(folder_handle parent) {
    static test_nt_create_file create;
    if (create == NULL) {
        create = (test_nt_create_file)(void (*)(void))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateFile");
    }
    WCHAR name[] = L"d";
    UNICODE_STRING relative = {sizeof(WCHAR), sizeof(WCHAR), name};
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &relative, OBJ_CASE_INSENSITIVE, parent, NULL);
    IO_STATUS_BLOCK io;
    HANDLE child = INVALID_HANDLE_VALUE;
    LONG result = create(&child, DEEP_ACCESS, &attributes, &io, NULL, 0, DEEP_SHARE, 3 /* FILE_OPEN_IF */,
                         0x1 /* FILE_DIRECTORY_FILE */ | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    return result < 0 ? NO_FOLDER : child;
}
#else
typedef int folder_handle;
#define NO_FOLDER (-1)

static folder_handle open_folder_handle(const char *path) {
    return open(path, O_RDONLY | O_DIRECTORY);
}

static void close_folder_handle(folder_handle folder) {
    close(folder);
}

static folder_handle open_deeper(folder_handle parent) {
    mkdirat(parent, "d", 0777);
    return openat(parent, "d", O_RDONLY | O_DIRECTORY);
}
#endif

/** One more folder `d` below `deepest`, which it closes, and the new deepest held open. */
static folder_handle go_deeper(folder_handle deepest) {
    folder_handle deeper = open_deeper(deepest);
    close_folder_handle(deepest);
    return deeper;
}

/** `levels` nested folders `d` below `path`, made relative to each other, since their full path passes any limit. */
static void make_deep(const char *path, size_t levels) {
    folder_handle folder = open_folder_handle(path);
    for (size_t level = 0; level < levels && folder != NO_FOLDER; level++) {
        folder = go_deeper(folder);
    }
    if (folder == NO_FOLDER) {
        fprintf(stderr, "cannot make the deep folders\n");
        check_failures++;
        return;
    }
    close_folder_handle(folder);
}

/** Removes a `levels` deep `clone` below the root that the removal refused, in two halves each within its bound. */
static void remove_deep_clone(size_t levels) {
    size_t half = levels / 2;
    char *below = malloc(6 + half * 2 + 1);
    memcpy(below, "clone", 6);
    for (size_t level = 0; level < half; level++) {
        memcpy(below + 5 + level * 2, "/d", 3);
    }
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    CHECK(half == 0 || disk_tree_remove(root, below, &reason, &error) == NAULA_OK);
    CHECK(disk_tree_remove(root, "clone", &reason, &error) == NAULA_OK);
    free(below);
}

/**
 * The bound the deep tests reach: the system's own, except on Windows, where NTFS opens slow down with depth so far
 * that a tree at the real bound would take the test many minutes; there the bound is lowered and its value checked.
 */
static size_t depth_bound_for_tests(void) {
#ifdef _WIN32
    CHECK(disk_removal_depth_limit() == 16383);
    naula_disk_test_depth_limit(1024);
#endif
    return disk_removal_depth_limit();
}

/** A clone exactly as deep as the removal's bound, which no checkout passes, is removed. */
static void a_clone_as_deep_as_any_checkout_is_removed(void) {
    size_t levels = depth_bound_for_tests();
    fresh("deep");
    make_checkout(at("clone"), "deep");
    make_deep(at("clone"), levels);
    naula_status status = remove_below("clone");
    if (status != NAULA_OK) {
        fprintf(stderr, "removing a clone %zu folders deep: %d for reason %d\n", levels, (int)status,
                (int)removal_reason);
    }
    CHECK(status == NAULA_OK);
    CHECK(kind_at(at("clone")) == 0);
    if (kind_at(at("clone")) == 1) {
        remove_deep_clone(levels);
    }
    finish("deep");
    naula_disk_test_depth_limit(0);
}

static void a_clone_deeper_than_any_checkout_is_refused(void) {
    size_t levels = depth_bound_for_tests() + 1;
    fresh("too-deep");
    make_checkout(at("clone"), "deep");
    make_deep(at("clone"), levels);
    CHECK(removal_refused(remove_below("clone"), DISK_REMOVAL_TOO_DEEP));
    CHECK(kind_at(at("clone")) == 1);
    remove_deep_clone(levels);
    finish("too-deep");
    naula_disk_test_depth_limit(0);
}

/** Another program making one new folder below the deepest each time the removal goes a level down. */
typedef struct deep_writer {
    folder_handle deepest;
    size_t levels;
    size_t most;
} deep_writer;

static void write_one_level_deeper(disk_test_point point, const char *name, void *context) {
    deep_writer *writer = context;
    if (point != DISK_TEST_BEFORE_ENTRY_OPEN || strcmp(name, "d") != 0 || writer->deepest == NO_FOLDER) {
        return;
    }
    if (writer->levels >= writer->most) {
        close_folder_handle(writer->deepest);
        writer->deepest = NO_FOLDER;
        return;
    }
    writer->deepest = go_deeper(writer->deepest);
    writer->levels += writer->deepest != NO_FOLDER;
}

/**
 * Every folder the writer makes is filled only once, so no per-folder bound stops it; the depth bound does, at the
 * same level whatever the writer's speed. It stops making folders well past the bound, so a removal that misses the
 * bound still ends, and empties the clone.
 */
static void a_writer_making_ever_deeper_folders_is_stopped(void) {
    size_t limit = depth_bound_for_tests();
    fresh("deep-writer");
    make_checkout(at("clone"), "deep");
    make_folder(at("clone/d"));
    deep_writer writer = {open_folder_handle(at("clone/d")), 1, limit + 64};
    naula_disk_test_hook(write_one_level_deeper, &writer);
    naula_status status = remove_below("clone");
    naula_disk_test_hook(NULL, NULL);
    if (writer.deepest != NO_FOLDER) {
        close_folder_handle(writer.deepest);
    }
    CHECK(removal_refused(status, DISK_REMOVAL_TOO_DEEP));
    CHECK(writer.levels <= limit + 2);
    if (kind_at(at("clone")) == 1) {
        remove_deep_clone(writer.levels);
    }
    finish("deep-writer");
    naula_disk_test_depth_limit(0);
}

static void a_repointed_recorded_link_is_forgotten_by_the_scan(void) {
    fresh("repointed");
    make_folder(at("repos"));
    make_checkout(at("repos/" HEX), "one");
    make_checkout(at("repos/bbbbbbbbbbbb"), "two");
    make_folder(at("tools"));
    plan_start();
    plan_add(NAULA_MAKE_LINK, at("tools/naula"), at("repos/" HEX), NULL);
    CHECK(apply_plan() == NAULA_OK);
    unlink_link(at("tools/naula"));
    make_link(at("tools/naula"), at("repos/bbbbbbbbbbbb"));
    naula_layout_links scanned;
    CHECK(naula_layout_links_scan(root, &scanned, &refusal) == NAULA_OK);
    naula_layout_links_release(&scanned);
    CHECK(!is_recorded(at("tools/naula"), NULL));
    CHECK(a_journal_holds("\"state\":\"forgotten\"", at("tools/naula")));
    unlink_link(at("tools/naula"));
    make_link(at("tools/naula"), at("repos/" HEX));
    CHECK(naula_layout_links_scan(root, &scanned, &refusal) == NAULA_OK);
    const naula_layout_link *pointed_back = scanned_at(&scanned, at("tools/naula"));
    CHECK(pointed_back != NULL && pointed_back->made_by_naula == 0);
    naula_layout_links_release(&scanned);
    finish("repointed");
}

static void the_lock_of_a_run_that_changed_nothing_is_taken_over(void) {
    fresh("harmless-lock");
    plan_start();
    plan_add(NAULA_MAKE_FOLDER, at("org"), NULL, NULL);
    write_lock(own_process_id());
    CHECK(refused_with(apply_plan(), "root-locked"));
    CHECK(kind_at(at("org")) == 0);
    write_lock(GONE_PROCESS_ID);
    CHECK(apply_plan() == NAULA_OK);
    CHECK(kind_at(at("org")) == 1);
    CHECK(kind_at(at(".naula-journal/lock")) == 0);
    write_text(at(".naula-journal/lock"), "who\n");
    CHECK(refused_with(apply_plan(), "root-locked"));
    finish("harmless-lock");
}

static void writing_the_root_file_takes_the_roots_lock(void) {
    fresh("root-file-lock");
    naula_place top_place = place(1472199689);
    naula_root_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    file.top.size = sizeof file.top;
    file.top.id = "git:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    file.top.at = &top_place;
    file.top.at_count = 1;
    write_lock(own_process_id());
    CHECK(refused_with(naula_root_file_write(root, &file, &refusal), "root-locked"));
    CHECK(kind_at(at(".naula.json")) == 0);
    remove_tree(at(".naula-journal/lock"));
    CHECK(naula_root_file_write(root, &file, &refusal) == NAULA_OK);
    CHECK(kind_at(at(".naula.json")) == 2);
    CHECK(kind_at(at(".naula-journal/lock")) == 0);
    finish("root-file-lock");
}

static void a_move_never_replaces_an_empty_folder(void) {
    fresh("move-no-replace");
    make_folder(at("from"));
    write_text(at("from/work.txt"), "work");
    make_folder(at("to"));
    int held = 0;
    unsigned long error = 0;
    CHECK(disk_move(root, "from", "to", DISK_FOR_PLAN_STEP, &held, &error) == NAULA_REFUSED);
    CHECK(file_holds(at("from/work.txt"), "work"));
    CHECK(kind_at(at("to")) == 1);
    CHECK(kind_at(at("to/work.txt")) == 0);
    finish("move-no-replace");
}

typedef struct named_test {
    const char *name;
    void (*run)(void);
} named_test;

static const named_test TESTS[] = {
    {"memory_bank_key_matches_the_measured_form", memory_bank_key_matches_the_measured_form},
    {"apply_makes_folders_links_and_files", apply_makes_folders_links_and_files},
    {"applying_a_plan_twice_changes_nothing", applying_a_plan_twice_changes_nothing},
    {"apply_writes_the_journal_before_each_step", apply_writes_the_journal_before_each_step},
    {"apply_stops_at_a_held_folder_and_resumes", apply_stops_at_a_held_folder_and_resumes},
    {"apply_renames_the_memory_bank_of_a_moved_checkout", apply_renames_the_memory_bank_of_a_moved_checkout},
    {"apply_refuses_an_existing_memory_bank_target", apply_refuses_an_existing_memory_bank_target},
    {"a_memory_banks_folder_that_is_a_link_moves_each_bank", a_memory_banks_folder_that_is_a_link_moves_each_bank},
    {"removing_a_link_leaves_its_target_intact", removing_a_link_leaves_its_target_intact},
    {"an_emptied_folder_is_removed_and_one_holding_anything_stays",
     an_emptied_folder_is_removed_and_one_holding_anything_stays},
    {"remove_folder_leaves_a_link_and_a_file_alone", remove_folder_leaves_a_link_and_a_file_alone},
    {"remove_link_refuses_a_folder", remove_link_refuses_a_folder},
    {"remove_link_refuses_a_link_to_another_target", remove_link_refuses_a_link_to_another_target},
    {"removing_a_clone_never_follows_a_link_inside_it", removing_a_clone_never_follows_a_link_inside_it},
    {"a_move_is_done_once_its_caller_mended_what_led_there", a_move_is_done_once_its_caller_mended_what_led_there},
    {"a_move_its_caller_refuses_is_taken_back", a_move_its_caller_refuses_is_taken_back},
    {"a_step_through_a_link_below_the_root_is_refused", a_step_through_a_link_below_the_root_is_refused},
    {"make_link_replaces_only_a_link", make_link_replaces_only_a_link},
    {"the_record_holds_a_link_only_once_it_is_made_and_until_it_is_removed", the_record_holds_a_link_only_once_it_is_made_and_until_it_is_removed},
    {"the_record_is_refused_when_it_or_the_root_is_a_link", the_record_is_refused_when_it_or_the_root_is_a_link},
    {"a_scanned_link_is_made_by_naula_only_while_it_points_at_the_recorded_target", a_scanned_link_is_made_by_naula_only_while_it_points_at_the_recorded_target},
    {"a_vanished_recorded_link_is_forgotten_by_the_scan", a_vanished_recorded_link_is_forgotten_by_the_scan},
    {"a_text_naula_wrote_is_replaced_and_kept_in_the_journal", a_text_naula_wrote_is_replaced_and_kept_in_the_journal},
    {"a_text_somebody_wrote_is_never_replaced", a_text_somebody_wrote_is_never_replaced},
    {"a_file_is_removed_only_while_it_holds_what_the_plan_names",
     a_file_is_removed_only_while_it_holds_what_the_plan_names},
    {"a_write_through_a_link_at_the_file_is_refused", a_write_through_a_link_at_the_file_is_refused},
    {"a_step_outside_the_root_or_on_naulas_files_is_refused", a_step_outside_the_root_or_on_naulas_files_is_refused},
    {"dry_run_changes_nothing", dry_run_changes_nothing},
    {"root_file_round_trips", root_file_round_trips},
    {"root_file_keeps_quiet", root_file_keeps_quiet},
    {"root_file_refuses_a_quiet_outside_the_root", root_file_refuses_a_quiet_outside_the_root},
    {"quiet_alone_is_read_only_as_quiet", quiet_alone_is_read_only_as_quiet},
    {"root_file_keeps_the_folder_rules", root_file_keeps_the_folder_rules},
    {"root_file_refuses_a_rule_it_cannot_follow", root_file_refuses_a_rule_it_cannot_follow},
    {"root_file_with_rules_survives_every_failed_allocation", root_file_with_rules_survives_every_failed_allocation},
    {"a_resume_after_a_crash_at_every_boundary_converges", a_resume_after_a_crash_at_every_boundary_converges},
    {"a_journal_elsewhere_or_for_another_root_is_refused", a_journal_elsewhere_or_for_another_root_is_refused},
    {"survives_every_allocation_failure", survives_every_allocation_failure},
    {"a_root_another_naula_holds_is_refused", a_root_another_naula_holds_is_refused},
    {"a_stale_lock_beside_an_unfinished_journal_is_never_taken", a_stale_lock_beside_an_unfinished_journal_is_never_taken},
    {"a_second_apply_waits_for_an_unfinished_journal", a_second_apply_waits_for_an_unfinished_journal},
    {"a_run_refused_before_any_change_leaves_nothing_to_resume", a_run_refused_before_any_change_leaves_nothing_to_resume},
    {"a_long_memory_bank_key_ends_in_claude_codes_hash", a_long_memory_bank_key_ends_in_claude_codes_hash},
    {"removing_a_clone_never_follows_a_folder_swapped_for_a_link_while_it_runs", removing_a_clone_never_follows_a_folder_swapped_for_a_link_while_it_runs},
    {"a_resumed_move_refused_after_its_checkout_moved_stays_unfinished", a_resumed_move_refused_after_its_checkout_moved_stays_unfinished},
    {"a_resumed_link_replacement_refused_after_the_old_link_went_stays_unfinished", a_resumed_link_replacement_refused_after_the_old_link_went_stays_unfinished},
    {"a_stopped_journal_is_never_resumed", a_stopped_journal_is_never_resumed},
    {"a_journal_a_newer_one_follows_is_never_resumed", a_journal_a_newer_one_follows_is_never_resumed},
    {"a_journal_torn_inside_its_opening_append_reads_as_stopped", a_journal_torn_inside_its_opening_append_reads_as_stopped},
    {"a_clone_holding_a_read_only_folder_is_removed", a_clone_holding_a_read_only_folder_is_removed},
    {"removing_a_clone_leaves_a_hard_linked_read_only_file_read_only", removing_a_clone_leaves_a_hard_linked_read_only_file_read_only},
    {"a_step_naming_naulas_files_by_an_alias_is_refused_on_windows", a_step_naming_naulas_files_by_an_alias_is_refused_on_windows},
    {"a_name_with_a_tilde_moves_on_every_platform", a_name_with_a_tilde_moves_on_every_platform},
    {"a_name_windows_opens_as_another_is_refused_everywhere", a_name_windows_opens_as_another_is_refused_everywhere},
    {"a_path_with_a_trailing_separator_is_refused_as_input", a_path_with_a_trailing_separator_is_refused_as_input},
    {"a_journal_stamped_in_the_future_never_blocks_a_resume", a_journal_stamped_in_the_future_never_blocks_a_resume},
    {"removing_a_clone_refuses_a_folder_above_it_that_is_a_link", removing_a_clone_refuses_a_folder_above_it_that_is_a_link},
    {"removing_a_clone_never_follows_a_folder_above_it_swapped_for_a_link", removing_a_clone_never_follows_a_folder_above_it_swapped_for_a_link},
    {"a_clone_as_deep_as_any_checkout_is_removed", a_clone_as_deep_as_any_checkout_is_removed},
    {"a_clone_deeper_than_any_checkout_is_refused", a_clone_deeper_than_any_checkout_is_refused},
    {"a_writer_making_ever_deeper_folders_is_stopped", a_writer_making_ever_deeper_folders_is_stopped},
    {"every_change_refuses_a_folder_above_it_swapped_for_a_link", every_change_refuses_a_folder_above_it_swapped_for_a_link},
    {"removing_a_file_removes_only_a_regular_file", removing_a_file_removes_only_a_regular_file},
    {"removing_a_folder_removes_only_an_empty_one", removing_a_folder_removes_only_an_empty_one},
    {"a_step_that_removed_a_clone_is_refused", a_step_that_removed_a_clone_is_refused},
    {"an_ended_journal_that_removed_a_clone_stops_nothing", an_ended_journal_that_removed_a_clone_stops_nothing},
    {"removing_a_file_holding_bytes_removes_only_an_exact_match",
     removing_a_file_holding_bytes_removes_only_an_exact_match},
    {"a_fifo_swapped_in_for_a_file_is_refused_without_waiting", a_fifo_swapped_in_for_a_file_is_refused_without_waiting},
    {"a_repointed_recorded_link_is_forgotten_by_the_scan", a_repointed_recorded_link_is_forgotten_by_the_scan},
    {"writing_the_root_file_takes_the_roots_lock", writing_the_root_file_takes_the_roots_lock},
    {"the_lock_of_a_run_that_changed_nothing_is_taken_over", the_lock_of_a_run_that_changed_nothing_is_taken_over},
    {"a_move_never_replaces_an_empty_folder", a_move_never_replaces_an_empty_folder},
    {"a_journal_sequence_past_the_largest_refuses_the_run", a_journal_sequence_past_the_largest_refuses_the_run},
    {"two_journals_of_one_sequence_refuse_the_run_and_the_resume", two_journals_of_one_sequence_refuse_the_run_and_the_resume},
    {"a_step_into_naulas_files_is_refused_by_their_identity", a_step_into_naulas_files_is_refused_by_their_identity},
    {"an_alias_windows_generates_for_naulas_files_is_refused", an_alias_windows_generates_for_naulas_files_is_refused},
    {"a_folder_that_keeps_refilling_is_never_chased", a_folder_that_keeps_refilling_is_never_chased},
    {"a_folder_refilled_with_new_subfolders_stops_well_before_its_writers", a_folder_refilled_with_new_subfolders_stops_well_before_its_writers},
    {"a_wide_folder_is_removed_in_linear_work", a_wide_folder_is_removed_in_linear_work},
    {"a_file_held_without_read_sharing_is_removed", a_file_held_without_read_sharing_is_removed},
    {"a_file_system_mounted_inside_a_clone_is_never_entered", a_file_system_mounted_inside_a_clone_is_never_entered},
#ifdef __linux__
    {"a_clone_that_is_itself_a_mount_point_is_never_emptied", a_clone_that_is_itself_a_mount_point_is_never_emptied},
    {"a_file_bind_mounted_inside_a_clone_is_never_removed", a_file_bind_mounted_inside_a_clone_is_never_removed},
    {"mounts_inside_a_clone_are_told_apart_without_statx", mounts_inside_a_clone_are_told_apart_without_statx},
    {"a_clone_whose_mounts_cannot_be_told_apart_is_refused", a_clone_whose_mounts_cannot_be_told_apart_is_refused},
    {"a_mount_above_the_clone_stops_the_removal", a_mount_above_the_clone_stops_the_removal},
    {"every_change_refuses_a_mount_above_it", every_change_refuses_a_mount_above_it},
    {"a_plan_change_below_a_mount_it_cannot_tell_apart_is_refused", a_plan_change_below_a_mount_it_cannot_tell_apart_is_refused},
    {"a_change_the_system_does_not_support_is_refused_as_a_change", a_change_the_system_does_not_support_is_refused_as_a_change},
#endif
};

/** With a test's name as its argument, runs that test alone, so a mutation shows which test it turns red. */
int main(int argc, char **argv) {
    naula_json_use_allocator();
    snprintf(base, sizeof base, "%s/layout_apply", NAULA_TEST_SCRATCH);
    for (char *character = base; *character != '\0'; character++) {
        if (*character == '\\') {
            *character = '/';
        }
    }
    make_folder(base);
    int ran = 0;
    for (size_t index = 0; index < sizeof TESTS / sizeof TESTS[0]; index++) {
        if (argc < 2 || strcmp(argv[1], TESTS[index].name) == 0) {
            TESTS[index].run();
            ran++;
        }
    }
    if (ran == 0) {
        fprintf(stderr, "no test is named %s\n", argv[1]);
        return 2;
    }
    return check_summary("layout_apply_test");
}
