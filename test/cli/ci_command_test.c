#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#include <unistd.h>
#endif

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "disk.h"
#include "naula/json.h"
#include "naula/memory.h"

#ifndef NAULA_CI_TOOL
#error "NAULA_CI_TOOL names the program the jobs of these tests run"
#endif

#define COMMIT "4b825dc642cb6eb9a060e54bf8d69288fbee4904"
#define SAY(text) "[\"" NAULA_CI_TOOL "\",\"say\",\"" text "\"]"
#define WRITE(path, text) "[\"" NAULA_CI_TOOL "\",\"write\",\"" path "\",\"" text "\"]"
#define REMOVE(path) "[\"" NAULA_CI_TOOL "\",\"remove\",\"" path "\"]"
#define FAIL(code) "[\"" NAULA_CI_TOOL "\",\"fail\",\"" code "\"]"

static char repo[1024];

/** The repo `site` with a ci.json of one job `page`, whose members after `on` are `members`. */
static void make_site(const char *members) {
    char text[TEXT_SIZE];
    snprintf(text, sizeof text, "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},%s}}}",
             members);
    const char *files[] = {"ci.json", text, "PAGE.md", "old", "notes.txt", "notes", ".gitignore", "*.log\nout/\n", NULL};
    start_case();
    make_repo("site", files);
    path_in(repo, "site");
}

static void expect_run(int exit_code) {
    expect_exit(naula("ci", "run", "page", "--repo", repo, NULL), exit_code, "naula ci run page");
}

static void expect_refused(const char *code, const char *detail) {
    expect_run(1);
    expect_text(here.last.error, code, 1, "the refusal's code");
    expect_text(here.last.error, detail, 1, "the refusal's detail");
}

static int site_has(const char *relative) {
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", repo, relative);
    return exists(path);
}

static void write_site(const char *relative, const char *text) {
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", repo, relative);
    write_text(path, text);
}

static void commands_run_in_order_and_show_what_they_say(void) {
    make_site("\"run\":[" SAY("first") "," SAY("second") "]");
    expect_run(0);
    const char *first = strstr(here.last.output, "\nfirst");
    const char *second = strstr(here.last.output, "\nsecond");
    CHECK(first != NULL && second != NULL && first < second);
    expect_text(here.last.output, "say second", 1, "the command itself");
}

static void the_first_failure_ends_the_job_with_its_exit_code(void) {
    make_site("\"run\":[" SAY("first") "," FAIL("7") "," WRITE("PAGE.md", "new") "],\"writes\":[\"OTHER.md\"]");
    expect_run(7);
    expect_text(here.last.error, "page ended with 7", 1, "the job's end");
    char page[64];
    char path[1100];
    snprintf(path, sizeof path, "%s/PAGE.md", repo);
    read_text(path, page, sizeof page);
    check_text(page, "old", "a file a later command writes");
}

static void a_program_of_the_repo_is_found_from_any_folder(void) {
    char from[1100];
    char to[1100];
    make_site("\"run\":[[\"./tools/helper" NAULA_PROGRAM_SUFFIX "\",\"write\",\"notes.txt\",\"by the helper\"]]");
    snprintf(from, sizeof from, "%s/tools", repo);
    make_folder(from);
    snprintf(to, sizeof to, "%s/tools/helper" NAULA_PROGRAM_SUFFIX, repo);
    const char *copy[] = {NAULA_CMAKE, "-E", "copy", NAULA_CI_TOOL, to, NULL};
    naula_run_result copied;
    CHECK(run_in(NULL, copy, NULL, &copied) && copied.exit_code == 0);
    naula_run_result_release(&copied);
    expect_run(0);
    snprintf(from, sizeof from, "%s/notes.txt", repo);
    read_text(from, to, sizeof to);
    check_text(to, "by the helper", "the file the repo's own program wrote");
}

static void a_missing_program_and_an_unknown_job_are_refused(void) {
    make_site("\"run\":[[\"naula-no-such-program\"]]");
    expect_refused("program-not-found", "naula-no-such-program");
    expect_exit(naula("ci", "run", "pages", "--repo", repo, NULL), 1, "an unknown job");
    expect_text(here.last.error, "ci-job-unknown", 1, "the refusal's code");
    expect_text(here.last.error, "page", 1, "the jobs there are");
}

static void a_wrong_file_is_refused_before_anything_runs(void) {
    make_site("\"run\":[" WRITE("made.txt", "x") "],\"needs\":\"test\"");
    expect_refused("ci-file-invalid", "jobs.page: \"needs\"");
    CHECK(!site_has("made.txt"));
    remove_folder(repo);
    make_folder(repo);
    expect_refused("ci-file-missing", "ci.json");
}

