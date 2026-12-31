#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "hooks.h"
#include "http_fixture.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "provider_gitea_hooks.h"
#include "provider_github_hooks.h"

#define HOST "git.example"
#define ACCOUNT "spisor"
#define FIRST_NUMBER 100u
#define LARGEST_SIZE INT64_C(9223372036854774784)
#define BODY_SIZE 1024
#define FIRST_SHAPE_SIZE (offsetof(naula_repository, etag) + sizeof(char *))
#define GUARD 0xA5

#define UNREAD NAULA_FACT_UNREAD
#define ABSENT NAULA_FACT_ABSENT
#define STATED NAULA_FACT_STATED
#define UNKNOWN NAULA_VISIBILITY_UNKNOWN
#define PUBLIC NAULA_VISIBILITY_PUBLIC
#define PRIVATE NAULA_VISIBILITY_PRIVATE

typedef struct host_kind {
    const naula_provider *(*provider)(void);
    const char *list_route;
    const char *last_page_route;
    int is_gitea;
} host_kind;

static const host_kind hosts[] = {
    {naula_provider_github, "/orgs/" ACCOUNT "/repos?per_page=100&page=1", NULL, 0},
    {naula_provider_gitea, "/orgs/" ACCOUNT "/repos?limit=50&page=1", "/orgs/" ACCOUNT "/repos?limit=50&page=2", 1},
    {naula_provider_forgejo, "/orgs/" ACCOUNT "/repos?limit=50&page=1", "/orgs/" ACCOUNT "/repos?limit=50&page=2", 1},
};

#define HOST_COUNT (sizeof hosts / sizeof hosts[0])

/**
 * What a repository answer holding `member` says of `fact`: in a lookup of GitHub's, in one of Gitea's or Forgejo's, and in
 * a listing of any. `text` and `number` are the value where it is stated, the topics joined by commas.
 */
typedef struct fact_case {
    const char *member;
    naula_repository_fact fact;
    naula_fact_state on_github;
    naula_fact_state on_gitea;
    naula_fact_state listed;
    const char *text;
    int64_t number;
} fact_case;

static const fact_case cases[] = {
    {"\"description\":\"Gr\\u00fc\\u00dfe \\\"] = nil\\n\"", NAULA_FACT_DESCRIPTION, STATED, STATED, STATED,
     "Gr\xC3\xBC\xC3\x9F" "e \"] = nil\n", 0},
    {"\"description\":\"\"", NAULA_FACT_DESCRIPTION, ABSENT, ABSENT, ABSENT, NULL, 0},
    {"\"description\":null", NAULA_FACT_DESCRIPTION, ABSENT, ABSENT, ABSENT, NULL, 0},
    {"\"description\":7", NAULA_FACT_DESCRIPTION, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"description\":{\"a\":\"b\"}", NAULA_FACT_DESCRIPTION, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"other\":1", NAULA_FACT_DESCRIPTION, ABSENT, ABSENT, UNREAD, NULL, 0},
    {"\"language\":\"C++\"", NAULA_FACT_LANGUAGE, STATED, STATED, STATED, "C++", 0},
    {"\"language\":\"\"", NAULA_FACT_LANGUAGE, ABSENT, UNREAD, ABSENT, NULL, 0},
    {"\"language\":null", NAULA_FACT_LANGUAGE, ABSENT, UNREAD, ABSENT, NULL, 0},
    {"\"language\":false", NAULA_FACT_LANGUAGE, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"other\":1", NAULA_FACT_LANGUAGE, ABSENT, UNREAD, UNREAD, NULL, 0},
    {"\"fork\":true", NAULA_FACT_IS_FORK, STATED, STATED, STATED, NULL, 1},
    {"\"fork\":false", NAULA_FACT_IS_FORK, STATED, STATED, STATED, NULL, 0},
    {"\"fork\":null", NAULA_FACT_IS_FORK, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"fork\":\"true\"", NAULA_FACT_IS_FORK, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"other\":1", NAULA_FACT_IS_FORK, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"private\":true", NAULA_FACT_VISIBILITY, STATED, STATED, STATED, NULL, PRIVATE},
    {"\"private\":false,\"internal\":false", NAULA_FACT_VISIBILITY, STATED, STATED, STATED, NULL, PUBLIC},
    {"\"private\":false,\"internal\":false,\"visibility\":\"public\"", NAULA_FACT_VISIBILITY, STATED, STATED, STATED, NULL,
     PUBLIC},
    {"\"other\":1", NAULA_FACT_VISIBILITY, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"private\":0", NAULA_FACT_VISIBILITY, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"private\":null", NAULA_FACT_VISIBILITY, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"size\":0", NAULA_FACT_SIZE_BYTES, STATED, STATED, STATED, NULL, 0},
    {"\"size\":108", NAULA_FACT_SIZE_BYTES, STATED, STATED, STATED, NULL, 110592},
    {"\"size\":9007199254740991", NAULA_FACT_SIZE_BYTES, STATED, STATED, STATED, NULL, LARGEST_SIZE},
    {"\"size\":9007199254740992", NAULA_FACT_SIZE_BYTES, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"size\":18446744073709551615", NAULA_FACT_SIZE_BYTES, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"size\":1e999", NAULA_FACT_SIZE_BYTES, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"size\":-1", NAULA_FACT_SIZE_BYTES, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"size\":1.5", NAULA_FACT_SIZE_BYTES, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"size\":\"108\"", NAULA_FACT_SIZE_BYTES, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"size\":null", NAULA_FACT_SIZE_BYTES, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"other\":1", NAULA_FACT_SIZE_BYTES, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"topics\":[\"apps\",\"c\"]", NAULA_FACT_TOPICS, STATED, STATED, STATED, "apps,c", 0},
    {"\"topics\":[]", NAULA_FACT_TOPICS, STATED, STATED, STATED, "", 0},
    {"\"topics\":null", NAULA_FACT_TOPICS, STATED, STATED, STATED, "", 0},
    {"\"topics\":[\"apps\",7]", NAULA_FACT_TOPICS, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"topics\":[\"\"]", NAULA_FACT_TOPICS, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"topics\":\"apps\"", NAULA_FACT_TOPICS, UNREAD, UNREAD, UNREAD, NULL, 0},
    {"\"other\":1", NAULA_FACT_TOPICS, ABSENT, UNREAD, UNREAD, NULL, 0},
};

