#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "naula/git.h"
#include "naula/run.h"
#include "naula/json.h"

#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#define GETCWD _getcwd
#define CHDIR _chdir
#define NAULA_PROGRAM_SUFFIX ".exe"
#define OPEN_PROCESS _popen
#define CLOSE_PROCESS _pclose
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#define GETCWD getcwd
#define CHDIR chdir
#define NAULA_PROGRAM_SUFFIX ""
#define OPEN_PROCESS popen
#define CLOSE_PROCESS pclose
#endif

#ifndef NAULA_FIXTURE_ROOT
#error "NAULA_FIXTURE_ROOT names the folder make_repositories.cmake builds"
#endif

#define LINEAR NAULA_FIXTURE_ROOT "/linear"
#define MERGED NAULA_FIXTURE_ROOT "/merged"
#define WIDE NAULA_FIXTURE_ROOT "/wide"
#define REMOTE NAULA_FIXTURE_ROOT "/remote"
#define FETCHED NAULA_FIXTURE_ROOT "/fetched"
#define FLOOD_BYTES (1024 * 1024)

static const char *own_program;

typedef struct revision {
    char hex[65];
} revision;

static int resolve(const char *repository, const char *name, revision *found) {
    const char *arguments[] = {"git", "rev-parse", name, NULL};
    naula_run_result result;
    naula_refusal refusal;
    memset(found, 0, sizeof *found);
    if (naula_run(arguments, repository, NULL, &result, &refusal) != NAULA_OK || result.exit_code != 0) {
        fprintf(stderr, "cannot resolve %s in %s\n", name, repository);
        check_failures++;
        naula_run_result_release(&result);
        return 0;
    }
    size_t length = strcspn(result.output, "\r\n");
    snprintf(found->hex, sizeof found->hex, "%.*s", (int)length, result.output);
    naula_run_result_release(&result);
    return 1;
}

static void state_id(const revision *commit, char text[80]) {
    snprintf(text, 80, "git:%s", commit->hex);
}

static void expect_root(const char *repository, const char *ref, const char *expected_name, const char *label) {
    revision expected;
    char root[65] = "";
    naula_refusal refusal;
    CHECK(resolve(repository, expected_name, &expected));
    CHECK(naula_git_first_parent_root(repository, ref, root, &refusal) == NAULA_OK);
    check_text(root, expected.hex, label);
}

static void root_of_a_linear_history(void) {
    expect_root(LINEAR, "main", "main~2", "linear root");
}

static void root_follows_first_parents_past_a_merged_second_root(void) {
    revision second_root;
    revision first_root;
    CHECK(resolve(MERGED, "main^1~1", &first_root));
    CHECK(resolve(MERGED, "second", &second_root));
    CHECK(strcmp(first_root.hex, second_root.hex) != 0);
    expect_root(MERGED, "main", "main^1~1", "merged root");
}

static void root_of_a_sha256_repository(void) {
    char root[65] = "";
    naula_refusal refusal;
    CHECK(naula_git_first_parent_root(WIDE, "main", root, &refusal) == NAULA_OK);
    CHECK(strlen(root) == 64);
    expect_root(WIDE, "main", "main", "sha256 root");
}

static void fork_exception_accepts_its_first_own_commit(void) {
    revision own;
    char text[80];
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    naula_refusal refusal;
    CHECK(resolve(LINEAR, "main~1", &own));
    state_id(&own, text);
    CHECK(naula_git_repository_id(LINEAR, "main", text, &id, &refusal) == NAULA_OK);
    check_text(id.commit, own.hex, "fork id");
    naula_id_release(&id);
}

