#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli.h"
#include "cli_fixture.h"
#include "commit_checks.h"
#include "memory_testing.h"
#include "naula/home.h"
#include "naula/json.h"
#include "naula/memory.h"

#define TEST ".github/workflows/test.yml"
#define LINT ".github/workflows/lint.yml"
#define RELEASE ".github/workflows/release.yml"
#define ON_PUSH "on: push\n"
#define BRANCH "development"
#define CASE_CHECKS 4
#define NO_CHECK (-1)

/** What one check says: `run` a push run of a workflow, `other` a run of another event, `report` a check with no number. */
#define run(path, state) {sizeof(naula_check), 7, path, NULL, 1, 1, NAULA_CHECK_##state, NULL}
#define other(path, state) {sizeof(naula_check), 8, path, NULL, 0, 1, NAULA_CHECK_##state, NULL}
#define report(name, state) {sizeof(naula_check), 0, name, NULL, 1, 1, NAULA_CHECK_##state, NULL}
#define event_report(name, state) {sizeof(naula_check), 0, name, NULL, 0, 1, NAULA_CHECK_##state, NULL}

typedef struct judge_case {
    const char *label;
    const char *starting[3];
    const char *unreadable[2];
    const char *others[2];
    size_t may_start;
    size_t untold;
    int are_named;
    naula_check checks[CASE_CHECKS];
    commit_verdict expected;
    int decisive;
} judge_case;

