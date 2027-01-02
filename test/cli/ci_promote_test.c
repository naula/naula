#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "naula/json.h"
#include "naula/memory.h"

#define COMMIT "4b825dc642cb6eb9a060e54bf8d69288fbee4904"
#define SHIP "\"test\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]},"                                                           \
             "\"ship\":{\"on\":{\"manual\":true},\"needs\":[\"test\"],\"does\":\"promote\"}"
#define PAGE "\"page\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]],\"writes\":[\"PAGE.md\",\"charts/*.svg\"]}"

/** `work` is a person's clone with both branches, `runner` the checkout the host makes, `home` the bare repo of both. */
static char work[1024];
static char runner[1024];
static char home[1024];
static char start[65];

static void make_home(void) {
    const char *first[] = {"ci.json", "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{" SHIP "," PAGE "}}",
                           "code.txt", "one\ntwo\nthree\nfour\nfive\nsix\nseven\n", "PAGE.md", "first page", NULL};
    char url[1100];
    start_case();
    configure_git("[user]\n\tname = Person\n\temail = person@example.invalid\n[core]\n\tautocrlf = false\n"
                  "[advice]\n\tdetachedHead = false\n");
    make_repo("first", first);
    bare_clone("first", "origin");
    forge_url("origin", url);
    path_in(work, "work");
    path_in(runner, "runner");
    path_in(home, "origin");
    git(NULL, "clone", "--quiet", url, work, NULL);
    git(work, "checkout", "--quiet", "-b", "development", NULL);
    git(work, "push", "--quiet", "origin", "development", NULL);
    revision(home, "main", start);
    here.environment[2] = "NAULA_CI_AUTHOR=Starter <7+starter@users.example.invalid>";
    here.environment[3] = "NAULA_CI_COMMITTER=bot[bot] <1+bot[bot]@users.example.invalid>";
}

static void commit_on(const char *branch, const char *name, const char *text) {
    git(work, "checkout", "--quiet", branch, NULL);
    git(work, "pull", "--quiet", "--ff-only", "origin", branch, NULL);
    commit_file("work", name, text);
    git(work, "push", "--quiet", "origin", branch, NULL);
}

static int promote(const char *revision_text) {
    char url[1100];
    char folder[1100];
    char commit[65];
    forge_url("origin", url);
    revision(work, revision_text, commit);
    if (!exists(runner)) {
        git(NULL, "clone", "--quiet", "--depth", "1", url, runner, NULL);
    }
    git(runner, "fetch", "--quiet", "--depth", "1", work, commit, NULL);
    git(runner, "checkout", "--quiet", commit, NULL);
    path_in(folder, ".");
    return naula("ci", "promote", "ship", "--repo", runner, "--files", folder, NULL);
}

static void expect_shown(const char *what, const char *wanted, const char *label) {
    const char *show[] = {"git", "show", "-s", "--format=%an <%ae>|%cn <%ce>|%s|%P", what, NULL};
    const char *read[] = {"git", "show", what, NULL};
    naula_run_result result;
    if (run_in(home, strchr(what, ':') == NULL ? show : read, NULL, &result)) {
        expect_text(result.exit_code == 0 ? result.output : "(missing)", wanted, 1, label);
    }
    naula_run_result_release(&result);
}

static void expect_promoted(void) {
    expect_exit(promote("development"), 0, "naula ci promote ship");
    expect_text(here.last.output, "promoted ", 1, "what it says");
    CHECK(!exists("git"));
    revision(home, "main", start);
}

static void expect_refused(const char *what, const char *code, const char *detail) {
    char now[65];
    expect_exit(promote(what), 1, code);
    expect_text(here.last.error, code, 1, "the refusal's code");
    expect_text(here.last.error, detail, 1, "the refusal's detail");
    revision(home, "main", now);
    check_text(now, start, "the default branch");
}

static void a_commit_of_development_is_merged_for_who_started_the_run(void) {
    char parents[200];
    char development[65];
    make_home();
    commit_on("development", "new.txt", "new");
    revision(work, "development", development);
    snprintf(parents, sizeof parents, "|%s %s\n", start, development);
    expect_promoted();
    expect_shown("main", "Starter <7+starter@users.example.invalid>|bot[bot] <1+bot[bot]@users.example.invalid>|chore: merge ",
                 "its people");
    expect_shown("main", parents, "its parents");
    expect_shown("main:new.txt", "new", "the file");
    expect_exit(promote("development"), 0, "the same again");
    expect_text(here.last.output, "already", 1, "what it says the second time");
}

