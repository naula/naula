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
#define JOBS_PAGE(run, page) REPOSITORY_ROUTE "/actions/runs/" run "/jobs?filter=latest&per_page=100&page=" page
#define CHECK_RUNS_PAGE(page) REPOSITORY_ROUTE "/commits/" COMMIT "/check-runs?per_page=100&page=" page
#define STATUSES_PAGE(page) REPOSITORY_ROUTE "/commits/" COMMIT "/status?per_page=100&page=" page
#define RERUN_ROUTE REPOSITORY_ROUTE "/actions/runs/7/rerun-failed-jobs"
#define LIVE "{\"id\":1296269,\"name\":\"Hello-World\",\"owner\":{\"login\":\"octocat\"},\"archived\":false}"
#define RUN_OF(commit, id, path, event, status, conclusion)                                                        \
    "{\"id\":" id ",\"path\":\"" path "\",\"event\":\"" event "\",\"head_branch\":\"development\",\"head_sha\":\"" \
    commit "\",\"status\":\"" status "\",\"conclusion\":" conclusion ",\"run_attempt\":2,"                         \
    "\"html_url\":\"https://github.com/octocat/Hello-World/actions/runs/" id "\"}"
#define RUN(id, event, status, conclusion) \
    RUN_OF(COMMIT, id, ".github/workflows/w" id ".yml", event, status, conclusion)
#define RUNS(list) "{\"total_count\":1,\"workflow_runs\":[" list "]}"
#define JOBS(list) "{\"total_count\":1,\"jobs\":[" list "]}"
#define JOB(conclusion, runner) "{\"status\":\"completed\",\"conclusion\":" conclusion ",\"runner_id\":" runner "}"
#define UNCLAIMED_JOB JOB("\"cancelled\"", "0")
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
        route(CHECK_RUNS_PAGE("1"), 200, NO_CHECK_RUNS), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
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
    http_route routes[8] = {
        route(RUNS_PAGE("1"), 200,
              RUNS(RUN("1", "push", "queued", "null") "," RUN("2", "push", "completed", "\"success\"") ","
                   RUN("3", "push", "completed", "\"failure\"") "," RUN("4", "push", "completed", "\"skipped\"") ","
                   RUN("5", "push", "completed", "\"neutral\"") "," RUN("6", "push", "completed", "\"failure\"") ","
                   RUN("7", "push", "completed", "\"failure\"") "," RUN("8", "push", "completed", "\"startup_failure\"")
                   "," RUN("9", "push", "completed", "\"timed_out\"") "," RUN("10", "push", "in_progress", "null"))),
        route(JOBS_PAGE("3", "1"), 200, JOBS(JOB("\"failure\"", "1000001321") "," JOB("\"success\"", "1000001308"))),
        route(JOBS_PAGE("6", "1"), 200,
              JOBS(UNCLAIMED_JOB "," JOB("\"success\"", "1000001308") "," JOB("\"skipped\"", "null") ","
                   JOB("\"neutral\"", "3"))),
        route(JOBS_PAGE("7", "1"), 200, JOBS(UNCLAIMED_JOB "," JOB("\"cancelled\"", "1000001308"))),
        route(JOBS_PAGE("8", "1"), 200, JOBS("")),
        route(JOBS_PAGE("9", "1"), 200, JOBS(JOB("\"cancelled\"", "null"))),
        route(CHECK_RUNS_PAGE("1"), 200, NO_CHECK_RUNS), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    char *log = NULL;
    checks_answer answer = answered(routes, 8, &log);
    CHECK(answer.status == NAULA_OK && answer.count == 10);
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
    CHECK(times_asked(log, "/jobs?") == 5);
    naula_memory_release(log);
    release(&answer);
}

