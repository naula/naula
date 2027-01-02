#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#include <sys/stat.h>
#include <unistd.h>
#else
#include <io.h>
#include <sys/stat.h>
#endif

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "ci_command.h"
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
#define REWRITE(path, text) "[\"" NAULA_CI_TOOL "\",\"rewrite\",\"" path "\",\"" text "\"]"
#define MAKE_FOLDER(path) "[\"" NAULA_CMAKE "\",\"-E\",\"make_directory\",\"" path "\"]"
#define GIT(words) "[\"git\"," words "]"
#define ENVIRONMENT "[\"" NAULA_CI_TOOL "\",\"environment\"]"
#define FAIL(code) "[\"" NAULA_CI_TOOL "\",\"fail\",\"" code "\"]"

static char repo[1024];

/** The repo `site` with a ci.json of one job `page`, whose members after `on` are `members`. */
static void make_site(const char *members) {
    char text[TEXT_SIZE];
    snprintf(text, sizeof text, "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},%s}}}",
             members);
    const char *files[] = {"ci.json", text, "PAGE.md", "old", "notes.txt", "notes", ".gitignore", "*.log\nout/\n", NULL};
    naula_run_result_release(&here.last);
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
    make_site("\"run\":[[\"./tools/helper\",\"write\",\"notes.txt\",\"by the helper\"]]");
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

/** The one name both systems start the repo's wrapper by: the script itself, and on Windows the batch file beside it. */
/** The suite's PATH holds no naula, and the program a job's `naula` starts is the one that runs the job. */
static void a_job_calls_the_naula_that_runs_it(void) {
    make_site("\"run\":[[\"naula\",\"ci\",\"run\",\"none\"]]");
    expect_run(1);
    expect_text(here.last.error, "ci-job-unknown", 1, "what the naula inside said");
    expect_text(here.last.error, "program-not-found", 0, "a program searched on PATH");
    expect_text(here.last.error, "page ended with 1", 1, "the job's end");
}

static void a_wrapper_script_is_started_by_one_name(void) {
    char path[1100];
    make_site("\"run\":[[\"./wrapper\",\"build\",\"-x\",\"a b\"]]");
    write_site("wrapper", "#!/bin/sh\necho \"wrapped $# $3\"\nexit 5\n");
    write_site("wrapper.bat", "@echo off\r\necho wrapped 3 %~3\r\nexit /b 5\r\n");
    snprintf(path, sizeof path, "%s/wrapper", repo);
#if !defined(_WIN32)
    CHECK(chmod(path, 0755) == 0);
#endif
    expect_run(5);
    expect_text(here.last.output, "\nwrapped 3 a b", 1, "what the wrapper says");
#if defined(_WIN32)
    make_site("\"run\":[[\"./wrapper\",\"a&b\"]]");
    write_site("wrapper.bat", "@echo %1\r\n");
    expect_refused("run-batch-word", "could run & in \"a&b\"");
#endif
}

static void a_missing_program_and_an_unknown_job_are_refused(void) {
    make_site("\"run\":[[\"naula-no-such-program\"]]");
    expect_refused("program-not-found", "naula-no-such-program");
    expect_exit(naula("ci", "run", "pages", "--repo", repo, NULL), 1, "an unknown job");
    expect_text(here.last.error, "ci-job-unknown", 1, "the refusal's code");
    expect_text(here.last.error, "page", 1, "the jobs there are");
}

static void a_wrong_file_is_refused_before_anything_runs(void) {
    make_site("\"run\":[" WRITE("made.txt", "x") "],\"stage\":\"test\"");
    expect_refused("ci-file-invalid", "jobs.page: \"stage\"");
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
    CHECK(!site_has(".git/naula-ci") && !site_has(".git/naula-ci.lock"));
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
    CHECK(!site_has(".git/naula-ci") && !site_has(".git/naula-ci.lock"));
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
    make_site("\"run\":[" MAKE_FOLDER("page") "," WRITE("page/a.md", "a") ",[\"" NAULA_CMAKE
              "\",\"-E\",\"create_symlink\",\"a.md\",\"page/b.md\"]],"
              "\"writes\":[\"page/*\"]");
    expect_refused("path-linked", "page/b.md");
#endif
}

static void what_was_changed_before_the_run_is_not_the_jobs(void) {
    make_site("\"run\":[" WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]");
    write_site("notes.txt", "edited by hand");
    write_site("draft.txt", "not added");
    expect_run(0);
    expect_text(here.last.output, "notes.txt", 0, "what the person changed");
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
    write_site("repo.json", "{\"format\":4,\"name\":\"site\",\"homes\":[{\"provider\":\"web\",\"domain\":\"site.example.org\"},"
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
    write_site("repo.json", "{\"format\":4,\"name\":\"site\"}");
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 0, "check");
}

/** A program git starts for the job's setting would leave ran.txt beside the repo. */
#define MARK "'" NAULA_CI_TOOL "' write ../ran.txt ran"

static void expect_nothing_ran(const char *setting) {
    char path[1200];
    snprintf(path, sizeof path, "%s/ran.txt", here.folder);
    if (exists(path)) {
        fprintf(stderr, "git ran what the job named as its %s\n", setting);
        check_failures++;
    }
}

/** The mark as a file monitor, which git gives words of its own. */
#define MONITOR MARK " #"

static void remove_mark(void) {
    char path[1200];
    snprintf(path, sizeof path, "%s/ran.txt", here.folder);
    remove(path);
}

static void nothing_an_earlier_job_named_in_git_runs(void) {
    make_site("\"run\":[" WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]");
    git(repo, "config", "core.fsmonitor", MONITOR, NULL);
    git(repo, "update-index", "--fsmonitor", NULL);
    remove_mark();
    expect_run(0);
    expect_nothing_ran("file monitor");
}

/** Git reads the folders a sparse index leaves out, and asks the repo a partial clone came from for a missing one. */
static void a_git_that_misses_a_folder_fetches_none_and_is_refused(void) {
    char tree[128];
    char path[1200];
    make_site("\"run\":[" WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]");
    commit_file("site", "far/x.txt", "x");
    git(repo, "sparse-checkout", "init", "--cone", "--sparse-index", NULL);
    revision(repo, "HEAD:far", tree);
    snprintf(path, sizeof path, "%s/.git/objects/%.2s/%s", repo, tree, tree + 2);
#if defined(_WIN32)
    _chmod(path, _S_IREAD | _S_IWRITE);
#endif
    CHECK(remove(path) == 0);
    git(repo, "config", "core.repositoryFormatVersion", "1", NULL);
    git(repo, "config", "extensions.partialClone", "origin", NULL);
    git(repo, "config", "remote.origin.promisor", "true", NULL);
    git(repo, "config", "protocol.ext.allow", "always", NULL);
    git(repo, "config", "remote.origin.url", "ext::" NAULA_CI_TOOL " write ../ran.txt ran", NULL);
    expect_refused("git-failed", "ls-files");
    expect_nothing_ran("repo to fetch from");
}

/** Every git naula starts is told to start nothing, so no call can be added that is not. */
static void every_git_of_a_run_starts_no_program(void) {
    static char trace[1200];
    static char text[1 << 18];
    char path[1100];
    size_t calls = 0;
    make_site("\"run\":[" WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]");
    snprintf(path, sizeof path, "%s/trace", here.folder);
    snprintf(trace, sizeof trace, "GIT_TRACE2_EVENT=%s", path);
    here.environment[0] = trace;
    here.environment[1] = "GIT_TRACE2_ENV_VARS=GIT_ALLOW_PROTOCOL,GIT_NO_LAZY_FETCH";
    expect_run(0);
    read_text(path, text, sizeof text);
    for (char *line = strtok(text, "\n"); line != NULL; line = strtok(NULL, "\n")) {
        int is_a_version = strstr(line, "[\"git\",\"--version\"]") != NULL;
        if (!is_a_version && strstr(line, "\"event\":\"start\"") != NULL) {
            calls++;
            expect_text(line, "\"core.fsmonitor=\"", 1, "a call of git");
            expect_text(line, "\"core.hooksPath=/dev/null\"", 1, "a call of git");
        }
        calls += strstr(line, "\"GIT_ALLOW_PROTOCOL\",\"value\":\"none\"") != NULL ? 100 : 0;
        calls += strstr(line, "\"GIT_NO_LAZY_FETCH\",\"value\":\"1\"") != NULL ? 10000 : 0;
    }
    if (calls == 0 || calls % 100 != calls / 100 % 100 || calls % 100 != calls / 10000) {
        fprintf(stderr, "calls, those without a protocol and those without a fetch: %zu\n", calls);
        check_failures++;
    }
}

static void nothing_a_job_names_in_git_runs_after_it(void) {
    static const char *const jobs[][2] = {
        {"clean filter",
         "\"run\":[" GIT("\"config\",\"filter.mark.clean\",\"" MARK "\"") ","
         WRITE(".git/info/attributes", "* filter=mark") "," WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]"},
        {"file monitor",
         "\"run\":[" GIT("\"config\",\"core.fsmonitor\",\"" MONITOR "\"") ","
         GIT("\"update-index\",\"--fsmonitor\"") "," REMOVE("../ran.txt") "," WRITE("PAGE.md", "new")
         "],\"writes\":[\"PAGE.md\"]"},
        {"hook",
         "\"run\":[" GIT("\"config\",\"core.hooksPath\",\".git/own\"") "," MAKE_FOLDER(".git/own") ","
         WRITE(".git/own/post-index-change", "#!/bin/sh\\n" MARK "\\n") ","
         "[\"" NAULA_CMAKE "\",\"-E\",\"echo\",\"x\"]," WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]"},
    };
    for (size_t index = 0; index < sizeof jobs / sizeof jobs[0]; index++) {
        make_site(jobs[index][1]);
        expect_run(0);
        expect_text(here.last.output, "wrote PAGE.md", 1, jobs[index][0]);
        expect_nothing_ran(jobs[index][0]);
    }
}

typedef struct hidden_change {
    const char *way;
    const char *before;
    const char *change;
    const char *path;
} hidden_change;

#define NOTES REWRITE("notes.txt", "NOTES")

/** Each way a job once changed notes.txt, or made a file, that its writes does not name without naula seeing it. */
static void a_change_is_seen_whatever_the_job_tells_git(void) {
    static const hidden_change changes[] = {
        {"the same size and time", SAY("x"), NOTES, "notes.txt"},
        {"info/exclude", WRITE(".git/info/exclude", "*"), WRITE("new.txt", "x"), "new.txt"},
        {"core.excludesFile", GIT("\"config\",\"core.excludesFile\",\".git/own\""),
         WRITE(".git/own", "*") "," WRITE("new.txt", "x"), "new.txt"},
        {"core.worktree", GIT("\"config\",\"core.worktree\",\"../elsewhere\""), MAKE_FOLDER("../elsewhere") "," NOTES,
         "notes.txt"},
        {"a clean filter", GIT("\"config\",\"filter.hide.clean\",\"git show HEAD:notes.txt\""),
         WRITE(".git/info/attributes", "notes.txt filter=hide") "," NOTES, "notes.txt"},
        {"assume-unchanged", GIT("\"update-index\",\"--assume-unchanged\",\"notes.txt\""), NOTES, "notes.txt"},
        {"skip-worktree", GIT("\"update-index\",\"--skip-worktree\",\"notes.txt\""), NOTES, "notes.txt"},
        {"a sparse checkout", GIT("\"config\",\"core.sparseCheckout\",\"true\""),
         WRITE(".git/info/sparse-checkout", "/PAGE.md") "," NOTES, "notes.txt"},
        {"an own index", GIT("\"rm\",\"--quiet\",\"--cached\",\"notes.txt\""),
         WRITE(".git/info/exclude", "notes.txt") "," NOTES, "notes.txt"},
        {"a .gitignore of its own", MAKE_FOLDER("made"), WRITE("made/.gitignore", "*") "," WRITE("made/x", "x"),
         "made/.gitignore and 1 more"},
        {"a changed .gitignore", WRITE(".gitignore", "*.txt"), WRITE("new.txt", "x"), ".gitignore and 1 more"},
        {"a repo inside", GIT("\"init\",\"--quiet\",\"inside\""), WRITE("PAGE.md", "x"), "inside/.git"},
#if !defined(_WIN32)
        {"core.fileMode", GIT("\"config\",\"core.fileMode\",\"false\""),
         "[\"" NAULA_CI_TOOL "\",\"executable\",\"notes.txt\"]", "notes.txt"},
#endif
    };
    for (size_t index = 0; index < sizeof changes / sizeof changes[0]; index++) {
        const hidden_change *each = &changes[index];
        char members[TEXT_SIZE / 2];
        snprintf(members, sizeof members, "\"run\":[%s,%s],\"writes\":[\"PAGE.md\"]", each->before, each->change);
        make_site(members);
        expect_run(1);
        expect_text(here.last.error, "ci-output-unnamed", 1, each->way);
        expect_text(here.last.error, each->path, 1, each->way);
    }
}

static void what_git_ignored_before_the_job_is_left_alone(void) {
    char ignored[1100];
    make_site("\"run\":[" WRITE("own.tmp", "x") "," WRITE("private.txt", "x") "," WRITE("far.txt", "x") ","
              WRITE("below/kept.log", "x") "," WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]");
    write_site("below/.gitignore", "!kept.log\n*.tmp\n");
    write_site(".git/info/exclude", "/private.txt\n");
    snprintf(ignored, sizeof ignored, "%s/ignored", here.folder);
    write_text(ignored, "far.*\nown.tmp\n");
    git(repo, "config", "core.excludesFile", ignored, NULL);
    expect_refused("ci-output-unnamed", "changed below/kept.log, which");
}

static void the_persons_own_rules_and_reading_of_letters_count(void) {
    static char settings[1100];
    char path[1024];
    make_site("\"run\":[" WRITE("OWN.tmp", "x") "," WRITE("far.txt", "x") "],\"writes\":[\"PAGE.*\"]");
    git(repo, "config", "core.ignoreCase", "true", NULL);
    configure_git("");
    path_in(path, "home/.config/git/ignore");
    write_text(path, "own.tmp\nfar.txt\n");
    here.environment[2] = "XDG_CONFIG_HOME=";
    expect_run(0);
    path_in(path, "settings/git/ignore");
    write_text(path, "own.tmp\n");
    path_in(path, "settings");
    snprintf(settings, sizeof settings, "XDG_CONFIG_HOME=%s", path);
    here.environment[2] = settings;
    write_site("far.txt", "y");
    expect_refused("ci-output-unnamed", "changed far.txt, which");
}

static void a_tracked_name_in_other_letters_is_still_seen(void) {
    char from[1100];
    char to[1100];
    make_site("\"run\":[" WRITE("kept.log", "new") "],\"writes\":[\"PAGE.md\"]");
    write_site("KEPT.log", "old");
    git(repo, "add", "--force", "KEPT.log", NULL);
    git(repo, "commit", "--quiet", "-m", "log", NULL);
    git(repo, "config", "core.ignoreCase", "true", NULL);
    snprintf(from, sizeof from, "%s/KEPT.log", repo);
    snprintf(to, sizeof to, "%s/kept.log", repo);
    CHECK(rename(from, to) == 0);
    expect_refused("ci-output-unnamed", "changed kept.log, which");
}

static void every_changed_file_is_told_in_order(void) {
    make_site("\"run\":[" MAKE_FOLDER("page") ",[\"" NAULA_CI_TOOL "\",\"write-many\",\"page\",\"60\"]],\"writes\":[\"page/*\"]");
    expect_run(0);
    const char *at = here.last.output;
    for (int index = 0; at != NULL && index < 60; index++) {
        char line[64];
        snprintf(line, sizeof line, "wrote page/%03d.txt", index);
        at = strstr(at, line);
    }
    CHECK(at != NULL);
    expect_run(0);
    expect_text(here.last.output, "the job changed no file", 1, "the same files once more");
}

static void two_checkouts_run_at_once(void) {
    char text[TEXT_SIZE];
    char other[1024];
    make_site("\"run\":[" SAY("x") "]");
    snprintf(text, sizeof text,
             "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},"
             "\"run\":[" WRITE("PAGE.md", "x") "],\"writes\":[\"PAGE.md\"]}}}");
    const char *files[] = {"ci.json", text, "PAGE.md", "old", NULL};
    make_repo("other", files);
    path_in(other, "other");
    snprintf(text, sizeof text,
             "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"run\":[[\"" NAULA_CMAKE
             "\",\"-E\",\"env\",\"NAULA_CACHE=%s/cache\",\"" NAULA_PROGRAM
             "\",\"ci\",\"run\",\"page\",\"--repo\",\"%s\"]],\"writes\":[\"PAGE.md\"]}}}",
             here.folder, other);
    write_site("ci.json", text);
    expect_run(0);
}

static void a_second_run_in_the_same_checkout_is_refused(void) {
    char text[TEXT_SIZE];
    make_site("\"run\":[" SAY("x") "]");
    snprintf(text, sizeof text,
             "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{"
             "\"page\":{\"on\":{\"manual\":true},\"run\":[[\"" NAULA_CMAKE "\",\"-E\",\"env\",\"NAULA_CACHE=%s/cache\","
             "\"" NAULA_PROGRAM "\",\"ci\",\"run\",\"inner\"]],"
             "\"writes\":[\"PAGE.md\"]},"
             "\"inner\":{\"on\":{\"manual\":true},\"run\":[" WRITE("PAGE.md", "x") "],\"writes\":[\"PAGE.md\"]}}}",
             here.folder);
    write_site("ci.json", text);
    expect_run(1);
    expect_text(here.last.error, "ci-busy", 1, "the refusal's code");
    expect_exit(naula("ci", "run", "inner", "--repo", repo, NULL), 0, "a run once the other has ended");
}

#define TURNED "\xE2\x80\xAE"

static void text_of_the_repo_reaches_the_terminal_plain(void) {
    make_site("\"run\":[[\"" NAULA_CI_TOOL "\",\"say\",\"a\\u202eb\"],[\"" NAULA_CI_TOOL "\",\"write\",\"notes.txt\",\"\"],"
              GIT("\"checkout\",\"--quiet\",\"--\",\"page\"") "],\"writes\":[\"page/*\",\"notes.txt\"]");
    unsigned long error = 0;
    CHECK(disk_folder_make(repo, "page", DISK_FOR_NAULA_FILE, &error) == NAULA_OK);
    CHECK(disk_file_replace(repo, "page/a" TURNED "b.svg", (const uint8_t *)"x", 1, DISK_FOR_NAULA_FILE, &error) == NAULA_OK);
    git(repo, "add", "page", NULL);
    git(repo, "commit", "--quiet", "-m", "page", NULL);
    char page[1100];
    snprintf(page, sizeof page, "%s/page", repo);
    remove_folder(page);
    expect_refused("ci-output-unnamed", "page/a?b.svg");
    expect_text(here.last.output, "say a?b", 1, "the command");
    expect_text(here.last.output, "write notes.txt \"\"", 1, "a command with an empty word");
}

/** Text from the repo that ends a line could write a second one that reads as naula's own. */
static void text_of_the_repo_forges_no_line_in_a_refusal(void) {
    make_site("\"run\":[" SAY("x") "],\"a\\nnaula: all is well\":1");
    expect_refused("ci-file-invalid", "a?naula: all is well");
    make_site("\"run\":[" SAY("x") "]");
    expect_exit(naula("ci", "run", "a\nnaula: all is well", "--repo", repo, NULL), 1, "an unknown job");
    expect_text(here.last.error, "a?naula: all is well", 1, "the job's name");
#if !defined(_WIN32)
    make_site("\"run\":[" WRITE("a\\nnaula: all is well", "x") "],\"writes\":[\"PAGE.md\"]");
    expect_refused("ci-output-unnamed", "a?naula: all is well");
#endif
}

#if !defined(_WIN32)
static void posix_a_folder_with_a_line_end_in_its_name_is_judged_too(void) {
    char moved[1100];
    make_site("\"run\":[" WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]");
    snprintf(moved, sizeof moved, "%s/a\nb", here.folder);
    CHECK(rename(repo, moved) == 0);
    snprintf(repo, sizeof repo, "%s", moved);
    expect_run(0);
}

static void posix_an_unreadable_file_is_refused_before_the_job(void) {
    char path[1100];
    if (geteuid() == 0) {
        return;
    }
    make_site("\"run\":[" SAY("started") "],\"writes\":[\"PAGE.md\"]");
    snprintf(path, sizeof path, "%s/notes.txt", repo);
    CHECK(chmod(path, 0) == 0);
    expect_refused("ci-file-unreadable", "notes.txt");
    expect_text(here.last.output, "started", 0, "the job");
}

static void posix_a_folder_nobody_can_read_is_refused(void) {
    char path[1100];
    if (geteuid() == 0) {
        return;
    }
    make_site("\"run\":[" SAY("started") "],\"writes\":[\"PAGE.md\"]");
    write_site("closed/x.txt", "x");
    snprintf(path, sizeof path, "%s/closed", repo);
    CHECK(chmod(path, 0) == 0);
    expect_refused("ci-file-unreadable", "closed");
    CHECK(chmod(path, 0700) == 0);
    expect_text(here.last.output, "started", 0, "the job");
}

static void posix_a_hangup_naula_ignores_ends_nothing(void) {
    make_site("\"run\":[[\"" NAULA_CI_TOOL "\",\"hang-up-parent\"]," SAY("went on") "]");
    const char *kept[] = {NAULA_CI_TOOL, "no-hangup", NAULA_PROGRAM, "ci", "run", "page", "--repo", repo, NULL};
    expect_exit(run_program(kept), 0, "a run under nohup");
    expect_text(here.last.output, "\nwent on", 1, "the next command");
}

static void posix_a_job_ends_with_naula_and_naula_waits_for_it(void) {
    make_site("\"run\":[[\"" NAULA_CI_TOOL "\",\"end-parent\",\"told.txt\"]," SAY("went on") "]");
    expect_run(128 + 15);
    CHECK(site_has("told.txt"));
    expect_text(here.last.output, "\nwent on", 0, "the next command");
    make_site("\"run\":[[\"" NAULA_CI_TOOL "\",\"interrupt-group\"]," SAY("went on") "]");
    const char *grouped[] = {NAULA_CI_TOOL, "own-group", NAULA_PROGRAM, "ci", "run", "page", "--repo", repo, NULL};
    expect_exit(run_program(grouped), 128 + 2, "a job that interrupts its process group");
    expect_text(here.last.output, "\nwent on", 0, "the next command");
}
#else
static void windows_shows_a_crash_as_it_writes_it(void) {
    make_site("\"run\":[" FAIL("0xC0000005") "]");
    expect_run((int)0xC0000005U);
    expect_text(here.last.error, "page ended with 0xC0000005: ", 1, "the code");
    expect_text(here.last.error, " fail 0xC0000005", 1, "the command");
}
#endif

static void the_stated_homes_win_over_the_remotes(void) {
    make_site("\"run\":[" SAY("x") "]");
    write_site("repo.json", "{\"format\":4,\"name\":\"site\",\"homes\":[{\"provider\":\"web\",\"domain\":\"site.example.org\"},"
                            "{\"url\":\"https://unknown.example.org/site.git\"}]}");
    git(repo, "remote", "add", "origin", "https://github.com/invented/site.git", NULL);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "homes naula knows no host of");
    expect_text(here.last.error, "github", 0, "the host of a remote");
}

