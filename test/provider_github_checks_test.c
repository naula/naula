#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "hooks.h"
#include "http_fixture.h"
#include "forge_common.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "provider_github_hooks.h"

#define NUMBER 1296269u
#define TOKEN_TEXT "not-a-real-token"
#define COMMIT "f21c2f2fbfa652e708fdca389a953c091f42e8b4"
#define OTHER_COMMIT "62e66eaf2fbfa652e708fdca389a953c091f42e8"
#define REPOSITORY_ROUTE "/repositories/1296269"
#define RUNS_PAGE(page) REPOSITORY_ROUTE "/actions/runs?head_sha=" COMMIT "&per_page=100&page=" page
#define PUSH_RUNS_PAGE(page) REPOSITORY_ROUTE "/actions/runs?head_sha=" COMMIT "&event=push&per_page=100&page=" page
#define JOBS_PAGE(run, page) REPOSITORY_ROUTE "/actions/runs/" run "/jobs?filter=latest&per_page=100&page=" page
#define SUITES_PAGE(page) REPOSITORY_ROUTE "/commits/" COMMIT "/check-suites?per_page=100&page=" page
#define SUITE_RUNS_PAGE(suite, page) \
    REPOSITORY_ROUTE "/check-suites/" suite "/check-runs?filter=latest&per_page=100&page=" page
#define SMALL_SUITE_RUNS_PAGE(suite, page) \
    REPOSITORY_ROUTE "/check-suites/" suite "/check-runs?filter=latest&per_page=10&page=" page
#define STATUSES_PAGE(page) REPOSITORY_ROUTE "/commits/" COMMIT "/status?per_page=100&page=" page
#define RERUN_ROUTE REPOSITORY_ROUTE "/actions/runs/7/rerun-failed-jobs"
#define LIVE "{\"id\":1296269,\"name\":\"Hello-World\",\"owner\":{\"login\":\"octocat\"},\"archived\":false}"
#define RUN_OF(commit, id, path, event, status, conclusion)                                                        \
    "{\"id\":" id ",\"path\":\"" path "\",\"event\":\"" event "\",\"head_branch\":\"development\",\"head_sha\":\"" \
    commit "\",\"status\":\"" status "\",\"conclusion\":" conclusion ",\"run_attempt\":2,"                         \
    "\"html_url\":\"https://github.com/octocat/Hello-World/actions/runs/" id "\"}"
#define RUN(id, event, status, conclusion) \
    RUN_OF(COMMIT, id, ".github/workflows/w" id ".yml", event, status, conclusion)
#define RUNS_OF(total, list) "{\"total_count\":" total ",\"workflow_runs\":[" list "]}"
#define RUNS(list) RUNS_OF("1", list)
#define NO_RUNS RUNS_OF("0", "")
#define JOBS_OF(total, list) "{\"total_count\":" total ",\"jobs\":[" list "]}"
#define JOBS(list) JOBS_OF("1", list)
#define SUITES_OF(total, list) "{\"total_count\":" total ",\"check_suites\":[" list "]}"
#define SUITE(id, slug, runs) \
    "{\"id\":" id ",\"app\":{\"slug\":\"" slug "\"},\"latest_check_runs_count\":" runs "}"
#define CHECK_RUNS_OF(total, list) "{\"total_count\":" total ",\"check_runs\":[" list "]}"
#define STATUSES_OF(total, list) "{\"total_count\":" total ",\"statuses\":[" list "]}"
#define JOB_OF(id, conclusion, runner) \
    "{\"id\":" id ",\"status\":\"completed\",\"conclusion\":" conclusion ",\"runner_id\":" runner "}"
#define JOB(conclusion, runner) JOB_OF("1", conclusion, runner)
#define UNCLAIMED_JOB JOB("\"cancelled\"", "0")
#define NO_SUITES "{\"total_count\":0,\"check_suites\":[]}"
#define NO_CHECK_RUNS "{\"total_count\":0,\"check_runs\":[]}"
#define NO_STATUSES "{\"state\":\"pending\",\"statuses\":[],\"total_count\":0}"
#define CHECK_RUN(name, slug, status, conclusion)                                          \
    "{\"id\":5,\"name\":\"" name "\",\"status\":\"" status "\",\"conclusion\":" conclusion \
    ",\"html_url\":\"https://github.com/runs/5\",\"app\":{\"slug\":\"" slug "\"}}"
#define STATUS(context, state) \
    "{\"context\":\"" context "\",\"state\":\"" state "\",\"target_url\":\"https://ci.example.com/1\"}"
#define BUDGET_LEFT "X-RateLimit-Limit: 5000\r\nX-RateLimit-Remaining: 4999\r\nX-RateLimit-Reset: 1796774400\r\n"
#define BUDGET_SPENT "X-RateLimit-Limit: 5000\r\nX-RateLimit-Remaining: 0\r\nX-RateLimit-Reset: 1796774400\r\n"
#define NOT_ACCESSIBLE "{\"message\":\"Resource not accessible by personal access token\"}"
#define PAGE_TEXT_SIZE 65536

typedef struct checks_answer {
    naula_status status;
    naula_check *checks;
    size_t count;
    naula_refusal refusal;
} checks_answer;

static http_route route(const char *path, int status, const char *body) {
    http_route made;
    memset(&made, 0, sizeof made);
    made.path = path;
    made.status = status;
    made.body = body;
    made.body_length = strlen(body);
    made.declared_length = HTTP_ROUTE_BODY_LENGTH;
    return made;
}

static http_route refused(const char *path, const char *headers) {
    http_route made = route(path, 403, NOT_ACCESSIBLE);
    made.extra_headers = headers;
    return made;
}

static http_fixture *serve(const http_route *routes, size_t count) {
    http_fixture *server = http_fixture_start(routes, count);
    CHECK(server != NULL);
    if (server != NULL) {
        char root[64];
        snprintf(root, sizeof root, "http://127.0.0.1:%u", (unsigned)http_fixture_port(server));
        naula_github_use_api_root(root);
    }
    return server;
}

static char *finish(http_fixture *server) {
    naula_github_use_api_root(NULL);
    return http_fixture_stop(server);
}

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static const naula_provider *github(void) {
    return naula_provider_github();
}

/** Every answer but NAULA_OK must hand back nothing, whatever the caller's variables held before. */
static checks_answer ask(const naula_provider *provider, const char *commit) {
    checks_answer answer;
    naula_check stale;
    memset(&answer, 0, sizeof answer);
    answer.refusal = fresh_refusal();
    answer.checks = &stale;
    answer.count = 99;
    answer.status = provider->read_checks(provider->context, NULL, NUMBER, commit, TOKEN_TEXT, &answer.checks,
                                          &answer.count, &answer.refusal);
    CHECK(answer.status == NAULA_OK || (answer.checks == NULL && answer.count == 0));
    return answer;
}