static const judge_case judge_cases[] = {
    {"one green workflow", {TEST}, {0}, {0}, 0, 0, 0, {run(TEST, PASSED)}, COMMIT_PASSED, 0},
    {"a green run beside a red one", {TEST}, {0}, {0}, 0, 0, 0, {run(TEST, FAILED), run(TEST, PASSED)}, COMMIT_PASSED, 1},
    {"a green run beside one still going", {TEST}, {0}, {0}, 0, 0, 0, {run(TEST, RUNNING), run(TEST, PASSED)},
     COMMIT_PASSED, 1},
    {"a green run of another event beside a red push run", {TEST}, {0}, {0}, 0, 0, 0,
     {run(TEST, FAILED), other(TEST, PASSED)}, COMMIT_FAILED, 0},
    {"a green run of another event beside a push run still going", {TEST}, {0}, {0}, 0, 0, 0,
     {other(TEST, PASSED), run(TEST, RUNNING)}, COMMIT_RUNNING, 1},
    {"a green run of another event before the push run started", {TEST}, {0}, {0}, 0, 0, 0, {other(TEST, PASSED)},
     COMMIT_UNTESTED, NO_CHECK},
    {"a red run of another event beside a green push run", {TEST}, {0}, {0}, 0, 0, 0,
     {run(TEST, PASSED), other(TEST, FAILED)}, COMMIT_PASSED, 0},
    {"running beats unclaimed and failed", {TEST}, {0}, {0}, 0, 0, 0,
     {run(TEST, FAILED), run(TEST, UNCLAIMED), run(TEST, RUNNING)}, COMMIT_RUNNING, 2},
    {"unclaimed beats failed", {TEST}, {0}, {0}, 0, 0, 0, {run(TEST, FAILED), run(TEST, UNCLAIMED)}, COMMIT_UNCLAIMED, 1},
    {"a red run alone", {TEST}, {0}, {0}, 0, 0, 0, {run(TEST, FAILED)}, COMMIT_FAILED, 0},
    {"a red run beside a skipped one", {TEST}, {0}, {0}, 0, 0, 0,
     {run(TEST, SKIPPED), run(TEST, FAILED)}, COMMIT_FAILED, 1},
    {"a run skipped whole", {TEST}, {0}, {0}, 0, 0, 0, {run(TEST, SKIPPED)}, COMMIT_UNTESTED, 0},
    {"no run in the middle of a push", {TEST}, {0}, {0}, 0, 0, 0, {{0}}, COMMIT_UNTESTED, NO_CHECK},
    {"a workflow not started yet", {TEST, LINT}, {0}, {0}, 0, 0, 0, {run(LINT, PASSED)}, COMMIT_UNTESTED, NO_CHECK},
    {"one still running beside a green one", {TEST, LINT}, {0}, {0}, 0, 0, 0, {run(LINT, PASSED), run(TEST, RUNNING)},
     COMMIT_RUNNING, 1},
    {"the worst is failed", {TEST, LINT, RELEASE}, {0}, {0}, 0, 0, 0,
     {run(TEST, RUNNING), run(LINT, UNCLAIMED), run(RELEASE, FAILED)}, COMMIT_FAILED, 2},
    {"then unclaimed", {TEST, LINT, RELEASE}, {0}, {0}, 0, 0, 0, {run(TEST, RUNNING), run(LINT, UNCLAIMED)},
     COMMIT_UNCLAIMED, 1},
    {"then running, though one is untested", {TEST, LINT}, {0}, {0}, 0, 0, 0, {run(TEST, RUNNING)}, COMMIT_RUNNING, 0},
    {"a push run of a workflow not listed", {TEST}, {0}, {0}, 0, 0, 0,
     {run(TEST, PASSED), run(RELEASE, FAILED)}, COMMIT_FAILED, 1},
    {"and its green run redeems it", {TEST}, {0}, {0}, 0, 0, 0,
     {run(TEST, PASSED), run(RELEASE, FAILED), run(RELEASE, PASSED)}, COMMIT_PASSED, 0},
    {"a schedule's red run is not judged", {TEST}, {0}, {0}, 0, 0, 0,
     {run(TEST, PASSED), other(RELEASE, FAILED)}, COMMIT_PASSED, 0},
    {"a scheduled run where no push starts anything", {0}, {0}, {0}, 0, 0, 0, {other(RELEASE, FAILED)}, COMMIT_WITHOUT_CI,
     NO_CHECK},
    {"a scheduled run where some paths start something", {0}, {0}, {0}, 1, 0, 0, {other(RELEASE, PASSED)}, COMMIT_UNTESTED,
     NO_CHECK},
    {"another reporter's red beside a scheduled run", {0}, {0}, {0}, 0, 0, 0,
     {other(RELEASE, PASSED), report("status/ci", FAILED)}, COMMIT_FAILED, 1},
    {"another reporter still running where no push starts anything", {0}, {0}, {0}, 0, 0, 0, {report("status/ci", RUNNING)},
     COMMIT_RUNNING, 0},
    {"a neutral reporter beside a green workflow", {TEST}, {0}, {0}, 0, 0, 0,
     {report("app/x/a", SKIPPED), run(TEST, PASSED)}, COMMIT_PASSED, 1},
    {"a neutral reporter beside a green one", {0}, {0}, {0}, 0, 0, 0,
     {report("app/x/a", SKIPPED), report("app/y/a", PASSED)}, COMMIT_PASSED, 1},
    {"a neutral reporter beside a red one", {0}, {0}, {0}, 0, 0, 0,
     {report("app/x/a", SKIPPED), report("app/y/a", FAILED)}, COMMIT_FAILED, 1},
    {"a neutral reporter alone", {0}, {0}, {0}, 0, 0, 0, {report("app/x/a", SKIPPED)}, COMMIT_WITHOUT_CI, NO_CHECK},
    {"a neutral reporter beside a green scheduled run", {0}, {0}, {0}, 0, 0, 0,
     {report("app/x/a", SKIPPED), other(RELEASE, PASSED)}, COMMIT_WITHOUT_CI, NO_CHECK},
    {"a neutral reporter beside one still running", {0}, {0}, {0}, 0, 0, 0,
     {report("app/x/a", SKIPPED), report("app/y/a", RUNNING)}, COMMIT_RUNNING, 1},
    {"a neutral reporter where only some paths start something", {0}, {0}, {0}, 1, 0, 0, {report("app/x/a", SKIPPED)},
     COMMIT_UNTESTED, NO_CHECK},
    {"a neutral reporter beside a workflow without a run", {TEST}, {0}, {0}, 0, 0, 0, {report("app/x/a", SKIPPED)},
     COMMIT_UNTESTED, NO_CHECK},
    {"a push run skipped whole of a workflow not listed", {TEST}, {0}, {0}, 0, 0, 0,
     {run(TEST, PASSED), run(RELEASE, SKIPPED)}, COMMIT_UNTESTED, 1},
    {"an unreadable workflow without a run", {TEST}, {LINT}, {0}, 0, 0, 0, {run(TEST, PASSED)}, COMMIT_UNTESTED, NO_CHECK},
    {"an unreadable workflow with a green run", {0}, {LINT}, {0}, 0, 0, 0, {run(LINT, PASSED)}, COMMIT_PASSED, 0},
    {"only some paths start it and none did", {TEST}, {0}, {0}, 1, 0, 0, {run(TEST, PASSED)}, COMMIT_PASSED, 0},
    {"only some paths start it and it is red", {TEST}, {0}, {0}, 1, 0, 0,
     {run(TEST, PASSED), run(LINT, FAILED)}, COMMIT_FAILED, 1},
    {"only some paths start anything and none did", {0}, {0}, {0}, 1, 0, 0, {{0}}, COMMIT_UNTESTED, NO_CHECK},
    {"no workflow and no check", {0}, {0}, {0}, 0, 0, 0, {{0}}, COMMIT_WITHOUT_CI, NO_CHECK},
    {"another reporter alone", {0}, {0}, {0}, 0, 0, 0, {report("status/ci", PASSED)}, COMMIT_PASSED, 0},
    {"another reporter's red beside its green", {0}, {0}, {0}, 0, 0, 0,
     {report("app/x/a", PASSED), report("app/x/a", FAILED)}, COMMIT_FAILED, 1},
    {"another reporter's red beside a green workflow", {TEST}, {0}, {0}, 0, 0, 0,
     {run(TEST, PASSED), report("status/ci", FAILED)}, COMMIT_FAILED, 1},
    {"a report named as a workflow file is no run of it", {TEST}, {0}, {0}, 0, 0, 0,
     {report(TEST, PASSED)}, COMMIT_UNTESTED, NO_CHECK},
    {"named: every job green", {"CI"}, {0}, {0}, 0, 0, 1, {report("CI / a", PASSED), report("CI / b", PASSED)},
     COMMIT_PASSED, 0},
    {"named: one job red", {"CI"}, {0}, {0}, 0, 0, 1,
     {report("CI / a", PASSED), report("CI / b", FAILED)}, COMMIT_FAILED, 1},
    {"named: one job waits", {"CI"}, {0}, {0}, 0, 0, 1, {report("CI / a", PASSED), report("CI / b", RUNNING)},
     COMMIT_RUNNING, 1},
    {"named: a skipped job beside a green one", {"CI"}, {0}, {0}, 0, 0, 1,
     {report("CI / a", SKIPPED), report("CI / b", PASSED)}, COMMIT_PASSED, 1},
    {"named: every job skipped", {"CI"}, {0}, {0}, 0, 0, 1, {report("CI / a", SKIPPED)}, COMMIT_UNTESTED, 0},
    {"named: another workflow whose name starts alike", {"CI"}, {0}, {0}, 0, 0, 1,
     {report("CI2 / a", PASSED)}, COMMIT_UNTESTED, NO_CHECK},
    {"named: a job of another event is no run", {"CI"}, {0}, {0}, 0, 0, 1,
     {event_report("CI / a (workflow_dispatch)", PASSED)}, COMMIT_UNTESTED, NO_CHECK},
    {"named: a red schedule is not judged", {"CI"}, {0}, {0}, 0, 0, 1,
     {report("CI / a", PASSED), event_report("Nightly / a (schedule)", FAILED)}, COMMIT_PASSED, 0},
    {"named: a red reporter that names no event", {"CI"}, {0}, {0}, 0, 0, 1,
     {report("CI / a", PASSED), event_report("ci/woodpecker/push/test", FAILED)}, COMMIT_FAILED, 1},
    {"named: a red review is not judged", {"CI"}, {0}, {0}, 0, 0, 1,
     {report("CI / a", PASSED), event_report("Review / a (pull_request_review)", FAILED),
      event_report("Queue / a (merge_group)", FAILED), event_report("Review / a (pull_request_review_comment)", FAILED)},
     COMMIT_PASSED, 0},
    {"named: a scheduled job where no push starts anything", {0}, {0}, {"Nightly"}, 0, 0, 1,
     {event_report("Nightly / a (schedule)", PASSED)}, COMMIT_WITHOUT_CI, NO_CHECK},
    {"named: one that may start has a skipped job beside a green one", {"CI"}, {0}, {"Docs"}, 1, 0, 1,
     {report("CI / a", PASSED), report("Docs / a", SKIPPED), report("Docs / b", PASSED)}, COMMIT_PASSED, 0},
    {"named: one that may start was skipped whole", {"CI"}, {0}, {"Docs"}, 1, 0, 1,
     {report("CI / a", PASSED), report("Docs / a", SKIPPED)}, COMMIT_UNTESTED, 1},
    {"named: one that may start did not", {"CI"}, {0}, {"Docs"}, 1, 0, 1, {report("CI / a", PASSED)}, COMMIT_PASSED, 0},
    {"named: one that may start is red", {"CI"}, {0}, {"Docs"}, 1, 0, 1,
     {report("CI / a", PASSED), report("Docs / a", FAILED)}, COMMIT_FAILED, 1},
    {"named: a skipped job of no workflow known", {"CI"}, {0}, {0}, 0, 0, 1,
     {report("CI / a", PASSED), report("Else / a", SKIPPED)}, COMMIT_UNTESTED, 1},
    {"named: a neutral reporter that names no event", {"CI"}, {0}, {0}, 0, 0, 1,
     {report("CI / a", PASSED), event_report("ci/woodpecker", SKIPPED)}, COMMIT_PASSED, 0},
    {"a workflow whose checks cannot be told", {0}, {0}, {0}, 0, 1, 1,
     {report("CI / a", PASSED)}, COMMIT_UNTESTED, NO_CHECK},
};

