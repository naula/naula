#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "http_fixture.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "provider_gitea_hooks.h"
#include "forge_hooks.h"
#include "hooks.h"
#include "memory_testing.h"
#include "naula/json.h"

#ifndef NAULA_FORGEJO_FIXTURES
#error "NAULA_FORGEJO_FIXTURES names test/fixtures/forgejo"
#endif

#define HOST "codeberg.org"
#define NUMBER 16490u
#define COMMIT "28cde84643972ecdacd43a1a4c95bf52d017101f"
#define TOKEN_TEXT "not-a-real-token"
#define NOT_FOUND_BODY "{\"message\":\"The target couldn't be found.\",\"errors\":[]}"
#define REPOSITORY_ROUTE "/repositories/16490"
#define PREFIX "/repos/Codeberg/pages-server"
#define COMMITS_NOT_IN_MAIN PREFIX "/commits?sha=" COMMIT "&not=main&limit=1&stat=false&verification=false&files=false"
#define COMMIT_ROUTE PREFIX "/git/commits/" COMMIT "?stat=false&verification=false&files=false"
#define RAW_ROUTE PREFIX "/raw/README.md?ref=main"
#define VERSION_ROUTE "/version"
#define CODEBERG_VERSION "{\"version\":\"17.0.0-121-39320c0+gitea-1.22.0\"}"

static char *load(const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", NAULA_FORGEJO_FIXTURES, name);
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    if (file == NULL) {
        return NULL;
    }
    char *text = naula_memory_allocate(65536);
    size_t length = fread(text, 1, 65535, file);
    text[length] = '\0';
    fclose(file);
    return text;
}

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

static naula_commit fresh_commit(void) {
    naula_commit commit;
    memset(&commit, 0, sizeof commit);
    commit.size = sizeof commit;
    return commit;
}

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static naula_repository fresh_repository(void) {
    naula_repository repository;
    memset(&repository, 0, sizeof repository);
    repository.size = sizeof repository;
    return repository;
}

static const naula_provider *gitea(void) {
    return naula_provider_gitea();
}

static naula_status lookup_at(const char *host, uint64_t number, const char *token, naula_repository *out,
                              naula_refusal *refusal) {
    return gitea()->lookup(gitea()->context, host, number, token, out, refusal);
}

static naula_status lookup(uint64_t number, const char *token, naula_repository *out, naula_refusal *refusal) {
    return lookup_at(HOST, number, token, out, refusal);
}

static naula_status contains(const char *ref, int *contained, naula_refusal *refusal) {
    return gitea()->contains(gitea()->context, HOST, NUMBER, ref, COMMIT, NULL, contained, refusal);
}

static void lookup_reads_a_repository_with_its_etag(void) {
    char *body = load("repository.json");
    http_route routes[1] = {route(REPOSITORY_ROUTE, 200, body)};
    routes[0].etag = "W/\"abc\"";
    http_fixture *server = serve(routes, 1);
    naula_repository repository = fresh_repository();
    naula_refusal refusal = fresh_refusal();
    CHECK(lookup(NUMBER, NULL, &repository, &refusal) == NAULA_OK);
    CHECK(repository.number == NUMBER && repository.archived == 0 && repository.fork_parent == 0);
    check_text(repository.account, "Codeberg", "account");
    check_text(repository.name, "pages-server", "name");
    check_text(repository.default_branch, "main", "default branch");
    check_text(repository.clone_url, "https://codeberg.org/Codeberg/pages-server.git", "clone url");
    check_text(repository.etag, "W/\"abc\"", "etag");
    naula_repository_release(&repository);
    naula_memory_release(finish(server));
    naula_memory_release(body);
}