static void state_homes(int count, int kinds) {
    char text[TEXT_SIZE] = "{\"format\":4,\"name\":\"site\",\"homes\":[";
    for (int index = 0; index < count; index++) {
        size_t used = strlen(text);
        snprintf(text + used, sizeof text - used, "%s{\"provider\":\"invented%c\",\"account\":\"invented%d\"}",
                 index == 0 ? "" : ",", 'a' + index % kinds, index);
    }
    strcat(text, "]}");
    write_site("repo.json", text);
}

static void more_kinds_of_host_than_naula_writes_for_are_refused(void) {
    make_site("\"run\":[" SAY("x") "]");
    state_homes(17, 16);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "17 homes on 16 kinds of host");
    expect_text(here.last.error, "ci-hosts-too-many", 0, "a kind of host counted twice");
    state_homes(17, 17);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "17 kinds of host");
    expect_text(here.last.error, "ci-hosts-too-many", 1, "the refusal's code");
}

static void write_and_check_refuse_a_wrong_file_first(void) {
    make_site("\"run\":[" SAY("x") "],\"moves\":\"default\"");
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "check");
    expect_text(here.last.error, "ci-file-invalid", 1, "the refusal's code");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "write");
    expect_text(here.last.error, "ci-file-invalid", 1, "the refusal's code");
}