static size_t texts_in(const char *const *texts, size_t limit) {
    size_t count = 0;
    while (count < limit && texts[count] != NULL) {
        count++;
    }
    return count;
}

static void judge_one(const judge_case *item) {
    commit_workflows workflows = {(char **)item->starting,
                                  texts_in(item->starting, 3),
                                  (char **)item->unreadable,
                                  texts_in(item->unreadable, 2),
                                  (char **)item->others,
                                  texts_in(item->others, 2),
                                  NULL,
                                  0,
                                  0,
                                  0,
                                  item->may_start,
                                  item->untold,
                                  item->are_named,
                                  0};
    size_t count = 0;
    while (count < CASE_CHECKS && item->checks[count].workflow != NULL) {
        count++;
    }
    const naula_check *decisive = item->checks;
    commit_verdict verdict = commit_judge(&workflows, item->checks, count, &decisive);
    int at = decisive == NULL ? NO_CHECK : (int)(decisive - item->checks);
    if (verdict != item->expected || at != item->decisive) {
        fprintf(stderr, "%s: expected %d by check %d, got %d by check %d\n", item->label, (int)item->expected,
                item->decisive, (int)verdict, at);
        check_failures++;
    }
}

static void expect_texts(char *const *texts, size_t count, const char *expected, const char *label) {
    char joined[1024] = "";
    for (size_t index = 0; index < count; index++) {
        size_t length = strlen(joined);
        snprintf(joined + length, sizeof joined - length, "%s%s", index == 0 ? "" : ";", texts[index]);
    }
    check_text(joined, expected, label);
}