#define CASE_COUNT (sizeof cases / sizeof cases[0])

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
        naula_github_use_api_root(root);
        naula_gitea_use_api_root(root);
    }
    return server;
}

/** Stops the server and answers how many requests it was sent. */
static size_t finish(http_fixture *server) {
    naula_github_use_api_root(NULL);
    naula_gitea_use_api_root(NULL);
    char *heads = http_fixture_stop(server);
    size_t count = 0;
    for (const char *at = heads; at != NULL && (at = strstr(at, "GET /")) != NULL; at++) {
        count++;
    }
    naula_memory_release(heads);
    return count;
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

static void describe(char body[BODY_SIZE], unsigned number, const char *name, const char *members) {
    snprintf(body, BODY_SIZE,
             "{\"id\":%u,\"name\":\"%s\",\"owner\":{\"login\":\"" ACCOUNT "\",\"visibility\":\"public\"},%s}", number,
             name, members);
}

static int is_text_fact(naula_repository_fact fact) {
    return fact == NAULA_FACT_DESCRIPTION || fact == NAULA_FACT_LANGUAGE;
}

static void expect_topics(const naula_repository *repository, naula_fact_state state, const char *text, const char *label) {
    char topics[256] = "";
    size_t length = 0;
    for (size_t index = 0; index < repository->topic_count && length < sizeof topics; index++) {
        length += (size_t)snprintf(topics + length, sizeof topics - length, "%s%s", index == 0 ? "" : ",",
                                   repository->topics[index]);
    }
    check_text(topics, state == STATED ? text : "", label);
}

/** Holds a fact's state and value against what is wanted; one that is not stated leaves no value behind. */
static void expect_fact(const naula_repository *repository, naula_repository_fact fact, naula_fact_state state,
                        const char *text, int64_t number, const char *label) {
    naula_fact_state found = naula_repository_fact_state(repository, fact);
    if (found != state) {
        fprintf(stderr, "%s: expected state %d, got %d\n", label, (int)state, (int)found);
        check_failures++;
        return;
    }
    const char *told = fact == NAULA_FACT_DESCRIPTION ? repository->description : repository->language;
    int64_t counted = fact == NAULA_FACT_IS_FORK      ? repository->is_fork
                      : fact == NAULA_FACT_VISIBILITY ? repository->visibility
                                                      : repository->size_bytes;
    if (fact == NAULA_FACT_TOPICS) {
        expect_topics(repository, state, text, label);
    } else if (is_text_fact(fact) && state == STATED) {
        check_text(told, text, label);
    } else if (is_text_fact(fact) ? told != NULL : counted != (state == STATED ? number : 0)) {
        fprintf(stderr, "%s: a wrong value, text \"%s\", number %lld\n", label, told == NULL ? "" : told, (long long)counted);
        check_failures++;
    }
}

static void a_lookup_tells_stated_absent_and_unread_apart(const host_kind *kind) {
    static char bodies[CASE_COUNT][BODY_SIZE];
    static char paths[CASE_COUNT][64];
    http_route routes[CASE_COUNT];
    const naula_provider *provider = kind->provider();
    for (size_t index = 0; index < CASE_COUNT; index++) {
        describe(bodies[index], FIRST_NUMBER + (unsigned)index, "app", cases[index].member);
        snprintf(paths[index], sizeof paths[index], "/repositories/%u", FIRST_NUMBER + (unsigned)index);
        routes[index] = route(paths[index], 200, bodies[index]);
    }
    http_fixture *server = serve(routes, CASE_COUNT);
    for (size_t index = 0; index < CASE_COUNT; index++) {
        const fact_case *each = &cases[index];
        char label[160];
        snprintf(label, sizeof label, "%s lookup with %s, fact %u", provider->word, each->member, (unsigned)each->fact);
        naula_repository repository = fresh_repository();
        naula_refusal refusal = fresh_refusal();
        CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER + index, NULL, &repository, &refusal) == NAULA_OK);
        expect_fact(&repository, each->fact, kind->is_gitea ? each->on_gitea : each->on_github, each->text, each->number,
                    label);
        naula_repository_release(&repository);
    }
    CHECK(finish(server) == CASE_COUNT);
}