static void a_lookup_without_a_token_names_the_fix(void) {
    http_route routes[1] = {route(REPOSITORY_ROUTE, 401, "{\"message\":\"token is required\"}")};
    http_fixture *server = serve(routes, 1);
    naula_repository repository = fresh_repository();
    naula_refusal refusal = fresh_refusal();
    CHECK(lookup(NUMBER, NULL, &repository, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "token_needed", "refusal code");
    CHECK(refusal.fix != NULL && strstr(refusal.fix, "token") != NULL);
    naula_memory_release(finish(server));
}

static void a_lookup_that_names_no_host_is_refused_with_the_fix(void) {
    naula_repository repository = fresh_repository();
    naula_refusal refusal = fresh_refusal();
    CHECK(lookup_at(NULL, NUMBER, NULL, &repository, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "host_needed", "no host");
    CHECK(refusal.fix != NULL && strstr(refusal.fix, "gitea@") != NULL);
    CHECK(lookup_at("", NUMBER, NULL, &repository, &refusal) == NAULA_REFUSED);
    CHECK(lookup_at("bad host", NUMBER, NULL, &repository, &refusal) == NAULA_REFUSED);
}

static void lookup_compares_the_echoed_number(void) {
    char *body = load("repository.json");
    http_route routes[1] = {route("/repositories/60", 200, body)};
    http_fixture *server = serve(routes, 1);
    naula_repository repository = fresh_repository();
    naula_refusal refusal = fresh_refusal();
    CHECK(lookup(60, NULL, &repository, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "number_mismatch", "refusal code");
    CHECK(repository.name == NULL && repository.account == NULL);
    naula_memory_release(finish(server));
    naula_memory_release(body);
}

static void lookup_reads_the_fork_parent(void) {
    const char fork[] = "{\"id\":77,\"name\":\"tea\",\"owner\":{\"login\":\"o\"},\"parent\":{\"id\":60}}";
    http_route routes[1] = {route("/repositories/77", 200, fork)};
    http_fixture *server = serve(routes, 1);
    naula_repository repository = fresh_repository();
    naula_refusal refusal = fresh_refusal();
    CHECK(lookup(77, NULL, &repository, &refusal) == NAULA_OK);
    CHECK(repository.fork_parent == 60);
    naula_repository_release(&repository);
    naula_memory_release(finish(server));
}

static void each_failure_status_is_its_own_answer_and_only_404_is_not_found(void) {
    const int statuses[] = {404, 403, 429, 401, 500};
    const naula_status answers[] = {NAULA_NOT_FOUND, NAULA_REFUSED, NAULA_REFUSED, NAULA_REFUSED, NAULA_REFUSED};
    const char *const codes[] = {"not_found", "forbidden_or_rate_limited", "rate_limited", "token_needed",
                                 "unexpected_status"};
    for (size_t index = 0; index < 5; index++) {
        http_route routes[1] = {route(REPOSITORY_ROUTE, statuses[index], "{}")};
        http_fixture *server = serve(routes, 1);
        naula_repository repository = fresh_repository();
        naula_refusal refusal = fresh_refusal();
        CHECK(lookup(NUMBER, NULL, &repository, &refusal) == answers[index]);
        check_text(refusal.code, codes[index], "status refusal");
        naula_memory_release(finish(server));
    }
}

static void a_timeout_is_timed_out_not_not_found(void) {
    char *body = load("repository.json");
    http_route routes[1] = {route(REPOSITORY_ROUTE, 200, body)};
    routes[0].stall_milliseconds = 1500;
    http_fixture *server = serve(routes, 1);
    naula_forge_use_deadline(300);
    naula_repository repository = fresh_repository();
    naula_refusal refusal = fresh_refusal();
    CHECK(lookup(NUMBER, NULL, &repository, &refusal) == NAULA_TIMED_OUT);
    CHECK(refusal.fix != NULL);
    naula_forge_use_deadline(0);
    naula_memory_release(finish(server));
    naula_memory_release(body);
}

static void the_token_is_sent_only_when_given_and_never_repeated(void) {
    http_route routes[1] = {route(REPOSITORY_ROUTE, 403, "{}")};
    http_fixture *server = serve(routes, 1);
    naula_repository repository = fresh_repository();
    naula_refusal refusal = fresh_refusal();
    CHECK(lookup(NUMBER, NULL, &repository, &refusal) == NAULA_REFUSED);
    CHECK(lookup(NUMBER, TOKEN_TEXT, &repository, &refusal) == NAULA_REFUSED);
    CHECK(strstr(refusal.detail, TOKEN_TEXT) == NULL && (refusal.fix == NULL || strstr(refusal.fix, TOKEN_TEXT) == NULL));
    char *log = finish(server);
    CHECK(log != NULL);
    if (log != NULL) {
        const char *second = strstr(log, "GET " REPOSITORY_ROUTE);
        second = second == NULL ? NULL : strstr(second + 1, "GET " REPOSITORY_ROUTE);
        CHECK(second != NULL && strstr(second, "token " TOKEN_TEXT) != NULL);
        CHECK(strstr(log, TOKEN_TEXT) == strstr(second, TOKEN_TEXT));
    }
    naula_memory_release(log);
    refusal = fresh_refusal();
    CHECK(lookup(NUMBER, "has a space", &repository, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "invalid_token", "unusable token");
}

static void every_call_sends_the_accept_header(void) {
    char *body = load("repository.json");
    http_route routes[1] = {route(REPOSITORY_ROUTE, 200, body)};
    http_fixture *server = serve(routes, 1);
    naula_repository repository = fresh_repository();
    naula_refusal refusal = fresh_refusal();
    CHECK(lookup(NUMBER, NULL, &repository, &refusal) == NAULA_OK);
    naula_repository_release(&repository);
    char *log = finish(server);
    CHECK(log != NULL && strstr(log, "Accept: application/json") != NULL);
    naula_memory_release(log);
    naula_memory_release(body);
}

static void find_reads_the_number_and_answers_zero_for_a_missing_or_renamed_name(void) {
    char *body = load("repository.json");
    char location[160];
    http_route routes[4] = {route(PREFIX, 200, body), route("/repos/Codeberg/gone", 404, NOT_FOUND_BODY),
                            route("/repos/Codeberg/old-name", 301, ""), route("/repos/CODEBERG/PAGES-SERVER", 200, body)};
    routes[2].extra_headers = location;
    http_fixture *server = serve(routes, 4);
    snprintf(location, sizeof location, "Location: http://127.0.0.1:%u" PREFIX "\r\n",
             (unsigned)http_fixture_port(server));
    naula_refusal refusal = fresh_refusal();
    uint64_t number = 5;
    CHECK(gitea()->find(gitea()->context, HOST, "Codeberg", "pages-server", NULL, &number, &refusal) == NAULA_OK);
    CHECK(number == NUMBER);
    CHECK(gitea()->find(gitea()->context, HOST, "Codeberg", "gone", NULL, &number, &refusal) == NAULA_OK);
    CHECK(number == 0);
    CHECK(gitea()->find(gitea()->context, HOST, "Codeberg", "old-name", NULL, &number, &refusal) == NAULA_OK);
    CHECK(number == 0);
    CHECK(gitea()->find(gitea()->context, HOST, "CODEBERG", "PAGES-SERVER", NULL, &number, &refusal) == NAULA_OK);
    CHECK(number == NUMBER);
    CHECK(gitea()->find(gitea()->context, HOST, "Codeberg", "../x", NULL, &number, &refusal) == NAULA_REFUSED);
    naula_memory_release(finish(server));
    naula_memory_release(body);
}

static void read_file_reads_the_raw_bytes_and_reverifies_the_number(void) {
    char *body = load("repository.json");
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(RAW_ROUTE, 200, "# Pages\n\x01\x02"), route(REPOSITORY_ROUTE, 404, NOT_FOUND_BODY)};
    routes[0].answer_limit = 1;
    routes[2].body_length = 10;
    http_fixture *server = serve(routes, 4);
    naula_refusal refusal = fresh_refusal();
    uint8_t *bytes = NULL;
    size_t length = 0;
    CHECK(gitea()->read_file(gitea()->context, HOST, NUMBER, "main", "README.md", NULL, &bytes, &length, &refusal) ==
          NAULA_NOT_FOUND);
    CHECK(bytes == NULL && length == 0);
    naula_memory_release(finish(server));
    routes[0].answer_limit = 0;
    server = serve(routes, 3);
    CHECK(gitea()->read_file(gitea()->context, HOST, NUMBER, "main", "README.md", NULL, &bytes, &length, &refusal) ==
          NAULA_OK);
    CHECK(length == 10 && memcmp(bytes, "# Pages\n\x01\x02", 10) == 0);
    naula_memory_release(bytes);
    naula_memory_release(finish(server));
    naula_memory_release(body);
}

static void read_file_refuses_bytes_from_a_repository_renamed_during_the_read(void) {
    char *body = load("repository.json");
    const char other[] = "{\"id\":16490,\"name\":\"other-name\",\"owner\":{\"login\":\"Codeberg\"}}";
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(RAW_ROUTE, 200, "bytes"), route(REPOSITORY_ROUTE, 200, other)};
    routes[0].answer_limit = 1;
    http_fixture *server = serve(routes, 4);
    naula_refusal refusal = fresh_refusal();
    uint8_t *bytes = NULL;
    size_t length = 0;
    CHECK(gitea()->read_file(gitea()->context, HOST, NUMBER, "main", "README.md", NULL, &bytes, &length, &refusal) ==
          NAULA_REFUSED);
    check_text(refusal.code, "repository_changed", "renamed during the read");
    CHECK(bytes == NULL && length == 0);
    naula_memory_release(finish(server));
    naula_memory_release(body);
}

static void a_missing_file_ref_or_commit_in_a_live_repository_is_not_not_found(void) {
    char *body = load("repository.json");
    http_route routes[5] = {route(PREFIX "/raw/nope?ref=main", 404, NOT_FOUND_BODY),
                            route(PREFIX "/raw/README.md?ref=nobranch", 404, NOT_FOUND_BODY),
                            route(COMMIT_ROUTE, 404, NOT_FOUND_BODY), route(REPOSITORY_ROUTE, 200, body),
                            route(VERSION_ROUTE, 200, CODEBERG_VERSION)};
    http_fixture *server = serve(routes, 5);
    naula_refusal refusal = fresh_refusal();
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_commit found = fresh_commit();
    CHECK(gitea()->read_file(gitea()->context, HOST, NUMBER, "main", "nope", NULL, &bytes, &length, &refusal) ==
          NAULA_REFUSED);
    check_text(refusal.code, "missing_file_or_ref", "missing file");
    CHECK(gitea()->read_file(gitea()->context, HOST, NUMBER, "nobranch", "README.md", NULL, &bytes, &length, &refusal) ==
          NAULA_REFUSED);
    check_text(refusal.code, "missing_file_or_ref", "unknown ref");
    CHECK(gitea()->commit(gitea()->context, HOST, NUMBER, COMMIT, NULL, &found, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "missing_commit_or_ref", "unknown commit");
    naula_memory_release(finish(server));
    naula_memory_release(body);
}

static void contains_is_yes_when_the_commit_holds_nothing_the_branch_lacks(void) {
    char *repository = load("repository.json");
    char *contained_body = load("commits_contained.json");
    http_route routes[3] = {route(REPOSITORY_ROUTE, 200, repository), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(COMMITS_NOT_IN_MAIN, 200, contained_body)};
    http_fixture *server = serve(routes, 3);
    naula_refusal refusal = fresh_refusal();
    int contained = 0;
    CHECK(contains("main", &contained, &refusal) == NAULA_OK && contained == 1);
    char *log = finish(server);
    CHECK(log != NULL && strstr(log, "/compare/") == NULL && strstr(log, "GET " COMMITS_NOT_IN_MAIN) != NULL);
    naula_memory_release(log);
    naula_memory_release(contained_body);
    naula_memory_release(repository);
}

static void contains_is_no_for_a_diverged_or_an_unrelated_commit(void) {
    const char *const fixtures[] = {"commits_diverged.json", "commits_unrelated.json"};
    char *repository = load("repository.json");
    for (size_t index = 0; index < 2; index++) {
        char *body = load(fixtures[index]);
        http_route routes[3] = {route(REPOSITORY_ROUTE, 200, repository), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                                route(COMMITS_NOT_IN_MAIN, 200, body)};
        http_fixture *server = serve(routes, 3);
        naula_refusal refusal = fresh_refusal();
        int contained = 1;
        CHECK(contains("main", &contained, &refusal) == NAULA_OK && contained == 0);
        naula_memory_release(finish(server));
        naula_memory_release(body);
    }
    naula_memory_release(repository);
}

static void contains_refuses_what_a_live_repository_does_not_know_and_is_not_found_once_it_is_gone(void) {
    char *repository = load("repository.json");
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, repository), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(COMMITS_NOT_IN_MAIN, 404, "null"), route(REPOSITORY_ROUTE, 404, NOT_FOUND_BODY)};
    http_fixture *server = serve(routes, 3);
    naula_refusal refusal = fresh_refusal();
    int contained = 1;
    CHECK(contains("main", &contained, &refusal) == NAULA_REFUSED && contained == 0);
    check_text(refusal.code, "missing_commit_or_ref", "unknown commit");
    naula_memory_release(finish(server));
    routes[2] = route(COMMITS_NOT_IN_MAIN, 500, "{\"message\":\"\",\"url\":\"https://codeberg.org/api/swagger\"}");
    server = serve(routes, 3);
    contained = 1;
    CHECK(contains("main", &contained, &refusal) == NAULA_REFUSED && contained == 0);
    check_text(refusal.code, "unexpected_status", "unknown ref");
    naula_memory_release(finish(server));
    routes[0].answer_limit = 1;
    routes[2] = route(COMMITS_NOT_IN_MAIN, 404, "null");
    server = serve(routes, 4);
    contained = 1;
    CHECK(contains("main", &contained, &refusal) == NAULA_NOT_FOUND && contained == 0);
    naula_memory_release(finish(server));
    naula_memory_release(repository);
}

static void contains_refuses_a_commit_that_is_not_hex_or_a_ref_that_reads_as_an_option(void) {
    naula_refusal refusal = fresh_refusal();
    int contained = 1;
    CHECK(gitea()->contains(gitea()->context, HOST, NUMBER, "main", "not-hex", NULL, &contained, &refusal) ==
          NAULA_REFUSED);
    CHECK(contained == 0);
    contained = 1;
    CHECK(contains("--all", &contained, &refusal) == NAULA_REFUSED && contained == 0);
    check_text(refusal.code, "invalid_request", "ref read as an option");
}

static naula_status version_answer(const char *body, int status, naula_refusal *refusal, char **log) {
    char *repository = load("repository.json");
    char *contained_body = load("commits_contained.json");
    http_route routes[3] = {route(REPOSITORY_ROUTE, 200, repository), route(VERSION_ROUTE, status, body),
                            route(COMMITS_NOT_IN_MAIN, 200, contained_body)};
    http_fixture *server = serve(routes, 3);
    int contained = 0;
    naula_status answer = contains("main", &contained, refusal);
    *log = finish(server);
    naula_memory_release(contained_body);
    naula_memory_release(repository);
    return answer;
}

static void a_host_older_than_gitea_1_20_is_refused_before_any_call_it_would_misread(void) {
    const char *const too_old[] = {"{\"version\":\"1.19.4\"}", "{\"version\":\"1.19.4+dev-3-gabc\"}",
                                   "{\"version\":\"1.18.5-0\"}", "{\"version\":\"11.0.0+gitea-1.19.0\"}"};
    for (size_t index = 0; index < 4; index++) {
        naula_refusal refusal = fresh_refusal();
        char *log = NULL;
        CHECK(version_answer(too_old[index], 200, &refusal, &log) == NAULA_REFUSED);
        check_text(refusal.code, "unsupported_operation", too_old[index]);
        CHECK(refusal.fix != NULL && strstr(refusal.fix, "1.20") != NULL);
        CHECK(log != NULL && strstr(log, "/commits?") == NULL);
        naula_memory_release(log);
    }
    naula_refusal refusal = fresh_refusal();
    char *log = NULL;
    CHECK(version_answer(NOT_FOUND_BODY, 404, &refusal, &log) == NAULA_REFUSED);
    check_text(refusal.code, "unsupported_operation", "no version endpoint");
    naula_memory_release(log);
    CHECK(version_answer("{\"version\":\"unknown\"}", 200, &refusal, &log) == NAULA_MALFORMED);
    naula_memory_release(log);
}

static void gitea_1_20_and_later_and_every_forgejo_scheme_on_it_are_accepted(void) {
    const char *const recent[] = {"{\"version\":\"1.20.0\"}", "{\"version\":\"1.22.3\"}",
                                  "{\"version\":\"1.23.0+dev-12-gabcdef0\"}", "{\"version\":\"1.21.11-1\"}",
                                  "{\"version\":\"7.0.0+gitea-1.22.0\"}", "{\"version\":\"2.0.0\"}", CODEBERG_VERSION};
    for (size_t index = 0; index < 7; index++) {
        naula_refusal refusal = fresh_refusal();
        char *log = NULL;
        CHECK(version_answer(recent[index], 200, &refusal, &log) == NAULA_OK);
        naula_memory_release(log);
    }
}

static void the_version_is_checked_after_the_lookup(void) {
    http_route routes[2] = {route(REPOSITORY_ROUTE, 401, "{\"message\":\"token is required\"}"),
                            route(VERSION_ROUTE, 200, "{\"version\":\"1.19.4\"}")};
    http_fixture *server = serve(routes, 2);
    naula_refusal refusal = fresh_refusal();
    int contained = 1;
    naula_commit found = fresh_commit();
    CHECK(contains("main", &contained, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "token_needed", "an old host that wants a token");
    CHECK(gitea()->commit(gitea()->context, HOST, NUMBER, COMMIT, NULL, &found, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "token_needed", "commit on an old host that wants a token");
    naula_memory_release(finish(server));
    routes[0] = route(REPOSITORY_ROUTE, 404, NOT_FOUND_BODY);
    server = serve(routes, 2);
    CHECK(contains("main", &contained, &refusal) == NAULA_NOT_FOUND && contained == 0);
    CHECK(gitea()->commit(gitea()->context, HOST, NUMBER, COMMIT, NULL, &found, &refusal) == NAULA_NOT_FOUND);
    char *log = finish(server);
    CHECK(log != NULL && strstr(log, "GET " VERSION_ROUTE " ") == NULL);
    naula_memory_release(log);
}

static void read_file_and_commit_check_the_version_too(void) {
    char *repository = load("repository.json");
    http_route routes[2] = {route(REPOSITORY_ROUTE, 200, repository),
                            route(VERSION_ROUTE, 200, "{\"version\":\"1.19.4\"}")};
    http_fixture *server = serve(routes, 2);
    naula_refusal refusal = fresh_refusal();
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_commit found = fresh_commit();
    CHECK(gitea()->read_file(gitea()->context, HOST, NUMBER, "main", "README.md", NULL, &bytes, &length, &refusal) ==
          NAULA_REFUSED);
    check_text(refusal.code, "unsupported_operation", "read_file on an old host");
    CHECK(gitea()->commit(gitea()->context, HOST, NUMBER, COMMIT, NULL, &found, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "unsupported_operation", "commit on an old host");
    naula_memory_release(finish(server));
    naula_memory_release(repository);
}

static void commit_reads_its_id_and_first_parent(void) {
    char *repository = load("repository.json");
    char *commit = load("commit.json");
    const char root[] = "{\"sha\":\"" COMMIT "\",\"parents\":[]}";
    http_route routes[3] = {route(REPOSITORY_ROUTE, 200, repository), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(COMMIT_ROUTE, 200, commit)};
    http_fixture *server = serve(routes, 3);
    naula_refusal refusal = fresh_refusal();
    naula_commit found = fresh_commit();
    CHECK(gitea()->commit(gitea()->context, HOST, NUMBER, COMMIT, NULL, &found, &refusal) == NAULA_OK);
    CHECK(found.parent_count == 1 && found.first_parent[0] != '\0');
    check_text(found.id, COMMIT, "the commit");
    naula_memory_release(finish(server));
    routes[2] = route(COMMIT_ROUTE, 200, root);
    server = serve(routes, 3);
    found = fresh_commit();
    CHECK(gitea()->commit(gitea()->context, HOST, NUMBER, COMMIT, NULL, &found, &refusal) == NAULA_OK);
    CHECK(found.parent_count == 0 && found.first_parent[0] == '\0');
    naula_memory_release(finish(server));
    naula_memory_release(commit);
    naula_memory_release(repository);
}

static void list_repos_reads_pages_until_an_empty_one(void) {
    char *repository = load("repository.json");
    char first_page[4096];
    snprintf(first_page, sizeof first_page, "[%s]", repository);
    http_route routes[2] = {route("/orgs/Codeberg/repos?limit=50&page=1", 200, first_page),
                            route("/orgs/Codeberg/repos?limit=50&page=2", 200, "[]")};
    http_fixture *server = serve(routes, 2);
    naula_refusal refusal = fresh_refusal();
    naula_repository *repositories = NULL;
    size_t count = 0;
    CHECK(gitea()->list_repos(gitea()->context, HOST, "Codeberg", NULL, &repositories, &count, &refusal) == NAULA_OK);
    CHECK(count == 1 && repositories != NULL && repositories[0].number == NUMBER);
    naula_repository_list_release(repositories, count);
    naula_memory_release(finish(server));
    naula_memory_release(repository);
}

static void list_repos_falls_back_to_a_user_and_answers_not_found_for_neither(void) {
    http_route routes[2] = {route("/orgs/nobody/repos?limit=50&page=1", 404, NOT_FOUND_BODY),
                            route("/users/nobody/repos?limit=50&page=1", 200, "[]")};
    http_fixture *server = serve(routes, 2);
    naula_refusal refusal = fresh_refusal();
    naula_repository *repositories = NULL;
    size_t count = 7;
    CHECK(gitea()->list_repos(gitea()->context, HOST, "nobody", NULL, &repositories, &count, &refusal) == NAULA_OK);
    CHECK(count == 0 && repositories == NULL);
    naula_memory_release(finish(server));
    routes[1] = route("/users/nobody/repos?limit=50&page=1", 404, NOT_FOUND_BODY);
    server = serve(routes, 2);
    CHECK(gitea()->list_repos(gitea()->context, HOST, "nobody", NULL, &repositories, &count, &refusal) ==
          NAULA_NOT_FOUND);
    naula_memory_release(finish(server));
}

static void describe_names_the_supported_operations(void) {
    const naula_provider *words[] = {naula_provider_gitea(), naula_provider_forgejo()};
    const char *const names[] = {"gitea", "forgejo"};
    for (size_t index = 0; index < 2; index++) {
        uint32_t supported = 0;
        int anonymous = 1;
        check_text(words[index]->word, names[index], "word");
        CHECK(words[index]->describe(words[index]->context, &supported, &anonymous) == NAULA_OK);
        CHECK((supported & NAULA_OP_CONTAINS) != 0 && (supported & NAULA_OP_COMMIT) != 0);
        CHECK((supported & NAULA_OP_RELEASE_INDEX) != 0 && anonymous == 0);
    }
}

#define RELEASE_LATEST_ROUTE PREFIX "/releases/latest"
#define INDEX_ASSET "forgejo-17.0.2-linux-amd64.sha256"
#define ATTACHMENT_ROUTE "/attachments/92e3c606-69a4-4c32-94fe-c28942633339"
#define INDEX_URL "https://codeberg.org/forgejo/forgejo/releases/download/v17.0.2/forgejo-17.0.2-linux-amd64.sha256"
#define INDEX_BYTES "{\"items\":{}}\n"
#define OLD_VERSION "{\"version\":\"1.19.4\"}"

static naula_release_index fresh_index(void) {
    naula_release_index index;
    memset(&index, 0, sizeof index);
    index.size = sizeof index;
    return index;
}

static naula_status release_index(const char *tag, const char *asset, naula_release_index *out,
                                  naula_refusal *refusal) {
    return gitea()->release_index(gitea()->context, HOST, NUMBER, tag, asset, TOKEN_TEXT, out, refusal);
}

static void release_index_reads_by_the_looked_up_names_after_the_version(void) {
    char *body = load("repository.json");
    char *release = load("release.json");
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(RELEASE_LATEST_ROUTE, 200, release), route(ATTACHMENT_ROUTE, 200, INDEX_BYTES)};
    http_fixture *server = serve(routes, 4);
    naula_release_index index = fresh_index();
    naula_refusal refusal = fresh_refusal();
    CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_OK);
    CHECK(index.length == strlen(INDEX_BYTES) && index.bytes != NULL &&
          memcmp(index.bytes, INDEX_BYTES, index.length) == 0);
    check_text(index.url, INDEX_URL, "the address the release offers the index at");
    naula_release_index_release(&index);
    char *log = finish(server);
    const char *lookup_request = log == NULL ? NULL : strstr(log, "GET " REPOSITORY_ROUTE);
    const char *version_request = log == NULL ? NULL : strstr(log, "GET " VERSION_ROUTE);
    const char *release_request = log == NULL ? NULL : strstr(log, "GET " RELEASE_LATEST_ROUTE);
    const char *attachment_request = log == NULL ? NULL : strstr(log, "GET " ATTACHMENT_ROUTE);
    CHECK(lookup_request != NULL && version_request != NULL && release_request != NULL && attachment_request != NULL);
    CHECK(lookup_request < version_request && version_request < release_request && release_request < attachment_request);
    CHECK(attachment_request != NULL && strstr(attachment_request, "GET " REPOSITORY_ROUTE) != NULL);
    naula_memory_release(log);
    naula_memory_release(release);
    naula_memory_release(body);
}

/**
 * Every allocation a release index read makes fails cleanly, the copies of each answer's body and etag among them: the
 * read answers out of memory, hands back nothing and leaves no block behind, though its caller releases a reply only
 * once the fetch succeeded.
 */
static void release_index_out_of_memory_at_any_allocation_leaves_nothing(void) {
    char *body = load("repository.json");
    char *release = load("release.json");
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(RELEASE_LATEST_ROUTE, 200, release), route(ATTACHMENT_ROUTE, 200, INDEX_BYTES)};
    for (size_t at = 0; at < 4; at++) {
        routes[at].etag = "W/one";
    }
    http_fixture *server = serve(routes, 4);
    naula_release_index index = fresh_index();
    naula_refusal refusal = fresh_refusal();
    naula_memory_fail_at(0);
    CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_OK);
    naula_release_index_release(&index);
    uint64_t attempts = naula_memory_attempts();
    CHECK(attempts > 0);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        uint64_t live = naula_memory_live_blocks();
        index = fresh_index();
        naula_memory_fail_at(attempt);
        naula_status status = release_index(NULL, INDEX_ASSET, &index, &refusal);
        naula_memory_fail_at(0);
        if (status != NAULA_OUT_OF_MEMORY || index.bytes != NULL || naula_memory_live_blocks() != live) {
            fprintf(stderr, "a release index read failing allocation %llu answered %d and left %lld blocks\n",
                    (unsigned long long)attempt, (int)status,
                    (long long)naula_memory_live_blocks() - (long long)live);
            check_failures++;
        }
        naula_release_index_release(&index);
    }
    naula_memory_release(finish(server));
    naula_memory_release(release);
    naula_memory_release(body);
}