static void fork_exception_refuses_the_root(void) {
    revision root;
    char text[80];
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    naula_refusal refusal;
    CHECK(resolve(LINEAR, "main~2", &root));
    state_id(&root, text);
    CHECK(naula_git_repository_id(LINEAR, "main", text, &id, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "fork-id-is-root", "root refusal");
}

static void fork_exception_refuses_a_commit_off_the_line(void) {
    revision off_line;
    char text[80];
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    naula_refusal refusal;
    CHECK(resolve(MERGED, "second", &off_line));
    state_id(&off_line, text);
    CHECK(naula_git_repository_id(MERGED, "main", text, &id, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "fork-id-not-on-line", "off line refusal");
}

static void id_kept_across_a_fast_forward(void) {
    naula_refusal refusal;
    CHECK(naula_git_check_id_kept(LINEAR, "previous", NULL, "main", NULL, &refusal) == NAULA_OK);
}

static void id_changed_by_a_rebase_across_the_root_is_refused(void) {
    naula_refusal refusal;
    CHECK(naula_git_check_id_kept(LINEAR, "main", NULL, "rewritten", NULL, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "id-changed", "changed refusal");
}

static void id_change_allowed_when_the_new_tip_states_the_fork_exception(void) {
    revision own;
    char text[80];
    naula_refusal refusal;
    CHECK(resolve(LINEAR, "rewritten", &own));
    state_id(&own, text);
    CHECK(naula_git_check_id_kept(LINEAR, "main", NULL, "rewritten", text, &refusal) == NAULA_OK);
}

static void id_kept_when_the_stated_id_is_unchanged(void) {
    revision own;
    char text[80];
    naula_refusal refusal;
    CHECK(resolve(LINEAR, "main~1", &own));
    state_id(&own, text);
    CHECK(naula_git_check_id_kept(LINEAR, "main", text, "main", text, &refusal) == NAULA_OK);
}

static void id_change_refused_when_a_stated_id_is_dropped(void) {
    revision own;
    char text[80];
    naula_refusal refusal;
    CHECK(resolve(LINEAR, "main~1", &own));
    state_id(&own, text);
    CHECK(naula_git_check_id_kept(LINEAR, "main", text, "main", NULL, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "id-changed", "dropped stated id");
}

static void id_change_refused_when_a_stated_id_is_replaced(void) {
    revision first;
    revision second;
    char first_text[80];
    char second_text[80];
    naula_refusal refusal;
    CHECK(resolve(LINEAR, "main~1", &first));
    CHECK(resolve(LINEAR, "main", &second));
    state_id(&first, first_text);
    state_id(&second, second_text);
    CHECK(naula_git_check_id_kept(LINEAR, "main", first_text, "main", second_text, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "id-changed", "replaced stated id");
}

static void parents_and_ancestry(void) {
    naula_refusal refusal;
    revision merge_tip;
    size_t count = 0;
    int ancestor = 0;
    CHECK(resolve(MERGED, "main", &merge_tip));
    CHECK(naula_git_parent_count(MERGED, merge_tip.hex, &count, &refusal) == NAULA_OK);
    CHECK(count == 2);
    CHECK(naula_git_parent_count(MERGED, "second", &count, &refusal) == NAULA_OK);
    CHECK(count == 0);
    CHECK(naula_git_is_ancestor(LINEAR, "previous", "main", &ancestor, &refusal) == NAULA_OK);
    CHECK(ancestor == 1);
    CHECK(naula_git_is_ancestor(LINEAR, "main", "previous", &ancestor, &refusal) == NAULA_OK);
    CHECK(ancestor == 0);
}

static void check_version_accepts_the_installed_git(void) {
    naula_refusal refusal;
    CHECK(naula_git_check_version(&refusal) == NAULA_OK);
}

static void file_url(const char *path, char *url, size_t capacity) {
    snprintf(url, capacity, "file://%s%s", path[0] == '/' ? "" : "/", path);
}

static void fetch_commits_with_tree_filter_reads_no_trees(void) {
    char url[1100];
    naula_refusal refusal;
    naula_run_result result;
    const char *listing[] = {"git", "rev-list", "--objects", "--missing=print", "FETCH_HEAD", NULL};
    file_url(REMOTE, url, sizeof url);
    CHECK(naula_git_fetch_commits(FETCHED, url, "main", &refusal) == NAULA_OK);
    CHECK(naula_run(listing, FETCHED, NULL, &result, &refusal) == NAULA_OK);
    CHECK(result.exit_code == 0);
    CHECK(strstr(result.output, "?") != NULL);
    naula_run_result_release(&result);
    char fetched_root[65] = "";
    revision remote_root;
    CHECK(resolve(REMOTE, "main~1", &remote_root));
    CHECK(naula_git_first_parent_root(FETCHED, "FETCH_HEAD", fetched_root, &refusal) == NAULA_OK);
    check_text(fetched_root, remote_root.hex, "fetched root");
}

static void run_passes_an_argument_with_spaces_and_quotes(void) {
    const char *arguments[] = {own_program, "--print-arguments", "a b", "he said \"hi\"", "trailing\\", "dir with space\\",
                               "", "plain", "two\\\\\"quotes", NULL};
    const char *expected = "[a b]\n[he said \"hi\"]\n[trailing\\]\n[dir with space\\]\n[]\n[plain]\n[two\\\\\"quotes]\n";
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_OK);
    CHECK(result.exit_code == 0);
    check_text(result.output, expected, "echoed arguments");
    naula_run_result_release(&result);
}

static void run_collects_large_output_on_both_streams(void) {
    const char *arguments[] = {own_program, "--flood", NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_OK);
    CHECK(result.exit_code == 3);
    CHECK(result.output_length == FLOOD_BYTES);
    CHECK(strlen(result.error) == FLOOD_BYTES);
    naula_run_result_release(&result);
}

static void run_says_a_missing_program_is_not_found(void) {
    const char *arguments[] = {"naula-no-such-program", NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_NOT_FOUND);
    check_text(refusal.code, "program-not-found", "missing program");
    naula_run_result_release(&result);
}

static void run_gives_the_child_the_added_environment(void) {
    const char *arguments[] = {own_program, "--print-environment", "NAULA_TEST_ADDED", NULL};
    const char *added[] = {"NAULA_TEST_ADDED=with value", NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, NULL, added, &result, &refusal) == NAULA_OK);
    check_text(result.output, "with value\n", "added variable");
    naula_run_result_release(&result);
}

static void git_children_never_wait_for_a_person(void) {
    const char *arguments[] = {own_program, "--print-environment", "GIT_TERMINAL_PROMPT", NULL};
    naula_git_environment_entries entries;
    naula_run_result result;
    naula_refusal refusal;
    naula_git_environment(&entries);
    CHECK(naula_run(arguments, NULL, entries.list, &result, &refusal) == NAULA_OK);
    check_text(result.output, "0\n", "GIT_TERMINAL_PROMPT");
    naula_run_result_release(&result);
}

static int copy_file(const char *from, const char *to) {
    FILE *source = fopen(from, "rb");
    FILE *target = source == NULL ? NULL : fopen(to, "wb");
    char block[4096];
    size_t got;
    int copied = source != NULL && target != NULL;
    while (copied && (got = fread(block, 1, sizeof block, source)) > 0) {
        copied = fwrite(block, 1, got, target) == got;
    }
    if (source != NULL) {
        fclose(source);
    }
    if (target != NULL) {
        fclose(target);
    }
    return copied;
}

static void set_variable(const char *name, const char *value) {
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

static void remove_variable(const char *name) {
#if defined(_WIN32)
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

static void run_replaces_a_variable_the_parent_already_has(void) {
    const char *arguments[] = {own_program, "--print-environment", "NAULA_TEST_OVERRIDDEN", NULL};
    const char *added[] = {"NAULA_TEST_OVERRIDDEN=added", NULL};
    naula_run_result result;
    naula_refusal refusal;
    set_variable("NAULA_TEST_OVERRIDDEN", "parent");
    CHECK(naula_run(arguments, NULL, added, &result, &refusal) == NAULA_OK);
    check_text(result.output, "added\n", "overridden variable");
    naula_run_result_release(&result);
}

static void git_children_never_inherit_another_repository(void) {
    static const char *const names[] = {"GIT_DIR", "GIT_WORK_TREE", "GIT_CONFIG_GLOBAL", "GIT_CONFIG_KEY_0",
                                        "GIT_EXEC_PATH", "GIT_SSH_COMMAND"};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        set_variable(names[index], "inherited");
    }
    naula_git_environment_entries entries;
    naula_git_environment(&entries);
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        const char *arguments[] = {own_program, "--print-environment", names[index], NULL};
        naula_run_result result;
        naula_refusal refusal;
        CHECK(naula_run(arguments, NULL, entries.list, &result, &refusal) == NAULA_OK);
        int inherited = result.output != NULL && strcmp(result.output, "inherited\n") == 0;
        if (inherited) {
            fprintf(stderr, "%s reached the git child\n", names[index]);
        }
        CHECK(!inherited);
        naula_run_result_release(&result);
    }
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        remove_variable(names[index]);
    }
}

static void run_removes_the_variables_an_entry_names_without_a_value(void) {
    set_variable("NAULA_TEST_REMOVED", "parent");
    set_variable("NAULA_TEST_PREFIXED_ONE", "parent");
    const char *removed[] = {"NAULA_TEST_REMOVED", "NAULA_TEST_PREFIXED_*", NULL};
    const char *names[] = {"NAULA_TEST_REMOVED", "NAULA_TEST_PREFIXED_ONE"};
    for (size_t index = 0; index < 2; index++) {
        const char *arguments[] = {own_program, "--print-environment", names[index], NULL};
        naula_run_result result;
        naula_refusal refusal;
        CHECK(naula_run(arguments, NULL, removed, &result, &refusal) == NAULA_OK);
        check_text(result.output, "(unset)\n", names[index]);
        naula_run_result_release(&result);
    }
}

#if defined(_WIN32)
#define PATH_BREAK ";"
#define SYSTEM_FOLDER "C:\\Windows"
#else
#define PATH_BREAK ":"
#define SYSTEM_FOLDER "/usr/bin"
#endif

static void expect_fake_tool(const char *path, naula_status expected) {
    const char *arguments[] = {"naula-fake-tool", "--print-arguments", NULL};
    naula_run_result result;
    naula_refusal refusal;
    set_variable("PATH", path);
    naula_status status = naula_run(arguments, NULL, NULL, &result, &refusal);
    if (status != expected) {
        fprintf(stderr, "with the PATH \"%s\" the planted program answers %d\n", path, (int)status);
        check_failures++;
    }
    if (status != NAULA_OK) {
        check_text(refusal.code, "program-not-found", "planted program");
    }
    naula_run_result_release(&result);
}

/** An empty entry, one that names no root and, on Windows, one that leaves out the drive all mean the folder naula is in. */
static void run_never_runs_a_program_from_the_current_directory(void) {
    static const char *const folder = NAULA_FIXTURE_ROOT "/home";
    static const char *const fake = NAULA_FIXTURE_ROOT "/home/naula-fake-tool" NAULA_PROGRAM_SUFFIX;
    static const char *const relative[] = {
        SYSTEM_FOLDER,
        PATH_BREAK SYSTEM_FOLDER,
        SYSTEM_FOLDER PATH_BREAK,
        SYSTEM_FOLDER PATH_BREAK PATH_BREAK SYSTEM_FOLDER,
        PATH_BREAK,
        ".",
        "." PATH_BREAK SYSTEM_FOLDER,
        SYSTEM_FOLDER PATH_BREAK "../home",
#if defined(_WIN32)
        "\\.",
        " " PATH_BREAK SYSTEM_FOLDER,
#endif
    };
    char previous[1024];
    char original_path[8192];
    const char *path_now = getenv("PATH");
    snprintf(original_path, sizeof original_path, "%s", path_now == NULL ? "" : path_now);
    CHECK(copy_file(own_program, fake));
#if !defined(_WIN32)
    CHECK(chmod(fake, 0755) == 0);
#endif
    CHECK(GETCWD(previous, sizeof previous) != NULL);
    CHECK(CHDIR(folder) == 0);
    for (size_t index = 0; index < sizeof relative / sizeof relative[0]; index++) {
        expect_fake_tool(relative[index], NAULA_NOT_FOUND);
    }
#if defined(_WIN32)
    char drive[] = "X:" PATH_BREAK SYSTEM_FOLDER;
    char rooted[1100];
    CHECK(GETCWD(rooted, sizeof rooted) != NULL);
    drive[0] = rooted[0];
    expect_fake_tool(drive, NAULA_NOT_FOUND);
    expect_fake_tool(rooted + 2, NAULA_NOT_FOUND);
#endif
    expect_fake_tool(PATH_BREAK NAULA_FIXTURE_ROOT "/home", NAULA_OK);
    set_variable("PATH", original_path);
    CHECK(CHDIR(previous) == 0);
}

static int print_environment(const char *name) {
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    const char *value = getenv(name);
    printf("%s\n", value == NULL ? "(unset)" : value);
    return 0;
}

static int print_arguments(int count, char **values) {
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    for (int index = 2; index < count; index++) {
        printf("[%s]\n", values[index]);
    }
    return 0;
}

static int copy_input(void) {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    char block[512];
    size_t got;
    while ((got = fread(block, 1, sizeof block, stdin)) > 0) {
        fwrite(block, 1, got, stdout);
    }
    return 0;
}

static void run_passes_input_and_then_end_of_file(void) {
    const char *arguments[] = {own_program, "--copy-input", NULL};
    const char input[] = "protocol=https\nhost=example.org\n\n";
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run_with_input(arguments, NULL, NULL, input, sizeof input - 1, &result, &refusal) == NAULA_OK);
    CHECK(result.exit_code == 0);
    check_text(result.output, input, "copied input");
    naula_run_result_release(&result);
    CHECK(naula_run_with_input(arguments, NULL, NULL, "", 0, &result, &refusal) == NAULA_OK);
    check_text(result.output, "", "empty input");
    naula_run_result_release(&result);
}

static void run_refuses_input_past_its_limit(void) {
    static char input[NAULA_RUN_INPUT_LIMIT + 1];
    const char *arguments[] = {own_program, "--copy-input", NULL};
    naula_run_result result;
    naula_refusal refusal;
    memset(input, 'x', sizeof input);
    CHECK(naula_run_with_input(arguments, NULL, NULL, input, sizeof input, &result, &refusal) == NAULA_MALFORMED);
    check_text(refusal.code, "run-input-too-large", "input past the limit");
    naula_run_result_release(&result);
}

#define WAIT_TENTHS 100

static void pause_tenth(void) {
#if defined(_WIN32)
    Sleep(100);
#else
    struct timespec tenth = {0, 100 * 1000 * 1000};
    nanosleep(&tenth, NULL);
#endif
}

/** Says `started`, then `seen` once `path` is there, or `too late` when nobody made it in time. */
static int start_and_wait_for(const char *path) {
    puts("started");
    fflush(stdout);
    for (int tenth = 0; tenth < WAIT_TENTHS; tenth++) {
        FILE *made = fopen(path, "rb");
        if (made != NULL) {
            fclose(made);
            puts("seen");
            return 0;
        }
        pause_tenth();
    }
    puts("too late");
    return 1;
}

/** Runs the arguments after `--show` shown, and ends as that program does; 99 and the code of a refusal. */
static int show(char **arguments) {
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    int exit_code = 0;
    naula_refusal refusal = {sizeof refusal, "", "", NULL};
    if (naula_run_shown((const char *const *)arguments, NULL, NULL, &exit_code, &refusal) != NAULA_OK) {
        puts(refusal.code);
        return 99;
    }
    return exit_code;
}

static void run_shown_keeps_the_streams_and_the_exit_code(void) {
    const char *arguments[] = {own_program, "--show", own_program, "--flood", NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_OK);
    CHECK(result.exit_code == 3);
    CHECK(result.output_length == FLOOD_BYTES && strlen(result.error) == FLOOD_BYTES);
    naula_run_result_release(&result);
}

static void run_shown_passes_words_as_written_and_no_input(void) {
    const char *words[] = {own_program, "--show", own_program, "--print-arguments", "a b", "", "he said \"hi\"", NULL};
    const char *copy[] = {own_program, "--show", own_program, "--copy-input", NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(words, NULL, NULL, &result, &refusal) == NAULA_OK);
    check_text(result.output, "[a b]\n[]\n[he said \"hi\"]\n", "shown arguments");
    naula_run_result_release(&result);
    CHECK(naula_run_with_input(copy, NULL, NULL, "typed", 5, &result, &refusal) == NAULA_OK);
    check_text(result.output, "", "the input of a shown program");
    naula_run_result_release(&result);
}

static void run_shown_says_a_missing_program_is_not_found(void) {
    const char *arguments[] = {own_program, "--show", "naula-no-such-program", NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_OK);
    CHECK(result.exit_code == 99);
    check_text(result.output, "program-not-found\n", "the refusal");
    naula_run_result_release(&result);
}

static void run_shown_shows_output_before_the_program_ends(void) {
    static const char *const seen = NAULA_FIXTURE_ROOT "/seen";
    char command[4096];
    char line[64] = "";
    remove(seen);
    snprintf(command, sizeof command, "%s --show %s --start-and-wait-for %s", own_program, own_program, seen);
    FILE *output = OPEN_PROCESS(command, "r");
    CHECK(output != NULL);
    if (output == NULL) {
        return;
    }
    CHECK(fgets(line, sizeof line, output) != NULL && strcmp(line, "started\n") == 0);
    FILE *made = fopen(seen, "wb");
    CHECK(made != NULL && fclose(made) == 0);
    CHECK(fgets(line, sizeof line, output) != NULL);
    check_text(line, "seen\n", "what the program says once its first line was read");
    CHECK(CLOSE_PROCESS(output) == 0);
    remove(seen);
}

static int flood(void) {
    char block[1024];
    memset(block, 'x', sizeof block);
    for (int written = 0; written < FLOOD_BYTES; written += (int)sizeof block) {
        fwrite(block, 1, sizeof block, stdout);
        fwrite(block, 1, sizeof block, stderr);
    }
    return 3;
}

#if defined(_WIN32)
#define close_output(descriptor) _close(descriptor)
#define pause_seconds(seconds) Sleep((seconds) * 1000u)
#else
#define close_output(descriptor) close(descriptor)
#define pause_seconds(seconds) sleep(seconds)
#endif

/** Closes both outputs and lives on, so its caller sees them end long before it does. */
static int outlive_output(void) {
    close_output(1);
    close_output(2);
    pause_seconds(15u);
    return 0;
}

static void run_stops_a_program_that_closed_its_output(void) {
    const char *arguments[] = {own_program, "--outlive-output", NULL};
    naula_run_limits limits = {sizeof limits, 1000, NULL, NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run_limited(arguments, NULL, NULL, NULL, 0, &limits, &result, &refusal) == NAULA_TIMED_OUT);
    check_text(refusal.code, "run-timed-out", "a program without outputs");
}

#if defined(_WIN32)
#define LONG_PART L"a folder whose name is long enough that two of them reach past what Windows calls the longest path, " \
                  L"which is two hundred and sixty characters"

/** Makes `<fixtures>/<long>/<long>` and copies this program into it; `folder` answers the plain path as UTF-8. */
static void copy_below_a_long_path(wchar_t *wide, size_t capacity, char *folder, size_t folder_capacity) {
    wchar_t root[512];
    wchar_t from[1024];
    wchar_t to[1024];
    CHECK(GetFullPathNameW(L"" NAULA_FIXTURE_ROOT, 512, root, NULL) > 0);
    swprintf(wide, capacity, L"\\\\?\\%ls\\%ls", root, LONG_PART);
    CreateDirectoryW(wide, NULL);
    swprintf(wide, capacity, L"\\\\?\\%ls\\%ls\\%ls", root, LONG_PART, LONG_PART);
    CreateDirectoryW(wide, NULL);
    swprintf(to, 1024, L"%ls\\copy.exe", wide);
    CHECK(GetModuleFileNameW(NULL, from, 1024) > 0 && CopyFileW(from, to, FALSE));
    CHECK(WideCharToMultiByte(CP_UTF8, 0, wide + 4, -1, folder, (int)folder_capacity, NULL, NULL) > 0);
}

static void remove_long_path(wchar_t *wide) {
    wchar_t copy[1024];
    swprintf(copy, 1024, L"%ls\\copy.exe", wide);
    for (int attempt = 0; attempt < 50 && !DeleteFileW(copy); attempt++) {
        Sleep(20);
    }
    CHECK(RemoveDirectoryW(wide));
    *wcsrchr(wide, L'\\') = L'\0';
    CHECK(RemoveDirectoryW(wide));
}

static void run_starts_a_program_at_a_long_path(void) {
    wchar_t wide[1024];
    char folder[2048];
    char program[2100];
    copy_below_a_long_path(wide, 1024, folder, sizeof folder);
    snprintf(program, sizeof program, "%s\\copy.exe", folder);
    const char *arguments[] = {program, "--print-arguments", "found", NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(strlen(program) > 260);
    naula_status status = naula_run(arguments, NULL, NULL, &result, &refusal);
    check_text(status == NAULA_OK ? result.output : refusal.detail, "[found]\n", "a program at a long path");
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    remove_long_path(wide);
}

/** Without naula asking otherwise Windows shows a dialog for such a file, and the start waits for somebody to close it. */
static void run_refuses_a_file_that_is_no_program_without_a_dialog(void) {
    const char *path = NAULA_FIXTURE_ROOT "/no-program.exe";
    const char *arguments[] = {path, NULL};
    naula_run_result result;
    naula_refusal refusal;
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL && fputs("text", file) >= 0);
    CHECK(file != NULL && fclose(file) == 0);
    UINT before = SetErrorMode(0);
    CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_REFUSED);
    CHECK(GetErrorMode() == 0);
    SetErrorMode(before);
    check_text(refusal.code, "run-failed", "a file that is no program");
}