static void a_listing_tells_stated_absent_and_unread_apart(const host_kind *kind) {
    static char page[CASE_COUNT * BODY_SIZE];
    const naula_provider *provider = kind->provider();
    size_t length = 0;
    for (size_t index = 0; index < CASE_COUNT; index++) {
        char body[BODY_SIZE];
        describe(body, FIRST_NUMBER + (unsigned)index, "app", cases[index].member);
        length += (size_t)snprintf(page + length, sizeof page - length, "%s%s", index == 0 ? "[" : ",", body);
    }
    snprintf(page + length, sizeof page - length, "]");
    http_route routes[2] = {route(kind->list_route, 200, page),
                            route(kind->last_page_route == NULL ? "/none" : kind->last_page_route, 200, "[]")};
    http_fixture *server = serve(routes, 2);
    naula_repository *listed = NULL;
    size_t count = 0;
    naula_refusal refusal = fresh_refusal();
    CHECK(provider->list_repos(provider->context, HOST, ACCOUNT, NULL, &listed, &count, &refusal) == NAULA_OK);
    CHECK(count == CASE_COUNT);
    for (size_t index = 0; index < count; index++) {
        const fact_case *each = &cases[index];
        char label[160];
        snprintf(label, sizeof label, "%s listing with %s, fact %u", provider->word, each->member, (unsigned)each->fact);
        expect_fact(&listed[index], each->fact, each->listed, each->text, each->number, label);
    }
    naula_repository_list_release(listed, count);
    CHECK(finish(server) == (kind->is_gitea ? 2u : 1u));
}

/** Who may see a repo, by every member an answer spreads that over; `owner` and `members` stand in it as they are. */
typedef struct sight_case {
    const char *owner;
    const char *members;
    naula_visibility visibility;
} sight_case;

#define PUBLIC_OWNER "\"visibility\":\"public\""

static const sight_case sights_on_gitea[] = {
    {PUBLIC_OWNER, "\"private\":false,\"internal\":false", PUBLIC},
    {PUBLIC_OWNER, "\"private\":true,\"internal\":false", PRIVATE},
    {PUBLIC_OWNER, "\"private\":false,\"internal\":true", PRIVATE},
    {"\"visibility\":\"private\"", "\"private\":false,\"internal\":true", PRIVATE},
    {"\"visibility\":\"private\"", "\"private\":false,\"internal\":false", PRIVATE},
    {"\"visibility\":\"limited\"", "\"private\":false,\"internal\":false", PRIVATE},
    {"\"visibility\":\"limited\"", "\"private\":false", PRIVATE},
    {"\"other\":1", "\"private\":true", PRIVATE},
    {"\"other\":1", "\"private\":false,\"internal\":false", UNKNOWN},
    {"\"visibility\":\"\"", "\"private\":false,\"internal\":false", UNKNOWN},
    {"\"visibility\":0", "\"private\":false,\"internal\":false", UNKNOWN},
    {PUBLIC_OWNER, "\"private\":false", UNKNOWN},
    {PUBLIC_OWNER, "\"private\":false,\"internal\":null", UNKNOWN},
    {PUBLIC_OWNER, "\"internal\":false", UNKNOWN},
};

static const sight_case sights_on_github[] = {
    {"\"other\":1", "\"private\":false", PUBLIC},
    {"\"other\":1", "\"private\":false,\"visibility\":\"public\"", PUBLIC},
    {"\"other\":1", "\"private\":true,\"visibility\":\"internal\"", PRIVATE},
    {"\"other\":1", "\"private\":false,\"visibility\":\"internal\"", PRIVATE},
    {"\"other\":1", "\"private\":false,\"visibility\":\"private\"", PRIVATE},
    {"\"other\":1", "\"visibility\":\"internal\"", PRIVATE},
    {"\"other\":1", "\"private\":false,\"visibility\":\"\"", UNKNOWN},
    {"\"other\":1", "\"private\":false,\"visibility\":null", UNKNOWN},
    {"\"other\":1", "\"visibility\":\"public\"", UNKNOWN},
};