static void release(checks_answer *answer) {
    naula_check_list_release(answer->checks, answer->count);
    memset(answer, 0, sizeof *answer);
}

/** What one read answers from these routes; `log` takes the requests, NULL drops them. */
static checks_answer answered(const http_route *routes, size_t count, char **log) {
    http_fixture *server = serve(routes, count);
    checks_answer answer = ask(github(), COMMIT);
    char *requests = finish(server);
    if (log != NULL) {
        *log = requests;
    } else {
        naula_memory_release(requests);
    }
    return answer;
}

static size_t times_asked(const char *log, const char *text) {
    size_t times = 0;
    for (const char *at = log == NULL ? NULL : strstr(log, text); at != NULL; at = strstr(at + 1, text)) {
        times++;
    }
    return times;
}

static const naula_check *check_of(const checks_answer *answer, const char *workflow) {
    for (size_t index = 0; index < answer->count; index++) {
        if (strcmp(answer->checks[index].workflow, workflow) == 0) {
            return &answer->checks[index];
        }
    }
    return NULL;
}

static void expect_state(const checks_answer *answer, const char *workflow, naula_check_state state) {
    const naula_check *check = check_of(answer, workflow);
    if (check == NULL || check->state != state) {
        fprintf(stderr, "%s: expected state %d, got %d\n", workflow, (int)state,
                check == NULL ? -1 : (int)check->state);
        check_failures++;
    }
}

