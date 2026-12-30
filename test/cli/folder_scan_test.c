#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#else
#include <windows.h>
#endif

#include "check.h"
#include "cli.h"
#include "disk.h"
#include "folder_scan.h"
#include "memory_testing.h"
#include "naula/git.h"
#include "naula/memory.h"

#ifndef NAULA_SCAN_SCRATCH
#error "NAULA_SCAN_SCRATCH names the folder these tests work in"
#endif

#define REPO NAULA_SCAN_SCRATCH "/repo"
/** @implNote The allocator that counts is not thread safe. */
#define WORKERS 1

static unsigned long random_state = 20261230;

/** The same row of numbers on every machine. */
static size_t pick(size_t count) {
    random_state = (random_state * 1103515245UL + 12345UL) & 0x7fffffffUL;
    return (size_t)(random_state >> 12) % count;
}

static void write_file(const char *path, const char *text) {
    char whole[512];
    snprintf(whole, sizeof whole, REPO "/%s", path);
    FILE *file = fopen(whole, "wb");
    CHECK(file != NULL && fputs(text, file) >= 0);
    if (file != NULL) {
        fclose(file);
    }
}

static void forget_ignore_files(void) {
    write_file(".gitignore", "");
    write_file("a/.gitignore", "");
}

static void run_git(const char *const *arguments, naula_run_result *result) {
    naula_refusal refusal;
    CHECK(naula_git_run(REPO, arguments, NULL, 0, result, &refusal) == NAULA_OK && result->exit_code == 0);
}

static const char *const FOLDERS[] = {"a", "b", "ab", "a/b", "a/b/a", "b/a", "ab/b", "A.b"};
static const char *const NAMES[] = {"a", "b", "ab", "abc", "a.b", "a b", "b.log", ".b", "[a]", "a-b", "B", "!a", "#a"};

static void make_tree(void) {
    unsigned long error = 0;
    disk_removal_refusal reason;
    naula_refusal refusal;
    naula_run_result result;
    const char *start[] = {"init", "--quiet", NULL};
    CHECK(cli_make_folders(NAULA_SCAN_SCRATCH, &refusal) == NAULA_OK);
    if (cli_exists(REPO)) {
        CHECK(disk_tree_remove(NAULA_SCAN_SCRATCH, "repo", &reason, &error) == NAULA_OK);
    }
    CHECK(cli_make_folders(REPO, &refusal) == NAULA_OK);
    run_git(start, &result);
    naula_run_result_release(&result);
    for (size_t folder = 0; folder < sizeof FOLDERS / sizeof FOLDERS[0]; folder++) {
        CHECK(cli_make_folders_below(REPO, FOLDERS[folder], &refusal) == NAULA_OK);
    }
    for (size_t folder = 0; folder <= sizeof FOLDERS / sizeof FOLDERS[0]; folder++) {
        const char *below = folder == 0 ? "" : FOLDERS[folder - 1];
        for (size_t name = 0; name < sizeof NAMES / sizeof NAMES[0]; name++) {
            char path[256];
            snprintf(path, sizeof path, "%s%s%s", below, folder == 0 ? "" : "/", NAMES[name]);
            char whole[512];
            snprintf(whole, sizeof whole, REPO "/%s", path);
            if (!cli_is_folder(whole)) {
                write_file(path, path);
            }
        }
    }
}

static const char *const PIECES[] = {"a",  "b",  "a",     "b",         "/",      "/",       "*",     "**",      "?",
                                     "/**", "**/", "[ab]", "[!a]",     "[^b-z]", "[a-",     "\\",    ".",       " ",
                                     "[[:alpha:]]", "[[:none:]]", "[]a]", "[a-]", "[[:punct:]-]", "log", "#", "!", "-", "c",
                                     "\\B", "[A]", "[^B]", "[A-b]", "[[:upper:]]", "[\\B]", "B"};

/** Whether every git reads the rules alike: git 2.47 takes the stars of `b**` at the end of a name for folders, 2.54 does not. */
static int is_read_alike(const char *text) {
    for (const char *stars = strstr(text, "**"); stars != NULL; stars = strstr(stars, "**")) {
        int is_at_a_start = stars == text || strchr("/!\n", stars[-1]) != NULL;
        stars += strspn(stars, "*");
        if (!is_at_a_start && strchr("/\r\n", *stars) != NULL) {
            return 0;
        }
    }
    return 1;
}