static void only_what_everyone_sees_is_not_private(const host_kind *kind) {
    const sight_case *sights = kind->is_gitea ? sights_on_gitea : sights_on_github;
    size_t count = kind->is_gitea ? sizeof sights_on_gitea / sizeof sights_on_gitea[0]
                                  : sizeof sights_on_github / sizeof sights_on_github[0];
    const naula_provider *provider = kind->provider();
    for (size_t index = 0; index < count; index++) {
        const sight_case *each = &sights[index];
        naula_fact_state state = each->visibility == UNKNOWN ? UNREAD : STATED;
        char body[BODY_SIZE];
        char page[BODY_SIZE + 8];
        char label[256];
        snprintf(label, sizeof label, "%s, owner %s, %s", provider->word, each->owner, each->members);
        snprintf(body, sizeof body, "{\"id\":%u,\"name\":\"app\",\"owner\":{\"login\":\"" ACCOUNT "\",%s},%s}",
                 FIRST_NUMBER, each->owner, each->members);
        snprintf(page, sizeof page, "[%s]", body);
        http_route routes[3] = {route("/repositories/100", 200, body), route(kind->list_route, 200, page),
                                route(kind->last_page_route == NULL ? "/none" : kind->last_page_route, 200, "[]")};
        http_fixture *server = serve(routes, 3);
        naula_repository found = fresh_repository();
        naula_repository *listed = NULL;
        size_t listed_count = 0;
        naula_refusal refusal = fresh_refusal();
        CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, &found, &refusal) == NAULA_OK);
        expect_fact(&found, NAULA_FACT_VISIBILITY, state, NULL, each->visibility, label);
        CHECK(provider->list_repos(provider->context, HOST, ACCOUNT, NULL, &listed, &listed_count, &refusal) == NAULA_OK);
        CHECK(listed_count == 1);
        if (listed_count == 1) {
            expect_fact(&listed[0], NAULA_FACT_VISIBILITY, state, NULL, each->visibility, label);
        }
        naula_repository_release(&found);
        naula_repository_list_release(listed, listed_count);
        finish(server);
    }
}

/** A NUL or bytes that are no UTF-8 anywhere in an answer refuse it whole, so no fact is ever made of one. */
static void a_text_no_json_may_hold_refuses_the_answer(const host_kind *kind) {
    static const char *const members[] = {"\"description\":\"a\\u0000b\"", "\"description\":\"a\xFF\xFE\"",
                                          "\"language\":\"\xC0\x80\"", "\"topics\":[\"\xED\xA0\x80\"]"};
    const naula_provider *provider = kind->provider();
    for (size_t index = 0; index < sizeof members / sizeof members[0]; index++) {
        char body[BODY_SIZE];
        describe(body, FIRST_NUMBER, "app", members[index]);
        http_route routes[1] = {route("/repositories/100", 200, body)};
        http_fixture *server = serve(routes, 1);
        naula_repository repository = fresh_repository();
        naula_refusal refusal = fresh_refusal();
        CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, &repository, &refusal) != NAULA_OK);
        CHECK(repository.description == NULL && repository.language == NULL && repository.topics == NULL);
        CHECK(repository.stated == 0 && repository.absent == 0);
        naula_repository_release(&repository);
        finish(server);
    }
}

/** A caller built before the facts states a shorter struct, and nothing is written behind it. */
static void an_older_caller_is_never_written_past(const host_kind *kind) {
    union {
        naula_repository repository;
        unsigned char bytes[sizeof(naula_repository) + 16];
    } block;
    char body[BODY_SIZE];
    const naula_provider *provider = kind->provider();
    describe(body, FIRST_NUMBER, "app",
             "\"description\":\"d\",\"language\":\"C\",\"topics\":[\"a\"],\"size\":3,\"fork\":true,\"private\":true");
    http_route routes[1] = {route("/repositories/100", 200, body)};
    http_fixture *server = serve(routes, 1);
    uint64_t before = naula_memory_live_blocks();
    memset(block.bytes, GUARD, sizeof block.bytes);
    memset(block.bytes, 0, FIRST_SHAPE_SIZE);
    block.repository.size = (uint32_t)FIRST_SHAPE_SIZE;
    naula_refusal refusal = fresh_refusal();
    CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, &block.repository, &refusal) == NAULA_OK);
    CHECK(block.repository.number == FIRST_NUMBER);
    CHECK(naula_repository_fact_state(&block.repository, NAULA_FACT_VISIBILITY) == UNREAD);
    naula_repository_release(&block.repository);
    for (size_t index = FIRST_SHAPE_SIZE; index < sizeof block.bytes; index++) {
        CHECK(block.bytes[index] == GUARD);
    }
    CHECK(naula_memory_live_blocks() == before);
    finish(server);
}

static void running_out_of_memory_leaves_nothing(const host_kind *kind) {
    char body[BODY_SIZE];
    const naula_provider *provider = kind->provider();
    describe(body, FIRST_NUMBER, "app", "\"description\":\"d\",\"language\":\"C\",\"topics\":[\"a\",\"b\"],\"size\":3");
    http_route routes[1] = {route("/repositories/100", 200, body)};
    http_fixture *server = serve(routes, 1);
    naula_status status = NAULA_OUT_OF_MEMORY;
    for (uint64_t attempt = 1; status == NAULA_OUT_OF_MEMORY && attempt < 2000; attempt++) {
        naula_repository repository = fresh_repository();
        naula_refusal refusal = fresh_refusal();
        uint64_t before = naula_memory_live_blocks();
        naula_memory_fail_at(attempt);
        status = provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, &repository, &refusal);
        naula_memory_fail_at(0);
        if (status == NAULA_OK) {
            expect_fact(&repository, NAULA_FACT_TOPICS, STATED, "a,b", 0, "topics once memory is enough");
        }
        naula_repository_release(&repository);
        CHECK(naula_memory_live_blocks() == before);
    }
    CHECK(status == NAULA_OK);
    finish(server);
}

#define UNREAD_BY_NUMBER "\"description\":\"by number\",\"language\":\"\",\"fork\":false,\"private\":true,\"size\":1"
#define BY_NAME_ROUTE "/repos/" ACCOUNT "/app"
#define TOPICS_ROUTE BY_NAME_ROUTE "/topics"

