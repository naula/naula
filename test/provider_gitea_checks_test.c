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
#include "provider_gitea_hooks.h"

#define HOST "codeberg.org"
#define NUMBER 16490u
#define TOKEN_TEXT "not-a-real-token"
#define COMMIT "792bbb7febb0bf7fdc0c442fe27fd19455a1a559"
#define REPOSITORY_ROUTE "/repositories/16490"
#define PREFIX "/repos/Codeberg/pages-server"
#define STATUSES_PAGE(page) PREFIX "/commits/" COMMIT "/status?limit=50&page=" page
#define COMMIT_ROUTE PREFIX "/git/commits/" COMMIT "?stat=false&verification=false&files=false"
#define LIVE "{\"id\":16490,\"name\":\"pages-server\",\"owner\":{\"login\":\"Codeberg\"},\"archived\":false}"
#define VERSION "{\"version\":\"17.0.0-121-39320c0+gitea-1.22.0\"}"
#define FOUND_COMMIT "{\"sha\":\"" COMMIT "\",\"parents\":[]}"
#define NOTHING "{\"state\":\"\",\"sha\":\"\",\"total_count\":0,\"statuses\":null,\"repository\":null}"
#define NOT_FOUND_BODY "{\"message\":\"The target couldn't be found.\",\"errors\":[]}"
#define STATUS(context, status, address) \
    "{\"id\":38,\"status\":\"" status "\",\"target_url\":\"" address "\",\"context\":\"" context "\",\"creator\":null}"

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

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

/** Every answer but NAULA_OK must hand back nothing, whatever the caller's variables held before. */
static checks_answer ask(const naula_provider *provider, const char *commit) {
    checks_answer answer;
    naula_check stale;
    memset(&answer, 0, sizeof answer);
    answer.refusal = fresh_refusal();
    answer.checks = &stale;
    answer.count = 99;
    answer.status = provider->read_checks(provider->context, HOST, NUMBER, commit, TOKEN_TEXT, &answer.checks,
                                          &answer.count, &answer.refusal);
    CHECK(answer.status == NAULA_OK || (answer.checks == NULL && answer.count == 0));
    return answer;
}

static void release(checks_answer *answer) {
    naula_check_list_release(answer->checks, answer->count);
    memset(answer, 0, sizeof *answer);
}

static http_fixture *serve(const http_route *routes, size_t count) {
    http_fixture *server = http_fixture_start(routes, count);
    CHECK(server != NULL);
    if (server != NULL) {
        char root[64];
        snprintf(root, sizeof root, "http://127.0.0.1:%u", (unsigned)http_fixture_port(server));
        naula_gitea_use_api_root(root);
    }
    return server;
}

static char *finish(http_fixture *server) {
    naula_gitea_use_api_root(NULL);
    return http_fixture_stop(server);
}

static checks_answer answered(const http_route *routes, size_t count) {
    http_fixture *server = serve(routes, count);
    checks_answer answer = ask(naula_provider_forgejo(), COMMIT);
    naula_memory_release(finish(server));
    return answer;
}

static void expect(const checks_answer *answer, size_t index, const char *workflow, int is_push,
                   naula_check_state state) {
    if (index >= answer->count) {
        fprintf(stderr, "%s: no check %zu was answered\n", workflow, index);
        check_failures++;
        return;
    }
    const naula_check *check = &answer->checks[index];
    check_text(check->workflow, workflow, "the context");
    CHECK(check->number == 0 && check->attempt == 1 && check->branch == NULL && check->size == sizeof *check);
    if (check->is_push != is_push || check->state != state) {
        fprintf(stderr, "%s: expected push %d and state %d, got %d and %d\n", workflow, is_push, (int)state,
                check->is_push, (int)check->state);
        check_failures++;
    }
}