static void write_rules(char *text, size_t size) {
    size_t length = 0;
    size_t lines = 1 + pick(4);
    text[0] = '\0';
    for (size_t line = 0; line < lines; line++) {
        const char *start = pick(5) == 0 ? "!" : "";
        const char *end = pick(8) == 0 ? "\r\n" : pick(6) == 0 ? "/\n" : "\n";
        length += (size_t)snprintf(text + length, size - length, "%s", start);
        for (size_t pieces = 1 + pick(5); pieces > 0; pieces--) {
            length += (size_t)snprintf(text + length, size - length, "%s", PIECES[pick(sizeof PIECES / sizeof PIECES[0])]);
        }
        length += (size_t)snprintf(text + length, size - length, "%s", end);
    }
}

static naula_status scan_repo(folder_tracked *tracked, folder_scan *scan) {
    ignore_rules rules;
    naula_refusal refusal;
    memset(&rules, 0, sizeof rules);
    rules.ignores_case = tracked->ignores_case;
    naula_status status = folder_scan_take(REPO, tracked, &rules, 1, WORKERS, scan, &refusal);
    ignore_rules_release(&rules);
    return status;
}

static size_t count_paths(const naula_run_result *listed) {
    size_t count = 0;
    for (size_t index = 0; index < listed->output_length; index++) {
        count += listed->output[index] == '\0';
    }
    return count;
}