/** Looks the repo up by number and completes its facts, `requests` receiving how many that took beside the lookup. */
static naula_status complete(const host_kind *kind, const http_route *routes, size_t count, naula_repository *repository,
                             size_t *requests, naula_refusal *refusal) {
    const naula_provider *provider = kind->provider();
    http_fixture *server = serve(routes, count);
    *repository = fresh_repository();
    *refusal = fresh_refusal();
    CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, repository, refusal) == NAULA_OK);
    naula_status status = NAULA_REFUSED;
    if (naula_provider_completes_facts(provider)) {
        status = provider->complete_facts(provider->context, HOST, NULL, repository, refusal);
    }
    *requests = finish(server) - 1;
    return status;
}

static void what_a_number_leaves_open_is_asked_by_name(const host_kind *kind) {
    char by_number[BODY_SIZE];
    char by_name[BODY_SIZE];
    naula_repository repository;
    naula_refusal refusal;
    size_t requests = 0;
    describe(by_number, FIRST_NUMBER, "app", UNREAD_BY_NUMBER ",\"topics\":[\"a\"]");
    describe(by_name, FIRST_NUMBER, "app",
             "\"description\":\"by name\",\"language\":\"C\",\"private\":false,\"topics\":[\"b\"]");
    http_route routes[3] = {route("/repositories/100", 200, by_number), route(BY_NAME_ROUTE, 200, by_name),
                            route(TOPICS_ROUTE, 200, "{\"topics\":[\"x\",\"y\"]}")};
    CHECK(complete(kind, routes, 3, &repository, &requests, &refusal) == NAULA_OK && requests == 1);
    expect_fact(&repository, NAULA_FACT_LANGUAGE, STATED, "C", 0, "the language its name answers");
    expect_fact(&repository, NAULA_FACT_DESCRIPTION, STATED, "by number", 0, "a stated fact stays");
    expect_fact(&repository, NAULA_FACT_VISIBILITY, STATED, NULL, PRIVATE, "a stated visibility stays");
    expect_fact(&repository, NAULA_FACT_TOPICS, STATED, "a", 0, "stated topics stay");
    naula_repository_release(&repository);

    describe(by_number, FIRST_NUMBER, "app", UNREAD_BY_NUMBER);
    describe(by_name, FIRST_NUMBER, "app", "\"language\":\"\"");
    routes[0] = route("/repositories/100", 200, by_number);
    routes[1] = route(BY_NAME_ROUTE, 200, by_name);
    CHECK(complete(kind, routes, 3, &repository, &requests, &refusal) == NAULA_OK && requests == 2);
    expect_fact(&repository, NAULA_FACT_LANGUAGE, ABSENT, NULL, 0, "its name says it has no language");
    expect_fact(&repository, NAULA_FACT_TOPICS, STATED, "x,y", 0, "the topics of a host that keeps them apart");
    naula_repository_release(&repository);
}

static void a_completion_that_fails_leaves_the_facts_unread(const host_kind *kind) {
    char by_number[BODY_SIZE];
    char other[BODY_SIZE];
    naula_repository repository;
    naula_refusal refusal;
    size_t requests = 0;
    describe(by_number, FIRST_NUMBER, "app", UNREAD_BY_NUMBER);
    describe(other, FIRST_NUMBER + 1, "app", "\"language\":\"Cobol\"");
    const struct {
        http_route by_name;
        const char *code;
    } failures[] = {{route(BY_NAME_ROUTE, 200, other), "repository_changed"},
                    {route(BY_NAME_ROUTE, 404, "{}"), "repository_changed"},
                    {route(BY_NAME_ROUTE, 403, "{}"), NULL},
                    {route(BY_NAME_ROUTE, 200, "[]"), NULL}};
    for (size_t index = 0; index < sizeof failures / sizeof failures[0]; index++) {
        http_route routes[3] = {route("/repositories/100", 200, by_number), failures[index].by_name,
                                route(TOPICS_ROUTE, 200, "{\"topics\":[\"x\"]}")};
        CHECK(complete(kind, routes, 3, &repository, &requests, &refusal) != NAULA_OK);
        if (failures[index].code != NULL) {
            check_text(refusal.code, failures[index].code, "a name another repo answers");
        }
        expect_fact(&repository, NAULA_FACT_LANGUAGE, UNREAD, NULL, 0, "the language stays unread");
        expect_fact(&repository, NAULA_FACT_TOPICS, UNREAD, NULL, 0, "the topics stay unread");
        expect_fact(&repository, NAULA_FACT_DESCRIPTION, STATED, "by number", 0, "what was told stays");
        naula_repository_release(&repository);
    }
}