static void runs_that_test_a_merge_are_left_out(void) {
    http_route routes[3] = {
        route(RUNS_PAGE("1"), 200,
              RUNS(RUN("1", "pull_request", "completed", "\"failure\"") ","
                   RUN("2", "pull_request_target", "completed", "\"failure\"") ","
                   RUN("3", "workflow_dispatch", "completed", "\"success\""))),
        route(CHECK_RUNS_PAGE("1"), 200, NO_CHECK_RUNS), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    checks_answer answer = answered(routes, 3, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 1);
    expect_state(&answer, ".github/workflows/w3.yml", NAULA_CHECK_PASSED);
    CHECK(answer.count == 1 && !answer.checks[0].is_push);
    release(&answer);
}

static const char *full_page(const char *opening, const char *item) {
    static char text[PAGE_TEXT_SIZE];
    size_t length = (size_t)snprintf(text, sizeof text, "%s", opening);
    for (size_t index = 0; index < 100; index++) {
        length += (size_t)snprintf(text + length, sizeof text - length, "%s%s", index == 0 ? "" : ",", item);
    }
    snprintf(text + length, sizeof text - length, "]}");
    return text;
}

static void every_page_of_runs_is_read(void) {
    const char *first = full_page("{\"workflow_runs\":[", RUN("1", "push", "completed", "\"success\""));
    http_route routes[5] = {
        route(RUNS_PAGE("1"), 200, first),
        route(RUNS_PAGE("2"), 200, RUNS(RUN("2", "push", "completed", "\"failure\""))),
        route(JOBS_PAGE("2", "1"), 200, JOBS(JOB("\"failure\"", "4"))),
        route(CHECK_RUNS_PAGE("1"), 200, NO_CHECK_RUNS), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    checks_answer answer = answered(routes, 5, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 101);
    expect_state(&answer, ".github/workflows/w2.yml", NAULA_CHECK_FAILED);
    release(&answer);
}

/** A hundred jobs no machine took hide one that failed for real, which only the second page shows. */
static void every_page_of_jobs_is_read(void) {
    const char *first = full_page("{\"jobs\":[", UNCLAIMED_JOB);
    http_route routes[5] = {
        route(RUNS_PAGE("1"), 200, RUNS(RUN("1", "push", "completed", "\"failure\""))),
        route(JOBS_PAGE("1", "1"), 200, first), route(JOBS_PAGE("1", "2"), 200, JOBS(JOB("\"failure\"", "4"))),
        route(CHECK_RUNS_PAGE("1"), 200, NO_CHECK_RUNS), route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
    checks_answer answer = answered(routes, 5, NULL);
    CHECK(answer.status == NAULA_OK);
    expect_state(&answer, ".github/workflows/w1.yml", NAULA_CHECK_FAILED);
    release(&answer);
}

static void what_other_reporters_say_is_read_by_name(void) {
    http_route routes[3] = {
        route(RUNS_PAGE("1"), 200, RUNS("")),
        route(CHECK_RUNS_PAGE("1"), 200,
              "{\"check_runs\":[" CHECK_RUN("test / ubuntu", "github-actions", "completed", "\"failure\"") ","
              CHECK_RUN("Vercel", "vercel", "completed", "\"success\"") ","
              CHECK_RUN("Scan", "scanner", "completed", "\"action_required\"") ","
              CHECK_RUN("Notes", "scanner", "completed", "\"neutral\"") ","
              CHECK_RUN("Slow", "scanner", "in_progress", "null") ","
              "{\"name\":\"Nameless app\",\"status\":\"completed\",\"conclusion\":\"cancelled\",\"app\":null}]}"),
        route(STATUSES_PAGE("1"), 200,
              "{\"statuses\":[" STATUS("ci/green", "success") "," STATUS("ci/red", "failure") ","
              STATUS("ci/broken", "error") "," STATUS("ci/waiting", "pending") "]}")};
    checks_answer answer = answered(routes, 3, NULL);
    CHECK(answer.status == NAULA_OK && answer.count == 9);
    CHECK(check_of(&answer, "test / ubuntu") == NULL);
    expect_state(&answer, "Vercel", NAULA_CHECK_PASSED);
    expect_state(&answer, "Scan", NAULA_CHECK_FAILED);
    expect_state(&answer, "Notes", NAULA_CHECK_SKIPPED);
    expect_state(&answer, "Slow", NAULA_CHECK_RUNNING);
    expect_state(&answer, "Nameless app", NAULA_CHECK_FAILED);
    expect_state(&answer, "ci/green", NAULA_CHECK_PASSED);
    expect_state(&answer, "ci/red", NAULA_CHECK_FAILED);
    expect_state(&answer, "ci/broken", NAULA_CHECK_FAILED);
    expect_state(&answer, "ci/waiting", NAULA_CHECK_RUNNING);
    for (size_t index = 0; index < answer.count; index++) {
        CHECK(answer.checks[index].number == 0 && answer.checks[index].is_push && answer.checks[index].attempt == 1 &&
              answer.checks[index].branch == NULL);
    }
    const naula_check *red = check_of(&answer, "ci/red");
    check_text(red == NULL ? NULL : red->url, "https://ci.example.com/1", "the address of a status");
    release(&answer);
}

static void a_token_that_may_not_read_a_list_is_forbidden_with_the_permission_it_lacks(void) {
    static const struct {
        size_t refused_at;
        const char *permission;
    } cases[] = {{0, "Actions"}, {1, "Checks"}, {2, "Commit statuses"}, {3, "Actions"}};
    for (size_t at = 0; at < sizeof cases / sizeof cases[0]; at++) {
        http_route routes[4] = {route(RUNS_PAGE("1"), 200, RUNS(RUN("1", "push", "completed", "\"failure\""))),
                                route(CHECK_RUNS_PAGE("1"), 200, NO_CHECK_RUNS),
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
    http_route routes[3] = {route(RUNS_PAGE("1"), 200, RUNS("")),
                            route(CHECK_RUNS_PAGE("1"), 422, "{\"message\":\"No commit found for SHA\"}"),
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
        RUNS(RUN("1", "push", "completed", "null")), RUNS("{\"id\":1}"), "{\"total_count\":0}", "[]"};
    for (size_t at = 0; at < sizeof answers / sizeof answers[0]; at++) {
        http_route routes[3] = {route(RUNS_PAGE("1"), 200, answers[at]),
                                route(CHECK_RUNS_PAGE("1"), 200, NO_CHECK_RUNS),
                                route(STATUSES_PAGE("1"), 200, NO_STATUSES)};
        checks_answer answer = answered(routes, 3, NULL);
        CHECK(answer.status == NAULA_MALFORMED);
        check_text(answer.refusal.code, "malformed_answer", answers[at]);
        release(&answer);
    }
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
            route(CHECK_RUNS_PAGE("1"), 200, NO_CHECK_RUNS), route(STATUSES_PAGE("1"), 200, NO_STATUSES),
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

static void out_of_memory_at_any_allocation_leaves_nothing(void) {
    http_route routes[4] = {
        route(RUNS_PAGE("1"), 200, RUNS(RUN("1", "push", "completed", "\"failure\""))),
        route(JOBS_PAGE("1", "1"), 200, JOBS(UNCLAIMED_JOB)),
        route(CHECK_RUNS_PAGE("1"), 200,
              "{\"check_runs\":[" CHECK_RUN("Vercel", "vercel", "completed", "\"success\"") "]}"),
        route(STATUSES_PAGE("1"), 200, "{\"statuses\":[" STATUS("ci/green", "success") "]}")};
    http_fixture *server = serve(routes, 4);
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
    runs_that_test_a_merge_are_left_out();
    every_page_of_runs_is_read();
    every_page_of_jobs_is_read();
    what_other_reporters_say_is_read_by_name();
    a_token_that_may_not_read_a_list_is_forbidden_with_the_permission_it_lacks();
    a_commit_the_repository_lacks_is_missing_and_a_gone_repository_not_found();
    what_cannot_name_a_whole_commit_is_refused_before_any_request();
    an_answer_that_does_not_say_what_it_must_is_malformed();
    rerun_starts_the_failed_jobs_again();
    a_provider_of_the_older_size_refuses_both();
    the_host_is_asked_again_for_the_same_commit();
    a_repo_made_in_a_rehearsal_has_no_checks_to_read();
    out_of_memory_at_any_allocation_leaves_nothing();
    return check_summary("provider_github_checks_test");
}