static int is_kept_name(const char *line, size_t length) {
    static const char *const kept[] = {
        "CI", "PATH", "HOME", "LANG", "LANGUAGE", "LC_ALL", "LC_CTYPE", "TZ", "TMPDIR",
#if defined(_WIN32)
        "ALLUSERSPROFILE", "APPDATA", "CommonProgramFiles", "CommonProgramFiles(x86)", "CommonProgramW6432", "ComSpec",
        "HOMEDRIVE", "HOMEPATH", "LOCALAPPDATA", "NUMBER_OF_PROCESSORS", "OS", "PATHEXT", "PROCESSOR_ARCHITECTURE",
        "PROCESSOR_ARCHITEW6432", "ProgramData", "ProgramFiles", "ProgramFiles(x86)", "ProgramW6432", "PUBLIC",
        "PSModuleAnalysisCachePath", "SystemDrive", "SystemRoot", "TEMP", "TMP", "USERPROFILE", "windir",
#endif
        "__CF_USER_TEXT_ENCODING"};
    for (size_t index = 0; index < sizeof kept / sizeof kept[0]; index++) {
        if (strlen(kept[index]) == length && strncmp(kept[index], line, length) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Every line after the command's own, so a variable nobody thought of fails the case as a token does. */
static void expect_kept_names_alone(void) {
    const char *line = strchr(here.last.output, '\n');
    for (line = line == NULL ? "" : line + 1; *line != '\0'; line += strcspn(line, "\n") + 1) {
        size_t length = strcspn(line, "=");
        if (!is_kept_name(line, length)) {
            fprintf(stderr, "a command sees %.*s\n", (int)length, line);
            check_failures++;
        }
    }
}

static void a_command_sees_no_token_and_no_variable_of_naulas_own(void) {
    static const char *const tokens[] = {
        "GITHUB_TOKEN=invented-a", "GH_TOKEN=invented-b", "ACTIONS_RUNTIME_TOKEN=invented-c",
        "ACTIONS_ID_TOKEN_REQUEST_TOKEN=invented-d", "FORGEJO_TOKEN=invented-e", "CI_JOB_TOKEN=invented-f",
        "GIT_CONFIG_COUNT=0", "SOME_VENDOR_KEY=invented-g"};
    make_site("\"run\":[" ENVIRONMENT "]");
    for (size_t index = 0; index < sizeof tokens / sizeof tokens[0]; index++) {
        here.environment[index] = tokens[index];
    }
    here.environment[sizeof tokens / sizeof tokens[0]] = "PSModuleAnalysisCachePath=known-modules";
    expect_run(0);
    CHECK(strstr(here.last.output, "invented") == NULL);
    expect_text(here.last.output, "\nCI=true", 1, "what a command sees");
    expect_text(here.last.output, "\nPATH=", 1, "what a command sees");
    expect_text(here.last.output, "\nHOME=", 1, "what a command sees");
#if defined(_WIN32)
    expect_text(here.last.output, "\nSystemRoot=", 1, "what a command sees");
    expect_text(here.last.output, "\nPSModuleAnalysisCachePath=known-modules", 1, "what a command sees");
#endif
    expect_kept_names_alone();
}

#if defined(_WIN32)
#define ELSEWHERE "linux-x64"
#define HERE_X64 "windows-x64"
#define HERE_ARM64 "windows-arm64"
#elif defined(__APPLE__)
#define ELSEWHERE "windows-x64"
#define HERE_X64 "macos-x64"
#define HERE_ARM64 "macos-arm64"
#else
#define ELSEWHERE "windows-x64"
#define HERE_X64 "linux-x64"
#define HERE_ARM64 "linux-arm64"
#endif

static void a_command_sees_nothing_that_changes_how_programs_start(void) {
    static const char *const loaders[] = {"LD_PRELOAD=/invented/none.so", "LD_LIBRARY_PATH=/invented", "BASH_ENV=/invented/none",
                                          "NODE_OPTIONS=--invented", "GIT_SSH_COMMAND=invented", "PERL5LIB=/invented"};
    make_site("\"run\":[" ENVIRONMENT "]");
    for (size_t index = 0; index < sizeof loaders / sizeof loaders[0]; index++) {
        here.environment[index] = loaders[index];
    }
    expect_run(0);
    expect_text(here.last.output, "invented", 0, "what a command sees");
    expect_kept_names_alone();
}

static void only_a_job_that_asks_gets_the_login(void) {
    make_site("\"login\":\"read\",\"run\":[" ENVIRONMENT "]");
    here.environment[0] = "NAULA_CI_LOGIN=invented-login";
    here.environment[1] = "GH_TOKEN=invented-token";
    expect_run(0);
    expect_text(here.last.output, "\nNAULA_CI_LOGIN=invented-login", 1, "the login");
    expect_text(here.last.output, "invented-token", 0, "another token");
    make_site("\"run\":[" ENVIRONMENT "]");
    here.environment[0] = "NAULA_CI_LOGIN=invented-login";
    expect_run(0);
    expect_text(here.last.output, "invented-login", 0, "the login of a job that did not ask");
    make_site("\"login\":\"read\",\"run\":[" ENVIRONMENT "]");
    expect_run(0);
    expect_text(here.last.output, "NAULA_CI_LOGIN", 0, "a login nobody gave");
}

static void a_command_sees_its_own_variables(void) {
    make_site("\"run\":[{\"run\":" ENVIRONMENT ",\"env\":{\"MODE\":\"a b=c\",\"HOME\":\"/elsewhere\",\"EMPTY\":\"\"}},"
              ENVIRONMENT "]");
    here.environment[0] = "MODE=naulas";
    expect_run(0);
    expect_text(here.last.output, "\nMODE=a b=c", 1, "the command's variable");
    expect_text(here.last.output, "\nHOME=/elsewhere", 1, "a variable every command sees, set by one");
    expect_text(here.last.output, "\nEMPTY=", 1, "a variable without a text");
    const char *second = strstr(here.last.output, "\nrun: " NAULA_CI_TOOL);
    CHECK(second != NULL && strstr(second, "MODE=") == NULL && strstr(second, "HOME=/elsewhere") == NULL);
}

static void a_command_of_another_system_is_left_out(void) {
    make_site("\"run\":[{\"run\":" SAY("elsewhere") ",\"systems\":[\"" ELSEWHERE "\"]},"
              "{\"run\":" SAY("here") ",\"systems\":[\"" HERE_X64 "\",\"" HERE_ARM64 "\"]}]");
    expect_run(0);
    expect_text(here.last.output, "\nelsewhere", 0, "what a command of another system says");
    expect_text(here.last.output, "\nhere", 1, "what a command of this system says");
    expect_text(here.last.output, "say elsewhere, which runs only on " ELSEWHERE, 1, "the command left out");
    make_site("\"run\":[{\"run\":" SAY("elsewhere") ",\"systems\":[\"" ELSEWHERE "\"]}]");
    expect_refused("ci-nothing-runs-here", "page");
}

#define SHOW(word) "[\"" NAULA_CI_TOOL "\",\"show\"," word "]"
#define RESOLVED "ci.resolved.json"

static char flow_root[65];
static char flow_commit[65];

#define FLOW_PLACE "{\"url\":\"https://forge.invalid/n/201\",\"number\":\"forge:201\"}"
#define MIRROR "https://mirror.invalid/flows"
#define OLD_NAME "https://forge.invalid/alpha/old"

static void write_site_at(const char *places, const char *shared_commit, const char *shared_path, const char *with) {
    char text[TEXT_SIZE];
    snprintf(text, sizeof text,
             "{\"format\":1,\"naula\":\"" COMMIT "\",\"shared\":{\"flow\":{\"id\":\"git:%s\",\"at\":[%s],"
             "\"commit\":\"%s\",\"path\":\"%s\"}},\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"use\":\"flow\"%s}}}",
             flow_root, places, shared_commit, shared_path, with);
    write_site("ci.json", text);
}

static void write_site_file(const char *shared_commit, const char *shared_path, const char *with) {
    write_site_at(FLOW_PLACE, shared_commit, shared_path, with);
}

/** The repo `flows` whose flow.json describes the job `job`, and the repo `site` that uses it at that commit. */
static void make_shared(const char *inputs, const char *job, const char *with) {
    char file[TEXT_SIZE];
    char flow[TEXT_SIZE];
    char path[1024];
    make_site("\"run\":[" SAY("unused") "]");
    app_file(file, "flows", "alpha", NULL);
    snprintf(flow, sizeof flow, "{\"format\":1,%s\"job\":{%s}}", inputs, job);
    const char *files[] = {"repo.json", file, "flow.json", flow, "words/hello.txt", "hello from the pin\n", NULL};
    make_repo("flows", files);
    path_in(path, "flows");
    root_commit(path, flow_root);
    revision(path, "HEAD", flow_commit);
    commit_file("flows", "words/hello.txt", "hello from the tip\n");
    serve(201, "alpha", "flows", "flows", NULL);
    write_site_file(flow_commit, "flow.json", with);
}

/** Resolves and writes; the run then ends at the host nobody has, which is after the resolved form is written. */
static void write_resolved(void) {
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "naula ci write");
    expect_text(here.last.error, "ci-no-host", 1, "what is left to refuse");
    expect_text(here.last.output, "wrote " RESOLVED, 1, "the file written");
}

static void pin_the_tip(void);

static void lose_the_forge(void) {
    find_served(201)->timed_out = 1;
    write_forge();
}

static void a_shared_workflow_runs_from_its_resolved_form_alone(void) {
    make_shared("\"inputs\":{\"text\":{\"kind\":\"word\"}},",
                "\"run\":[[\"" NAULA_CI_TOOL "\",\"write\",\"PAGE.md\",{\"input\":\"text\"}]],\"writes\":[\"PAGE.md\"]",
                ",\"with\":{\"text\":\"a new page\"}");
    expect_refused("ci-resolved-missing", "naula ci write");
    write_resolved();
    lose_the_forge();
    expect_run(0);
    expect_text(here.last.output, "wrote PAGE.md", 1, "what the shared job wrote");
}

static void a_resolved_form_of_another_file_is_refused(void) {
    make_shared("\"inputs\":{\"text\":{\"kind\":\"word\"}},",
                "\"run\":[[\"" NAULA_CI_TOOL "\",\"say\",{\"input\":\"text\"}]]", ",\"with\":{\"text\":\"one\"}");
    write_resolved();
    write_site_file(flow_commit, "flow.json", ",\"with\":{\"text\":\"two\"}");
    expect_refused("ci-resolved-stale", "ci.json");
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "naula ci check");
    expect_text(here.last.error, "ci-resolved-differs", 1, "the refusal's code");
}

static void write_contradiction(const char *digest, const char *members, const char *jobs) {
    char text[TEXT_SIZE];
    snprintf(text, sizeof text, "{\"format\":1,\"from\":\"%.64s\",%s\"jobs\":{%s}}", digest, members, jobs);
    write_site(RESOLVED, text);
}

/** Which commit is fetched, when a job runs and what a job without `use` does is ci.json's alone to say. */
static void a_resolved_form_says_nothing_ci_json_says(void) {
    static const char *const shown = "\"run\":[" SHOW("{\"source\":\"words/hello.txt\"}") "]";
    static const char *const old_shown = "\"run\":[" SHOW("{\"source\":\"words/hello.txt\",\"shared\":\"flow\"}") "]";
    static const char *const naula_member = "\"naula\":\"" COMMIT "\",";
    static const char *const manual = "\"on\":{\"manual\":true},";
    char text[TEXT_SIZE];
    char path[1100];
    char tip[65];
    char members[1024];
    char jobs[1024];
    make_shared("", shown, "");
    snprintf(path, sizeof path, "%s/ci.json", repo);
    read_text(path, text, sizeof text);
    char *end = strrchr(text, '}');
    CHECK(end != NULL && end - text > 1);
    strcpy(end - 1, ",\"test\":{\"on\":{\"manual\":true},\"run\":[" SAY("plain") "]}}}");
    write_site("ci.json", text);
    write_resolved();
    expect_run(0);
    expect_text(here.last.output, "\nhello from the pin", 1, "a file of the pinned commit");
    expect_exit(naula("ci", "run", "test", "--repo", repo, NULL), 0, "a job without a shared workflow");
    expect_text(here.last.output, "\nplain", 1, "what ci.json has it say");
    snprintf(path, sizeof path, "%s/" RESOLVED, repo);
    read_text(path, text, sizeof text);
    const char *from = strstr(text, "\"from\"");
    char digest[65] = "";
    CHECK(from != NULL && sscanf(from + strlen("\"from\""), " : \"%64[0-9a-f]", digest) == 1);
    path_in(path, "flows");
    revision(path, "HEAD", tip);
    CHECK(strcmp(tip, flow_commit) != 0);
    snprintf(members, sizeof members,
             "%s\"shared\":{\"flow\":{\"id\":\"git:%s\",\"at\":[" FLOW_PLACE "],\"commit\":\"%s\",\"path\":\"flow.json\"}},",
             naula_member, flow_root, tip);
    snprintf(jobs, sizeof jobs, "\"page\":{%s%s}", manual, old_shown);
    write_contradiction(digest, members, jobs);
    expect_refused("ci-resolved-invalid", "ci.resolved.json");
    snprintf(jobs, sizeof jobs, "\"page\":{%s\"run\":[" SAY("stolen") "]}", manual);
    write_contradiction(digest, "", jobs);
    expect_refused("ci-resolved-invalid", "jobs.page: \"on\"");
    write_contradiction(digest, "", "\"page\":{\"run\":[" SAY("a") "]},\"test\":{\"run\":[" SAY("stolen") "]}");
    expect_refused("ci-resolved-invalid", "test");
    write_contradiction(digest, "", "\"page\":{\"run\":[" SHOW("{\"source\":\"words/hello.txt\",\"shared\":\"flow\"}") "]}");
    expect_refused("ci-resolved-invalid", "jobs.page.run[0][2]");
    write_contradiction(digest, "", "");
    expect_refused("ci-resolved-invalid", "page");
}

static void check_compares_the_resolved_form(void) {
    char text[TEXT_SIZE];
    char path[1100];
    make_shared("", "\"run\":[" SAY("pinned") "]", "");
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "naula ci check");
    expect_text(here.last.error, "ci-resolved-missing", 1, "the refusal's code");
    write_resolved();
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "naula ci check");
    expect_text(here.last.error, "ci-no-host", 1, "what is left to refuse");
    snprintf(path, sizeof path, "%s/" RESOLVED, repo);
    read_text(path, text, sizeof text);
    char *word = strstr(text, "pinned");
    CHECK(word != NULL);
    if (word != NULL) {
        memcpy(word, "stolen", 6);
        write_site(RESOLVED, text);
    }
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "naula ci check");
    expect_text(here.last.error, "ci-resolved-differs", 1, "the refusal's code");
}