static void the_merge_carries_the_checks_it_is_marked_with(void) {
    char marked[200];
    char made[65];
    make_home();
    commit_on("development", "ci.json",
              "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"test\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]},"
              "\"ship\":{\"on\":{\"manual\":true},\"needs\":[\"test\"],\"marks\":[\"test\"],\"does\":\"promote\"}}}");
    expect_refused("development", "ci-place-missing", "NAULA_CI_PLACE");
    serve(301, "alpha", "first", "first", NULL);
    here.environment[4] = "NAULA_CI_PLACE=forge:301";
    find_served(301)->refuse_rerun = 1;
    write_forge();
    expect_refused("development", "forbidden", "mark a commit");
    find_served(301)->refuse_rerun = 0;
    write_forge();
    expect_promoted();
    revision(home, "main", made);
    snprintf(marked, sizeof marked, "mark 301 %s test", made);
    CHECK(strstr(here.log, marked) != NULL);
    const char *held[] = {"git", "for-each-ref", "refs/promotion", NULL};
    naula_run_result listed;
    CHECK(run_in(home, held, NULL, &listed) && listed.output_length == 0);
    naula_run_result_release(&listed);
}

static void files_jobs_write_stay_as_the_default_branch_has_them(void) {
    make_home();
    commit_on("main", "PAGE.md", "made page");
    commit_on("main", "charts/a.svg", "made chart");
    commit_on("development", "PAGE.md", "stale page");
    commit_on("development", "charts/old.svg", "stale chart");
    expect_promoted();
    expect_shown("main:PAGE.md", "made page", "the page");
    expect_shown("main:charts/a.svg", "made chart", "the chart");
    expect_shown("main:charts/old.svg", "(missing)", "a chart only development has");
    commit_on("main", "PAGE.md", "newer page");
    commit_on("development", "new.txt", "new");
    expect_promoted();
    expect_shown("main:PAGE.md", "newer page", "the page after the next promotion");
}

static void work_of_the_default_branch_is_never_dropped(void) {
    make_home();
    commit_on("development", "new.txt", "new");
    expect_promoted();
    commit_on("main", "code.txt", "ONE\ntwo\nthree\nfour\nfive\nsix\nseven\n");
    revision(home, "main", start);
    commit_on("development", "newer.txt", "newer");
    expect_refused("development", "ci-default-branch-ahead", "code.txt");
    git(work, "checkout", "--quiet", "development", NULL);
    git(work, "cherry-pick", "main", NULL);
    git(work, "push", "--quiet", "origin", "development", NULL);
    commit_on("development", "code.txt", "ONE\ntwo\nthree\nfour\nfive\nsix\nSEVEN\n");
    expect_promoted();
    expect_shown("main:code.txt", "ONE\ntwo\nthree\nfour\nfive\nsix\nSEVEN\n", "the file both changed");
}

static void work_made_in_a_merge_is_never_dropped(void) {
    make_home();
    commit_on("development", "new.txt", "new");
    git(work, "checkout", "--quiet", "main", NULL);
    git(work, "merge", "--quiet", "--no-ff", "--no-commit", "development", NULL);
    commit_file("work", "only-there.txt", "made in the merge");
    git(work, "push", "--quiet", "origin", "main", NULL);
    revision(home, "main", start);
    commit_on("development", "newer.txt", "newer");
    expect_refused("development", "ci-default-branch-ahead", "only-there.txt");
}

static void only_a_commit_on_development_is_promoted(void) {
    make_home();
    git(work, "checkout", "--quiet", "-b", "feature", NULL);
    commit_file("work", "new.txt", "new");
    git(work, "push", "--quiet", "origin", "feature", NULL);
    expect_refused("feature", "ci-not-on-development", "is not on development");
}