static void run_says_a_directory_is_too_long_to_run_in(void) {
    wchar_t wide[1024];
    char folder[2048];
    copy_below_a_long_path(wide, 1024, folder, sizeof folder);
    const char *arguments[] = {own_program, "--print-arguments", NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, folder, NULL, &result, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "run-directory-too-long", "a directory Windows starts no program in");
    remove_long_path(wide);
}
#endif

#if !defined(_WIN32)
#define LOW_DESCRIPTOR 9
#define HIGH_DESCRIPTOR 200

static void run_passes_no_descriptor_of_the_caller(void) {
    int held = open("/dev/null", O_RDONLY);
    CHECK(held >= 0 && dup2(held, LOW_DESCRIPTOR) == LOW_DESCRIPTOR && dup2(held, HIGH_DESCRIPTOR) == HIGH_DESCRIPTOR);
    const char *arguments[] = {own_program, "--count-descriptors", NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_OK);
    CHECK(result.exit_code == 0);
    naula_run_result_release(&result);
    close(held);
    close(LOW_DESCRIPTOR);
    close(HIGH_DESCRIPTOR);
}

/** How many descriptors beside the three standard ones are open here. */
static int count_descriptors(void) {
    int open_ones = 0;
    for (int descriptor = 3; descriptor < 1024; descriptor++) {
        open_ones += fcntl(descriptor, F_GETFD) >= 0;
    }
    return open_ones;
}
#endif