static void release_index_reads_the_attachment_from_the_web_root_beside_the_api(void) {
    char *body = load("repository.json");
    char *release = load("release.json");
    http_route routes[4] = {route("/api/v1" REPOSITORY_ROUTE, 200, body), route("/api/v1" VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route("/api/v1" RELEASE_LATEST_ROUTE, 200, release), route(ATTACHMENT_ROUTE, 200, INDEX_BYTES)};
    http_fixture *server = http_fixture_start(routes, 4);
    CHECK(server != NULL);
    char root[80];
    snprintf(root, sizeof root, "http://127.0.0.1:%u/api/v1", (unsigned)http_fixture_port(server));
    naula_gitea_use_api_root(root);
    naula_release_index index = fresh_index();
    naula_refusal refusal = fresh_refusal();
    CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_OK);
    CHECK(index.length == strlen(INDEX_BYTES));
    naula_release_index_release(&index);
    naula_memory_release(finish(server));
    naula_memory_release(release);
    naula_memory_release(body);
}

static void release_index_reads_a_tagged_release_and_refuses_an_old_host(void) {
    char *body = load("repository.json");
    char *release = load("release.json");
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(PREFIX "/releases/tags/v17%2F2", 200, release),
                            route(ATTACHMENT_ROUTE, 200, INDEX_BYTES)};
    http_fixture *server = serve(routes, 4);
    naula_release_index index = fresh_index();
    naula_refusal refusal = fresh_refusal();
    CHECK(release_index("v17/2", INDEX_ASSET, &index, &refusal) == NAULA_OK);
    naula_release_index_release(&index);
    naula_memory_release(finish(server));
    routes[1] = route(VERSION_ROUTE, 200, OLD_VERSION);
    server = serve(routes, 4);
    CHECK(release_index("v17/2", INDEX_ASSET, &index, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "unsupported_operation", "a host older than the minimum");
    char *log = finish(server);
    CHECK(log != NULL && strstr(log, "/releases/") == NULL);
    naula_memory_release(log);
    naula_memory_release(release);
    naula_memory_release(body);
}