static void expect_workflows(const char *folder, const char *provider, const char *starting, const char *unreadable,
                             const char *others, size_t may_start, size_t untold) {
    char repository[1024];
    char tip[65];
    path_in(repository, folder);
    revision(repository, "main", tip);
    commit_workflows workflows;
    memset(&workflows, 0x55, sizeof workflows);
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = commit_workflows_in(repository, provider, tip, BRANCH, &workflows, &refusal);
    CHECK(status == NAULA_OK);
    if (status != NAULA_OK) {
        fprintf(stderr, "%s: %s %s\n", folder, refusal.code, refusal.detail);
        return;
    }
    expect_texts(workflows.starting, workflows.starting_count, starting, folder);
    expect_texts(workflows.unreadable, workflows.unreadable_count, unreadable, folder);
    expect_texts(workflows.others, workflows.others_count, others, folder);
    if (workflows.may_start_count != may_start || workflows.untold_count != untold) {
        fprintf(stderr, "%s: expected %zu that may start and %zu untold, got %zu and %zu\n", folder, may_start, untold,
                workflows.may_start_count, workflows.untold_count);
        check_failures++;
    }
    commit_workflows_release(&workflows);
}

static void workflow_files_are_read_from_githubs_folder(void) {
    const char *const files[] = {TEST, ON_PUSH, ".github/workflows/nightly.yaml", "on: schedule\n",
                                 ".github/workflows/docs.yml", "on:\n  push:\n    paths: [docs/**]\n",
                                 ".github/workflows/odd.yml", "on: *events\n", ".github/workflows/main.yml",
                                 "on:\n  push:\n    branches: [main]\n", ".github/workflows/below/inner.yml", ON_PUSH,
                                 ".github/workflows/README.md", ON_PUSH, ".gitea/workflows/ours.yml", ON_PUSH, NULL};
    make_repo("github", files);
    expect_workflows("github", "github", TEST, ".github/workflows/odd.yml", "", 1, 0);
}

static void a_folder_that_is_not_there_holds_no_workflow(void) {
    const char *const files[] = {"a.txt", "a", ".github/dependabot.yml", "version: 2\n", NULL};
    make_repo("without", files);
    expect_workflows("without", "github", "", "", "", 0, 0);
    expect_workflows("without", "forgejo", "", "", "", 0, 0);
}

/** Gitea and Forgejo read the first folder that exists and no other, with every folder below it. */
static void gitea_and_forgejo_read_their_own_folder_first(void) {
    const char *const files[] = {".forgejo/workflows/a.yml", "name: Forgejo's\n" ON_PUSH, ".gitea/workflows/b.yml",
                                 "name: Gitea\n" ON_PUSH, ".gitea/workflows/deep/unnamed.yaml", ON_PUSH, TEST,
                                 "name: GitHub\n" ON_PUSH, NULL};
    make_repo("folders", files);
    expect_workflows("folders", "gitea", "Gitea;unnamed.yaml", "", "", 0, 0);
    expect_workflows("folders", "forgejo", "", "", "", 0, 1);
    expect_workflows("folders", "github", TEST, "", "", 0, 0);
    const char *const shared[] = {TEST, "name: GitHub\n" ON_PUSH, NULL};
    make_repo("shared", shared);
    expect_workflows("shared", "forgejo", "GitHub", "", "", 0, 0);
}