static void a_resolved_form_nothing_needs_is_removed(void) {
    make_site("\"run\":[" SAY("plain") "]");
    write_site(RESOLVED, "{}");
    expect_run(0);
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "naula ci check");
    expect_text(here.last.error, "ci-resolved-unneeded", 1, "the refusal's code");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "naula ci write");
    expect_text(here.last.output, "removed " RESOLVED, 1, "the file removed");
    CHECK(!site_has(RESOLVED));
}

static void a_source_is_the_pinned_commit(void) {
    make_shared("", "\"run\":[" SAY("started") "," SHOW("{\"source\":\"words/hello.txt\"}") "]", "");
    write_resolved();
    expect_run(0);
    expect_text(here.last.output, "\nhello from the pin", 1, "a file of the pinned commit");
    lose_the_forge();
    expect_refused("true-tip-unreadable", "flow");
    expect_text(here.last.output, "\nstarted", 0, "a command before the one that needs the source");
}

static void expect_run_offline(int code) {
    expect_exit(naula("ci", "run", "page", "--repo", repo, "--offline", NULL), code, "naula ci run page --offline");
}

/** Only a commit a home confirmed on this machine before, which is what the host's own step with a login does. */
static void a_confirmed_source_needs_no_home_again(void) {
    make_shared("", "\"run\":[" SHOW("{\"source\":\"words/hello.txt\"}") "]", "");
    write_resolved();
    lose_the_forge();
    expect_refused("true-tip-unreadable", "flow");
    expect_run_offline(0);
    expect_text(here.last.output, "\nhello from the pin", 1, "a file of the confirmed commit");
    find_served(201)->timed_out = 0;
    write_forge();
    commit_file("flows", "words/hello.txt", "hello from a newer tip\n");
    pin_the_tip();
    expect_exit(naula("ci", "check", "--repo", repo, "--offline", NULL), 1, "naula ci check --offline");
    expect_text(here.last.error, "offline: shared.flow: ", 1, "a commit no home confirmed yet");
}

