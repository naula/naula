#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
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
                                     "[[:alpha:]]", "[[:none:]]", "[]a]", "[a-]", "[[:punct:]-]", "log", "#", "!", "-", "c"};

/** Whether every git reads the rules alike: git 2.47 takes the stars of `b**` before a slash for folders, 2.54 does not. */
static int is_read_alike(const char *text) {
    for (const char *stars = strstr(text, "**"); stars != NULL; stars = strstr(stars, "**")) {
        int is_at_a_start = stars == text || strchr("/!\n", stars[-1]) != NULL;
        stars += strspn(stars, "*");
        if (!is_at_a_start && *stars == '/') {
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

static void make_rules(char *text, size_t size) {
    do {
        write_rules(text, size);
    } while (!is_read_alike(text));
}

static naula_status scan_repo(folder_tracked *tracked, folder_scan *scan) {
    ignore_rules rules;
    naula_refusal refusal;
    memset(&rules, 0, sizeof rules);
    rules.ignores_case = tracked->ignores_case;
    naula_status status = folder_scan_take(REPO, tracked, &rules, 1, scan, &refusal);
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

/** Compares what naula sees with the files git would add. */
static void compare_with_git(const char *what, int ignores_case) {
    const char *list[] = {"-c", ignores_case ? "core.ignoreCase=true" : "core.ignoreCase=false", "ls-files", "-z",
                          "--others", "--cached", "--exclude-per-directory=.gitignore", NULL};
    folder_tracked tracked = {NULL, 0, ignores_case};
    folder_scan scan;
    naula_run_result listed;
    int is_same = 1;
    run_git(list, &listed);
    CHECK(scan_repo(&tracked, &scan) == NAULA_OK);
    for (size_t at = 0; at < listed.output_length; at += strlen(listed.output + at) + 1) {
        if (folder_scan_file(&scan, listed.output + at) == NULL) {
            fprintf(stderr, "only git sees %s\n", listed.output + at);
            is_same = 0;
        }
    }
    for (size_t index = 0; index < scan.count && count_paths(&listed) < scan.count; index++) {
        if (!is_listed(&listed, scan.files[index].path)) {
            fprintf(stderr, "only naula sees %s\n", scan.files[index].path);
        }
    }
    if (!is_same || count_paths(&listed) != scan.count) {
        fprintf(stderr, "git lists %zu files and naula %zu with\n%s\n", count_paths(&listed), scan.count, what);
        check_failures++;
    }
    folder_scan_release(&scan);
    naula_run_result_release(&listed);
}

static void naula_ignores_what_git_ignores(void) {
    static const char *const written[] = {
        "a/**/a\n", "**/b\n", "/a/**\n!/a/b\n", "a b\n", "a b   \n", "a\\ \n", "\\!a\n\\#a\n", "\xEF\xBB\xBF" "abc\n", "a/\n",
        "/*\n!/a\n", "b/a\n", "A\n", "[A-B]\n", "[[:upper:]]\n", "a//b\n", "/\n", "a**b\n", "***/a\n", "**\n!a\n", "a*b*c*\n",
        "[a\n", "a[/]b\n", "a/**b\n", "*.log\n!b.log\n", "\\[a\\]\n"};
    for (size_t index = 0; index < sizeof written / sizeof written[0]; index++) {
        write_file(".gitignore", written[index]);
        compare_with_git(written[index], 0);
        compare_with_git(written[index], 1);
    }
    for (int round = 0; round < 150; round++) {
        char top[512];
        char below[512];
        char both[1100];
        make_rules(top, sizeof top);
        make_rules(below, sizeof below);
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
    write_file(".gitignore", "");
    write_file("a/ab", "b");
    CHECK(!is_same_once_replaced("a/ab", NULL));
    CHECK(!is_same_once_replaced("a/ab", "b"));
    CHECK(is_same_once_replaced("a/ab", "b"));
    CHECK(!is_same_once_replaced("a/ab", "abc"));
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
    every_failed_allocation_is_answered();
    return check_summary("folder_scan_test");
}