/** One context may then be either's, so a green one proves neither. */
static void workflows_one_context_may_belong_to_are_not_told_apart(void) {
    const char *const files[] = {".gitea/workflows/a.yml", "name: CI\n" ON_PUSH, ".gitea/workflows/b.yml",
                                 "name: CI\non: pull_request\n", ".gitea/workflows/c.yml", "name: Deploy\n" ON_PUSH,
                                 ".gitea/workflows/d.yml", "name: Deploy / web\n" ON_PUSH, ".gitea/workflows/e.yml",
                                 "name: Alone\non: *events\n", NULL};
    make_repo("alike", files);
    expect_workflows("alike", "gitea", "", "Alone", "", 0, 3);
}

/** Their jobs are judged together once a push ran them, which takes their name. */
static void workflows_a_push_need_not_start_are_named_too(void) {
    const char *const files[] = {".gitea/workflows/a.yml", "name: CI\n" ON_PUSH, ".gitea/workflows/b.yml",
                                 "name: Docs\non:\n  push:\n    paths: [docs/**]\n", ".gitea/workflows/c.yml",
                                 "name: Release\non:\n  push:\n    tags: [v1]\n", NULL};
    make_repo("optional", files);
    expect_workflows("optional", "gitea", "CI", "", "Docs;Release", 1, 0);
}

static void a_name_that_cannot_be_read_may_be_any_other(void) {
    const char *const folded[] = {".gitea/workflows/a.yml", "name: CI\n" ON_PUSH, ".gitea/workflows/b.yml",
                                  "name: >-\n  CI\non:\n  push:\n    paths: [docs/**]\n", NULL};
    const char *const escaped[] = {".gitea/workflows/a.yml", "name: CI\n" ON_PUSH, ".gitea/workflows/b.yml",
                                   "name: \"C\\u0049\"\non:\n  push:\n    branches: [main]\n", NULL};
    make_repo("folded", folded);
    expect_workflows("folded", "gitea", "", "", "", 1, 1);
    make_repo("escaped", escaped);
    expect_workflows("escaped", "gitea", "", "", "", 0, 1);
}

#define ON_DOCS "on:\n  push:\n    paths: [docs/**]\n"
#define ON_MAIN "on:\n  push:\n    branches: [main]\n"
#define FIRST_FILE ".gitea/workflows/a.yml"
#define SECOND_FILE ".gitea/workflows/b.yml"

typedef struct shared_case {
    const char *folder;
    const char *files[7];
    naula_check checks[CASE_CHECKS];
    commit_verdict expected;
} shared_case;

/**
 * The host answers the newest status of a context alone, so where two files may have posted it, a green one may have
 * replaced the other's red.
 */
static const shared_case shared_cases[] = {
    {"twins", {FIRST_FILE, "name: CI\n" ON_DOCS, SECOND_FILE, "name: CI\n" ON_DOCS, NULL}, {report("CI / a", PASSED)},
     COMMIT_UNTESTED},
    {"twins", {NULL}, {report("CI / a", FAILED)}, COMMIT_FAILED},
    {"twins", {NULL}, {report("CI / a", RUNNING)}, COMMIT_RUNNING},
    {"twins", {NULL}, {event_report("ci/woodpecker", PASSED)}, COMMIT_PASSED},
    {"half", {FIRST_FILE, "name: CI\n" ON_DOCS, SECOND_FILE, "name: CI\n" ON_MAIN, NULL}, {report("CI / a", PASSED)},
     COMMIT_UNTESTED},
    {"beside", {FIRST_FILE, "name: CI\n" ON_DOCS, SECOND_FILE, "name: CI\n" ON_DOCS, ".gitea/workflows/c.yml",
                "name: Test\n" ON_PUSH, NULL},
     {report("Test / a", PASSED), report("CI / a", PASSED)}, COMMIT_UNTESTED},
    {"beside", {NULL}, {report("Test / a", PASSED)}, COMMIT_PASSED},
    {"longer", {FIRST_FILE, "name: CI\n" ON_DOCS, SECOND_FILE, "name: CI / web\n" ON_DOCS, NULL},
     {report("CI / web / a", PASSED)}, COMMIT_UNTESTED},
    {"unread", {FIRST_FILE, "name: CI\n" ON_DOCS, SECOND_FILE, "name: >-\n  CI\n" ON_DOCS, NULL},
     {report("CI / a", PASSED)}, COMMIT_UNTESTED},
    {"both", {FIRST_FILE, "name: >-\n  CI\n" ON_DOCS, SECOND_FILE, "name: >-\n  CI\n" ON_DOCS, NULL},
     {report("CI / a", PASSED)}, COMMIT_UNTESTED},
    {"nameless", {FIRST_FILE, ON_DOCS, SECOND_FILE, ON_DOCS, NULL}, {report("/ a", PASSED)}, COMMIT_UNTESTED},
    {"nameless", {NULL}, {report("a.yml / a", PASSED)}, COMMIT_PASSED},
    {"single", {FIRST_FILE, ON_DOCS, SECOND_FILE, "name: CI\n" ON_DOCS, NULL}, {report("/ a", PASSED)}, COMMIT_PASSED},
};