static int is_listed(const naula_run_result *listed, const char *path) {
    for (size_t at = 0; at < listed->output_length; at += strlen(listed->output + at) + 1) {
        if (strcmp(listed->output + at, path) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Compares what naula sees with the files git would add; where one git reads the rules otherwise, naula may see more. */
static void compare_with_git(const char *what, int ignores_case) {
    const char *list[] = {"-c", ignores_case ? "core.ignoreCase=true" : "core.ignoreCase=false", "ls-files", "-z",
                          "--others", "--cached", "--exclude-per-directory=.gitignore", NULL};
    folder_tracked tracked = {NULL, 0, ignores_case};
    folder_scan scan;
    naula_run_result listed;
    int is_same = 1;
    int is_alike = is_read_alike(what);
    run_git(list, &listed);
    CHECK(scan_repo(&tracked, &scan) == NAULA_OK);
    for (size_t at = 0; at < listed.output_length; at += strlen(listed.output + at) + 1) {
        if (folder_scan_file(&scan, listed.output + at) == NULL) {
            fprintf(stderr, "only git sees %s\n", listed.output + at);
            is_same = 0;
        }
    }
    for (size_t index = 0; is_alike && index < scan.count && count_paths(&listed) < scan.count; index++) {
        if (!is_listed(&listed, scan.files[index].path)) {
            fprintf(stderr, "only naula sees %s\n", scan.files[index].path);
        }
    }
    if (!is_same || (is_alike && count_paths(&listed) != scan.count)) {
        fprintf(stderr, "git lists %zu files and naula %zu with\n%s\n", count_paths(&listed), scan.count, what);
        check_failures++;
    }
    folder_scan_release(&scan);
    naula_run_result_release(&listed);
}

static void naula_ignores_what_git_ignores(void) {
    static const char *const written[] = {
        "a/**/a\n", "**/b\n", "/a/**\n!/a/b\n", "a b\n", "a b   \n", "a\\ \n", "\\!a\n\\#a\n", "\xEF\xBB\xBF*bc\n", "a/\n",
        "/*\n!/a\n", "b/a\n", "A\n", "[A-B]\n", "[[:upper:]]\n", "a//b\n", "/\n", "a**b\n", "***/a\n", "**\n!a\n", "a*b*c*\n",
        "[a\n", "a[/]b\n", "a/**b\n", "*.log\n!b.log\n", "\\[a\\]\n", "[B]\n", "[A-b]\n", "[^A]\n", "\\B\n",
        "a\\B\n", "[[:lower:]]\n", "[B-a]\n", "/a/b**/\n", "*\n!*/\n!/a/b**/ab\n", "/a/**\n!/a/b**/ab\n", "/a/a**\n",
        "a/*\n!a/b**/\n"};
    for (size_t index = 0; index < sizeof written / sizeof written[0]; index++) {
        write_file(".gitignore", written[index]);
        compare_with_git(written[index], 0);
        compare_with_git(written[index], 1);
    }
    for (int round = 0; round < 150; round++) {
        char top[512];
        char below[512];
        char both[1100];
        write_rules(top, sizeof top);
        write_rules(below, sizeof below);
        write_file(".gitignore", top);
        write_file("a/.gitignore", below);
        snprintf(both, sizeof both, "%s-- a/.gitignore\n%s", top, below);
        compare_with_git(both, round % 2);
    }
}

static void a_tracked_file_counts_in_an_ignored_folder(void) {
    const char *paths[] = {"b/ab", "A/B/ab"};
    folder_tracked tracked = {paths, 2, 1};
    folder_scan scan;
    write_file(".gitignore", "*\n");
    write_file("a/.gitignore", "");
    folder_tracked_sort(&tracked);
    CHECK(scan_repo(&tracked, &scan) == NAULA_OK);
    CHECK(scan.count == 2 && folder_scan_file(&scan, "a/b/ab") != NULL && folder_scan_file(&scan, "b/ab") != NULL);
    folder_scan_release(&scan);
}

/** A repo inside this one is an entry of its own, whose git folder is read no further. */
static void the_git_folder_of_an_inner_repo_is_one_entry(void) {
    folder_tracked tracked = {NULL, 0, 0};
    folder_scan scan;
    naula_refusal refusal;
    write_file(".gitignore", "");
    CHECK(cli_make_folders_below(REPO, "a/.git", &refusal) == NAULA_OK);
    write_file("a/.git/config", "");
    CHECK(scan_repo(&tracked, &scan) == NAULA_OK);
    CHECK(folder_scan_file(&scan, "a/.git") != NULL && folder_scan_file(&scan, "a/.git/config") == NULL);
    CHECK(folder_scan_file(&scan, ".git") == NULL && folder_scan_file(&scan, "a/b/ab") != NULL);
    folder_scan_release(&scan);
}

#if !defined(_WIN32)
/** Scans before and after `path` becomes a link to `target`, or a file that may run where there is none. */
static int is_same_once_replaced(const char *path, const char *target) {
    folder_tracked tracked = {NULL, 0, 0};
    folder_scan before;
    folder_scan after;
    char whole[512];
    snprintf(whole, sizeof whole, REPO "/%s", path);
    CHECK(scan_repo(&tracked, &before) == NAULA_OK);
    CHECK(target == NULL ? chmod(whole, 0755) == 0 : unlink(whole) == 0 && symlink(target, whole) == 0);
    CHECK(scan_repo(&tracked, &after) == NAULA_OK);
    const folder_file *old = folder_scan_file(&before, path);
    const folder_file *replaced = folder_scan_file(&after, path);
    CHECK(old != NULL && replaced != NULL);
    int is_same = old != NULL && replaced != NULL && folder_file_is_same(old, replaced);
    folder_scan_release(&before);
    folder_scan_release(&after);
    return is_same;
}

static void a_link_and_a_right_to_run_are_changes(void) {
    forget_ignore_files();
    write_file("a/ab", "b");
    CHECK(!is_same_once_replaced("a/ab", NULL));
    CHECK(!is_same_once_replaced("a/ab", "b"));
    CHECK(is_same_once_replaced("a/ab", "b"));
    uint8_t digest[DISK_HASH_SIZE];
    unsigned long error = 0;
    int is_executable = 0;
    CHECK(disk_file_hash(REPO "/a/ab", digest, &is_executable, &error) == NAULA_REFUSED && error != 0);
    CHECK(chmod(REPO "/b/ab", 0655) == 0);
    CHECK(disk_file_hash(REPO "/b/ab", digest, &is_executable, &error) == NAULA_OK && !is_executable);
    CHECK(chmod(REPO "/b/ab", 0744) == 0);
    CHECK(disk_file_hash(REPO "/b/ab", digest, &is_executable, &error) == NAULA_OK && is_executable);
    CHECK(!is_same_once_replaced("a/ab", "abc"));
}
#endif

static void expect_refused_with(const folder_tracked *tracked, const char *code, const char *detail) {
    folder_scan scan;
    ignore_rules rules;
    naula_refusal refusal = {sizeof refusal, "", "", NULL};
    memset(&rules, 0, sizeof rules);
    CHECK(folder_scan_take(REPO, tracked, &rules, 1, WORKERS, &scan, &refusal) == NAULA_REFUSED);
    if (strcmp(refusal.code, code) != 0 || strstr(refusal.detail, detail) == NULL) {
        fprintf(stderr, "refused %s: %s\nexpected %s with %s\n", refusal.code, refusal.detail, code, detail);
        check_failures++;
    }
    folder_scan_release(&scan);
    ignore_rules_release(&rules);
}

static void expect_refused_scan(const char *code, const char *detail) {
    folder_tracked tracked = {NULL, 0, 0};
    expect_refused_with(&tracked, code, detail);
}

static void take_away(disk_test_point point, const char *name, void *path) {
    if (point == DISK_TEST_BEFORE_FILE_OPEN && strcmp(name, REPO "/b/.gitignore") == 0) {
        remove(path);
    }
}

/** A name the folder listed that then answers to nothing may as well be one this system cannot open. */
static void a_listed_file_that_is_gone_is_refused(void) {
    forget_ignore_files();
    write_file("b/gone", "x");
    naula_disk_test_hook(take_away, REPO "/b/gone");
    expect_refused_scan("ci-file-unreadable", "b/gone");
    naula_disk_test_hook(NULL, NULL);
}

#if defined(_WIN32)
#define EXACT_SIZE 4096

/** Writes the path of `name` in the repo in the form that has Windows take it as it is, however long. */
static void write_exact_path(const wchar_t *name, wchar_t path[EXACT_SIZE]) {
    wchar_t folder[MAX_PATH];
    CHECK(GetFullPathNameW(L"" NAULA_SCAN_SCRATCH, MAX_PATH, folder, NULL) != 0);
    swprintf(path, EXACT_SIZE, L"\\\\?\\%ls\\repo\\%ls", folder, name);
}

static void change_strange_file(const wchar_t *name, int is_made) {
    wchar_t path[EXACT_SIZE];
    write_exact_path(name, path);
    if (is_made) {
        HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(file != INVALID_HANDLE_VALUE);
        CloseHandle(file);
    } else {
        CHECK(DeleteFileW(path));
    }
}

static void a_name_windows_takes_for_another_is_refused(void) {
    static const wchar_t *const names[] = {L"x.", L"x ", L"abc.", L"aux.txt"};
    static const char *const shown[] = {"x.", "x ", "abc.", "aux.txt"};
    forget_ignore_files();
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        change_strange_file(names[index], 1);
        expect_refused_scan("ci-name-unsafe", shown[index]);
        change_strange_file(names[index], 0);
    }
}

/** `> nul` in a shell that is not Windows' own leaves a file by that name. */
static void an_ignored_name_windows_takes_for_another_is_passed_over(void) {
    static const wchar_t *const names[] = {L"nul", L"log.", L"a\\b\\aux.txt"};
    static const char *const shown[] = {"nul", "log.", "a/b/aux.txt"};
    static const char *const rules[] = {"nul\nlog.\na/\n", "*\n"};
    static const char *const others[] = {"nul/\nlog.x\n", "nul\n!nul\nlog.\n!log.\n", "nul\n!nul/\nlog.\n!log./\n"};
    forget_ignore_files();
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        change_strange_file(names[index], 1);
        for (size_t rule = 0; rule < sizeof rules / sizeof rules[0]; rule++) {
            folder_tracked tracked = {NULL, 0, 0};
            folder_scan scan;
            write_file(".gitignore", rules[rule]);
            CHECK(scan_repo(&tracked, &scan) == NAULA_OK && folder_scan_file(&scan, shown[index]) == NULL);
            folder_scan_release(&scan);
        }
        for (size_t rule = 0; rule < sizeof others / sizeof others[0]; rule++) {
            write_file(".gitignore", others[rule]);
            expect_refused_scan("ci-name-unsafe", shown[index]);
        }
        change_strange_file(names[index], 0);
    }
    forget_ignore_files();
}

/** A file git tracks counts in an ignored folder too, so the folder's name is not passed over. */
static void an_ignored_name_with_a_tracked_file_is_refused(void) {
    static const wchar_t *const names[] = {L"aux", L"gen."};
    static const char *const shown[] = {"aux", "gen."};
    const char *paths[] = {"aux/x", "gen./x"};
    const char *similar[] = {"auxiliary/x", "gen.x"};
    forget_ignore_files();
    write_file(".gitignore", "aux\ngen.\n");
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        const folder_tracked tracked = {&paths[index], 1, 0};
        folder_tracked other = {&similar[index], 1, 0};
        folder_scan scan;
        wchar_t path[EXACT_SIZE];
        write_exact_path(names[index], path);
        CHECK(CreateDirectoryW(path, NULL));
        expect_refused_with(&tracked, "ci-name-unsafe", shown[index]);
        CHECK(scan_repo(&other, &scan) == NAULA_OK);
        folder_scan_release(&scan);
        change_strange_file(index == 0 ? L"aux\\x" : L"gen.\\x", 1);
        expect_refused_with(&tracked, "ci-name-unsafe", shown[index]);
        change_strange_file(index == 0 ? L"aux\\x" : L"gen.\\x", 0);
        CHECK(RemoveDirectoryW(path));
    }
    forget_ignore_files();
}
#endif