static void each_context_is_one_check_on_every_page(void) {
    http_route routes[5] = {
        route(REPOSITORY_ROUTE, 200, LIVE), route("/version", 200, VERSION),
        route(STATUSES_PAGE("1"), 200,
              "{\"statuses\":[" STATUS("testing / test-sqlite (push)", "pending", "/forgejo/actions/runs/1/jobs/9") ","
              STATUS("testing / test-unit (pull_request)", "failure", "") ","
              STATUS("testing / lint (push)", "success", "https://ci.example.com/2") ","
              STATUS("testing / e2e (push)", "skipped", "") "]}"),
        route(STATUSES_PAGE("2"), 200,
              "{\"statuses\":[" STATUS("ci/woodpecker", "error", "") "," STATUS("(push)", "warning", "") ","
              STATUS("build (push)", "running", "") "," STATUS("odd", "invented", "") "]}"),
        route(STATUSES_PAGE("3"), 200, NOTHING)};
    checks_answer answer = answered(routes, 5);
    CHECK(answer.status == NAULA_OK && answer.count == 8);
    expect(&answer, 0, "testing / test-sqlite", 1, NAULA_CHECK_RUNNING);
    expect(&answer, 1, "testing / test-unit (pull_request)", 0, NAULA_CHECK_FAILED);
    expect(&answer, 2, "testing / lint", 1, NAULA_CHECK_PASSED);
    expect(&answer, 3, "testing / e2e", 1, NAULA_CHECK_SKIPPED);
    expect(&answer, 4, "ci/woodpecker", 0, NAULA_CHECK_FAILED);
    expect(&answer, 5, "(push)", 1, NAULA_CHECK_FAILED);
    expect(&answer, 6, "build", 1, NAULA_CHECK_RUNNING);
    expect(&answer, 7, "odd", 0, NAULA_CHECK_FAILED);
    if (answer.count == 8) {
        check_text(answer.checks[0].url, "https://" HOST "/forgejo/actions/runs/1/jobs/9", "an address on the host");
        CHECK(answer.checks[1].url == NULL);
        check_text(answer.checks[2].url, "https://ci.example.com/2", "an address elsewhere");
    }
    release(&answer);
}

#define DESCRIBED(context, status, description) \
    "{\"status\":\"" status "\",\"context\":\"" context "\",\"description\":\"" description "\"}"

/** Gitea before 1.25 and Forgejo to 11.0 post a skipped job as a success and say otherwise in its description alone. */
static void a_success_described_as_skipped_is_skipped(void) {
    http_route routes[4] = {
        route(REPOSITORY_ROUTE, 200, LIVE), route("/version", 200, VERSION),
        route(STATUSES_PAGE("1"), 200,
              "{\"statuses\":[" DESCRIBED("CI / a (push)", "success", "Has been skipped") ","
              DESCRIBED("CI / b (push)", "success", "Skipped") "," DESCRIBED("CI / c (push)", "success", "Successful in 3s")
              "," DESCRIBED("CI / d (push)", "failure", "Has been skipped") "]}"),
        route(STATUSES_PAGE("2"), 200, NOTHING)};
    checks_answer answer = answered(routes, 4);
    CHECK(answer.status == NAULA_OK && answer.count == 4);
    expect(&answer, 0, "CI / a", 1, NAULA_CHECK_SKIPPED);
    expect(&answer, 1, "CI / b", 1, NAULA_CHECK_SKIPPED);
    expect(&answer, 2, "CI / c", 1, NAULA_CHECK_PASSED);
    expect(&answer, 3, "CI / d", 1, NAULA_CHECK_FAILED);
    release(&answer);
}

/**
 * Between the first two pages `late` fails and moves to the front unseen, which pushes `lint` onto the second page. Only a
 * list that stood still is answered.
 */
static void a_list_that_moved_between_two_pages_is_read_again(void) {
    http_route routes[6] = {
        route(REPOSITORY_ROUTE, 200, LIVE), route("/version", 200, VERSION),
        route(STATUSES_PAGE("1"), 200, "{\"statuses\":[" STATUS("lint (push)", "success", "") "]}"),
        route(STATUSES_PAGE("1"), 200, "{\"statuses\":[" STATUS("late (push)", "failure", "") "]}"),
        route(STATUSES_PAGE("2"), 200, "{\"statuses\":[" STATUS("lint (push)", "success", "") "]}"),
        route(STATUSES_PAGE("3"), 200, NOTHING)};
    routes[2].answer_limit = 1;
    checks_answer answer = answered(routes, 6);
    CHECK(answer.status == NAULA_OK && answer.count == 2);
    expect(&answer, 0, "late", 1, NAULA_CHECK_FAILED);
    expect(&answer, 1, "lint", 1, NAULA_CHECK_PASSED);
    release(&answer);
    routes[2].answer_limit = 0;
    answer = answered(routes, 6);
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "checks_moving", "a list that never stands still");
    release(&answer);
}

/** The host answers an empty list alike for a commit without checks and for one it does not hold. */
static void no_checks_are_told_from_no_commit(void) {
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, LIVE), route("/version", 200, VERSION),
                            route(STATUSES_PAGE("1"), 200, NOTHING), route(COMMIT_ROUTE, 200, FOUND_COMMIT)};
    checks_answer answer = answered(routes, 4);
    CHECK(answer.status == NAULA_OK && answer.count == 0);
    release(&answer);
    routes[3] = route(COMMIT_ROUTE, 404, NOT_FOUND_BODY);
    answer = answered(routes, 4);
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "missing_commit_or_ref", "a commit the repository does not hold");
    release(&answer);
    answer = answered(&routes[1], 1);
    CHECK(answer.status == NAULA_NOT_FOUND);
    release(&answer);
}

