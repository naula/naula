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
    expect_no_writer("write", "github");
    write_site("repo.json", "{\"format\":3,\"name\":\"site\"}");
    expect_no_writer("check", "github");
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
    expect_run(0);
    expect_text(here.last.output, "say a?b", 1, "the command");
    expect_text(here.last.output, "write notes.txt \"\"", 1, "a command with an empty word");
    expect_text(here.last.output, "wrote page/a?b.svg", 1, "the file");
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
    write_site("repo.json", "{\"format\":3,\"name\":\"site\",\"homes\":[{\"provider\":\"web\",\"domain\":\"site.example.org\"},"
                            "{\"url\":\"https://unknown.example.org/site.git\"}]}");
    git(repo, "remote", "add", "origin", "https://github.com/invented/site.git", NULL);
    expect_exit(naula("ci", "write", "--repo", repo, NULL), 1, "homes naula knows no host of");
    expect_text(here.last.error, "github", 0, "the host of a remote");
}

static void state_homes(int count, int kinds) {
    char text[TEXT_SIZE] = "{\"format\":3,\"name\":\"site\",\"homes\":[";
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

static void other_words_are_a_usage_error(void) {
    make_site("\"run\":[" SAY("x") "]");
    expect_exit(naula("ci", NULL), 2, "naula ci");
    expect_exit(naula("ci", "run", "--repo", repo, NULL), 2, "naula ci run");
    expect_exit(naula("ci", "check", "page", "--repo", repo, NULL), 2, "naula ci check page");
    expect_exit(naula("ci", "commit", "page", "--repo", repo, NULL), 2, "naula ci commit");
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