#if !defined(__APPLE__)
/** Makes `levels` folders inside each other, all named `d`. */
static void make_deep_folder(size_t levels) {
#if defined(_WIN32)
    wchar_t path[EXACT_SIZE];
    write_exact_path(L"d", path);
    size_t length = wcslen(path);
#else
    char path[4096] = REPO "/d";
    size_t length = strlen(path);
#endif
    for (size_t level = 0; level < levels; level++, length += 2) {
#if defined(_WIN32)
        CHECK(CreateDirectoryW(path, NULL));
        wcscpy(path + length, L"\\d");
#else
        CHECK(mkdir(path, 0755) == 0);
        strcpy(path + length, "/d");
#endif
    }
}

/** @implNote Left out on macOS, which opens no path of more than 1,024 characters. */
static void a_folder_too_deep_is_refused(void) {
    static char path[2 * 1001 + 1];
    folder_tracked tracked = {NULL, 0, 0};
    folder_scan scan;
    unsigned long error = 0;
    disk_removal_refusal reason;
    forget_ignore_files();
    make_deep_folder(1001);
    for (size_t level = 0; level < 1001; level++) {
        memcpy(path + 2 * level, "d/", 2);
    }
    path[2 * 1001 - 1] = '\0';
    expect_refused_scan("ci-folder-too-deep", "d/d/d/...");
    CHECK(disk_tree_remove(REPO, path, &reason, &error) == NAULA_OK);
    CHECK(scan_repo(&tracked, &scan) == NAULA_OK);
    folder_scan_release(&scan);
    CHECK(disk_tree_remove(REPO, "d", &reason, &error) == NAULA_OK);
}
#endif