static void what_cannot_be_read_is_refused_whole(void) {
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, LIVE), route("/version", 200, VERSION),
                            route(STATUSES_PAGE("1"), 200, "{\"statuses\":[" STATUS("a (push)", "success", "") "]}"),
                            route(STATUSES_PAGE("2"), 403, "{}")};
    routes[3].extra_headers = "X-RateLimit-Remaining: 10\r\n";
    checks_answer answer = answered(routes, 4);
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "forbidden", "a second page the token may not read");
    release(&answer);
    static const char *const malformed[] = {"[]", "{\"statuses\":[{\"status\":\"success\"}]}",
                                            "{\"statuses\":[{\"context\":\"a\"}]}", "{\"statuses\":7}"};
    for (size_t at = 0; at < sizeof malformed / sizeof malformed[0]; at++) {
        routes[2] = route(STATUSES_PAGE("1"), 200, malformed[at]);
        answer = answered(routes, 4);
        CHECK(answer.status == NAULA_MALFORMED);
        check_text(answer.refusal.code, "malformed_answer", malformed[at]);
        release(&answer);
    }
    answer = ask(naula_provider_gitea(), "792bbb7");
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "invalid_request", "a shortened commit");
    release(&answer);
}

static void running_a_check_again_is_unsupported(void) {
    const naula_provider *providers[] = {naula_provider_gitea(), naula_provider_forgejo(), naula_provider_web()};
    for (size_t at = 0; at < sizeof providers / sizeof providers[0]; at++) {
        const naula_provider *provider = providers[at];
        naula_refusal refusal = fresh_refusal();
        uint32_t supported = 0;
        int anonymous = 0;
        CHECK(provider->describe(provider->context, &supported, &anonymous) == NAULA_OK);
        CHECK(!(supported & NAULA_OP_RERUN) && naula_provider_offers_checks(provider));
        CHECK(!!(supported & NAULA_OP_READ_CHECKS) == (provider != naula_provider_web()));
        CHECK(provider->rerun(provider->context, HOST, NUMBER, 7, TOKEN_TEXT, &refusal) == NAULA_REFUSED);
        check_text(refusal.code, "unsupported_operation", provider->word);
    }
    checks_answer answer = ask(naula_provider_web(), COMMIT);
    check_text(answer.refusal.code, "unsupported_operation", "the web provider");
    release(&answer);
}

/** A dry run must not say a check was started where the host has no way to start one. */
static void a_rehearsed_rerun_is_unsupported_too(void) {
    naula_providers *providers = NULL;
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_providers_open(&providers) == NAULA_OK && naula_providers_rehearse(providers) == NAULA_OK);
    const naula_provider *provider = naula_providers_find(providers, "forgejo", &refusal);
    CHECK(provider->rerun(provider->context, HOST, NUMBER, 7, TOKEN_TEXT, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "unsupported_operation", "a rehearsed rerun");
    naula_providers_close(providers);
}

/** Fails every allocation of one read in turn; `count` is how many checks the read answers when none fails. */
static void fail_every_allocation(const http_route *routes, size_t route_count, size_t count) {
    http_fixture *server = serve(routes, route_count);
    naula_memory_fail_at(0);
    checks_answer answer = ask(naula_provider_forgejo(), COMMIT);
    CHECK(answer.status == NAULA_OK && answer.count == count);
    release(&answer);
    uint64_t attempts = naula_memory_attempts();
    CHECK(attempts > 0);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        uint64_t live = naula_memory_live_blocks();
        naula_memory_fail_at(attempt);
        answer = ask(naula_provider_forgejo(), COMMIT);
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

static void out_of_memory_at_any_allocation_leaves_nothing(void) {
    http_route routes[5] = {route(REPOSITORY_ROUTE, 200, LIVE), route("/version", 200, VERSION),
                            route(STATUSES_PAGE("1"), 200,
                                  "{\"statuses\":[" STATUS("a (push)", "success", "/runs/1") "]}"),
                            route(STATUSES_PAGE("2"), 200, NOTHING), route(COMMIT_ROUTE, 200, FOUND_COMMIT)};
    fail_every_allocation(routes, 5, 1);
    routes[2] = route(STATUSES_PAGE("1"), 200, NOTHING);
    fail_every_allocation(routes, 5, 0);
}

int main(void) {
    naula_json_use_allocator();
    download_allow_plain_http(1);
    each_context_is_one_check_on_every_page();
    a_success_described_as_skipped_is_skipped();
    a_list_that_moved_between_two_pages_is_read_again();
    no_checks_are_told_from_no_commit();
    what_cannot_be_read_is_refused_whole();
    running_a_check_again_is_unsupported();
    a_rehearsed_rerun_is_unsupported_too();
    out_of_memory_at_any_allocation_leaves_nothing();
    return check_summary("provider_gitea_checks_test");
}