static void release_index_refuses_a_missing_release_or_asset_of_a_live_repository(void) {
    char *body = load("repository.json");
    char *release = load("release.json");
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(RELEASE_LATEST_ROUTE, 404, NOT_FOUND_BODY), route(ATTACHMENT_ROUTE, 404, NOT_FOUND_BODY)};
    http_fixture *server = serve(routes, 4);
    naula_release_index index = fresh_index();
    naula_refusal refusal = fresh_refusal();
    CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "missing_release", "no release on a live repository");
    naula_memory_release(finish(server));

    http_route gone[4] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                          route(RELEASE_LATEST_ROUTE, 404, NOT_FOUND_BODY), route(REPOSITORY_ROUTE, 404, NOT_FOUND_BODY)};
    gone[0].answer_limit = 1;
    server = serve(gone, 4);
    CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_NOT_FOUND);
    naula_memory_release(finish(server));

    routes[2] = route(RELEASE_LATEST_ROUTE, 200, release);
    server = serve(routes, 4);
    refusal = fresh_refusal();
    CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "missing_index", "an asset gone from a live repository");
    refusal = fresh_refusal();
    CHECK(release_index(NULL, "weivel-index.json", &index, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "no_index_asset", "a release without the asset");
    CHECK(index.bytes == NULL && index.url == NULL);
    naula_memory_release(finish(server));
    naula_memory_release(release);
    naula_memory_release(body);
}