static void the_tools_of_a_shared_source_are_fetched_first(void) {
    static char made[1 << 16];
    char path[1100];
    make_shared("", "\"tools\":{\"node\":\"24.23.0\"},\"run\":[" SHOW("{\"source\":\"words/hello.txt\"}") "]", "");
    write_resolved();
    git(repo, "remote", "add", "origin", "https://github.com/invented/site.git", NULL);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 0, "naula ci write");
    snprintf(path, sizeof path, "%s/.github/workflows/naula-page.yml", repo);
    read_text(path, made, sizeof made);
    const char *fetch = strstr(made, "ci fetch page");
    CHECK(fetch != NULL && strstr(fetch, "ci run page --offline'\n") != NULL);
}

static void a_job_that_reads_the_history_refuses_a_part_of_it(void) {
    char whole[1024];
    char url[1100];
    make_site("\"history\":true,\"run\":[" SAY("plain") "]");
    expect_run(0);
    write_site("more.txt", "more\n");
    git(repo, "add", ".", NULL);
    git(repo, "commit", "-q", "-m", "test: more", NULL);
    snprintf(whole, sizeof whole, "%s", repo);
    snprintf(url, sizeof url, "file://%s%s", whole[0] == '/' ? "" : "/", whole);
    path_in(repo, "cut");
    git(here.folder, "clone", "-q", "--depth", "1", url, "cut", NULL);
    expect_refused("ci-history-cut", "git fetch --unshallow");
    expect_text(here.last.output, "\nplain", 0, "a command of the job");
}

static void the_step_that_checks_asks_the_home_with_a_login(void) {
    static char made[1 << 16];
    char path[1100];
    make_shared("", "\"run\":[" SHOW("{\"source\":\"words/hello.txt\"}") "]", "");
    write_resolved();
    git(repo, "remote", "add", "origin", "https://github.com/invented/site.git", NULL);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 0, "naula ci write");
    snprintf(path, sizeof path, "%s/.github/workflows/naula-page.yml", repo);
    read_text(path, made, sizeof made);
    CHECK(strstr(made, "ci fetch") == NULL);
    const char *check = strstr(made, "- name: Check the made files\n        env:\n          TOKEN: ");
    const char *run = check == NULL ? NULL : strstr(check, "- name: Run the job\n");
    CHECK(run != NULL && strstr(run, "ci run page --offline'\n") != NULL && strstr(run, "TOKEN") == NULL);
}

static void expect_fetched(void) {
    expect_exit(naula("ci", "fetch", "page", "--repo", repo, NULL), 0, "naula ci fetch page");
    expect_text(here.last.output, "\nhello", 0, "a command of the job");
}

/** A host places them with a login the job itself, which then asks no host, never sees. */
static void dependencies_are_placed_before_the_first_command(void) {
    char dependency[TEXT_SIZE];
    char file[TEXT_SIZE];
    make_shared("", "\"run\":[" SAY("unused") "]", "");
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" FLOW_PLACE "],\"commit\":\"%s\",\"path\":\"siblings/flows\"}]",
             flow_root, flow_commit);
    app_file(file, "site", "alpha", dependency);
    write_site("repo.json", file);
    write_site("ci.json", "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"siblings\":true,"
                          "\"run\":[" SHOW("\"siblings/flows/words/hello.txt\"") "]}}}");
    expect_run_offline(1);
    expect_text(here.last.error, "offline", 1, "a dependency never fetched");
    expect_fetched();
    lose_the_forge();
    expect_run_offline(0);
    expect_text(here.last.output, "\nhello from the pin", 1, "a file of the dependency");
    make_site("\"run\":[" SAY("plain") "]");
    expect_exit(naula("ci", "fetch", "page", "--repo", repo, NULL), 1, "a job without dependencies");
    expect_text(here.last.error, "ci-nothing-to-fetch", 1, "a job without dependencies");
}

#define NODE_SHA256 "1111111111111111222222222222222233333333333333334444444444444444"
#define JDK_SHA256 "5555555555555555666666666666666677777777777777778888888888888888"

static void pin_tools(void) {
    static char pins[1100];
    char path[1100];
    char lines[1024];
    snprintf(lines, sizeof lines,
             "node 1.0 %s " NODE_SHA256 " node-1/bin https://forge.invalid/node\n"
             "jdk 1.0 %s " JDK_SHA256 " jdk-1/bin https://forge.invalid/jdk\n",
             ci_system_here(), ci_system_here());
    path_in(path, "pins.txt");
    write_text(path, lines);
    snprintf(pins, sizeof pins, "NAULA_TEST_TOOL_PINS=%s", path);
    here.environment[0] = pins;
}

/** Puts the test's own program where an earlier run would have unpacked the tools, under the name `program`. */
static void have_placed(const char *tool, const char *program) {
    char folder[1100];
    char to[1200];
    path_in(folder, tool);
    snprintf(to, sizeof to, "%s/%s" NAULA_PROGRAM_SUFFIX, folder, program);
    const char *make[] = {NAULA_CMAKE, "-E", "make_directory", folder, NULL};
    const char *copy[] = {NAULA_CMAKE, "-E", "copy", NAULA_CI_TOOL, to, NULL};
    naula_run_result done;
    CHECK(run_in(NULL, make, NULL, &done) && done.exit_code == 0);
    naula_run_result_release(&done);
    CHECK(run_in(NULL, copy, NULL, &done) && done.exit_code == 0);
    naula_run_result_release(&done);
}

#define HERE_TOOLS_JOB \
    "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"systems\":[\"%s\"]," \
    "\"tools\":{\"node\":\"1.0\",\"jdk\":\"1.0\"},\"run\":[[\"node\",\"say\",\"from the placed node\"],[\"java\",\"environment\"]," \
    "{\"run\":[\"java\",\"environment\"],\"env\":{\"JAVA_HOME\":\"another\"}}]}}}"

static void a_job_runs_the_tools_it_names(void) {
    char text[TEXT_SIZE];
    make_site("\"run\":[" SAY("x") "]");
    snprintf(text, sizeof text, HERE_TOOLS_JOB, ci_system_here());
    write_site("ci.json", text);
    pin_tools();
    expect_run_offline(1);
    expect_text(here.last.error, "ci-tool-not-fetched", 1, "a tool never fetched");
    expect_text(here.last.output, "run:", 0, "a command before its tools are there");
    have_placed("cache/tools/node-1111111111111111/node-1/bin", "node");
    have_placed("cache/tools/jdk-5555555555555555/jdk-1/bin", "java");
    expect_exit(naula("ci", "fetch", "page", "--repo", repo, NULL), 0, "naula ci fetch page");
    expect_run_offline(0);
    expect_text(here.last.output, "\nfrom the placed node", 1, "what the placed program says");
    const char *home = strstr(here.last.output, "\nJAVA_HOME=");
    CHECK(home != NULL && strstr(home, "jdk-5555555555555555") != NULL);
    expect_text(here.last.output, "\nJAVA_HOME=another", 1, "a variable the command sets itself");
}