static void a_completion_out_of_memory_leaves_nothing_behind(const host_kind *kind) {
    char by_number[BODY_SIZE];
    char by_name[BODY_SIZE];
    const naula_provider *provider = kind->provider();
    describe(by_number, FIRST_NUMBER, "app", UNREAD_BY_NUMBER);
    describe(by_name, FIRST_NUMBER, "app", "\"language\":\"C\"");
    http_route routes[3] = {route("/repositories/100", 200, by_number), route(BY_NAME_ROUTE, 200, by_name),
                            route(TOPICS_ROUTE, 200, "{\"topics\":[\"x\"]}")};
    http_fixture *server = serve(routes, 3);
    naula_status status = NAULA_OUT_OF_MEMORY;
    for (uint64_t attempt = 1; status == NAULA_OUT_OF_MEMORY && attempt < 2000; attempt++) {
        naula_repository repository = fresh_repository();
        naula_refusal refusal = fresh_refusal();
        uint64_t before = naula_memory_live_blocks();
        CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, &repository, &refusal) == NAULA_OK);
        naula_memory_fail_at(attempt);
        status = provider->complete_facts(provider->context, HOST, NULL, &repository, &refusal);
        naula_memory_fail_at(0);
        expect_fact(&repository, NAULA_FACT_LANGUAGE, status == NAULA_OK ? STATED : UNREAD, "C", 0, "the language");
        naula_repository_release(&repository);
        CHECK(naula_memory_live_blocks() == before);
    }
    CHECK(status == NAULA_OK);
    finish(server);
}

static void nothing_is_asked_where_nothing_is_unread(const host_kind *kind) {
    char by_number[BODY_SIZE];
    naula_repository repository;
    naula_refusal refusal;
    size_t requests = 0;
    describe(by_number, FIRST_NUMBER, "app",
             "\"description\":\"\",\"language\":\"C\",\"fork\":false,\"private\":true,\"size\":1,\"topics\":[]");
    http_route routes[1] = {route("/repositories/100", 200, by_number)};
    CHECK(complete(kind, routes, 1, &repository, &requests, &refusal) == NAULA_OK && requests == 0);
    naula_repository_release(&repository);
}

/** naula_repository as a plugin built before the facts knows it. */
typedef struct older_repository {
    uint32_t size;
    uint64_t number;
    char *account;
    char *name;
    char *default_branch;
    int archived;
    char *clone_url;
    uint64_t fork_parent;
    char *etag;
} older_repository;

static const char *const older_names[] = {"one", "two", "three"};

#define OLDER_COUNT (sizeof older_names / sizeof older_names[0])