static void release_index_refuses_an_index_from_a_repository_renamed_during_the_read(void) {
    char *body = load("repository.json");
    char *release = load("release.json");
    const char other[] = "{\"id\":16490,\"name\":\"other-name\",\"owner\":{\"login\":\"Codeberg\"}}";
    http_route routes[5] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(RELEASE_LATEST_ROUTE, 200, release), route(ATTACHMENT_ROUTE, 200, INDEX_BYTES),
                            route(REPOSITORY_ROUTE, 200, other)};
    routes[0].answer_limit = 1;
    http_fixture *server = serve(routes, 5);
    naula_release_index index = fresh_index();
    naula_refusal refusal = fresh_refusal();
    CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repository_changed", "renamed during the read");
    CHECK(index.bytes == NULL && index.url == NULL && index.length == 0);
    naula_memory_release(finish(server));
    naula_memory_release(release);
    naula_memory_release(body);
}

static void release_index_empties_a_garbage_result_before_refusing_it(void) {
    const naula_provider *words[] = {naula_provider_gitea(), naula_provider_forgejo()};
    for (size_t at = 0; at < 2; at++) {
        naula_release_index index;
        memset(&index, 0xAB, sizeof index);
        index.size = sizeof index;
        naula_refusal refusal = fresh_refusal();
        CHECK(words[at]->release_index(words[at]->context, HOST, 0, NULL, INDEX_ASSET, TOKEN_TEXT, &index,
                                       &refusal) == NAULA_REFUSED);
        CHECK(index.bytes == NULL && index.url == NULL && index.length == 0);
        naula_release_index_release(&index);
    }
}