static void a_run_is_read_with_everything_a_verdict_needs(void) {
    http_route routes[3] = {
        route(RUNS_PAGE("1"), 200,
              RUNS(RUN_OF(COMMIT, "49881826728", ".github/workflows/test.yml@refs/heads/a@b", "push", "completed",
                          "\"success\"") ","
                   RUN_OF(COMMIT, "9", ".github/workflows/nightly.yaml@main", "schedule", "completed", "\"success\"") ","
                   RUN_OF(COMMIT, "10", "dynamic/pages/pages-build-deployment", "dynamic", "completed",
                          "\"success\""))),
        route(SUITES_PAGE("1"), 200, NO_SUITES), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    checks_answer answer = answered(routes, 3, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 3);
    if (answer.count == 3) {
        const naula_check *check = &answer.checks[0];
        CHECK(check->size == sizeof *check && check->number == 49881826728u && check->attempt == 2 && check->is_push);
        check_text(check->workflow, ".github/workflows/test.yml", "the file without the ref it was read at");
        check_text(check->branch, "development", "the branch");
        check_text(check->url, "https://github.com/octocat/Hello-World/actions/runs/49881826728", "the address");
        CHECK(!answer.checks[1].is_push);
        check_text(answer.checks[1].workflow, ".github/workflows/nightly.yaml", "a yaml file");
        check_text(answer.checks[2].workflow, "dynamic/pages/pages-build-deployment", "a run with no file");
    }
    release(&answer);
}

static void each_state_of_a_run_is_told_apart(void) {
    http_route routes[6] = {
        route(RUNS_PAGE("1"), 200,
              RUNS(RUN("1", "push", "queued", "null") "," RUN("2", "push", "completed", "\"success\"") ","
                   RUN("3", "push", "completed", "\"failure\"") "," RUN("4", "push", "completed", "\"skipped\"") ","
                   RUN("5", "push", "completed", "\"neutral\"") "," RUN("6", "push", "completed", "\"failure\"") ","
                   RUN("7", "push", "completed", "\"failure\"") "," RUN("8", "push", "completed", "\"startup_failure\"")
                   "," RUN("9", "push", "completed", "\"timed_out\"") "," RUN("10", "push", "in_progress", "null") ","
                   RUN("11", "push", "completed", "\"cancelled\"") ","
                   RUN("12", "push", "completed", "\"action_required\"") ","
                   RUN("13", "push", "completed", "\"invented\""))),
        route(JOBS_PAGE("3", "1"), 200, JOBS(JOB("\"failure\"", "1000001321") "," JOB("\"success\"", "1000001308"))),
        route(JOBS_PAGE("6", "1"), 200,
              JOBS(UNCLAIMED_JOB "," JOB("\"success\"", "1000001308") "," JOB("\"skipped\"", "null") ","
                   JOB("\"neutral\"", "3"))),
        route(JOBS_PAGE("7", "1"), 200, JOBS(UNCLAIMED_JOB "," JOB("\"cancelled\"", "1000001308"))),
        route(SUITES_PAGE("1"), 200, NO_SUITES), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    char *log = NULL;
    checks_answer answer = answered(routes, 6, &log);
    CHECK(answer.status == NAULA_OK && answer.count == 13);
    expect_state(&answer, ".github/workflows/w1.yml", NAULA_CHECK_RUNNING);
    expect_state(&answer, ".github/workflows/w2.yml", NAULA_CHECK_PASSED);
    expect_state(&answer, ".github/workflows/w3.yml", NAULA_CHECK_FAILED);
    expect_state(&answer, ".github/workflows/w4.yml", NAULA_CHECK_SKIPPED);
    expect_state(&answer, ".github/workflows/w5.yml", NAULA_CHECK_SKIPPED);
    expect_state(&answer, ".github/workflows/w6.yml", NAULA_CHECK_UNCLAIMED);
    expect_state(&answer, ".github/workflows/w7.yml", NAULA_CHECK_FAILED);
    expect_state(&answer, ".github/workflows/w8.yml", NAULA_CHECK_FAILED);
    expect_state(&answer, ".github/workflows/w9.yml", NAULA_CHECK_FAILED);
    expect_state(&answer, ".github/workflows/w10.yml", NAULA_CHECK_RUNNING);
    expect_state(&answer, ".github/workflows/w11.yml", NAULA_CHECK_FAILED);
    expect_state(&answer, ".github/workflows/w12.yml", NAULA_CHECK_FAILED);
    expect_state(&answer, ".github/workflows/w13.yml", NAULA_CHECK_FAILED);
    CHECK(times_asked(log, "/jobs?") == 3);
    naula_memory_release(log);
    release(&answer);
}

/** A run somebody cancelled, or one that ran out of time, failed, though no machine had taken its one job yet. */
static void only_a_run_that_ended_failure_can_be_unclaimed(void) {
    static const char *const runs[] = {RUNS(RUN("1", "push", "completed", "\"cancelled\"")),
                                       RUNS(RUN("1", "push", "completed", "\"timed_out\"")),
                                       RUNS(RUN("1", "push", "completed", "\"action_required\"")),
                                       RUNS(RUN("1", "push", "completed", "\"invented\""))};
    for (size_t at = 0; at < sizeof runs / sizeof runs[0]; at++) {
        http_route routes[4] = {
            route(RUNS_PAGE("1"), 200, runs[at]), route(JOBS_PAGE("1", "1"), 200, JOBS(UNCLAIMED_JOB)),
            route(SUITES_PAGE("1"), 200, NO_SUITES), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
        checks_answer answer = answered(routes, 4, NULL);
        expect_state(&answer, ".github/workflows/w1.yml", NAULA_CHECK_FAILED);
        release(&answer);
    }
}

/** A run with no job at all failed before it could start one, so no machine is to blame. */
static void a_failed_run_without_jobs_is_failed(void) {
    http_route routes[4] = {route(RUNS_PAGE("1"), 200, RUNS(RUN("1", "push", "completed", "\"failure\""))),
                            route(JOBS_PAGE("1", "1"), 200, JOBS_OF("0", "")),
                            route(SUITES_PAGE("1"), 200, NO_SUITES),
                            route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    checks_answer answer = answered(routes, 4, NULL);
    expect_state(&answer, ".github/workflows/w1.yml", NAULA_CHECK_FAILED);
    release(&answer);
}

static void runs_that_test_a_merge_are_left_out(void) {
    http_route routes[3] = {
        route(RUNS_PAGE("1"), 200,
              RUNS(RUN("1", "pull_request", "completed", "\"failure\"") ","
                   RUN("2", "pull_request_target", "completed", "\"failure\"") ","
                   RUN("3", "workflow_dispatch", "completed", "\"success\""))),
        route(SUITES_PAGE("1"), 200, NO_SUITES), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    checks_answer answer = answered(routes, 3, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 1);
    expect_state(&answer, ".github/workflows/w3.yml", NAULA_CHECK_PASSED);
    CHECK(answer.count == 1 && !answer.checks[0].is_push);
    release(&answer);
}

#define NUMBERED_RUN(conclusion) \
    RUN_OF(COMMIT, "%u", ".github/workflows/first.yml", "push", "completed", conclusion)

/** A page of a hundred items, `item` a format that takes the number of each, from 1000 on. */
static const char *full_page(const char *opening, const char *item) {
    static char text[PAGE_TEXT_SIZE];
    size_t length = (size_t)snprintf(text, sizeof text, "%s", opening);
    for (unsigned index = 0; index < 100; index++) {
        length += (size_t)snprintf(text + length, sizeof text - length, "%s", index == 0 ? "" : ",");
        length += (size_t)snprintf(text + length, sizeof text - length, item, 1000 + index, 1000 + index);
    }
    snprintf(text + length, sizeof text - length, "]}");
    return text;
}

static void every_page_of_runs_is_read(void) {
    const char *first = full_page("{\"total_count\":101,\"workflow_runs\":[", NUMBERED_RUN("\"success\""));
    http_route routes[5] = {
        route(RUNS_PAGE("1"), 200, first),
        route(RUNS_PAGE("2"), 200, RUNS(RUN("2", "push", "completed", "\"failure\""))),
        route(JOBS_PAGE("2", "1"), 200, JOBS(JOB("\"failure\"", "4"))),
        route(SUITES_PAGE("1"), 200, NO_SUITES), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    checks_answer answer = answered(routes, 5, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 101);
    expect_state(&answer, ".github/workflows/w2.yml", NAULA_CHECK_FAILED);
    release(&answer);
}

/** A hundred jobs no machine took hide one that failed for real, which only the second page shows. */
static void every_page_of_jobs_is_read(void) {
    const char *first = full_page("{\"total_count\":101,\"jobs\":[", JOB_OF("%u", "\"cancelled\"", "0"));
    http_route routes[5] = {
        route(RUNS_PAGE("1"), 200, RUNS(RUN("1", "push", "completed", "\"failure\""))),
        route(JOBS_PAGE("1", "1"), 200, first), route(JOBS_PAGE("1", "2"), 200, JOBS(JOB_OF("2", "\"failure\"", "4"))),
        route(SUITES_PAGE("1"), 200, NO_SUITES), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    checks_answer answer = answered(routes, 5, NULL);
    CHECK(answer.status == NAULA_OK);
    expect_state(&answer, ".github/workflows/w1.yml", NAULA_CHECK_FAILED);
    release(&answer);
}

static void what_other_reporters_say_is_read_by_name(void) {
    http_route routes[6] = {
        route(RUNS_PAGE("1"), 200, NO_RUNS),
        route(SUITES_PAGE("1"), 200,
              SUITES_OF("4", SUITE("1", "github-actions", "1") "," SUITE("2", "vercel", "1") ","
                        SUITE("3", "scanner", "3") ",{\"id\":4,\"app\":null,\"latest_check_runs_count\":1}")),
        route(SUITE_RUNS_PAGE("2", "1"), 200,
              CHECK_RUNS_OF("1", CHECK_RUN("Vercel", "vercel", "completed", "\"success\""))),
        route(SUITE_RUNS_PAGE("3", "1"), 200,
              "{\"total_count\":3,\"check_runs\":[" CHECK_RUN("Scan", "scanner", "completed", "\"action_required\"") ","
              CHECK_RUN("Notes", "scanner", "completed", "\"neutral\"") ","
              CHECK_RUN("Slow", "scanner", "in_progress", "null") "]}"),
        route(SUITE_RUNS_PAGE("4", "1"), 200,
              CHECK_RUNS_OF("1", "{\"id\":6,\"name\":\"Nameless app\",\"status\":\"completed\","
                                 "\"conclusion\":\"cancelled\",\"app\":null}")),
        route(STATUSES_PAGE("1"), 200,
              "{\"total_count\":4,\"statuses\":[" STATUS("ci/green", "success") "," STATUS("ci/red", "failure") ","
              STATUS("ci/broken", "error") "," STATUS("ci/waiting", "pending") "]}")};
    checks_answer answer = answered(routes, 6, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 9);
    expect_state(&answer, "app/vercel/Vercel", NAULA_CHECK_PASSED);
    expect_state(&answer, "app/scanner/Scan", NAULA_CHECK_FAILED);
    expect_state(&answer, "app/scanner/Notes", NAULA_CHECK_SKIPPED);
    expect_state(&answer, "app/scanner/Slow", NAULA_CHECK_RUNNING);
    expect_state(&answer, "app//Nameless app", NAULA_CHECK_FAILED);
    expect_state(&answer, "status/ci/green", NAULA_CHECK_PASSED);
    expect_state(&answer, "status/ci/red", NAULA_CHECK_FAILED);
    expect_state(&answer, "status/ci/broken", NAULA_CHECK_FAILED);
    expect_state(&answer, "status/ci/waiting", NAULA_CHECK_RUNNING);
    for (size_t index = 0; index < answer.count; index++) {
        CHECK(answer.checks[index].number == 0 && answer.checks[index].is_push && answer.checks[index].attempt == 1 &&
              answer.checks[index].branch == NULL);
    }
    const naula_check *red = check_of(&answer, "status/ci/red");
    check_text(red == NULL ? NULL : red->url, "https://ci.example.com/1", "the address of a status");
    release(&answer);
}

static void two_reporters_of_one_name_are_told_apart(void) {
    http_route routes[5] = {
        route(RUNS_PAGE("1"), 200, NO_RUNS),
        route(SUITES_PAGE("1"), 200, SUITES_OF("2", SUITE("1", "scanner", "1") "," SUITE("2", "vercel", "1"))),
        route(SUITE_RUNS_PAGE("1", "1"), 200,
              CHECK_RUNS_OF("1", CHECK_RUN("build", "scanner", "completed", "\"failure\""))),
        route(SUITE_RUNS_PAGE("2", "1"), 200,
              CHECK_RUNS_OF("1", CHECK_RUN("build", "vercel", "completed", "\"neutral\""))),
        route(STATUSES_PAGE("1"), 200, STATUSES_OF("1", STATUS("build", "success")))};
    checks_answer answer = answered(routes, 5, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 3);
    expect_state(&answer, "app/scanner/build", NAULA_CHECK_FAILED);
    expect_state(&answer, "app/vercel/build", NAULA_CHECK_SKIPPED);
    expect_state(&answer, "status/build", NAULA_CHECK_PASSED);
    release(&answer);
}

/**
 * GitHub lists the check runs of a commit's newest 1000 suites alone and says no word of the rest, and every workflow run
 * is a suite: the red report here is in the oldest, where only the list of suites shows it.
 */
static void a_report_older_than_a_thousand_suites_is_read(void) {
    http_route routes[6] = {
        route(RUNS_PAGE("1"), 200, NO_RUNS),
        route(SUITES_PAGE("1"), 200, full_page("{\"total_count\":103,\"check_suites\":[",
                                               SUITE("%u", "github-actions", "4"))),
        route(SUITES_PAGE("2"), 200,
              SUITES_OF("103", SUITE("2", "quiet", "0") "," SUITE("3", "scanner", "1") ","
                        "{\"id\":4,\"app\":null}")),
        route(SUITE_RUNS_PAGE("3", "1"), 200,
              CHECK_RUNS_OF("1", CHECK_RUN("Scan", "scanner", "completed", "\"failure\""))),
        route(SUITE_RUNS_PAGE("4", "1"), 200, NO_CHECK_RUNS), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    char *log = NULL;
    checks_answer answer = answered(routes, 6, &log);
    CHECK(answer.status == NAULA_OK && answer.count == 1);
    expect_state(&answer, "app/scanner/Scan", NAULA_CHECK_FAILED);
    CHECK(times_asked(log, "GET " REPOSITORY_ROUTE "/check-suites/") == 2);
    naula_memory_release(log);
    release(&answer);
}

static void expect_incomplete(const http_route *routes, size_t count, const char *label) {
    checks_answer answer = answered(routes, count, NULL);
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "checks-incomplete", label);
    CHECK(answer.refusal.fix != NULL && strstr(answer.refusal.fix, "newer commit") != NULL);
    release(&answer);
}

static void a_list_shorter_than_its_first_page_says_is_refused(void) {
    static const struct {
        size_t cut_at;
        const char *body;
    } cases[] = {{0, RUNS_OF("2", "")},
                 {0, RUNS_OF("2", RUN("1", "push", "completed", "\"success\""))},
                 {1, SUITES_OF("2", SUITE("1", "github-actions", "1"))},
                 {4, CHECK_RUNS_OF("2", CHECK_RUN("Scan", "scanner", "completed", "\"success\""))},
                 {2, STATUSES_OF("2", STATUS("ci/green", "success"))},
                 {3, JOBS_OF("2", UNCLAIMED_JOB)}};
    for (size_t at = 0; at < sizeof cases / sizeof cases[0]; at++) {
        http_route routes[5] = {route(RUNS_PAGE("1"), 200, RUNS(RUN("1", "push", "completed", "\"failure\""))),
                                route(SUITES_PAGE("1"), 200, SUITES_OF("1", SUITE("9", "scanner", "1"))),
                                route(STATUSES_PAGE("1"), 200, NO_STATUSES),
                                route(JOBS_PAGE("1", "1"), 200, JOBS(UNCLAIMED_JOB)),
                                route(SUITE_RUNS_PAGE("9", "1"), 200, NO_CHECK_RUNS)};
        http_route served[10];
        routes[cases[at].cut_at].body = cases[at].body;
        routes[cases[at].cut_at].body_length = strlen(cases[at].body);
        memcpy(served, routes, sizeof routes);
        served[5] = route(RUNS_PAGE("2"), 200, NO_RUNS);
        served[6] = route(SUITES_PAGE("2"), 200, NO_SUITES);
        served[7] = route(STATUSES_PAGE("2"), 200, NO_STATUSES);
        served[8] = route(JOBS_PAGE("1", "2"), 200, JOBS_OF("0", ""));
        served[9] = route(SUITE_RUNS_PAGE("9", "2"), 200, NO_CHECK_RUNS);
        expect_incomplete(served, 10, cases[at].body);
    }
}

/** GitHub answers the newest 1000 runs of a commit alone, so past that only its push runs are read. */
static void a_commit_of_too_many_runs_is_judged_by_its_push_runs(void) {
    const char *cut = full_page("{\"total_count\":2500,\"workflow_runs\":[",
                                NUMBERED_RUN("\"success\""));
    http_route routes[6] = {
        route(RUNS_PAGE("1"), 200, cut),
        route(PUSH_RUNS_PAGE("1"), 200, RUNS(RUN("2", "push", "completed", "\"failure\""))),
        route(JOBS_PAGE("2", "1"), 200, JOBS(JOB("\"failure\"", "4"))),
        route(SUITES_PAGE("1"), 200, NO_SUITES), route(STATUSES_PAGE("1"), 200, NO_STATUSES),
        route(RUNS_PAGE("2"), 200, RUNS_OF("0", ""))};
    char *log = NULL;
    checks_answer answer = answered(routes, 6, &log);
    CHECK(answer.status == NAULA_OK && answer.count == 1);
    expect_state(&answer, ".github/workflows/w2.yml", NAULA_CHECK_FAILED);
    CHECK(times_asked(log, "GET " RUNS_PAGE("1")) == 1 && times_asked(log, "GET " RUNS_PAGE("2")) == 0);
    naula_memory_release(log);
    release(&answer);
    routes[1] = route(PUSH_RUNS_PAGE("1"), 200, cut);
    expect_incomplete(routes, 6, "more than 1000 push runs");
}

/** The contexts `c<first>` to `c<first + 99>`, each green but `red`, as one page of `total`. */
static void fill_statuses(char *text, size_t capacity, unsigned total, unsigned first, unsigned red) {
    size_t length = (size_t)snprintf(text, capacity, "{\"total_count\":%u,\"statuses\":[", total);
    for (unsigned index = first; index < first + 100; index++) {
        length += (size_t)snprintf(text + length, capacity - length, "%s{\"context\":\"c%u\",\"state\":\"%s\"}",
                                   index == first ? "" : ",", index, index == red ? "failure" : "success");
    }
    snprintf(text + length, capacity - length, "]}");
}

/** Between the two pages c0 reports again and moves to the end, which pulls the red c100 onto the page already read. */
static void a_list_that_moved_between_two_pages_is_read_again(void) {
    static char before[PAGE_TEXT_SIZE];
    static char after[PAGE_TEXT_SIZE];
    fill_statuses(before, sizeof before, 102, 0, 100);
    fill_statuses(after, sizeof after, 102, 1, 100);
    http_route routes[5] = {
        route(RUNS_PAGE("1"), 200, NO_RUNS), route(SUITES_PAGE("1"), 200, NO_SUITES),
        route(STATUSES_PAGE("1"), 200, before), route(STATUSES_PAGE("1"), 200, after),
        route(STATUSES_PAGE("2"), 200, STATUSES_OF("102", STATUS("c101", "success") "," STATUS("c0", "success")))};
    routes[2].answer_limit = 1;
    checks_answer answer = answered(routes, 5, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 102);
    expect_state(&answer, "status/c100", NAULA_CHECK_FAILED);
    release(&answer);
    routes[2].answer_limit = 0;
    expect_incomplete(routes, 5, "a list that moved twice");
}

/** The check runs `c<first>` to `c<first + 99>` by their id, each green but the red one, as one page of `total`. */
static void fill_check_runs(char *text, size_t capacity, unsigned total, unsigned first, unsigned red) {
    size_t length = (size_t)snprintf(text, capacity, "{\"total_count\":%u,\"check_runs\":[", total);
    for (unsigned index = first; index < first + 100; index++) {
        length += (size_t)snprintf(text + length, capacity - length,
                                   "%s{\"id\":%u,\"name\":\"c%u\",\"status\":\"completed\",\"conclusion\":\"%s\"}",
                                   index == first ? "" : ",", index + 1, index, index == red ? "failure" : "success");
    }
    snprintf(text + length, capacity - length, "]}");
}

/**
 * Between the two pages c0 is requested again: it comes back at the end under a new id, so neither the total nor an id
 * answered twice shows that the red c100 moved onto the page already read.
 */
static void a_check_run_replaced_between_two_pages_hides_no_other(void) {
    static char before[PAGE_TEXT_SIZE];
    static char after[PAGE_TEXT_SIZE];
    fill_check_runs(before, sizeof before, 102, 0, 100);
    fill_check_runs(after, sizeof after, 102, 1, 100);
    const char *last = CHECK_RUNS_OF("102", "{\"id\":102,\"name\":\"c101\",\"status\":\"queued\"},"
                                            "{\"id\":900,\"name\":\"c0\",\"status\":\"queued\"}");
    http_route routes[6] = {
        route(RUNS_PAGE("1"), 200, NO_RUNS), route(SUITES_PAGE("1"), 200, SUITES_OF("1", SUITE("3", "scanner", "102"))),
        route(SUITE_RUNS_PAGE("3", "1"), 200, before), route(SUITE_RUNS_PAGE("3", "1"), 200, after),
        route(SUITE_RUNS_PAGE("3", "2"), 200, last), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    routes[2].answer_limit = 1;
    checks_answer answer = answered(routes, 6, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 102);
    expect_state(&answer, "app//c100", NAULA_CHECK_FAILED);
    release(&answer);
    http_route moving[7];
    memcpy(moving, routes, sizeof routes);
    moving[6] = route(SUITE_RUNS_PAGE("3", "1"), 200, before);
    moving[3].answer_limit = 1;
    expect_incomplete(moving, 7, "no two readings alike");
}

/** Whose limit a list is past is said, since GitHub answers every suite of a commit and naula stops reading. */
static void a_list_past_a_limit_names_whose_it_is(void) {
    http_route routes[3] = {
        route(RUNS_PAGE("1"), 200, NO_RUNS),
        route(SUITES_PAGE("1"), 200, full_page("{\"total_count\":16450,\"check_suites\":[",
                                               SUITE("%u", "github-actions", "4"))),
        route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    checks_answer answer = answered(routes, 3, NULL);
    check_text(answer.refusal.code, "checks-incomplete", "16450 suites");
    check_text(answer.refusal.detail, "the commit holds 16450 check suites, more than the 10000 naula reads",
               "naula's own limit");
    CHECK(answer.refusal.fix != NULL && strstr(answer.refusal.fix, "push") != NULL);
    release(&answer);
    const char *cut = full_page("{\"total_count\":2500,\"workflow_runs\":[", NUMBERED_RUN("\"success\""));
    routes[0] = route(RUNS_PAGE("1"), 200, cut);
    routes[1] = route(PUSH_RUNS_PAGE("1"), 200, cut);
    answer = answered(routes, 3, NULL);
    check_text(answer.refusal.detail, "the commit holds 2500 workflow runs, more than the 1000 GitHub lets a caller read",
               "GitHub's limit");
    release(&answer);
}

static void runs_that_moved_between_two_pages_are_never_answered(void) {
    const char *first = full_page("{\"total_count\":101,\"workflow_runs\":[",
                                  NUMBERED_RUN("\"success\""));
    http_route routes[4] = {route(RUNS_PAGE("1"), 200, first),
                            route(RUNS_PAGE("2"), 200, RUNS(RUN("1000", "push", "completed", "\"success\""))),
                            route(SUITES_PAGE("1"), 200, NO_SUITES),
                            route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    expect_incomplete(routes, 4, "a run answered on both pages");
}

/** A check run carries up to 128 Ki characters of report, so a hundred of them can be more than is read at once. */
static void a_page_too_large_to_read_is_asked_for_in_smaller_ones(void) {
    static char large[FORGE_HISTORY_BODY_CAPACITY + 2];
    memset(large, ' ', sizeof large - 1);
    http_route routes[5] = {
        route(RUNS_PAGE("1"), 200, NO_RUNS), route(SUITE_RUNS_PAGE("3", "1"), 200, large),
        route(SMALL_SUITE_RUNS_PAGE("3", "1"), 200,
              CHECK_RUNS_OF("1", CHECK_RUN("Scan", "scanner", "completed", "\"failure\""))),
        route(STATUSES_PAGE("1"), 200, NO_STATUSES),
        route(SUITES_PAGE("1"), 200, SUITES_OF("1", SUITE("3", "scanner", "1")))};
    checks_answer answer = answered(routes, 5, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 1);
    expect_state(&answer, "app/scanner/Scan", NAULA_CHECK_FAILED);
    release(&answer);
    routes[2].body = large;
    routes[2].body_length = strlen(large);
    answer = answered(routes, 5, NULL);
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "answer_too_large", "a small page that is too large as well");
    release(&answer);
}

static void a_token_that_may_not_read_a_list_is_forbidden_with_the_permission_it_lacks(void) {
    static const struct {
        size_t refused_at;
        const char *permission;
    } cases[] = {{0, "Actions"}, {1, "Checks"}, {2, "Commit statuses"}, {3, "Actions"}};
    for (size_t at = 0; at < sizeof cases / sizeof cases[0]; at++) {
        http_route routes[4] = {route(RUNS_PAGE("1"), 200, RUNS(RUN("1", "push", "completed", "\"failure\""))),
                                route(SUITES_PAGE("1"), 200, NO_SUITES),
                                route(STATUSES_PAGE("1"), 200, NO_STATUSES),
                                route(JOBS_PAGE("1", "1"), 200, JOBS(JOB("\"failure\"", "4")))};
        routes[cases[at].refused_at] = refused(routes[cases[at].refused_at].path, BUDGET_LEFT);
        checks_answer answer = answered(routes, 4, NULL);
        CHECK(answer.status == NAULA_REFUSED);
        check_text(answer.refusal.code, "forbidden", "a 403 with budget to spare");
        CHECK(answer.refusal.fix != NULL && strstr(answer.refusal.fix, cases[at].permission) != NULL);
        CHECK(strstr(answer.refusal.detail, "may not read") != NULL);
        release(&answer);
    }
}

static void a_commit_the_repository_lacks_is_missing_and_a_gone_repository_not_found(void) {
    http_route routes[3] = {route(RUNS_PAGE("1"), 200, NO_RUNS),
                            route(SUITES_PAGE("1"), 422, "{\"message\":\"No commit found for SHA\"}"),
                            route(REPOSITORY_ROUTE, 200, LIVE)};
    checks_answer answer = answered(routes, 3, NULL);
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "missing_commit_or_ref", "a commit the repository does not hold");
    release(&answer);
    http_route nothing[1] = {route("/nothing", 200, "")};
    answer = answered(nothing, 1, NULL);
    CHECK(answer.status == NAULA_NOT_FOUND);
    release(&answer);
}

static void what_cannot_name_a_whole_commit_is_refused_before_any_request(void) {
    static const char *const unusable[] = {"f21c2f2", "development", "", "F21C2F2FBFA652E708FDCA389A953C091F42E8B4",
                                           NULL};
    http_route routes[1] = {route(REPOSITORY_ROUTE, 200, LIVE)};
    http_fixture *server = serve(routes, 1);
    for (size_t at = 0; at < sizeof unusable / sizeof unusable[0]; at++) {
        checks_answer answer = ask(github(), unusable[at]);
        CHECK(answer.status == NAULA_REFUSED);
        check_text(answer.refusal.code, "invalid_request", "a name that is no whole commit");
        release(&answer);
    }
    char *log = finish(server);
    CHECK(log != NULL && log[0] == '\0');
    naula_memory_release(log);
}

static void an_answer_that_does_not_say_what_it_must_is_malformed(void) {
    static const char *const answers[] = {
        RUNS(RUN_OF(OTHER_COMMIT, "1", ".github/workflows/test.yml", "push", "completed", "\"success\"")),
        RUNS(RUN("1", "push", "completed", "null")), RUNS("{\"id\":1}"), "{\"total_count\":0}", "[]",
        "{\"workflow_runs\":[]}", "{\"total_count\":-1,\"workflow_runs\":[]}",
        RUNS(RUN_OF(COMMIT, "9007199254740993", ".github/workflows/test.yml", "push", "completed", "\"success\"")),
        RUNS("{\"id\":1,\"path\":\"a.yml\",\"event\":\"push\",\"head_sha\":\"" COMMIT
             "\",\"status\":\"completed\",\"conclusion\":\"success\",\"run_attempt\":4294967297}")};
    for (size_t at = 0; at < sizeof answers / sizeof answers[0]; at++) {
        http_route routes[3] = {route(RUNS_PAGE("1"), 200, answers[at]),
                                route(SUITES_PAGE("1"), 200, NO_SUITES),
                                route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
        checks_answer answer = answered(routes, 3, NULL);
        CHECK(answer.status == NAULA_MALFORMED);
        check_text(answer.refusal.code, "malformed_answer", answers[at]);
        release(&answer);
    }
}

static void a_failed_run_whose_jobs_cannot_be_read_refuses_everything(void) {
    http_route routes[5] = {route(RUNS_PAGE("1"), 200, RUNS(RUN("1", "push", "completed", "\"failure\""))),
                            route(SUITES_PAGE("1"), 200, NO_SUITES),
                            route(STATUSES_PAGE("1"), 200, NO_STATUSES), route(REPOSITORY_ROUTE, 200, LIVE),
                            route(JOBS_PAGE("1", "1"), 200, "{\"total_count\":1}")};
    checks_answer answer = answered(routes, 5, NULL);
    CHECK(answer.status == NAULA_MALFORMED);
    release(&answer);
    answer = answered(routes, 4, NULL);
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "missing_run", "a run deleted before its jobs were read");
    release(&answer);
}

static naula_status rerun_answered(const http_route *routes, size_t count, const char *token, uint64_t check,
                                   naula_refusal *refusal, char **log) {
    *refusal = fresh_refusal();
    http_fixture *server = serve(routes, count);
    naula_status status = github()->rerun(github()->context, NULL, NUMBER, check, token, refusal);
    *log = finish(server);
    return status;
}

static void rerun_starts_the_failed_jobs_again(void) {
    http_route routes[2] = {route(RERUN_ROUTE, 201, "{}"), route(REPOSITORY_ROUTE, 200, LIVE)};
    naula_refusal refusal;
    char *log = NULL;
    CHECK(rerun_answered(routes, 2, TOKEN_TEXT, 7, &refusal, &log) == NAULA_OK);
    CHECK(log != NULL && strstr(log, "POST " RERUN_ROUTE " HTTP/1.1\r\n") == log);
    CHECK(log != NULL && strstr(log, "Authorization: token " TOKEN_TEXT "\r\n") != NULL);
    CHECK(log != NULL && strstr(log, "Content-Length: 0\r\n") != NULL);
    naula_memory_release(log);
    routes[0] = refused(RERUN_ROUTE, BUDGET_LEFT);
    CHECK(rerun_answered(routes, 2, TOKEN_TEXT, 7, &refusal, &log) == NAULA_REFUSED);
    check_text(refusal.code, "forbidden", "a 403 for a rerun");
    CHECK(refusal.fix != NULL && strstr(refusal.fix, "Actions") != NULL);
    naula_memory_release(log);
    routes[0] = refused(RERUN_ROUTE, BUDGET_SPENT);
    CHECK(rerun_answered(routes, 2, TOKEN_TEXT, 7, &refusal, &log) == NAULA_REFUSED);
    check_text(refusal.code, "rate_limited", "a 403 with no budget left");
    naula_memory_release(log);
    CHECK(rerun_answered(&routes[1], 1, TOKEN_TEXT, 7, &refusal, &log) == NAULA_REFUSED);
    check_text(refusal.code, "not_permitted", "a 404 while the repository lives");
    naula_memory_release(log);
    CHECK(rerun_answered(routes, 2, NULL, 7, &refusal, &log) == NAULA_REFUSED);
    check_text(refusal.code, "token_needed", "a rerun without a token");
    CHECK(log != NULL && log[0] == '\0');
    naula_memory_release(log);
    CHECK(rerun_answered(routes, 2, TOKEN_TEXT, 0, &refusal, &log) == NAULA_REFUSED);
    check_text(refusal.code, "invalid_request", "a check another reporter gave");
    CHECK(log != NULL && log[0] == '\0');
    naula_memory_release(log);
}

static naula_status mark_answered(const http_route *routes, size_t count, const char *token, const char *commit,
                                  naula_refusal *refusal, char **log) {
    *refusal = fresh_refusal();
    http_fixture *server = serve(routes, count);
    naula_status status = github()->mark_commit(github()->context, NULL, NUMBER, commit, "neutral", token, refusal);
    *log = finish(server);
    return status;
}

static void a_mark_is_a_status_that_says_success(void) {
    http_route marked = route(REPOSITORY_ROUTE "/statuses/" COMMIT, 201, "{}");
    naula_refusal refusal;
    char *log = NULL;
    CHECK(mark_answered(&marked, 1, TOKEN_TEXT, COMMIT, &refusal, &log) == NAULA_OK);
    CHECK(log != NULL && strstr(log, "POST " REPOSITORY_ROUTE "/statuses/" COMMIT " HTTP/1.1\r\n") == log);
    CHECK(log != NULL && strstr(log, "{\"state\":\"success\",\"context\":\"neutral\"}") != NULL);
    naula_memory_release(log);
    CHECK(mark_answered(&marked, 1, NULL, COMMIT, &refusal, &log) == NAULA_REFUSED);
    check_text(refusal.code, "token_needed", "a mark without a token");
    naula_memory_release(log);
    CHECK(mark_answered(&marked, 1, TOKEN_TEXT, "1111111", &refusal, &log) == NAULA_REFUSED);
    check_text(refusal.code, "invalid_request", "a shortened commit");
    naula_memory_release(log);
    marked = route(REPOSITORY_ROUTE "/statuses/" COMMIT, 404, "{}");
    CHECK(mark_answered(&marked, 1, TOKEN_TEXT, COMMIT, &refusal, &log) == NAULA_REFUSED);
    check_text(refusal.code, "not_permitted", "a token that may not mark");
    naula_memory_release(log);
}

static uint32_t operations_of(const naula_provider *provider) {
    uint32_t supported = 0;
    int anonymous = 0;
    CHECK(provider->describe(provider->context, &supported, &anonymous) == NAULA_OK);
    return supported;
}

/** One registry as a run uses it: the memo alone, or over a rehearsal. */
static void layer(naula_providers *providers, int rehearsed) {
    CHECK(!rehearsed || naula_providers_rehearse(providers) == NAULA_OK);
    CHECK(naula_providers_remember(providers) == NAULA_OK);
}

static void expect_both_refused(const naula_provider *provider) {
    checks_answer answer = ask(provider, COMMIT);
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "unsupported_operation", "reading checks");
    release(&answer);
    naula_refusal refusal = fresh_refusal();
    CHECK(provider->rerun(provider->context, NULL, NUMBER, 7, TOKEN_TEXT, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "unsupported_operation", "running a check again");
}

static void a_provider_of_the_older_size_refuses_both(void) {
    naula_provider older = *github();
    older.word = "older";
    older.size = (uint32_t)offsetof(naula_provider, read_checks);
    naula_provider incomplete = *github();
    incomplete.word = "incomplete";
    incomplete.rerun = NULL;
    for (int rehearsed = 0; rehearsed < 2; rehearsed++) {
        naula_providers *providers = NULL;
        naula_refusal refusal = fresh_refusal();
        CHECK(naula_providers_open(&providers) == NAULA_OK);
        CHECK(naula_provider_offers_checks(naula_providers_find(providers, "github", &refusal)));
        CHECK(naula_providers_register(providers, &older, &refusal) == NAULA_OK);
        CHECK(naula_providers_register(providers, &incomplete, &refusal) == NAULA_REFUSED);
        check_text(refusal.code, "invalid_provider", "a check call left NULL");
        const naula_provider *found = naula_providers_find(providers, "older", &refusal);
        CHECK(found != NULL && !naula_provider_offers_checks(found) && naula_provider_offers_accounts(found));
        expect_both_refused(found);
        layer(providers, rehearsed);
        expect_both_refused(found);
        naula_providers_close(providers);
    }
    CHECK(operations_of(github()) & NAULA_OP_READ_CHECKS);
    CHECK(operations_of(github()) & NAULA_OP_RERUN);
}

static void the_host_is_asked_again_for_the_same_commit(void) {
    for (int rehearsed = 0; rehearsed < 2; rehearsed++) {
        http_route routes[6] = {
            route(RUNS_PAGE("1"), 200, RUNS(RUN("7", "push", "in_progress", "null"))),
            route(RUNS_PAGE("1"), 200, RUNS(RUN("7", "push", "completed", "\"success\""))),
            refused(RUNS_PAGE("1"), BUDGET_SPENT),
            route(SUITES_PAGE("1"), 200, NO_SUITES), route(STATUSES_PAGE("1"), 200, NO_STATUSES),
            route(RERUN_ROUTE, 201, "{}")};
        routes[0].answer_limit = 1;
        routes[1].answer_limit = 1;
        http_fixture *server = serve(routes, 6);
        naula_providers *providers = NULL;
        CHECK(naula_providers_open(&providers) == NAULA_OK);
        layer(providers, rehearsed);
        const naula_provider *provider = naula_providers_find(providers, "github", NULL);
        checks_answer answer = ask(provider, COMMIT);
        expect_state(&answer, ".github/workflows/w7.yml", NAULA_CHECK_RUNNING);
        release(&answer);
        naula_refusal refusal = fresh_refusal();
        CHECK(provider->rerun(provider->context, NULL, NUMBER, 7, TOKEN_TEXT, &refusal) == NAULA_OK);
        answer = ask(provider, COMMIT);
        expect_state(&answer, ".github/workflows/w7.yml", NAULA_CHECK_PASSED);
        release(&answer);
        for (int asked = 0; asked < 2; asked++) {
            answer = ask(provider, COMMIT);
            CHECK(answer.status == NAULA_REFUSED);
            check_text(answer.refusal.code, "rate_limited", "a host whose budget is spent");
            release(&answer);
        }
        naula_providers_close(providers);
        char *log = finish(server);
        CHECK(times_asked(log, "GET " RUNS_PAGE("1")) == 3);
        CHECK(times_asked(log, "POST ") == (rehearsed ? 0u : 1u));
        naula_memory_release(log);
    }
}

static void a_repo_made_in_a_rehearsal_has_no_checks_to_read(void) {
    naula_providers *providers = NULL;
    CHECK(naula_providers_open(&providers) == NAULA_OK);
    layer(providers, 1);
    const naula_provider *provider = naula_providers_find(providers, "github", NULL);
    naula_refusal refusal = fresh_refusal();
    uint64_t number = 0;
    CHECK(provider->create(provider->context, NULL, "octocat", "new", NULL, TOKEN_TEXT, &number, &refusal) ==
          NAULA_OK);
    naula_check *checks = NULL;
    size_t count = 9;
    CHECK(provider->read_checks(provider->context, NULL, number, COMMIT, TOKEN_TEXT, &checks, &count, &refusal) ==
          NAULA_NOT_FOUND);
    CHECK(count == 0);
    check_text(refusal.code, "rehearsed", "a repo that exists only in the dry run");
    naula_providers_close(providers);
}

/** A dry run says no check was started where the host would refuse before any request, or has no such repo. */
static void a_rehearsed_rerun_refuses_what_the_host_would(void) {
    naula_providers *providers = NULL;
    CHECK(naula_providers_open(&providers) == NAULA_OK);
    layer(providers, 1);
    const naula_provider *provider = naula_providers_find(providers, "github", NULL);
    naula_refusal refusal = fresh_refusal();
    CHECK(provider->rerun(provider->context, NULL, NUMBER, 0, TOKEN_TEXT, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "invalid_request", "a rehearsed rerun of no check");
    CHECK(provider->rerun(provider->context, NULL, 0, 7, TOKEN_TEXT, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "invalid_request", "a rehearsed rerun in no repository");
    CHECK(provider->rerun(provider->context, NULL, NUMBER, 7, NULL, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "token_needed", "a rehearsed rerun without a token");
    uint64_t number = 0;
    CHECK(provider->create(provider->context, NULL, "octocat", "new", NULL, TOKEN_TEXT, &number, &refusal) ==
          NAULA_OK);
    CHECK(provider->rerun(provider->context, NULL, number, 7, TOKEN_TEXT, &refusal) == NAULA_NOT_FOUND);
    check_text(refusal.code, "rehearsed", "a rerun in a repo that exists only in the dry run");
    naula_providers_close(providers);
}

static void out_of_memory_at_any_allocation_leaves_nothing(void) {
    http_route routes[5] = {
        route(RUNS_PAGE("1"), 200, RUNS(RUN("1", "push", "completed", "\"failure\""))),
        route(JOBS_PAGE("1", "1"), 200, JOBS(UNCLAIMED_JOB)),
        route(SUITES_PAGE("1"), 200, SUITES_OF("1", SUITE("3", "vercel", "1"))),
        route(SUITE_RUNS_PAGE("3", "1"), 200,
              CHECK_RUNS_OF("1", CHECK_RUN("Vercel", "vercel", "completed", "\"success\""))),
        route(STATUSES_PAGE("1"), 200, STATUSES_OF("1", STATUS("ci/green", "success")))};
    http_fixture *server = serve(routes, 5);
    naula_memory_fail_at(0);
    checks_answer answer = ask(github(), COMMIT);
    CHECK(answer.status == NAULA_OK && answer.count == 3);
    release(&answer);
    uint64_t attempts = naula_memory_attempts();
    CHECK(attempts > 0);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        uint64_t live = naula_memory_live_blocks();
        naula_memory_fail_at(attempt);
        answer = ask(github(), COMMIT);
        naula_memory_fail_at(0);
        if (answer.status != NAULA_OUT_OF_MEMORY || naula_memory_live_blocks() != live) {
            fprintf(stderr, "failing allocation %llu answered %d and left %lld blocks\n", (unsigned long long)attempt,
                    (int)answer.status, (long long)naula_memory_live_blocks() - (long long)live);
            check_failures++;
        }
        release(&answer);
    }
    naula_memory_release(finish(server));
}

int main(void) {
    naula_json_use_allocator();
    download_allow_plain_http(1);
    a_run_is_read_with_everything_a_verdict_needs();
    each_state_of_a_run_is_told_apart();
    only_a_run_that_ended_failure_can_be_unclaimed();
    a_failed_run_without_jobs_is_failed();
    runs_that_test_a_merge_are_left_out();
    every_page_of_runs_is_read();
    every_page_of_jobs_is_read();
    what_other_reporters_say_is_read_by_name();
    two_reporters_of_one_name_are_told_apart();
    a_report_older_than_a_thousand_suites_is_read();
    a_list_shorter_than_its_first_page_says_is_refused();
    a_commit_of_too_many_runs_is_judged_by_its_push_runs();
    a_list_that_moved_between_two_pages_is_read_again();
    a_check_run_replaced_between_two_pages_hides_no_other();
    a_list_past_a_limit_names_whose_it_is();
    runs_that_moved_between_two_pages_are_never_answered();
    a_page_too_large_to_read_is_asked_for_in_smaller_ones();
    a_token_that_may_not_read_a_list_is_forbidden_with_the_permission_it_lacks();
    a_commit_the_repository_lacks_is_missing_and_a_gone_repository_not_found();
    what_cannot_name_a_whole_commit_is_refused_before_any_request();
    an_answer_that_does_not_say_what_it_must_is_malformed();
    a_failed_run_whose_jobs_cannot_be_read_refuses_everything();
    rerun_starts_the_failed_jobs_again();
    a_mark_is_a_status_that_says_success();
    a_provider_of_the_older_size_refuses_both();
    the_host_is_asked_again_for_the_same_commit();
    a_repo_made_in_a_rehearsal_has_no_checks_to_read();
    a_rehearsed_rerun_refuses_what_the_host_would();
    out_of_memory_at_any_allocation_leaves_nothing();
    return check_summary("provider_github_checks_test");
}