static void a_job_two_files_may_have_posted_is_no_pass(void) {
    for (size_t at = 0; at < sizeof shared_cases / sizeof shared_cases[0]; at++) {
        const shared_case *item = &shared_cases[at];
        char repository[1024];
        char tip[65];
        commit_workflows workflows;
        naula_refusal refusal = cli_fresh_refusal();
        if (item->files[0] != NULL) {
            make_repo(item->folder, item->files);
        }
        path_in(repository, item->folder);
        revision(repository, "main", tip);
        CHECK(commit_workflows_in(repository, "gitea", tip, BRANCH, &workflows, &refusal) == NAULA_OK);
        size_t count = 0;
        while (count < CASE_CHECKS && item->checks[count].workflow != NULL) {
            count++;
        }
        const naula_check *decisive = NULL;
        commit_verdict verdict = commit_judge(&workflows, item->checks, count, &decisive);
        if (verdict != item->expected) {
            fprintf(stderr, "%s, case %zu: expected %d, got %d\n", item->folder, at, (int)item->expected, (int)verdict);
            check_failures++;
        }
        commit_workflows_release(&workflows);
    }
}

static void a_folder_that_is_a_link_is_never_taken_for_none(void) {
    const char *const files[] = {"a.txt", "elsewhere", NULL};
    make_repo("linked", files);
    char repository[1024];
    char blob[65];
    char entry[128];
    path_in(repository, "linked");
    revision(repository, "main:a.txt", blob);
    snprintf(entry, sizeof entry, "120000,%s,.github/workflows", blob);
    git(repository, "update-index", "--add", "--cacheinfo", entry, NULL);
    git(repository, "commit", "--quiet", "-m", "a link", NULL);
    expect_workflows("linked", "github", "", "", "", 0, 1);
}

/** Takes the object out of the repository, as a host that handed over a partial history leaves it. */
static void lose_object(const char *repository, const char *name) {
    char id[65];
    char path[1200];
    revision(repository, name, id);
    snprintf(path, sizeof path, "%s/.git/objects/%.2s/%s", repository, id, id + 2);
    const char *arguments[] = {NAULA_CMAKE, "-E", "rm", "-f", path, NULL};
    naula_run_result result;
    CHECK(exists(path));
    if (run_in(NULL, arguments, NULL, &result)) {
        naula_run_result_release(&result);
    }
    CHECK(!exists(path));
}

static void what_cannot_be_read_is_an_error(void) {
    static const char *const lost[] = {"main:.github/workflows/test.yml", "main:.github/workflows", "main:.github",
                                       "main^{tree}"};
    const char *const files[] = {TEST, ON_PUSH, NULL};
    for (size_t at = 0; at < sizeof lost / sizeof lost[0]; at++) {
        char folder[32];
        char repository[1024];
        char tip[65];
        snprintf(folder, sizeof folder, "lost%zu", at);
        make_repo(folder, files);
        path_in(repository, folder);
        revision(repository, "main", tip);
        lose_object(repository, lost[at]);
        commit_workflows workflows;
        naula_refusal refusal = cli_fresh_refusal();
        naula_status status = commit_workflows_in(repository, "github", tip, BRANCH, &workflows, &refusal);
        if (status != NAULA_REFUSED || refusal.code[0] == '\0' || workflows.starting_count != 0) {
            fprintf(stderr, "without %s: status %d, code \"%s\"\n", lost[at], (int)status, refusal.code);
            check_failures++;
        }
    }
}

/** @implNote On Windows a run that cannot allocate its handle list says it could not start, so any error will do here. */
static void out_of_memory_at_any_allocation_is_an_error_and_leaves_nothing(void) {
    const char *const files[] = {".gitea/workflows/a.yml", "name: A\n" ON_PUSH, NULL};
    make_repo("memory", files);
    char repository[1024];
    char tip[65];
    path_in(repository, "memory");
    revision(repository, "main", tip);
    commit_workflows workflows;
    naula_refusal refusal = cli_fresh_refusal();
    naula_memory_fail_at(0);
    CHECK(commit_workflows_in(repository, "gitea", tip, BRANCH, &workflows, &refusal) == NAULA_OK);
    commit_workflows_release(&workflows);
    uint64_t attempts = naula_memory_attempts();
    CHECK(attempts > 0);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        uint64_t live = naula_memory_live_blocks();
        naula_memory_fail_at(attempt);
        naula_status status = commit_workflows_in(repository, "gitea", tip, BRANCH, &workflows, &refusal);
        naula_memory_fail_at(0);
        if (status == NAULA_OK || naula_memory_live_blocks() != live) {
            fprintf(stderr, "failing allocation %llu answered %d and left %lld blocks\n", (unsigned long long)attempt,
                    (int)status, (long long)naula_memory_live_blocks() - (long long)live);
            check_failures++;
        }
    }
}