static naula_status fill_older(older_repository *out, uint64_t number) {
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->number = number;
    out->account = naula_memory_duplicate_text(ACCOUNT);
    out->name = naula_memory_duplicate_text(older_names[number - 1]);
    return out->account == NULL || out->name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status older_lookup(void *context, const char *host, uint64_t number, const char *token,
                                 naula_repository *out, naula_refusal *refusal) {
    (void)context, (void)host, (void)token, (void)refusal;
    older_repository found;
    naula_status status = fill_older(&found, number);
    found.size = out->size;
    memcpy(out, &found, sizeof found);
    return status;
}

static int is_garbled;

static naula_status older_list(void *context, const char *host, const char *account, const char *token,
                               naula_repository **out, size_t *count, naula_refusal *refusal) {
    (void)context, (void)host, (void)account, (void)token, (void)refusal;
    older_repository *list = naula_memory_allocate(OLDER_COUNT * sizeof *list);
    if (list == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(list, 0, OLDER_COUNT * sizeof *list);
    list[0].size = sizeof(uint32_t);
    for (size_t index = 0; !is_garbled && index < OLDER_COUNT; index++) {
        if (fill_older(&list[index], index + 1) != NAULA_OK) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    *out = (naula_repository *)(void *)list;
    *count = OLDER_COUNT;
    return NAULA_OK;
}

static const naula_provider *open_older(naula_providers **providers, int is_rehearsed, int is_remembered) {
    naula_provider older = *naula_provider_github();
    naula_refusal refusal = fresh_refusal();
    older.word = "older";
    older.size = (uint32_t)offsetof(naula_provider, complete_facts);
    older.lookup = older_lookup;
    older.list_repos = older_list;
    CHECK(naula_providers_open(providers) == NAULA_OK);
    CHECK(naula_providers_register(*providers, &older, &refusal) == NAULA_OK);
    CHECK(!is_rehearsed || naula_providers_rehearse(*providers) == NAULA_OK);
    CHECK(!is_remembered || naula_providers_remember(*providers) == NAULA_OK);
    return naula_providers_find(*providers, "older", &refusal);
}

static void expect_older_listing(const naula_provider *older) {
    naula_refusal refusal = fresh_refusal();
    naula_repository *listed = NULL;
    size_t count = 0;
    is_garbled = 0;
    CHECK(older->list_repos(older->context, NULL, ACCOUNT, NULL, &listed, &count, &refusal) == NAULA_OK);
    CHECK(count == OLDER_COUNT);
    int fits = count == OLDER_COUNT && listed[0].size == sizeof listed[0];
    CHECK(fits);
    for (size_t index = 0; fits && index < count; index++) {
        CHECK(listed[index].size == sizeof listed[index] && listed[index].number == index + 1);
        check_text(listed[index].name, older_names[index], "a listed name");
        CHECK(listed[index].stated == 0 && listed[index].absent == 0 && listed[index].description == NULL);
    }
    if (fits) {
        naula_repository_list_release(listed, count);
    }
    is_garbled = 1;
    listed = NULL;
    CHECK(older->list_repos(older->context, NULL, ACCOUNT, NULL, &listed, &count, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "invalid_provider", "a list without sizes");
    CHECK(listed == NULL && count == 0);
}

/** A provider built before the facts is asked as before, and nothing of them is taken for known. */
static void an_older_provider_keeps_working_with_its_facts_unread(int is_rehearsed, int is_remembered) {
    naula_providers *providers = NULL;
    uint64_t before = naula_memory_live_blocks();
    const naula_provider *older = open_older(&providers, is_rehearsed, is_remembered);
    naula_refusal refusal = fresh_refusal();
    CHECK(!naula_provider_completes_facts(older));
    expect_older_listing(older);
    for (int again = 0; again < 2; again++) {
        naula_repository found = fresh_repository();
        found.stated = NAULA_FACTS_ALL;
        CHECK(older->lookup(older->context, NULL, 2, NULL, &found, &refusal) == NAULA_OK && found.number == 2);
        for (uint32_t fact = 1; fact <= NAULA_FACTS_ALL; fact <<= 1) {
            CHECK(naula_repository_fact_state(&found, (naula_repository_fact)fact) == UNREAD);
        }
        naula_repository_release(&found);
    }
    naula_providers_close(providers);
    CHECK(naula_memory_live_blocks() == before);
}

/** What a run remembers of a repo holds its facts, and an older caller neither loses them nor is written past. */
static void a_remembered_lookup_keeps_the_facts(void) {
    naula_providers *providers = NULL;
    char body[BODY_SIZE];
    describe(body, FIRST_NUMBER, "app",
             "\"description\":\"d\",\"language\":null,\"topics\":[\"a\"],\"size\":2,\"private\":7");
    http_route routes[1] = {route("/repositories/100", 200, body)};
    http_fixture *server = serve(routes, 1);
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_providers_open(&providers) == NAULA_OK && naula_providers_remember(providers) == NAULA_OK);
    const naula_provider *provider = naula_providers_find(providers, "github", &refusal);
    naula_repository older = fresh_repository();
    older.size = (uint32_t)FIRST_SHAPE_SIZE;
    CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, &older, &refusal) == NAULA_OK);
    CHECK(older.stated == 0 && older.absent == 0 && older.description == NULL);
    naula_repository_release(&older);
    for (int again = 0; again < 2; again++) {
        naula_repository found = fresh_repository();
        CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, &found, &refusal) == NAULA_OK);
        expect_fact(&found, NAULA_FACT_DESCRIPTION, STATED, "d", 0, "remembered description");
        expect_fact(&found, NAULA_FACT_LANGUAGE, ABSENT, NULL, 0, "remembered language");
        expect_fact(&found, NAULA_FACT_TOPICS, STATED, "a", 0, "remembered topics");
        expect_fact(&found, NAULA_FACT_SIZE_BYTES, STATED, NULL, 2048, "remembered size");
        expect_fact(&found, NAULA_FACT_VISIBILITY, UNREAD, NULL, 0, "remembered as unread");
        naula_repository_release(&found);
    }
    naula_providers_close(providers);
    CHECK(finish(server) == 1);
}

static void expect_written_facts(const naula_repository *seen) {
    check_text(seen->name, "renamed", "the rehearsed name");
    expect_fact(seen, NAULA_FACT_DESCRIPTION, STATED, "after", 0, "the rehearsed description");
    expect_fact(seen, NAULA_FACT_TOPICS, STATED, "games", 0, "the rehearsed topics");
    expect_fact(seen, NAULA_FACT_VISIBILITY, STATED, NULL, PRIVATE, "the rehearsed visibility");
    expect_fact(seen, NAULA_FACT_LANGUAGE, STATED, "C", 0, "a fact no write changes");
    expect_fact(seen, NAULA_FACT_SIZE_BYTES, STATED, NULL, 2048, "a size no write changes");
}

static void expect_made_facts(const naula_repository *made) {
    expect_fact(made, NAULA_FACT_VISIBILITY, STATED, NULL, PRIVATE, "a repo made private");
    expect_fact(made, NAULA_FACT_IS_FORK, STATED, NULL, 0, "a repo made is no fork");
    expect_fact(made, NAULA_FACT_DESCRIPTION, ABSENT, NULL, 0, "a repo made without a description");
    expect_fact(made, NAULA_FACT_TOPICS, STATED, "", 0, "a repo made without topics");
    expect_fact(made, NAULA_FACT_SIZE_BYTES, UNREAD, NULL, 0, "what is pushed to it is not known");
    expect_fact(made, NAULA_FACT_LANGUAGE, UNREAD, NULL, 0, "nor in which language");
}