int main(int count, char **values) {
    naula_json_use_allocator();
    if (count > 1 && strcmp(values[1], "--outlive-output") == 0) {
        return outlive_output();
    }
#if !defined(_WIN32)
    if (count > 1 && strcmp(values[1], "--count-descriptors") == 0) {
        return count_descriptors();
    }
#endif
    if (count > 1 && strcmp(values[1], "--print-arguments") == 0) {
        return print_arguments(count, values);
    }
    if (count > 2 && strcmp(values[1], "--print-environment") == 0) {
        return print_environment(values[2]);
    }
    if (count > 1 && strcmp(values[1], "--copy-input") == 0) {
        return copy_input();
    }
    if (count > 1 && strcmp(values[1], "--flood") == 0) {
        return flood();
    }
    if (count > 2 && strcmp(values[1], "--show") == 0) {
        return show(values + 2);
    }
    if (count > 2 && strcmp(values[1], "--start-and-wait-for") == 0) {
        return start_and_wait_for(values[2]);
    }
    own_program = values[0];
    root_of_a_linear_history();
    root_follows_first_parents_past_a_merged_second_root();
    root_of_a_sha256_repository();
    fork_exception_accepts_its_first_own_commit();
    fork_exception_refuses_the_root();
    fork_exception_refuses_a_commit_off_the_line();
    id_kept_across_a_fast_forward();
    id_changed_by_a_rebase_across_the_root_is_refused();
    id_change_allowed_when_the_new_tip_states_the_fork_exception();
    id_kept_when_the_stated_id_is_unchanged();
    id_change_refused_when_a_stated_id_is_dropped();
    id_change_refused_when_a_stated_id_is_replaced();
    parents_and_ancestry();
    check_version_accepts_the_installed_git();
    fetch_commits_with_tree_filter_reads_no_trees();
    run_passes_an_argument_with_spaces_and_quotes();
    run_collects_large_output_on_both_streams();
    run_says_a_missing_program_is_not_found();
    run_gives_the_child_the_added_environment();
    git_children_never_wait_for_a_person();
    run_replaces_a_variable_the_parent_already_has();
    run_removes_the_variables_an_entry_names_without_a_value();
    git_children_never_inherit_another_repository();
    run_never_runs_a_program_from_the_current_directory();
    run_passes_input_and_then_end_of_file();
    run_refuses_input_past_its_limit();
    run_stops_a_program_that_closed_its_output();
    run_shown_keeps_the_streams_and_the_exit_code();
    run_shown_passes_words_as_written_and_no_input();
    run_shown_says_a_missing_program_is_not_found();
    run_shown_shows_output_before_the_program_ends();
#if defined(_WIN32)
    run_starts_a_program_at_a_long_path();
    run_says_a_directory_is_too_long_to_run_in();
    run_refuses_a_file_that_is_no_program_without_a_dialog();
#else
    run_passes_no_descriptor_of_the_caller();
#endif
    return check_summary("git_test");
}