static void every_failed_allocation_is_answered(void) {
    folder_tracked tracked = {NULL, 0, 0};
    folder_scan scan;
    write_file(".gitignore", "*b*\n[a]*\n!**/abc\n");
    uint64_t before = naula_memory_live_blocks();
    naula_memory_fail_at(0);
    CHECK(scan_repo(&tracked, &scan) == NAULA_OK);
    uint64_t attempts = naula_memory_attempts();
    folder_scan_release(&scan);
    CHECK(attempts > 0 && naula_memory_live_blocks() == before);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        naula_memory_fail_at(attempt);
        CHECK(scan_repo(&tracked, &scan) == NAULA_OUT_OF_MEMORY);
        naula_memory_fail_at(0);
        folder_scan_release(&scan);
        CHECK(naula_memory_live_blocks() == before);
    }
}

int main(void) {
    make_tree();
    naula_ignores_what_git_ignores();
    a_tracked_file_counts_in_an_ignored_folder();
    the_git_folder_of_an_inner_repo_is_one_entry();
#if !defined(_WIN32)
    a_link_and_a_right_to_run_are_changes();
#endif
    a_listed_file_that_is_gone_is_refused();
#if defined(_WIN32)
    a_name_windows_takes_for_another_is_refused();
    an_ignored_name_windows_takes_for_another_is_passed_over();
    an_ignored_name_with_a_tracked_file_is_refused();
#endif
#if !defined(__APPLE__)
    a_folder_too_deep_is_refused();
#endif
    every_failed_allocation_is_answered();
    return check_summary("folder_scan_test");
}