/** A dry run's reads answer as the host would after its writes, the facts a metadata write changes included. */
static void a_rehearsed_write_is_seen_in_the_facts(void) {
    naula_providers *providers = NULL;
    char body[BODY_SIZE];
    char page[BODY_SIZE + 8];
    char topic[] = "games";
    char text[] = "after";
    char *topics[] = {topic};
    describe(body, FIRST_NUMBER, "app",
             "\"description\":\"before\",\"language\":\"C\",\"topics\":[\"a\"],\"private\":false,\"size\":2");
    snprintf(page, sizeof page, "[%s]", body);
    http_route routes[2] = {route("/repositories/100", 200, body), route(hosts[0].list_route, 200, page)};
    http_fixture *server = serve(routes, 2);
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_providers_open(&providers) == NAULA_OK && naula_providers_rehearse(providers) == NAULA_OK);
    const naula_provider *provider = naula_providers_find(providers, "github", &refusal);
    naula_metadata wanted = {sizeof wanted, text, topics, 1, NULL, cJSON_Parse("{\"visibility\":\"private\"}"),
                             NAULA_METADATA_DESCRIPTION | NAULA_METADATA_TOPICS | NAULA_METADATA_SETTINGS};
    uint32_t applied = 0;
    uint64_t made = 0;
    CHECK(provider->write_metadata(provider->context, HOST, FIRST_NUMBER, &wanted, "token", &applied, &refusal) == NAULA_OK);
    CHECK(provider->rename(provider->context, HOST, FIRST_NUMBER, "renamed", "token", &refusal) == NAULA_OK);
    CHECK(provider->create(provider->context, HOST, ACCOUNT, "fresh", &wanted, "token", &made, &refusal) == NAULA_OK);
    naula_repository *listed = NULL;
    size_t count = 0;
    CHECK(provider->list_repos(provider->context, HOST, ACCOUNT, NULL, &listed, &count, &refusal) == NAULA_OK);
    CHECK(count == 2);
    naula_repository found = fresh_repository();
    CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, &found, &refusal) == NAULA_OK);
    expect_written_facts(&found);
    if (count == 2) {
        expect_written_facts(&listed[0]);
        CHECK(listed[1].number == made);
        expect_made_facts(&listed[1]);
    }
    uint64_t by_name = 0;
    CHECK(provider->find(provider->context, HOST, ACCOUNT, "renamed", NULL, &by_name, &refusal) == NAULA_OK);
    CHECK(by_name == FIRST_NUMBER);
    naula_repository_release(&found);
    naula_repository_list_release(listed, count);
    cJSON_Delete(wanted.settings);
    naula_providers_close(providers);
    finish(server);
}

/** The host knows nothing of a rehearsed rename, so what is left open is asked by the name it still has. */
static void a_rehearsed_rename_does_not_hide_the_facts(void) {
    naula_providers *providers = NULL;
    char by_number[BODY_SIZE];
    char by_name[BODY_SIZE];
    describe(by_number, FIRST_NUMBER, "app", UNREAD_BY_NUMBER ",\"topics\":[]");
    describe(by_name, FIRST_NUMBER, "app", "\"language\":\"C\"");
    http_route routes[2] = {route("/repositories/100", 200, by_number), route(BY_NAME_ROUTE, 200, by_name)};
    http_fixture *server = serve(routes, 2);
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_providers_open(&providers) == NAULA_OK && naula_providers_rehearse(providers) == NAULA_OK &&
          naula_providers_remember(providers) == NAULA_OK);
    const naula_provider *provider = naula_providers_find(providers, "gitea", &refusal);
    CHECK(provider->rename(provider->context, HOST, FIRST_NUMBER, "renamed", "token", &refusal) == NAULA_OK);
    naula_repository found = fresh_repository();
    CHECK(provider->lookup(provider->context, HOST, FIRST_NUMBER, NULL, &found, &refusal) == NAULA_OK);
    CHECK(naula_provider_completes_facts(provider) &&
          provider->complete_facts(provider->context, HOST, NULL, &found, &refusal) == NAULA_OK);
    check_text(found.name, "renamed", "the rehearsed name stays");
    expect_fact(&found, NAULA_FACT_LANGUAGE, STATED, "C", 0, "the language under the host's own name");
    naula_repository_release(&found);
    naula_providers_close(providers);
    finish(server);
}

int main(void) {
    download_allow_plain_http(1);
    naula_json_use_allocator();
    for (size_t index = 0; index < HOST_COUNT; index++) {
        a_lookup_tells_stated_absent_and_unread_apart(&hosts[index]);
        a_listing_tells_stated_absent_and_unread_apart(&hosts[index]);
        only_what_everyone_sees_is_not_private(&hosts[index]);
        a_text_no_json_may_hold_refuses_the_answer(&hosts[index]);
        an_older_caller_is_never_written_past(&hosts[index]);
        running_out_of_memory_leaves_nothing(&hosts[index]);
        if (hosts[index].is_gitea) {
            what_a_number_leaves_open_is_asked_by_name(&hosts[index]);
            a_completion_that_fails_leaves_the_facts_unread(&hosts[index]);
            a_completion_out_of_memory_leaves_nothing_behind(&hosts[index]);
            nothing_is_asked_where_nothing_is_unread(&hosts[index]);
        }
    }
    a_remembered_lookup_keeps_the_facts();
    a_rehearsed_write_is_seen_in_the_facts();
    a_rehearsed_rename_does_not_hide_the_facts();
    an_older_provider_keeps_working_with_its_facts_unread(0, 1);
    an_older_provider_keeps_working_with_its_facts_unread(1, 0);
    an_older_provider_keeps_working_with_its_facts_unread(1, 1);
    return check_summary("provider_facts_test");
}