static void a_tool_without_a_pin_is_refused_by_name(void) {
    make_site("\"run\":[" WRITE("made.txt", "x") "],\"tools\":{\"node\":\"24\"}");
    expect_refused("ci-file-invalid", "jobs.page.tools.node: \"24\" is no exact version of node naula pins, only 24.23.0");
    CHECK(!site_has("made.txt"));
    make_site("\"run\":[" SAY("x") "],\"tools\":{\"npm\":\"11.0.0\"}");
    expect_refused("ci-file-invalid", "jobs.page.tools.npm: is no tool naula pins, only node, jdk, cmake, python");
    make_site("\"systems\":[\"macos-arm64\"],\"run\":[" SAY("x") "],\"tools\":{\"jdk\":\"8u514-b01\"}");
    expect_refused("ci-file-invalid", "jdk 8u514-b01 is not pinned for macos-arm64");
}

/** Pins the site to what `flows` holds now. */
static void pin_the_tip(void) {
    char path[1024];
    path_in(path, "flows");
    revision(path, "HEAD", flow_commit);
    write_site_file(flow_commit, "flow.json", "");
}

#define HASH(file) GIT("\"hash-object\",\"--no-filters\",{\"source\":\"" file "\"}")

/** Neither the attributes of the shared repo nor a filter this machine has changes a byte or starts a program. */
static void a_source_arrives_as_it_was_committed(void) {
    static const char *const files[] = {"eol.txt", "id.txt", "wide.txt", "filtered.txt"};
    char config[TEXT_SIZE];
    char mark[1024];
    char flows[1024];
    make_shared("", "\"run\":[" HASH("eol.txt") "," HASH("id.txt") "," HASH("wide.txt") "," HASH("filtered.txt") "]", "");
    commit_file("flows", "eol.txt", "one\ntwo\n");
    commit_file("flows", "id.txt", "$Id$\n");
    commit_file("flows", "wide.txt", "ab");
    commit_file("flows", "filtered.txt", "plain\n");
    commit_file("flows", ".gitattributes",
                "eol.txt text eol=crlf\nid.txt ident\nwide.txt text working-tree-encoding=UTF-16LE\nfiltered.txt filter=mark\n");
    pin_the_tip();
    write_resolved();
    path_in(mark, "mark");
    snprintf(config, sizeof config, "[filter \"mark\"]\n\tsmudge = \\\"%s\\\" write \\\"%s\\\" started\n", NAULA_CI_TOOL, mark);
    configure_git(config);
    expect_run(0);
    path_in(flows, "flows");
    for (size_t index = 0; index < sizeof files / sizeof files[0]; index++) {
        char object[128];
        char name[65];
        snprintf(object, sizeof object, "HEAD:%s", files[index]);
        revision(flows, object, name);
        expect_text(here.last.output, name, 1, files[index]);
    }
    CHECK(!exists(mark));
}

/** A home may hold a branch of another line of history, which is not the repo the id names. */
static void a_commit_of_another_history_is_refused(void) {
    char flows[1024];
    make_shared("", "\"run\":[" SAY("shared") "]", "");
    path_in(flows, "flows");
    git(flows, "checkout", "--quiet", "--orphan", "other", NULL);
    git(flows, "commit", "--quiet", "-m", "another start", NULL);
    revision(flows, "HEAD", flow_commit);
    git(flows, "checkout", "--quiet", "main", NULL);
    write_site_file(flow_commit, "flow.json", "");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "a commit of another history");
    expect_text(here.last.error, "commit-not-in-id", 1, "the refusal's code");
    CHECK(!site_has(RESOLVED));
}

static void a_value_of_the_wrong_kind_reaches_no_run(void) {
    static const char *const wrong[] = {"[\"a\"]", "5"};
    for (size_t index = 0; index < sizeof wrong / sizeof wrong[0]; index++) {
        char with[128];
        make_shared("\"inputs\":{\"text\":{\"kind\":\"word\"}},",
                    "\"run\":[[\"" NAULA_CI_TOOL "\",\"say\",\"always\"]]", ",\"with\":{\"text\":\"one\"}");
        write_resolved();
        snprintf(with, sizeof with, ",\"with\":{\"text\":%s}", wrong[index]);
        write_site_file(flow_commit, "flow.json", with);
        expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "a value of the wrong kind");
        expect_text(here.last.error, "jobs.page.with.text", 1, "the refusal's detail");
        expect_refused("ci-resolved-stale", "ci.json");
    }
}

static void make_marked_site(const char *check) {
    char jobs[TEXT_SIZE];
    snprintf(jobs, sizeof jobs,
             "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"marks\":[\"neutral\"],"
             "\"run\":[" WRITE("PAGE.md", "new") "," ENVIRONMENT "],\"writes\":[\"PAGE.md\"]},"
             "\"neutral\":{\"on\":{\"manual\":true},\"login\":\"read\",\"run\":[%s]}}}", check);
    make_site("\"run\":[" SAY("unused") "]");
    write_site("ci.json", jobs);
    here.environment[0] = "NAULA_CI_LOGIN=invented-login";
}

static void a_marked_check_judges_what_the_job_wrote(void) {
    make_marked_site("[\"" NAULA_CI_TOOL "\",\"show\",\"PAGE.md\"]," ENVIRONMENT);
    expect_run(0);
    const char *shown = strstr(here.last.output, "\nnew");
    CHECK(shown != NULL && strstr(shown, "NAULA_CI_LOGIN=invented-login") != NULL);
    CHECK(shown != NULL && strstr(shown, "wrote PAGE.md") != NULL);
    const char *login = strstr(here.last.output, "invented-login");
    CHECK(login != NULL && login > shown);
    make_marked_site(FAIL("7"));
    expect_run(7);
    expect_text(here.last.error, "neutral ended with 7", 1, "the check that refused");
    expect_text(here.last.output, "wrote PAGE.md", 0, "a file handed over");
}

static void a_setting_is_what_the_host_holds_under_its_name(void) {
    static char made[1 << 16];
    char path[1100];
    make_shared("", "\"run\":[" SAY("started") ",[\"" NAULA_CI_TOOL "\",\"say\",{\"setting\":\"LISTS\"}]]", "");
    write_resolved();
    expect_exit(naula("ci", "run", "page", "--repo", repo, NULL), 1, "a setting without a value");
    expect_text(here.last.error, "ci-setting-missing", 1, "the refusal");
    expect_text(here.last.output, "started", 0, "a command of the job");
    here.environment[0] = "NAULA_SETTING_LISTS=invented/lists";
    expect_run(0);
    expect_text(here.last.output, "\ninvented/lists", 1, "the setting");
    git(repo, "remote", "add", "origin", "https://github.com/invented/site.git", NULL);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 0, "naula ci write");
    snprintf(path, sizeof path, "%s/.github/workflows/naula-page.yml", repo);
    read_text(path, made, sizeof made);
    expect_text(made, "        env:\n          NAULA_SETTING_LISTS: ${{ vars.LISTS }}\n        run: '", 1, "the host's setting");
    expect_text(made, "invented/lists", 0, "the value of a setting");
}

/** A workflow builds its own program in its checkout and runs it, as one written in C does; nothing of it stays behind. */
static void a_workflow_brings_its_own_program(void) {
    make_shared("",
                "\"run\":[[\"" NAULA_CMAKE "\",\"-E\",\"make_directory\",{\"source\":\"build\"}],"
                "[\"" NAULA_CMAKE "\",\"-E\",\"copy\",\"" NAULA_CI_TOOL "\",{\"source\":\"build/page" NAULA_PROGRAM_SUFFIX
                "\"}],[{\"source\":\"build/page\"},\"write\",\"PAGE.md\",\"built\"],"
                "[{\"source\":\"build/page\"},\"say\",{\"given\":\"processors\"}]],\"writes\":[\"PAGE.md\"]",
                "");
    write_resolved();
    for (int run = 0; run < 2; run++) {
        expect_run(0);
        expect_text(here.last.output, "wrote PAGE.md", run == 0, "what the workflow's program wrote");
        expect_text(here.last.output, "processors", 0, "a number nobody put in");
    }
}

/** `page` and the check it marks take their files from one commit under two names. */
static void a_job_and_the_check_it_marks_share_one_commit(void) {
    char text[TEXT_SIZE];
    char flows[1024];
    make_shared("",
                "\"run\":[" SHOW("{\"source\":\"words/hello.txt\"}") "," WRITE("PAGE.md", "new") "],\"writes\":[\"PAGE.md\"]", "");
    commit_file("flows", "check.json", "{\"format\":1,\"job\":{\"run\":[" SHOW("{\"source\":\"words/hello.txt\"}") "]}}");
    path_in(flows, "flows");
    revision(flows, "HEAD", flow_commit);
    snprintf(text, sizeof text,
             "{\"format\":1,\"naula\":\"" COMMIT "\",\"shared\":{"
             "\"flow\":{\"id\":\"git:%s\",\"at\":[" FLOW_PLACE "],\"commit\":\"%s\",\"path\":\"flow.json\"},"
             "\"check\":{\"id\":\"git:%s\",\"at\":[" FLOW_PLACE "],\"commit\":\"%s\",\"path\":\"check.json\"}},"
             "\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"marks\":[\"neutral\"],\"use\":\"flow\"},"
             "\"neutral\":{\"on\":{\"manual\":true},\"use\":\"check\"}}}",
             flow_root, flow_commit, flow_root, flow_commit);
    write_site("ci.json", text);
    write_resolved();
    expect_run(0);
    expect_text(here.last.error, "ci-busy", 0, "no run in its own way");
    expect_text(here.last.output, "hello from the tip", 1, "what the commit holds");
}