static void named_files_pass_and_nothing_of_git_changes(void) {
    char before[65];
    char after[65];
    char index[1100];
    uint8_t *index_before = NULL;
    uint8_t *index_after = NULL;
    size_t length_before = 0;
    size_t length_after = 0;
    unsigned long error = 0;
    make_site("\"run\":[" WRITE("PAGE.md", "new") "," WRITE("page/a.svg", "a") "," WRITE("debug.log", "x")
              "],\"writes\":[\"PAGE.md\",\"page/*.svg\"]");
    write_site("page/kept.txt", "kept");
    write_site(".git/naula-ci/left.txt", "left by a run that was stopped");
    snprintf(index, sizeof index, "%s/.git/index", repo);
    CHECK(disk_file_read(index, &index_before, &length_before, &error) == NAULA_OK);
    revision(repo, "HEAD", before);
    expect_run(0);
    expect_text(here.last.output, "wrote PAGE.md", 1, "a file the job wrote");
    expect_text(here.last.output, "wrote page/a.svg", 1, "a file a star names");
    expect_text(here.last.output, "nothing is committed", 1, "what the run left out");
    revision(repo, "HEAD", after);
    CHECK(disk_file_read(index, &index_after, &length_after, &error) == NAULA_OK);
    check_text(after, before, "HEAD");
    CHECK(length_before == length_after && memcmp(index_before, index_after, length_before) == 0);
    naula_memory_release(index_before);
    naula_memory_release(index_after);
    CHECK(!site_has(".git/naula-ci"));
}

static void a_run_that_changes_nothing_says_so(void) {
    make_site("\"run\":[" WRITE("PAGE.md", "old") "],\"writes\":[\"PAGE.md\"]");
    expect_run(0);
    expect_text(here.last.output, "wrote PAGE.md", 0, "a file with the same bytes");
    expect_text(here.last.output, "changed no file", 1, "what the run says");
    expect_text(here.last.output, "changes of its own", 0, "a clean folder");
}

static void a_file_writes_does_not_name_is_refused(void) {
    make_site("\"run\":[" WRITE("PAGE.md", "new") "," WRITE("extra.txt", "x") "],\"writes\":[\"PAGE.md\"]");
    expect_refused("ci-output-unnamed", "extra.txt");
    make_site("\"run\":[" REMOVE("notes.txt") "],\"writes\":[\"PAGE.md\"]");
    expect_refused("ci-output-unnamed", "notes.txt");
    CHECK(!site_has(".git/naula-ci"));
}

static void a_named_file_that_is_not_there_is_refused(void) {
    make_site("\"run\":[" SAY("nothing made") "],\"writes\":[\"PAGE.md\",\"facts.json\"]");
    expect_refused("ci-output-missing", "facts.json");
    make_site("\"run\":[" REMOVE("PAGE.md") "],\"writes\":[\"PAGE.md\"]");
    expect_refused("ci-output-missing", "PAGE.md");
}

static void a_named_file_git_ignores_is_refused(void) {
    make_site("\"run\":[" WRITE("facts.log", "x") "],\"writes\":[\"facts.log\"]");
    expect_refused("ci-output-ignored", "facts.log");
}

static void a_tracked_file_git_would_ignore_is_still_seen(void) {
    make_site("\"run\":[" WRITE("kept.log", "new") "],\"writes\":[\"PAGE.md\"]");
    write_site("kept.log", "old");
    git(repo, "add", "-f", "kept.log", NULL);
    git(repo, "commit", "--quiet", "-m", "log", NULL);
    expect_refused("ci-output-unnamed", "kept.log");
}

static void a_folder_or_a_link_is_no_file(void) {
    make_site("\"run\":[" WRITE("page/a.svg", "a") "],\"writes\":[\"page\",\"page/*.svg\"]");
    write_site("page/kept.txt", "kept");
    expect_refused("ci-output-not-a-file", "page");
#if !defined(_WIN32)
    char link[1100];
    make_site("\"run\":[" SAY("linked") "],\"writes\":[\"LINK.md\"]");
    snprintf(link, sizeof link, "%s/LINK.md", repo);
    CHECK(symlink("PAGE.md", link) == 0);
    expect_refused("path-linked", "LINK.md");
#endif
}

static void what_was_changed_before_the_run_is_not_the_jobs(void) {
    make_site("\"run\":[" WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]");
    write_site("notes.txt", "edited by hand");
    write_site("draft.txt", "not added");
    expect_run(0);
    expect_text(here.last.output, "changes of its own", 1, "the note on a dirty folder");
    make_site("\"run\":[" WRITE("notes.txt", "by the job") "],\"writes\":[\"PAGE.md\"]");
    write_site("notes.txt", "edited by hand");
    expect_refused("ci-output-unnamed", "notes.txt");
}

static void a_job_without_writes_needs_no_git_and_is_not_judged(void) {
    make_site("\"run\":[" WRITE("built.txt", "x") "]");
    char git_folder[1100];
    snprintf(git_folder, sizeof git_folder, "%s/.git", repo);
    remove_folder(git_folder);
    expect_run(0);
    CHECK(site_has("built.txt"));
}

static void files_are_judged_only_at_the_top_of_a_checkout(void) {
    char below[1100];
    char text[TEXT_SIZE];
    make_site("\"run\":[" WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]");
    snprintf(below, sizeof below, "%s/ci.json", repo);
    read_text(below, text, sizeof text);
    write_site("below/ci.json", text);
    snprintf(below, sizeof below, "%s/below", repo);
    expect_exit(naula("ci", "run", "page", "--repo", below, NULL), 1, "a folder below the top");
    expect_text(here.last.error, "ci-not-at-the-top", 1, "the refusal's code");
}