#define FORGE_RUN(path, event, state) "{\"workflow\":\"" path "\",\"event\":\"" event "\",\"state\":\"" state "\"}"

static void serve_with(unsigned number, const char *folder, const char *const *files, const char *checks) {
    make_repo(folder, files);
    serve(number, "octo", folder, folder, NULL);
    snprintf(served(number)->checks, CHECKS_SIZE, "%s", checks);
}

static naula_status read_verdict(cli_context *context, unsigned number, const char *commit, commit_verdict *verdict,
                                 char **url, naula_refusal *refusal) {
    char text[32];
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    snprintf(text, sizeof text, "forge:%u", number);
    *refusal = cli_fresh_refusal();
    CHECK(naula_place_parse(text, &place, refusal) == NAULA_OK);
    naula_status status = commit_verdict_read(context, &place, commit, BRANCH, verdict, url, refusal);
    naula_place_release(&place);
    return status;
}

static void expect_verdict(cli_context *context, unsigned number, const char *revision_name, commit_verdict expected,
                           int has_url) {
    char tip[65];
    commit_verdict verdict = COMMIT_WITHOUT_CI;
    char *url = NULL;
    naula_refusal refusal;
    revision(served(number)->path, revision_name, tip);
    naula_status status = read_verdict(context, number, tip, &verdict, &url, &refusal);
    if (status != NAULA_OK || verdict != expected || (url != NULL) != has_url) {
        fprintf(stderr, "repo %u at %s: expected verdict %d, got %d (status %d %s) at %s\n", number, revision_name,
                (int)expected, (int)verdict, (int)status, refusal.code, url == NULL ? "no address" : url);
        check_failures++;
    }
    naula_memory_release(url);
}

static void expect_unread(cli_context *context, unsigned number, const char *commit, naula_status expected,
                          const char *code) {
    commit_verdict verdict = COMMIT_PASSED;
    char *url = NULL;
    naula_refusal refusal;
    naula_status status = read_verdict(context, number, commit, &verdict, &url, &refusal);
    CHECK(status == expected && verdict == COMMIT_UNREAD && url == NULL);
    check_text(refusal.code, code, "why it cannot be read");
}

/** From the lightest to the gravest, and a pass over them all. */
static void an_unread_answer_is_the_gravest(void) {
    static const commit_verdict order[] = {COMMIT_WITHOUT_CI, COMMIT_UNTESTED, COMMIT_RUNNING, COMMIT_UNCLAIMED,
                                           COMMIT_FAILED,     COMMIT_UNREAD,   COMMIT_PASSED};
    size_t count = sizeof order / sizeof order[0];
    for (size_t said = 0; said < count; said++) {
        for (size_t standing = 0; standing < count; standing++) {
            if (commit_verdict_outweighs(order[said], order[standing]) != (said > standing)) {
                fprintf(stderr, "verdict %d against %d\n", (int)order[said], (int)order[standing]);
                check_failures++;
            }
        }
    }
}

/** An answer nobody gave, as one left cleared, is told apart from every verdict. */
static void an_unread_workflow_has_no_verdict(cli_context *context) {
    char *names[] = {TEST, LINT};
    char tip[65];
    workflow_answer answers[2];
    naula_place place;
    naula_refusal refusal = cli_fresh_refusal();
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    memset(answers, 0xFF, sizeof answers);
    revision(served(5)->path, "main", tip);
    CHECK(naula_place_parse("forge:5", &place, &refusal) == NAULA_OK);
    CHECK(workflow_answers_read(context, &place, tip, BRANCH, names, 2, answers, &refusal) == NAULA_REFUSED);
    for (size_t index = 0; index < 2; index++) {
        CHECK(answers[index].verdict == COMMIT_UNREAD && answers[index].url == NULL);
    }
    naula_place_release(&place);
}