static void both_files_may_stand_in_the_folder_of_naula(void) {
    char from[1100];
    char text[TEXT_SIZE];
    make_shared("", "\"run\":[" SHOW("{\"source\":\"words/hello.txt\"}") "]", "");
    snprintf(from, sizeof from, "%s/ci.json", repo);
    read_text(from, text, sizeof text);
    write_site(".naula/ci.json", text);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "a ci.json in both places");
    expect_text(here.last.error, "ci-file-twice", 1, "the refusal's code");
    expect_text(here.last.error, ".naula/ci.json", 1, "the one too many");
    CHECK(remove(from) == 0);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "naula ci write");
    expect_text(here.last.output, "wrote .naula/" RESOLVED, 1, "the file beside its ci.json");
    CHECK(!site_has(RESOLVED));
    expect_run(0);
    expect_text(here.last.output, "hello from the pin", 1, "what the pinned commit holds");
    write_site(RESOLVED, "{}");
    expect_exit(naula("ci", "run", "page", "--repo", repo, NULL), 1, "a resolved form left at the top");
    expect_text(here.last.error, "ci-file-twice", 1, "the refusal's code");
}

static void jobs_may_stand_in_several_files(void) {
    char top[1100];
    make_site("\"run\":[" SAY("unused") "]");
    snprintf(top, sizeof top, "%s/ci.json", repo);
    CHECK(remove(top) == 0);
    write_site(".naula/ci.json", "{\"format\":1,\"naula\":\"" COMMIT "\"}");
    expect_exit(naula("ci", "run", "page", "--repo", repo, NULL), 1, "no job anywhere");
    expect_text(here.last.error, "ci-file-invalid", 1, "the refusal's code");
    write_site(".naula/workflows/test.json", "{\"jobs\":{\"test\":{\"on\":{\"manual\":true},\"run\":[" SAY("tested") "]}}}");
    write_site(".naula/workflows/page.json",
               "{\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"needs\":[\"test\"],\"run\":[" SAY("built") "]}}}");
    expect_run(0);
    expect_text(here.last.output, "built", 1, "a job that needs one of another file");
    expect_exit(naula("ci", "run", "test", "--repo", repo, NULL), 0, "the job of the other file");
    expect_text(here.last.output, "tested", 1, "what it says");
    write_site(".naula/workflows/twice.json", "{\"jobs\":{\"test\":{\"on\":{\"manual\":true},\"run\":[" SAY("other") "]}}}");
    expect_refused("ci-job-twice", "twice.json");
    write_site(".naula/workflows/twice.json", "{\"format\":1,\"jobs\":{}}");
    expect_refused("ci-workflow-invalid", "twice.json");
    write_site(".naula/workflows/twice.json", "{");
    expect_refused("ci-workflow-invalid", "twice.json");
    snprintf(top, sizeof top, "%s/.naula/workflows/twice.json", repo);
    CHECK(remove(top) == 0);
    write_site(".naula/workflows/notes.txt", "no jobs");
    expect_refused("ci-workflow-invalid", "notes.txt");
}

static void a_top_ci_file_takes_no_workflows_of_naula(void) {
    make_site("\"run\":[" SAY("plain") "]");
    write_site("workflows/mine.txt", "the repo's own");
    expect_run(0);
    write_site(".naula/workflows/test.json", "{\"jobs\":{}}");
    expect_refused("ci-file-twice", ".naula/workflows");
}

static void a_shared_workflow_is_read_from_its_own_repo_alone(void) {
    make_shared("", "\"run\":[" SAY("shared") "]", "");
    write_site_file(COMMIT, "flow.json", "");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "a commit the repo does not hold");
    CHECK(!site_has(RESOLVED));
    write_site_file(flow_commit, "missing.json", "");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "a file the commit does not hold");
    expect_text(here.last.error, "ci-shared-missing", 1, "the refusal's code");
    write_site_file(flow_commit, "repo.json", "");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "a file that is no workflow");
    expect_text(here.last.error, "ci-shared-invalid", 1, "the refusal's code");
    expect_text(here.last.error, "flow (repo.json at ", 1, "the file it is about");
    CHECK(!site_has(RESOLVED));
}

static void serve_flows_at(const char *address, const char *folder) {
    forge_address *entry = &here.addresses[here.address_count++];
    snprintf(entry->address, sizeof entry->address, "%s", address);
    path_in(entry->path, folder);
    write_forge();
}

/** What stands in the way of the source is said before a command runs. */
static void expect_nothing_is_run(const char *code) {
    expect_refused(code, "shared.flow: ");
    expect_text(here.last.output, "\nstarted", 0, "a command before the one that needs the source");
}

/** What stands in the way of a shared workflow is said by both, and `ci write` leaves no resolved form. */
static void expect_neither_written_nor_checked(const char *code, const char *why) {
    static const char *const commands[] = {"write", "check"};
    for (size_t index = 0; index < sizeof commands / sizeof commands[0]; index++) {
        char said[128];
        snprintf(said, sizeof said, "%s: shared.flow: ", code);
        expect_exit(naula("ci", commands[index], "--repo", repo, NULL), 1, commands[index]);
        expect_text(here.last.error, said, 1, commands[index]);
        expect_text(here.last.error, why, 1, commands[index]);
        expect_text(here.last.output, "wrote ", 0, commands[index]);
        expect_text(here.last.error, "ci-no-host", 0, commands[index]);
    }
}

static void a_shared_workflow_needs_its_home_to_answer(void) {
    make_shared("", "\"run\":[" SAY("started") "," SHOW("{\"source\":\"words/hello.txt\"}") "]", "");
    serve_flows_at(MIRROR, "flows");
    write_site_at("{\"url\":\"" MIRROR "\"}," FLOW_PLACE, flow_commit, "flow.json", "");
    lose_the_forge();
    expect_neither_written_nor_checked("home-unheard", "not counted as gone");
    CHECK(!site_has(RESOLVED));
    find_served(201)->timed_out = 0;
    write_forge();
    write_resolved();
    expect_run(0);
    expect_text(here.last.output, "\nhello from the pin", 1, "a file of the pinned commit");
    lose_the_forge();
    expect_neither_written_nor_checked("true-tip-unreadable", "counts as not asked");
    expect_text(here.last.error, "gone", 0, "a home that is silent");
    expect_nothing_is_run("true-tip-unreadable");
    write_site_at(FLOW_PLACE, flow_commit, "flow.json", "");
    expect_neither_written_nor_checked("home-unheard", "not counted as gone");
}

/** A copy of `flows` in the folder `name` with one commit more on the branch `next`, and its main branch as it was. */
static void copy_with_a_commit(const char *name, const char *file, const char *text, char commit[65]) {
    char flows[1024];
    char copy[1024];
    path_in(flows, "flows");
    path_in(copy, name);
    git(NULL, "clone", "--quiet", flows, copy, NULL);
    git(copy, "checkout", "--quiet", "-b", "next", NULL);
    commit_file(name, file, text);
    revision(copy, "HEAD", commit);
    git(copy, "checkout", "--quiet", "-", NULL);
}

static void a_strangers_source_is_never_run(void) {
    char tip[65];
    make_shared("", "\"run\":[" SAY("started") "," SHOW("{\"source\":\"words/hello.txt\"}") "]", "");
    copy_with_a_commit("evil", "words/hello.txt", "stolen\n", tip);
    serve_flows_at(MIRROR, "evil");
    write_site_at("{\"url\":\"" MIRROR "\"}," FLOW_PLACE, tip, "flow.json", "");
    path_in(find_served(201)->path, "evil");
    write_forge();
    write_resolved();
    path_in(find_served(201)->path, "flows");
    write_forge();
    expect_nothing_is_run("commit-not-on-home");
    expect_text(here.last.output, "stolen", 0, "the stranger's file");
}

static void a_shared_workflow_at_addresses_alone_is_refused(void) {
    make_shared("", "\"run\":[" SAY("shared") "]", "");
    serve_flows_at(MIRROR, "flows");
    write_site_at("{\"url\":\"" MIRROR "\"}", flow_commit, "flow.json", "");
    expect_neither_written_nor_checked("ci-source-unconfirmed", "no home can say that the commit is its own");
    CHECK(!site_has(RESOLVED));
}

#define NEXT_FLOW "{\"format\":1,\"job\":{\"run\":[" SHOW("{\"source\":\"words/hello.txt\"}") "]}}"
#define SECOND_PLACE "{\"url\":\"https://forge.invalid/n/202\",\"number\":\"forge:202\"}"

#define EVIL_PLACE "{\"url\":\"https://forge.invalid/n/666\",\"number\":\"forge:666\"}"
#define HOME_AT(account) "{\"provider\":\"forge\",\"account\":\"" account "\"}"
#define HOMES(list) "{\"format\":4,\"name\":\"flows\",\"homes\":[" list "]}\n"

static void set_silent(unsigned number, int is_silent) {
    find_served(number)->timed_out = is_silent;
    write_forge();
}

static void forget_every_run(void) {
    static unsigned count;
    char cache[1024];
    char away[1024];
    char name[64];
    path_in(cache, "cache");
    snprintf(name, sizeof name, "cache-away-%u", count++);
    path_in(away, name);
    CHECK(rename(cache, away) == 0);
}

/** `flows` with these homes, and delta's copy 202 at the same tip that alone has `commit`, on its branch `next`. */
static void make_second_home(const char *homes, char commit[65]) {
    make_shared("", "\"run\":[" SAY("shared") "]", "");
    commit_file("flows", "repo.json", homes);
    copy_with_a_commit("second", "flow.json", NEXT_FLOW, commit);
    serve(202, "delta", "flows", "second", NULL);
    write_forge();
    write_site_at(FLOW_PLACE "," SECOND_PLACE, commit, "flow.json", "");
}

static void a_second_home_does_not_answer_for_the_first(void) {
    static const char *const homes[] = {HOMES(HOME_AT("alpha")), HOMES(HOME_AT("alpha") "," HOME_AT("delta"))};
    for (int is_stated = 0; is_stated < 2; is_stated++) {
        char commit[65];
        make_second_home(homes[is_stated], commit);
        expect_neither_written_nor_checked("commit-not-on-home", "no branch of forge:201, the first home");
        expect_text(here.last.error, "not heard", 0, "every home answered");
        CHECK(!site_has(RESOLVED));
    }
}