static void a_repo_without_a_commit_is_judged_too(void) {
    make_site("\"run\":[" WRITE("PAGE.md", "new") "," WRITE("extra.txt", "x") "],\"writes\":[\"PAGE.md\"]");
    char git_folder[1100];
    snprintf(git_folder, sizeof git_folder, "%s/.git", repo);
    remove_folder(git_folder);
    git(NULL, "init", "--quiet", "-b", "main", repo, NULL);
    expect_refused("ci-output-unnamed", "extra.txt");
}

static void expect_no_writer(const char *command, const char *host) {
    char wanted[128];
    expect_exit(naula("ci", command, "--repo", repo, NULL), 1, command);
    expect_text(here.last.error, "ci-no-writer", 1, "the refusal's code");
    snprintf(wanted, sizeof wanted, "for %s", host);
    expect_text(here.last.error, wanted, 1, "the host");
    CHECK(!site_has(".github") && !site_has(".gitea"));
}

static void write_and_check_reach_the_writer_of_each_home(void) {
    make_site("\"run\":[" SAY("x") "]");
    write_site("repo.json", "{\"format\":3,\"name\":\"site\",\"homes\":[{\"provider\":\"web\",\"domain\":\"site.example.org\"},"
                            "{\"provider\":\"gitea\",\"host\":\"git.example.org\",\"account\":\"invented\"}]}");
    git(repo, "remote", "add", "origin", "https://github.com/invented/site.git", NULL);
    expect_no_writer("write", "gitea");
    expect_no_writer("check", "gitea");
    expect_text(here.last.output, "jobs: 1", 1, "what check has judged");
}

static void the_remotes_name_the_hosts_where_the_file_does_not(void) {
    make_site("\"run\":[" SAY("x") "]");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "no home");
    expect_text(here.last.error, "ci-no-host", 1, "the refusal's code");
    git(repo, "remote", "add", "origin", "https://github.com/invented/site.git", NULL);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 0, "write");
    write_site("repo.json", "{\"format\":3,\"name\":\"site\"}");
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 0, "check");
}

static void write_and_check_refuse_a_wrong_file_first(void) {
    make_site("\"run\":[" SAY("x") "],\"moves\":\"default\"");
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "check");
    expect_text(here.last.error, "ci-file-invalid", 1, "the refusal's code");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "write");
    expect_text(here.last.error, "ci-file-invalid", 1, "the refusal's code");
}

static void other_words_are_a_usage_error(void) {
    make_site("\"run\":[" SAY("x") "]");
    expect_exit(naula("ci", NULL), 2, "naula ci");
    expect_exit(naula("ci", "run", "--repo", repo, NULL), 2, "naula ci run");
    expect_exit(naula("ci", "check", "page", "--repo", repo, NULL), 2, "naula ci check page");
    expect_exit(naula("ci", "commit", "page", "--repo", repo, NULL), 2, "naula ci commit without --files");
    expect_exit(naula("ci", "write", "--files", "x", "--repo", repo, NULL), 2, "naula ci write --files");
}

typedef struct named_case {
    const char *name;
    void (*run)(void);
} named_case;

#define CASE(name) {#name, name}

static const named_case tests[] = {
    CASE(commands_run_in_order_and_show_what_they_say),
    CASE(the_first_failure_ends_the_job_with_its_exit_code),
    CASE(a_program_of_the_repo_is_found_from_any_folder),
    CASE(a_missing_program_and_an_unknown_job_are_refused),
    CASE(a_wrong_file_is_refused_before_anything_runs),
    CASE(named_files_pass_and_nothing_of_git_changes),
    CASE(a_run_that_changes_nothing_says_so),
    CASE(a_file_writes_does_not_name_is_refused),
    CASE(a_named_file_that_is_not_there_is_refused),
    CASE(a_named_file_git_ignores_is_refused),
    CASE(a_tracked_file_git_would_ignore_is_still_seen),
    CASE(a_folder_or_a_link_is_no_file),
    CASE(what_was_changed_before_the_run_is_not_the_jobs),
    CASE(a_job_without_writes_needs_no_git_and_is_not_judged),
    CASE(files_are_judged_only_at_the_top_of_a_checkout),
    CASE(a_repo_without_a_commit_is_judged_too),
    CASE(write_and_check_reach_the_writer_of_each_home),
    CASE(the_remotes_name_the_hosts_where_the_file_does_not),
    CASE(write_and_check_refuse_a_wrong_file_first),
    CASE(other_words_are_a_usage_error),
};

int main(int count, char **values) {
    naula_json_use_allocator();
    for (size_t index = 0; count == 2 && index < sizeof tests / sizeof tests[0]; index++) {
        if (strcmp(values[1], tests[index].name) == 0) {
            case_number = index;
            tests[index].run();
            naula_run_result_release(&here.last);
            check_failures += fixture_check_failures();
            return check_summary(values[1]);
        }
    }
    fprintf(stderr, "usage: ci_command_test <test name>\n");
    return 2;
}