#define TWICE_NAMED_RELEASE                                                                                           \
    "{\"assets\":[{\"name\":\"" INDEX_ASSET "\",\"uuid\":\"00000000-0000-0000-0000-000000000000\"},"                 \
    "{\"name\":\"" INDEX_ASSET "\",\"uuid\":\"92e3c606-69a4-4c32-94fe-c28942633339\",\"browser_download_url\":\""   \
    INDEX_URL "\"}]}"

#define LAST_ASSETS_RELEASE                                                                                           \
    "{\"assets\":[],\"assets\":[{\"name\":\"" INDEX_ASSET "\",\"uuid\":\"92e3c606-69a4-4c32-94fe-c28942633339\","   \
    "\"browser_download_url\":\"" INDEX_URL "\"}]}"

static void release_index_takes_the_addressed_asset_and_the_last_value_of_a_member(void) {
    const char *const releases[] = {TWICE_NAMED_RELEASE, LAST_ASSETS_RELEASE};
    char *body = load("repository.json");
    for (size_t at = 0; at < 2; at++) {
        http_route routes[4] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                                route(RELEASE_LATEST_ROUTE, 200, releases[at]),
                                route(ATTACHMENT_ROUTE, 200, INDEX_BYTES)};
        http_fixture *server = serve(routes, 4);
        naula_release_index index = fresh_index();
        naula_refusal refusal = fresh_refusal();
        CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_OK);
        check_text(index.url, INDEX_URL, releases[at]);
        naula_release_index_release(&index);
        naula_memory_release(finish(server));
    }
    naula_memory_release(body);
}