static void an_older_commit_of_development_is_promoted_as_it_was(void) {
    make_home();
    commit_on("development", "new.txt", "tested");
    commit_on("development", "new.txt", "untested");
    expect_exit(promote("development~1"), 0, "naula ci promote ship");
    expect_shown("main:new.txt", "tested", "the file");
}

static void branches_without_a_common_commit_are_refused(void) {
    make_home();
    git(work, "checkout", "--quiet", "--orphan", "other", NULL);
    git(work, "commit", "--quiet", "-m", "other", NULL);
    git(work, "push", "--quiet", "--force", "origin", "other:development", NULL);
    expect_refused("other", "ci-no-common-history", "share no commit");
}

static void a_home_without_two_branches_is_refused(void) {
    make_home();
    git(home, "symbolic-ref", "HEAD", "refs/heads/development", NULL);
    expect_refused("development", "ci-nothing-to-promote-to", "development itself");
}

static void a_default_branch_that_moves_meanwhile_is_merged_onto_again(void) {
    char path[1100];
    make_home();
    commit_on("development", "new.txt", "new");
    git(work, "checkout", "--quiet", "main", NULL);
    commit_file("work", "PAGE.md", "made meanwhile");
    snprintf(path, sizeof path, "%.900s/hooks/pre-receive", home);
    write_text(path, "#!/bin/sh\n[ -e moved ] && exit 0\n: > moved\n"
                     "unset GIT_QUARANTINE_PATH GIT_OBJECT_DIRECTORY GIT_ALTERNATE_OBJECT_DIRECTORIES\n"
                     "git fetch --quiet ../work main && git update-ref refs/heads/main FETCH_HEAD\nexit 1\n");
#if !defined(_WIN32)
    const char *allow[] = {"chmod", "+x", path, NULL};
    naula_run_result allowed;
    CHECK(run_in(NULL, allow, NULL, &allowed) && allowed.exit_code == 0);
    naula_run_result_release(&allowed);
#endif
    expect_promoted();
    expect_shown("main:PAGE.md", "made meanwhile", "what a job committed meanwhile");
    expect_shown("main:new.txt", "new", "what was promoted");
}

static void a_push_never_forces(void) {
    char trace[1100];
    char path[1100];
    static char text[1 << 20];
    make_home();
    commit_on("development", "new.txt", "new");
    path_in(path, "trace.txt");
    snprintf(trace, sizeof trace, "GIT_TRACE=%.1000s", path);
    here.environment[4] = trace;
    expect_exit(promote("development"), 0, "naula ci promote ship");
    read_text(path, text, sizeof text);
    expect_text(text, "push --quiet", 1, "git's own trace");
    expect_text(text, "--force ", 0, "git's own trace");
}

static void other_jobs_and_a_run_here_are_refused(void) {
    make_home();
    expect_exit(naula("ci", "promote", "test", "--repo", work, "--files", here.folder, NULL), 1, "another job");
    expect_text(here.last.error, "ci-job-does-not-promote", 1, "another job");
    expect_exit(naula("ci", "run", "ship", "--repo", work, NULL), 1, "a run here");
    expect_text(here.last.error, "ci-job-pushes", 1, "a run here");
    expect_exit(naula("ci", "promote", "ship", "--repo", work, NULL), 2, "no folder");
}

typedef struct named_test {
    const char *name;
    void (*run)(void);
} named_test;

#define CASE(name) {#name, name}

static const named_test tests[] = {
    CASE(a_commit_of_development_is_merged_for_who_started_the_run),
    CASE(the_merge_carries_the_checks_it_is_marked_with),
    CASE(files_jobs_write_stay_as_the_default_branch_has_them),
    CASE(work_of_the_default_branch_is_never_dropped),
    CASE(work_made_in_a_merge_is_never_dropped),
    CASE(only_a_commit_on_development_is_promoted),
    CASE(an_older_commit_of_development_is_promoted_as_it_was),
    CASE(branches_without_a_common_commit_are_refused),
    CASE(a_home_without_two_branches_is_refused),
    CASE(a_default_branch_that_moves_meanwhile_is_merged_onto_again),
    CASE(a_push_never_forces),
    CASE(other_jobs_and_a_run_here_are_refused),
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
    fprintf(stderr, "usage: ci_promote_test <test name>\n");
    return 2;
}