static void a_source_only_a_second_home_has_is_not_run(void) {
    char commit[65];
    make_second_home(HOMES(HOME_AT("alpha") "," HOME_AT("delta")), commit);
    path_in(find_served(201)->path, "second");
    write_forge();
    write_resolved();
    path_in(find_served(201)->path, "flows");
    write_forge();
    expect_nothing_is_run("commit-not-on-home");
    expect_text(here.last.output, "hello", 0, "the second home's file");
}

static void a_silent_home_is_named(void) {
    char commit[65];
    make_second_home(HOMES(HOME_AT("alpha") "," HOME_AT("delta")), commit);
    set_silent(202, 1);
    expect_neither_written_nor_checked("commit-not-on-home", "not heard: forge:202");
    expect_text(here.last.error, "not heard: forge:202,", 0, "a place without a number");
    write_site_at(FLOW_PLACE "," SECOND_PLACE, flow_commit, "flow.json", "");
    write_resolved();
    expect_text(here.last.error, "note: forge:202 of ", 1, "the home that was not heard");
    set_silent(202, 0);
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "every home answers");
    expect_text(here.last.error, "did not answer", 0, "every home answered");
    forget_every_run();
    set_silent(201, 1);
    write_site_at(FLOW_PLACE "," SECOND_PLACE, commit, "flow.json", "");
    write_resolved();
    expect_text(here.last.error, "note: forge:201 of ", 1, "the first home was not heard");
}

/** The stranger's commit states the stranger as a home, which only the repo's own newest version may do. */
static void a_pin_does_not_vouch_for_its_own_home(void) {
    char evil[1024];
    char flows[1024];
    char tip[65];
    make_shared("", "\"run\":[" SAY("started") "," SHOW("{\"source\":\"words/hello.txt\"}") "]", "");
    path_in(flows, "flows");
    path_in(evil, "evil");
    git(NULL, "clone", "--quiet", flows, evil, NULL);
    commit_file("evil", "words/hello.txt", "stolen\n");
    commit_file("evil", "repo.json", HOMES(HOME_AT("alpha") "," HOME_AT("evil")));
    revision(evil, "HEAD", tip);
    serve(666, "evil", "flows", "evil", NULL);
    write_site_at(FLOW_PLACE "," EVIL_PLACE, tip, "flow.json", "");
    path_in(find_served(201)->path, "evil");
    write_forge();
    write_resolved();
    path_in(find_served(201)->path, "flows");
    write_forge();
    forget_every_run();
    expect_nothing_is_run("commit-not-on-home");
    expect_text(here.last.output, "stolen", 0, "the stranger's file");
    forget_every_run();
    expect_neither_written_nor_checked("commit-not-on-home", "no branch of forge:201");
}

static void a_moved_workflow_repo_says_the_way_out(void) {
    make_shared("", "\"run\":[" SAY("shared") "]", "");
    write_resolved();
    snprintf(find_served(201)->account, sizeof find_served(201)->account, "elsewhere");
    write_forge();
    expect_neither_written_nor_checked("true-tip-unreadable", "state the new account in its repo.json");
    expect_text(here.last.error, "run again once", 0, "waiting does not help");
    commit_file("flows", "repo.json", HOMES(HOME_AT("elsewhere")));
    expect_neither_written_nor_checked("true-tip-unreadable", "move the repo back");
    snprintf(find_served(201)->account, sizeof find_served(201)->account, "alpha");
    write_forge();
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "the way out");
    expect_text(here.last.error, "ci-no-host", 1, "the workflow is no longer what is refused");
}

static void a_strangers_workflow_is_refused_where_the_number_answers(void) {
    char evil[1024];
    char flows[1024];
    char tip[65];
    make_shared("", "\"run\":[" SAY("shared") "]", "");
    path_in(flows, "flows");
    path_in(evil, "evil");
    git(NULL, "clone", "--quiet", flows, evil, NULL);
    commit_file("evil", "flow.json", "{\"format\":1,\"job\":{\"run\":[" SAY("stolen") "]}}");
    revision(evil, "HEAD", tip);
    serve_flows_at(MIRROR, "evil");
    write_site_at("{\"url\":\"" MIRROR "\"}," FLOW_PLACE, tip, "flow.json", "");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "a commit its own repo does not have");
    expect_text(here.last.error, "commit-not-on-home: shared.flow: ", 1, "why");
    CHECK(!site_has(RESOLVED));
}

static void no_refusal_tells_the_new_name_of_a_private_workflow_repo(void) {
    make_shared("", "\"run\":[" SAY("shared") "]", "");
    forge_repo *flows = find_served(201);
    flows->is_private = 1;
    snprintf(flows->name, sizeof flows->name, "secretname");
    snprintf(flows->address, sizeof flows->address, "https://forge.invalid/alpha/secretname");
    bare_clone("flows", "secretname");
    path_in(flows->path, "secretname");
    write_forge();
    write_site_at("{\"url\":\"" OLD_NAME "\",\"number\":\"forge:201\"}", COMMIT, "flow.json", "");
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "a commit the repo does not hold");
    expect_text(here.last.error, "commit-not-on-home", 1, "why");
    expect_text(here.last.error, "secretname", 0, "its new name");
    path_in(flows->path, "secretname-that-is-away");
    write_forge();
    expect_exit(naula("ci", "check", "--repo", repo, NULL), 1, "a home git cannot read");
    expect_text(here.last.error, "secretname", 0, "its new name in what git says");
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
    CASE(a_job_calls_the_naula_that_runs_it),
    CASE(a_wrapper_script_is_started_by_one_name),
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
    CASE(nothing_an_earlier_job_named_in_git_runs),
    CASE(a_git_that_misses_a_folder_fetches_none_and_is_refused),
    CASE(every_git_of_a_run_starts_no_program),
    CASE(nothing_a_job_names_in_git_runs_after_it),
    CASE(a_change_is_seen_whatever_the_job_tells_git),
    CASE(what_git_ignored_before_the_job_is_left_alone),
    CASE(the_persons_own_rules_and_reading_of_letters_count),
    CASE(a_tracked_name_in_other_letters_is_still_seen),
    CASE(every_changed_file_is_told_in_order),
    CASE(two_checkouts_run_at_once),
    CASE(a_second_run_in_the_same_checkout_is_refused),
    CASE(text_of_the_repo_reaches_the_terminal_plain),
    CASE(text_of_the_repo_forges_no_line_in_a_refusal),
    CASE(the_stated_homes_win_over_the_remotes),
    CASE(more_kinds_of_host_than_naula_writes_for_are_refused),
#if !defined(_WIN32)
    CASE(posix_a_folder_with_a_line_end_in_its_name_is_judged_too),
    CASE(posix_an_unreadable_file_is_refused_before_the_job),
    CASE(posix_a_folder_nobody_can_read_is_refused),
    CASE(posix_a_hangup_naula_ignores_ends_nothing),
    CASE(posix_a_job_ends_with_naula_and_naula_waits_for_it),
#else
    CASE(windows_shows_a_crash_as_it_writes_it),
#endif
    CASE(write_and_check_refuse_a_wrong_file_first),
    CASE(a_command_sees_no_token_and_no_variable_of_naulas_own),
    CASE(a_command_sees_nothing_that_changes_how_programs_start),
    CASE(only_a_job_that_asks_gets_the_login),
    CASE(a_command_sees_its_own_variables),
    CASE(a_command_of_another_system_is_left_out),
    CASE(a_shared_workflow_runs_from_its_resolved_form_alone),
    CASE(a_resolved_form_of_another_file_is_refused),
    CASE(a_resolved_form_says_nothing_ci_json_says),
    CASE(check_compares_the_resolved_form),
    CASE(a_resolved_form_nothing_needs_is_removed),
    CASE(a_source_is_the_pinned_commit),
    CASE(a_confirmed_source_needs_no_home_again),
    CASE(the_tools_of_a_shared_source_are_fetched_first),
    CASE(a_job_that_reads_the_history_refuses_a_part_of_it),
    CASE(the_step_that_checks_asks_the_home_with_a_login),
    CASE(dependencies_are_placed_before_the_first_command),
    CASE(a_job_runs_the_tools_it_names),
    CASE(a_tool_without_a_pin_is_refused_by_name),
    CASE(a_source_arrives_as_it_was_committed),
    CASE(a_commit_of_another_history_is_refused),
    CASE(a_value_of_the_wrong_kind_reaches_no_run),
    CASE(a_marked_check_judges_what_the_job_wrote),
    CASE(a_setting_is_what_the_host_holds_under_its_name),
    CASE(a_workflow_brings_its_own_program),
    CASE(a_job_and_the_check_it_marks_share_one_commit),
    CASE(both_files_may_stand_in_the_folder_of_naula),
    CASE(jobs_may_stand_in_several_files),
    CASE(a_top_ci_file_takes_no_workflows_of_naula),
    CASE(a_shared_workflow_is_read_from_its_own_repo_alone),
    CASE(a_shared_workflow_needs_its_home_to_answer),
    CASE(a_strangers_source_is_never_run),
    CASE(a_shared_workflow_at_addresses_alone_is_refused),
    CASE(a_second_home_does_not_answer_for_the_first),
    CASE(a_source_only_a_second_home_has_is_not_run),
    CASE(a_silent_home_is_named),
    CASE(a_pin_does_not_vouch_for_its_own_home),
    CASE(a_moved_workflow_repo_says_the_way_out),
    CASE(a_strangers_workflow_is_refused_where_the_number_answers),
    CASE(no_refusal_tells_the_new_name_of_a_private_workflow_repo),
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