#define INDEX_CAP (4u * 1024u * 1024u)

static void release_index_refuses_an_index_past_four_mebibytes(void) {
    char *body = load("repository.json");
    char *release = load("release.json");
    char *large = malloc(INDEX_CAP + 2);
    CHECK(large != NULL);
    if (large == NULL) {
        return;
    }
    memset(large, 'x', INDEX_CAP + 1);
    large[INDEX_CAP + 1] = '\0';
    http_route routes[4] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(RELEASE_LATEST_ROUTE, 200, release), route(ATTACHMENT_ROUTE, 200, large)};
    http_fixture *server = serve(routes, 4);
    naula_release_index index = fresh_index();
    naula_refusal refusal = fresh_refusal();
    CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "answer_too_large", "an index past the cap");
    CHECK(index.bytes == NULL && index.url == NULL);
    naula_memory_release(finish(server));
    large[INDEX_CAP] = '\0';
    routes[3] = route(ATTACHMENT_ROUTE, 200, large);
    server = serve(routes, 4);
    CHECK(release_index(NULL, INDEX_ASSET, &index, &refusal) == NAULA_OK);
    CHECK(index.length == INDEX_CAP);
    naula_release_index_release(&index);
    naula_memory_release(finish(server));
    free(large);
    naula_memory_release(release);
    naula_memory_release(body);
}