static void serve_every_repo(void) {
    const char *const two[] = {TEST, ON_PUSH, LINT, ON_PUSH, NULL};
    const char *const none[] = {"a.txt", "a", NULL};
    serve_with(1, "green", two,
               "{\"*\":[[" FORGE_RUN(TEST, "push", "passed") "," FORGE_RUN(LINT, "push", "failed") ","
               FORGE_RUN(LINT, "push", "passed") "]]}");
    serve_with(2, "waiting", two, "{\"*\":[[" FORGE_RUN(LINT, "push", "passed") "]]}");
    serve_with(3, "red", two, "{\"*\":[[" FORGE_RUN(TEST, "push", "passed") "," FORGE_RUN(LINT, "push", "failed") "]]}");
    serve_with(4, "bare", none, "");
    serve_with(5, "closed", two, "");
    served(5)->checks_forbidden = 1;
    serve_with(6, "late", none, "");
    commit_file("late", TEST, ON_PUSH);
    serve_with(7, "gone", none, "");
    served(7)->gone = 1;
    write_forge();
}

/** The red commit's verdict with each allocation failed in turn: the right one or an error, never another verdict. */
static void no_failed_allocation_changes_a_verdict(cli_context *context) {
    char tip[65];
    commit_verdict verdict = COMMIT_PASSED;
    char *url = NULL;
    naula_refusal refusal;
    revision(served(3)->path, "main", tip);
    naula_memory_fail_at(0);
    CHECK(read_verdict(context, 3, tip, &verdict, &url, &refusal) == NAULA_OK && verdict == COMMIT_FAILED);
    naula_memory_release(url);
    uint64_t attempts = naula_memory_attempts();
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    CHECK(attempts > 0 && naula_place_parse("forge:3", &place, &refusal) == NAULA_OK);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        uint64_t live = naula_memory_live_blocks();
        verdict = COMMIT_PASSED;
        naula_memory_fail_at(attempt);
        naula_status status = commit_verdict_read(context, &place, tip, BRANCH, &verdict, &url, &refusal);
        naula_memory_fail_at(0);
        int is_right = status == NAULA_OK ? verdict == COMMIT_FAILED && url != NULL
                                          : verdict == COMMIT_UNREAD && url == NULL;
        naula_memory_release(url);
        if (!is_right || naula_memory_live_blocks() != live) {
            fprintf(stderr, "failing allocation %llu answered status %d, verdict %d and left %lld blocks\n",
                    (unsigned long long)attempt, (int)status, (int)verdict,
                    (long long)naula_memory_live_blocks() - (long long)live);
            check_failures++;
        }
    }
    naula_place_release(&place);
}

static void a_verdict_is_read_from_a_home(void) {
    static cli_arguments arguments;
    static cli_context context;
    naula_refusal refusal = cli_fresh_refusal();
    serve_every_repo();
    CHECK(cli_context_open(&arguments, &context, &refusal) == NAULA_OK);
    expect_verdict(&context, 1, "main", COMMIT_PASSED, 1);
    expect_verdict(&context, 2, "main", COMMIT_UNTESTED, 0);
    expect_verdict(&context, 3, "main", COMMIT_FAILED, 1);
    expect_verdict(&context, 4, "main", COMMIT_WITHOUT_CI, 0);
    expect_verdict(&context, 6, "main~1", COMMIT_WITHOUT_CI, 0);
    expect_verdict(&context, 6, "main", COMMIT_UNTESTED, 0);
    char tip[65];
    revision(served(5)->path, "main", tip);
    expect_unread(&context, 5, tip, NAULA_REFUSED, "forbidden");
    expect_unread(&context, 1, "1111111111111111111111111111111111111111", NAULA_REFUSED, "missing_commit_or_ref");
    expect_unread(&context, 1, "main", NAULA_REFUSED, "missing_commit_or_ref");
    expect_unread(&context, 7, tip, NAULA_NOT_FOUND, "not_found");
    an_unread_answer_is_the_gravest();
    an_unread_workflow_has_no_verdict(&context);
    no_failed_allocation_changes_a_verdict(&context);
    cli_context_close(&context);
}

int main(void) {
    naula_json_use_allocator();
    for (size_t index = 0; index < sizeof judge_cases / sizeof judge_cases[0]; index++) {
        judge_one(&judge_cases[index]);
    }
    start_case();
    workflow_files_are_read_from_githubs_folder();
    a_folder_that_is_not_there_holds_no_workflow();
    gitea_and_forgejo_read_their_own_folder_first();
    workflows_one_context_may_belong_to_are_not_told_apart();
    workflows_a_push_need_not_start_are_named_too();
    a_name_that_cannot_be_read_may_be_any_other();
    a_job_two_files_may_have_posted_is_no_pass();
    a_folder_that_is_a_link_is_never_taken_for_none();
    what_cannot_be_read_is_an_error();
    out_of_memory_at_any_allocation_is_an_error_and_leaves_nothing();
    a_verdict_is_read_from_a_home();
    check_failures += fixture_check_failures();
    return check_summary("commit_checks_test");
}