static void release_index_refuses_an_unusable_attachment_id_before_asking_for_it(void) {
    char *body = load("repository.json");
    const char release[] = "{\"assets\":[{\"name\":\"index.json\",\"uuid\":\"../../x\","
                           "\"browser_download_url\":\"https://codeberg.org/a\"}]}";
    http_route routes[3] = {route(REPOSITORY_ROUTE, 200, body), route(VERSION_ROUTE, 200, CODEBERG_VERSION),
                            route(RELEASE_LATEST_ROUTE, 200, release)};
    http_fixture *server = serve(routes, 3);
    naula_release_index index = fresh_index();
    naula_refusal refusal = fresh_refusal();
    CHECK(release_index(NULL, "index.json", &index, &refusal) == NAULA_MALFORMED);
    char *log = finish(server);
    CHECK(log != NULL && strstr(log, "/attachments/") == NULL && strstr(log, "GET /x") == NULL);
    naula_memory_release(log);
    naula_memory_release(body);
}

static void forgejo_answers_from_its_own_word_and_the_registry_holds_every_built_in(void) {
    http_route routes[1] = {route(REPOSITORY_ROUTE, 401, "{}")};
    http_fixture *server = serve(routes, 1);
    naula_repository repository = fresh_repository();
    naula_refusal refusal = fresh_refusal();
    const naula_provider *forgejo = naula_provider_forgejo();
    CHECK(forgejo->lookup(forgejo->context, HOST, NUMBER, NULL, &repository, &refusal) == NAULA_REFUSED);
    CHECK(strstr(refusal.detail, "Forgejo") != NULL && strstr(refusal.detail, "Gitea") == NULL);
    naula_memory_release(finish(server));
    naula_providers *providers = NULL;
    CHECK(naula_providers_open(&providers) == NAULA_OK);
    const char *const words[] = {"github", "gitea", "forgejo", "web"};
    for (size_t index = 0; index < 4; index++) {
        CHECK(naula_providers_find(providers, words[index], &refusal) != NULL);
    }
    naula_providers_close(providers);
}

int main(void) {
    naula_json_use_allocator();
    download_allow_plain_http(1);
    lookup_reads_a_repository_with_its_etag();
    a_lookup_without_a_token_names_the_fix();
    a_lookup_that_names_no_host_is_refused_with_the_fix();
    lookup_compares_the_echoed_number();
    lookup_reads_the_fork_parent();
    each_failure_status_is_its_own_answer_and_only_404_is_not_found();
    a_timeout_is_timed_out_not_not_found();
    the_token_is_sent_only_when_given_and_never_repeated();
    every_call_sends_the_accept_header();
    find_reads_the_number_and_answers_zero_for_a_missing_or_renamed_name();
    read_file_reads_the_raw_bytes_and_reverifies_the_number();
    read_file_refuses_bytes_from_a_repository_renamed_during_the_read();
    a_missing_file_ref_or_commit_in_a_live_repository_is_not_not_found();
    contains_is_yes_when_the_commit_holds_nothing_the_branch_lacks();
    contains_is_no_for_a_diverged_or_an_unrelated_commit();
    contains_refuses_what_a_live_repository_does_not_know_and_is_not_found_once_it_is_gone();
    contains_refuses_a_commit_that_is_not_hex_or_a_ref_that_reads_as_an_option();
    a_host_older_than_gitea_1_20_is_refused_before_any_call_it_would_misread();
    gitea_1_20_and_later_and_every_forgejo_scheme_on_it_are_accepted();
    the_version_is_checked_after_the_lookup();
    read_file_and_commit_check_the_version_too();
    commit_reads_its_id_and_first_parent();
    list_repos_reads_pages_until_an_empty_one();
    list_repos_falls_back_to_a_user_and_answers_not_found_for_neither();
    describe_names_the_supported_operations();
    release_index_reads_by_the_looked_up_names_after_the_version();
    release_index_out_of_memory_at_any_allocation_leaves_nothing();
    release_index_reads_the_attachment_from_the_web_root_beside_the_api();
    release_index_reads_a_tagged_release_and_refuses_an_old_host();
    release_index_refuses_a_missing_release_or_asset_of_a_live_repository();
    release_index_refuses_an_index_from_a_repository_renamed_during_the_read();
    release_index_refuses_an_unusable_attachment_id_before_asking_for_it();
    release_index_empties_a_garbage_result_before_refusing_it();
    release_index_takes_the_addressed_asset_and_the_last_value_of_a_member();
    release_index_refuses_an_index_past_four_mebibytes();
    forgejo_answers_from_its_own_word_and_the_registry_holds_every_built_in();
    return check_summary("provider_gitea_test");
}
