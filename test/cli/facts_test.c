#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "check.h"
#include "fact_routes.h"
#include "facts.h"
#include "hooks.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "schema_json.h"
#include "schema_validate.h"

#ifndef NAULA_FACTS_SCHEMA
#error "NAULA_FACTS_SCHEMA names schema/facts.schema.json"
#endif

#ifndef NAULA_TEST_SCRATCH
#error "NAULA_TEST_SCRATCH names a folder to write in"
#endif

#define DAY "2026-12-30"
#define FACTS_PATH NAULA_TEST_SCRATCH "/" FACTS_FILE_NAME
#define FEATURED "\"featured\""
#define PUBLISHED "\"draft\":false,\"prerelease\":false"

static const char *const mira[] = {"mira"};
static const facts_request profile = {mira, 1, 1, "featured"};

/** What one gathering gave: `text` is the file, NULL for none. `log` is every request the host got. */
typedef struct gathered {
    naula_status status;
    naula_refusal refusal;
    char *text;
    char notices[8192];
    char *log;
} gathered;

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

/** The file's text, released with naula_memory_release, or NULL where there is none. */
static char *read_file(const char *path) {
    static char bytes[1u << 17];
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    bytes[fread(bytes, 1, sizeof bytes - 1, file)] = '\0';
    fclose(file);
    return naula_memory_duplicate_text(bytes);
}

static schema_verdict verdict_of(const char *text) {
    char problem[256] = "no JSON";
    char *schema_text = read_file(NAULA_FACTS_SCHEMA);
    cJSON *schema = cJSON_Parse(schema_text == NULL ? "" : schema_text);
    cJSON *document = schema_json_read(text, strlen(text));
    schema_verdict verdict = SCHEMA_UNSUPPORTED;
    if (schema != NULL && document != NULL) {
        verdict = schema_validate(schema, schema, document, problem, sizeof problem);
    }
    if (verdict == SCHEMA_UNSUPPORTED) {
        fprintf(stderr, "the schema cannot be read: %s\n", problem);
    }
    cJSON_Delete(document);
    cJSON_Delete(schema);
    naula_memory_release(schema_text);
    return verdict;
}

static gathered gather_with(const facts_host *host, fact_routes *world, const facts_request *request) {
    gathered answer;
    memset(&answer, 0, sizeof answer);
    answer.refusal = fresh_refusal();
    FILE *notices = tmpfile();
    CHECK(notices != NULL);
    remove(FACTS_PATH);
    fact_start(world);
    answer.status = facts_write(host, request, NAULA_TEST_SCRATCH, notices, &answer.refusal);
    answer.log = fact_stop(world);
    answer.text = read_file(FACTS_PATH);
    rewind(notices);
    answer.notices[fread(answer.notices, 1, sizeof answer.notices - 1, notices)] = '\0';
    fclose(notices);
    CHECK((answer.status == NAULA_OK) == (answer.text != NULL));
    CHECK(answer.text == NULL || verdict_of(answer.text) == SCHEMA_ACCEPTED);
    return answer;
}

static gathered gather(fact_routes *world, const facts_request *request) {
    const facts_host host = {naula_provider_github(), NULL, FACT_TOKEN};
    return gather_with(&host, world, request);
}

static void release(gathered *answer) {
    naula_memory_release(answer->text);
    naula_memory_release(answer->log);
    memset(answer, 0, sizeof *answer);
}

static int says(const char *text, const char *words) {
    return text != NULL && strstr(text, words) != NULL;
}

/** The member at `path`, such as `accounts/0/repos/1/stars`. The document is the caller's. */
static const cJSON *member_at(const cJSON *document, const char *path) {
    const cJSON *at = document;
    char name[64];
    for (; at != NULL && *path != '\0'; path += strcspn(path, "/"), path += *path == '/') {
        snprintf(name, sizeof name, "%.*s", (int)strcspn(path, "/"), path);
        at = cJSON_IsArray(at) ? cJSON_GetArrayItem(at, atoi(name)) : cJSON_GetObjectItemCaseSensitive(at, name);
    }
    return at;
}

static void check_unread(const gathered *answer, const char *path, const char *reason) {
    cJSON *document = cJSON_Parse(answer->text == NULL ? "" : answer->text);
    const cJSON *found = member_at(document, path);
    check_text(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(found, "unread")), reason, path);
    CHECK(cJSON_GetArraySize(found) == 1);
    CHECK(says(answer->notices, reason));
    cJSON_Delete(document);
}

/** mira is in loomwork: one featured repo each, and one of mira's that is not. */
static void add_small_world(fact_routes *world) {
    fact_person(world, "mira");
    fact_answer(world, "/users/mira/orgs?per_page=100&page=1", 200, "[{\"login\":\"loomwork\",\"id\":2}]");
    char items[4096];
    snprintf(items, sizeof items, "%s,%s", fact_repo(12, "mira", "tape-reader", "\"tape\"," FEATURED, 1204, PUBLIC_REPO),
             fact_repo(11, "mira", "notes", "", 0, PUBLIC_REPO));
    fact_repos(world, "users", "mira", items);
    snprintf(items, sizeof items, "%s,%s", fact_release(1, "2.0.0", "\"2026-10-01T08:00:00Z\"", PUBLISHED, 40),
             fact_release(2, "2.1.0", "\"2026-12-05T08:00:00Z\"", "\"draft\":false,\"prerelease\":true", 2));
    fact_releases(world, 12, items);
    fact_organization(world, "loomwork");
    fact_repos(world, "orgs", "loomwork", fact_repo(21, "loomwork", "engine", FEATURED, 12, PUBLIC_REPO));
    fact_releases(world, 21, "");
}

static const char small_world_text[] =
    "{\"format\":1,\"measured\":\"" DAY "\",\"accounts\":[{\"name\":\"mira\",\"kind\":\"person\","
    "\"address\":\"https://git.example/mira\",\"title\":\"mira Example\",\"description\":null,"
    "\"memberships\":[\"loomwork\"],\"repos\":["
    "{\"name\":\"notes\",\"address\":\"https://git.example/mira/notes\",\"visibility\":\"public\",\"archived\":false,"
    "\"fork\":false,\"topics\":[],\"description\":\"About notes.\",\"stars\":0},"
    "{\"name\":\"tape-reader\",\"address\":\"https://git.example/mira/tape-reader\",\"visibility\":\"public\","
    "\"archived\":false,\"fork\":false,\"topics\":[\"featured\",\"tape\"],\"description\":\"About tape-reader.\","
    "\"stars\":1204,\"downloads\":44,\"releases\":["
    "{\"version\":\"2.1.0\",\"day\":\"2026-12-05\",\"early\":true,\"address\":\"https://git.example/releases/2.1.0\"},"
    "{\"version\":\"2.0.0\",\"day\":\"2026-10-01\",\"early\":false,\"address\":\"https://git.example/releases/2.0.0\"}]}]},"
    "{\"name\":\"loomwork\",\"kind\":\"organization\",\"address\":\"https://git.example/loomwork\",\"title\":null,"
    "\"description\":\"The work of loomwork.\",\"repos\":["
    "{\"name\":\"engine\",\"address\":\"https://git.example/loomwork/engine\",\"visibility\":\"public\","
    "\"archived\":false,\"fork\":false,\"topics\":[\"featured\"],\"description\":\"About engine.\",\"stars\":12,"
    "\"downloads\":0,\"releases\":[]}]}]}";

static void check_small_world(const gathered *answer) {
    cJSON *document = cJSON_Parse(answer->text == NULL ? "" : answer->text);
    cJSON_ReplaceItemInObjectCaseSensitive(document, "measured", cJSON_CreateString(DAY));
    char *flat = document == NULL ? NULL : cJSON_PrintUnformatted(document);
    check_text(flat, small_world_text, "the small world");
    cJSON_free(flat);
    cJSON_Delete(document);
}

static void writes_what_the_host_says(void) {
    fact_routes world = {0};
    add_small_world(&world);
    gathered answer = gather(&world, &profile);
    CHECK(answer.status == NAULA_OK);
    check_small_world(&answer);
    check_text(answer.notices, "", "nothing to say");
    release(&answer);
}

static void says_nothing_that_is_not_public_whatever_the_login_sees(void) {
    static const char *const hidden[] = {"\"private\":true,\"visibility\":\"private\"",
                                         "\"private\":true,\"visibility\":\"internal\"",
                                         "\"private\":false,\"visibility\":\"internal\"", "\"private\":true",
                                         "\"visibility\":\"public\"", ""};
    fact_routes world = {0};
    char items[8192] = "";
    for (size_t index = 0; index < sizeof hidden / sizeof hidden[0]; index++) {
        char name[32];
        snprintf(name, sizeof name, "secret-%zu", index);
        size_t used = strlen(items);
        snprintf(items + used, sizeof items - used, "%s,",
                 fact_repo((unsigned)(50 + index), "mira", name, FEATURED, 9, hidden[index]));
    }
    size_t used = strlen(items);
    snprintf(items + used, sizeof items - used, "%s", fact_repo(12, "mira", "tape-reader", FEATURED, 3, PUBLIC_REPO));
    fact_person(&world, "mira");
    fact_answer(&world, "/user/orgs?per_page=100&page=1", 200, "[{\"login\":\"secret-org\",\"id\":3}]");
    fact_answer(&world, "/users/mira/orgs?per_page=100&page=1", 200, "[]");
    fact_repos(&world, "users", "mira", items);
    snprintf(items, sizeof items, "%s,%s",
             fact_release(1, "secret-3.0", "\"2026-11-01T08:00:00Z\"", "\"draft\":true,\"prerelease\":false", 7),
             fact_release(2, "2.0.0", "\"2026-10-01T08:00:00Z\"", PUBLISHED, 4));
    fact_releases(&world, 12, items);
    gathered answer = gather(&world, &profile);
    CHECK(answer.status == NAULA_OK);
    CHECK(says(answer.text, "tape-reader") && says(answer.text, "\"2.0.0\"") && says(answer.text, "\"downloads\":\t5"));
    CHECK(!says(answer.text, "secret") && !says(answer.notices, "secret"));
    CHECK(says(answer.notices, "left out of mira: 2 repo(s)"));
    CHECK(!says(answer.log, "GET /user/") && !says(answer.log, "/repositories/5"));
    CHECK(says(answer.log, FACT_TOKEN));
    release(&answer);
}

static void asks_for_no_more_than_was_asked(void) {
    static const char *const both[] = {"loomwork", "mira", "Mira"};
    const facts_request request = {both, 3, 0, NULL};
    fact_routes world = {0};
    add_small_world(&world);
    gathered answer = gather(&world, &request);
    CHECK(answer.status == NAULA_OK);
    CHECK(!says(answer.text, "memberships") && !says(answer.text, "releases") && !says(answer.text, "downloads"));
    CHECK(answer.text != NULL && strstr(answer.text, "\"loomwork\"") < strstr(answer.text, "\"mira\""));
    CHECK(fact_requests(answer.log) == 5);
    release(&answer);
}

static void holds_an_account_once_however_it_is_reached(void) {
    static const char *const both[] = {"mira", "LOOMWORK"};
    const facts_request request = {both, 2, 1, "featured"};
    fact_routes world = {0};
    fact_answer(&world, "/users/LOOMWORK", 200,
                "{\"login\":\"loomwork\",\"type\":\"Organization\",\"html_url\":\"https://git.example/loomwork\"}");
    fact_answer(&world, "/orgs/LOOMWORK", 200,
                "{\"login\":\"loomwork\",\"type\":\"Organization\",\"html_url\":\"https://git.example/loomwork\","
                "\"name\":null,\"description\":\"The work of loomwork.\"}");
    add_small_world(&world);
    gathered answer = gather(&world, &request);
    CHECK(answer.status == NAULA_OK);
    check_small_world(&answer);
    release(&answer);
}

static void writes_what_could_not_be_read_as_unread(void) {
    static const struct {
        const char *path;
        int status;
        const char *unread;
        const char *reason;
    } cases[] = {
        {"/users/mira/orgs?per_page=100&page=1", 500, "accounts/0/memberships", "unexpected_status"},
        {"/users/mira/orgs?per_page=100&page=1", 404, "accounts/0/memberships", "not_found"},
        {"/orgs/loomwork", 502, "accounts/0/memberships", "unexpected_status"},
        {"/orgs/loomwork", 404, "accounts/0/memberships", "not_found"},
        {"/users/mira/repos?per_page=100&page=1", 503, "accounts/0/repos", "unexpected_status"},
        {"/orgs/loomwork/repos?type=public&per_page=100&page=1", 401, "accounts/1/repos", "token_needed"},
        {"/orgs/loomwork/repos?type=public&per_page=100&page=1", 200, "accounts/1/repos", "malformed_answer"},
        {"/repositories/12/releases?per_page=100&page=1", 500, "accounts/0/repos/1/releases", "unexpected_status"},
        {"/repositories/12/releases?per_page=100&page=1", 404, "accounts/0/repos/1/downloads", "not_found"},
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        fact_routes world = {0};
        fact_answer(&world, cases[index].path, cases[index].status, "{}");
        add_small_world(&world);
        gathered answer = gather(&world, &profile);
        CHECK(answer.status == NAULA_OK);
        check_unread(&answer, cases[index].unread, cases[index].reason);
        CHECK(says(answer.text, "\"loomwork\"") || !says(answer.notices, "loomwork"));
        release(&answer);
    }
}

static void writes_what_the_host_left_out_as_unread(void) {
    fact_routes world = {0};
    fact_answer(&world, "/users/mira", 200,
                "{\"login\":\"mira\",\"type\":\"User\",\"html_url\":\"https://git.example/mira\"}");
    fact_answer(&world, "/users/mira/orgs?per_page=100&page=1", 200, "[]");
    fact_answer(&world, "/users/mira/repos?per_page=100&page=1", 200,
                "[{\"id\":7,\"name\":\"clock\",\"owner\":{\"login\":\"mira\"},\"html_url\":\"https://git.example/c\","
                "\"private\":false,\"fork\":false,\"archived\":true}]");
    gathered answer = gather(&world, &profile);
    CHECK(answer.status == NAULA_OK);
    static const char *const unread[] = {"accounts/0/title",           "accounts/0/description",
                                         "accounts/0/repos/0/topics",  "accounts/0/repos/0/description",
                                         "accounts/0/repos/0/stars",   "accounts/0/repos/0/downloads",
                                         "accounts/0/repos/0/releases"};
    for (size_t index = 0; index < sizeof unread / sizeof unread[0]; index++) {
        check_unread(&answer, unread[index], FACTS_NOT_STATED);
    }
    CHECK(says(answer.text, "\"archived\":\ttrue"));
    release(&answer);
}

static void add_turned_world(fact_routes *world, int turned) {
    static const char *const orders[2][3] = {{"attic", "loomwork", "Tidepool"}, {"Tidepool", "attic", "loomwork"}};
    char items[4096];
    fact_person(world, "mira");
    fact_answer(world, "/users/mira/orgs?per_page=100&page=1", 200,
                "[{\"login\":\"%s\",\"id\":1},{\"login\":\"%s\",\"id\":2},{\"login\":\"%s\",\"id\":3}]",
                orders[turned][0], orders[turned][1], orders[turned][2]);
    const char *first = fact_repo(1, "mira", "Beta", turned ? "\"c\"," FEATURED : FEATURED ",\"c\"", 1, PUBLIC_REPO);
    const char *second = fact_repo(2, "mira", "alpha", "", 1, PUBLIC_REPO);
    snprintf(items, sizeof items, "%s,%s", turned ? second : first, turned ? first : second);
    fact_repos(world, "users", "mira", items);
    first = fact_release(1, "1.0", "\"2026-10-01T08:00:00Z\"", PUBLISHED, 1);
    second = fact_release(2, "1.1", "\"2026-10-01T09:00:00Z\"", PUBLISHED, 1);
    const char *third = fact_release(3, "1.2", "\"2026-10-01T09:00:00Z\"", PUBLISHED, 1);
    snprintf(items, sizeof items, "%s,%s,%s", turned ? third : first, second, turned ? first : third);
    fact_releases(world, 1, items);
    for (size_t index = 0; index < 3; index++) {
        fact_organization(world, orders[turned][index]);
        fact_repos(world, "orgs", orders[turned][index], "");
    }
}

static void writes_the_same_bytes_in_whatever_order_the_host_answers(void) {
    gathered answers[2];
    for (int turned = 0; turned < 2; turned++) {
        fact_routes world = {0};
        add_turned_world(&world, turned);
        answers[turned] = gather(&world, &profile);
        CHECK(answers[turned].status == NAULA_OK);
    }
    check_text(answers[1].text, answers[0].text, "the same facts in another order");
    const char *text = answers[0].text;
    CHECK(text != NULL && strstr(text, "\"1.2\"") < strstr(text, "\"1.1\"") && strstr(text, "\"1.1\"") < strstr(text, "\"1.0\"") &&
          strstr(text, "\"Beta\"") < strstr(text, "\"alpha\"") && text[strlen(text) - 1] == '\n');
    release(&answers[0]);
    release(&answers[1]);
}

/** One person, five organisations and 120 repos, 20 each, three of each featured. */
static void add_large_world(fact_routes *world) {
    static const char *const accounts[] = {"mira", "attic", "harbour", "kiln", "loomwork", "tidepool"};
    fact_person(world, "mira");
    fact_answer(world, "/users/mira/orgs?per_page=100&page=1", 200,
                "[{\"login\":\"attic\",\"id\":1},{\"login\":\"harbour\",\"id\":2},{\"login\":\"kiln\",\"id\":3},"
                "{\"login\":\"loomwork\",\"id\":4},{\"login\":\"tidepool\",\"id\":5}]");
    for (unsigned account = 0; account < 6; account++) {
        char items[20000] = "";
        for (unsigned index = 0; index < 20; index++) {
            unsigned number = 100 * (account + 1) + index;
            char name[32];
            snprintf(name, sizeof name, "%s-%u", accounts[account], index);
            size_t used = strlen(items);
            snprintf(items + used, sizeof items - used, "%s%s", index == 0 ? "" : ",",
                     fact_repo(number, accounts[account], name, index < 3 ? FEATURED : "", index, PUBLIC_REPO));
            if (index < 3) {
                fact_releases(world, number, fact_release(1, "1.0", "\"2026-10-01T08:00:00Z\"", PUBLISHED, index));
            }
        }
        fact_repos(world, account == 0 ? "users" : "orgs", accounts[account], items);
        if (account > 0) {
            fact_organization(world, accounts[account]);
        }
    }
}

static void asks_a_person_with_five_organizations_in_forty_nine_requests(void) {
    fact_routes world = {0};
    add_large_world(&world);
    gathered answer = gather(&world, &profile);
    CHECK(answer.status == NAULA_OK);
    CHECK(fact_requests(answer.log) == 13 + 2 * 18);
    check_text(answer.notices, "", "nothing to say");
    release(&answer);
}

static void refuses_with_the_reason_once_the_budget_is_spent(void) {
    static const struct {
        const char *path;
        size_t requests;
    } spent_at[] = {{"/users/mira", 1},
                    {"/users/mira/orgs?per_page=100&page=1", 2},
                    {"/users/mira/repos?per_page=100&page=1", 3},
                    {"/repositories/12/releases?per_page=100&page=1", 4},
                    {"/repositories/12", 5},
                    {"/orgs/loomwork", 6},
                    {"/orgs/loomwork/repos?type=public&per_page=100&page=1", 7},
                    {"/repositories/21/releases?per_page=100&page=1", 8}};
    for (size_t index = 0; index < sizeof spent_at / sizeof spent_at[0]; index++) {
        fact_routes world = {0};
        fact_answer(&world, spent_at[index].path, 429, "{}");
        fact_say(&world, "X-RateLimit-Remaining: 0\r\nX-RateLimit-Reset: 1796475600\r\n");
        add_small_world(&world);
        gathered answer = gather(&world, &profile);
        CHECK(answer.status == NAULA_REFUSED && answer.text == NULL);
        check_text(answer.refusal.code, "rate_limited", spent_at[index].path);
        CHECK(says(answer.refusal.detail, "http://127.0.0.1:") && says(answer.refusal.detail, "resets at 2026-12-05T13:00:00Z"));
        CHECK(!says(answer.refusal.detail, "loomwork") && !says(answer.refusal.detail, "repos"));
        CHECK(!says(answer.refusal.detail, FACTS_FILE_NAME));
        CHECK(fact_requests(answer.log) == spent_at[index].requests);
        release(&answer);
    }
}

static void refuses_an_asked_account_it_cannot_read(void) {
    static const int statuses[] = {404, 500};
    for (size_t index = 0; index < 2; index++) {
        fact_routes world = {0};
        fact_answer(&world, "/users/mira", statuses[index], "{}");
        gathered answer = gather(&world, &profile);
        CHECK(answer.status == (index == 0 ? NAULA_NOT_FOUND : NAULA_REFUSED) && answer.refusal.code[0] != '\0');
        CHECK(fact_requests(answer.log) == 1);
        release(&answer);
    }
}

static void refuses_a_provider_that_answers_no_facts(void) {
    const facts_host host = {naula_provider_gitea(), "git.example", NULL};
    naula_refusal refusal = fresh_refusal();
    CHECK(facts_write(&host, &profile, NAULA_TEST_SCRATCH, stderr, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "unsupported_operation", "a provider without facts");
}

static void refuses_to_be_asked_for_nobody(void) {
    const facts_host host = {naula_provider_github(), NULL, NULL};
    const facts_request nobody = {NULL, 0, 1, NULL};
    naula_refusal refusal = fresh_refusal();
    CHECK(facts_write(&host, &nobody, NAULA_TEST_SCRATCH, stderr, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "facts-no-account", "no account");
}

static void asks_without_a_login(void) {
    const facts_host host = {naula_provider_github(), NULL, NULL};
    fact_routes world = {0};
    add_large_world(&world);
    gathered answer = gather_with(&host, &world, &profile);
    CHECK(answer.status == NAULA_OK && says(answer.text, "tidepool-19") && !says(answer.log, "Authorization"));
    release(&answer);
}

static void refuses_a_folder_that_is_not_there(void) {
    const facts_host host = {naula_provider_github(), NULL, NULL};
    fact_routes world = {0};
    naula_refusal refusal = fresh_refusal();
    add_small_world(&world);
    fact_start(&world);
    CHECK(facts_write(&host, &profile, NAULA_TEST_SCRATCH "/no-such-folder", stderr, &refusal) == NAULA_REFUSED);
    naula_memory_release(fact_stop(&world));
    check_text(refusal.code, "facts-not-written", "a folder that is not there");
}

static void has_a_schema_that_refuses_another_form(void) {
    static const struct {
        const char *from;
        const char *to;
    } changes[] = {{"\"visibility\":\"public\"", "\"visibility\":\"secret\""},
                   {"\"stars\":0", "\"stars\":{}"},
                   {"\"early\":true", "\"early\":null"},
                   {"\"format\":1", "\"format\":2"},
                   {"\"fork\"", "\"fake\""}};
    CHECK(verdict_of(small_world_text) == SCHEMA_ACCEPTED);
    for (size_t index = 0; index < sizeof changes / sizeof changes[0]; index++) {
        char text[sizeof small_world_text + 16];
        const char *at = strstr(small_world_text, changes[index].from);
        CHECK(at != NULL);
        snprintf(text, sizeof text, "%.*s%s%s", (int)(at - small_world_text), small_world_text, changes[index].to,
                 at + strlen(changes[index].from));
        CHECK(verdict_of(text) == SCHEMA_REFUSED);
    }
}

/** mira alone, in no organisation. */
static void add_mira(fact_routes *world, const char *repos) {
    fact_person(world, "mira");
    fact_answer(world, "/users/mira/orgs?per_page=100&page=1", 200, "[]");
    fact_repos(world, "users", "mira", repos);
}

static void reads_on_while_the_host_names_a_next_page(void) {
    fact_routes world = {0};
    add_mira(&world, fact_repo(1, "mira", "clock", "", 1, PUBLIC_REPO));
    fact_say(&world, "Link: <https://git.example/r?page=2>; rel=\"next\", <https://git.example/r?page=2>; rel=\"last\"\r\n");
    fact_answer(&world, "/users/mira/repos?per_page=100&page=2", 200, "[%s]",
                fact_repo(2, "mira", "tape-reader", "", 1, PUBLIC_REPO));
    fact_say(&world, "Link: <https://git.example/r?page=1>; rel=\"prev\"\r\n");
    gathered answer = gather(&world, &profile);
    CHECK(answer.status == NAULA_OK && says(answer.text, "clock") && says(answer.text, "tape-reader"));
    CHECK(fact_requests(answer.log) == 5);
    release(&answer);
}

/** A full first page of repos numbered from 1, the last of them as `who` says. */
static void add_full_page(fact_routes *world, const char *who) {
    static char items[65536];
    size_t used = 0;
    for (unsigned number = 1; number <= 100; number++) {
        used += (size_t)snprintf(items + used, sizeof items - used, "%s%s", number == 1 ? "" : ",",
                                 fact_repo(number, "mira", "early-secret", "", 1, number == 100 ? who : PUBLIC_REPO));
    }
    fact_repos(world, "users", "mira", items);
}

static void writes_no_repo_that_turned_private_while_the_list_was_read(void) {
    fact_routes world = {0};
    fact_person(&world, "mira");
    fact_answer(&world, "/users/mira/orgs?per_page=100&page=1", 200, "[]");
    add_full_page(&world, PUBLIC_REPO);
    world.routes[world.count - 1].answer_limit = 1;
    add_full_page(&world, "\"private\":true");
    fact_answer(&world, "/users/mira/repos?per_page=100&page=2", 200, "[]");
    gathered answer = gather(&world, &profile);
    CHECK(answer.status == NAULA_OK && !says(answer.text, "early-secret"));
    check_unread(&answer, "accounts/0/repos", "listing_changed");
    release(&answer);
}

static void writes_no_repo_that_turned_private_while_its_releases_were_read(void) {
    static const struct {
        int releases;
        int repository;
        const char *who;
        const char *said;
    } cases[] = {{200, 200, "\"private\":true", ""},
                 {200, 404, "", ""},
                 {404, 404, "", ""},
                 {500, 200, "\"private\":false,\"visibility\":\"internal\"", ""},
                 {200, 200, "", "left out of mira: 1 repo(s)"}};
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        fact_routes world = {0};
        char items[2048];
        fact_repository(&world, 12, cases[index].repository, cases[index].who);
        fact_answer(&world, "/repositories/12/releases?per_page=100&page=1", cases[index].releases, "[%s]",
                    fact_release(1, "1.0", "\"2026-10-01T08:00:00Z\"", PUBLISHED, 1));
        snprintf(items, sizeof items, "%s,%s", fact_repo(12, "mira", "secret", FEATURED, 1, PUBLIC_REPO),
                 fact_repo(13, "mira", "clock", "", 1, PUBLIC_REPO));
        add_mira(&world, items);
        gathered answer = gather(&world, &profile);
        CHECK(answer.status == NAULA_OK && says(answer.text, "clock"));
        CHECK(!says(answer.text, "secret") && !says(answer.notices, "secret") && !says(answer.notices, "/12"));
        CHECK(cases[index].said[0] == '\0' ? answer.notices[0] == '\0' : says(answer.notices, cases[index].said));
        release(&answer);
    }
}

static void writes_the_repos_as_unread_when_nobody_can_say_whether_one_is_still_public(void) {
    fact_routes world = {0};
    fact_repository(&world, 12, 500, "");
    fact_releases(&world, 12, fact_release(1, "1.0", "\"2026-10-01T08:00:00Z\"", PUBLISHED, 1));
    add_mira(&world, fact_repo(12, "mira", "secret", FEATURED, 1, PUBLIC_REPO));
    gathered answer = gather(&world, &profile);
    CHECK(answer.status == NAULA_OK);
    check_unread(&answer, "accounts/0/repos", "unexpected_status");
    CHECK(!says(answer.text, "secret") && !says(answer.notices, "secret") && !says(answer.notices, "/12"));
    release(&answer);
}

/** mira's one archived repo with these stars, and one release of it with files loaded this often. */
static gathered gather_counts(const char *stars, const char *downloads) {
    fact_routes world = {0};
    char item[1024];
    snprintf(item, sizeof item,
             "{\"id\":12,\"name\":\"clock\",\"owner\":{\"login\":\"mira\"},\"html_url\":\"https://git.example/c\","
             "\"description\":null,\"fork\":false,\"archived\":true,\"topics\":[" FEATURED "],\"stargazers_count\":%s,"
             PUBLIC_REPO "}",
             stars);
    add_mira(&world, item);
    snprintf(item, sizeof item,
             "{\"id\":1,\"tag_name\":\"1.0\",\"published_at\":\"2026-10-01T08:00:00Z\"," PUBLISHED ","
             "\"html_url\":\"https://git.example/r\",\"assets\":[%s]}",
             downloads);
    fact_releases(&world, 12, item);
    return gather(&world, &profile);
}

#define LARGEST "9007199254740991"
#define LOADED(count) "{\"download_count\":" count "}"

static void writes_a_count_exactly_or_as_unread(void) {
    static const char *const no_counts[] = {"9007199254740992", "18014398509481984", "1.5", "-1", "\"7\""};
    gathered answer = gather_counts(LARGEST, LOADED(LARGEST));
    CHECK(says(answer.text, "\"stars\":\t" LARGEST ",") && says(answer.text, "\"downloads\":\t" LARGEST ","));
    check_text(answer.notices, "", "nothing to say");
    release(&answer);
    answer = gather_counts("1", LOADED(LARGEST) "," LOADED("1"));
    check_unread(&answer, "accounts/0/repos/0/downloads", FACTS_TOO_LARGE);
    CHECK(says(answer.text, "\"version\":\t\"1.0\""));
    release(&answer);
    for (size_t index = 0; index < sizeof no_counts / sizeof no_counts[0]; index++) {
        char loaded[64];
        snprintf(loaded, sizeof loaded, "{\"download_count\":%s}", no_counts[index]);
        answer = gather_counts(no_counts[index], loaded);
        check_unread(&answer, "accounts/0/repos/0/stars", FACTS_NOT_STATED);
        check_unread(&answer, "accounts/0/repos/0/downloads", "malformed_answer");
        check_unread(&answer, "accounts/0/repos/0/releases", "malformed_answer");
        release(&answer);
    }
}

static void writes_the_name_that_answered(void) {
    fact_routes world = {0};
    fact_person(&world, "mira");
    fact_answer(&world, "/users/mira/orgs?per_page=100&page=1", 200,
                "[{\"login\":\"early-secret\",\"id\":2},{\"login\":\"loomwork\",\"id\":3},{\"login\":\"attic\",\"id\":4}]");
    fact_repos(&world, "users", "mira", "");
    fact_answer(&world, "/orgs/early-secret", 301, "{}");
    fact_say(&world, "Location: /orgs/loomwork\r\n");
    fact_organization(&world, "loomwork");
    fact_repos(&world, "orgs", "loomwork", "");
    fact_organization(&world, "attic");
    fact_repos(&world, "orgs", "attic", "");
    gathered answer = gather(&world, &profile);
    CHECK(answer.status == NAULA_OK && says(answer.text, "\"memberships\":\t[\"attic\", \"loomwork\"]"));
    CHECK(!says(answer.text, "secret") && !says(answer.notices, "secret"));
    CHECK(says(answer.notices, "an organization answers under another name: loomwork"));
    release(&answer);
}

static void says_that_a_login_answers_under_another_name(void) {
    fact_routes world = {0};
    fact_answer(&world, "/users/mira", 200,
                "{\"login\":\"tove\",\"type\":\"User\",\"html_url\":\"https://git.example/tove\",\"name\":null,\"bio\":null}");
    fact_answer(&world, "/users/tove/orgs?per_page=100&page=1", 200, "[]");
    fact_repos(&world, "users", "tove", "");
    gathered answer = gather(&world, &profile);
    CHECK(answer.status == NAULA_OK && says(answer.text, "\"name\":\t\"tove\""));
    check_text(answer.notices, "naula: facts: mira answers under another name: tove\n", "another name");
    release(&answer);
}

static void a_refused_run_leaves_the_older_file_and_says_so(void) {
    const facts_host host = {naula_provider_github(), NULL, NULL};
    fact_routes world = {0};
    naula_refusal refusal = fresh_refusal();
    add_small_world(&world);
    gathered older = gather(&world, &profile);
    fact_answer(&world, "/users/mira", 404, "{}");
    fact_start(&world);
    CHECK(facts_write(&host, &profile, NAULA_TEST_SCRATCH, stderr, &refusal) == NAULA_NOT_FOUND);
    naula_memory_release(fact_stop(&world));
    CHECK(says(refusal.detail, "; the older facts.json is left as it was"));
    char *left = read_file(FACTS_PATH);
    check_text(left, older.text, "the older file");
    naula_memory_release(left);
    release(&older);
}

static void refuses_more_than_a_job_may_be_given(void) {
    static const char *const three[] = {"mira", "tove", "ylva"};
    const facts_request request = {three, 3, 0, NULL};
    const size_t length = 6u * 1024u * 1024u;
    fact_routes world = {0};
    char *long_text = malloc(length + 1);
    CHECK(long_text != NULL);
    memset(long_text, 'a', length);
    long_text[length] = '\0';
    for (unsigned index = 0; index < 3; index++) {
        char path[128];
        fact_person(&world, three[index]);
        snprintf(path, sizeof path, "/users/%s/repos?per_page=100&page=1", three[index]);
        fact_answer(&world, path, 200,
                    "[{\"id\":7,\"name\":\"clock\",\"owner\":{\"login\":\"mira\"},\"html_url\":\"https://git.example/c\","
                    PUBLIC_REPO ",\"fork\":false,\"archived\":false,\"description\":\"%s\"}]",
                    long_text);
    }
    free(long_text);
    gathered answer = gather(&world, &request);
    CHECK(answer.status == NAULA_REFUSED);
    check_text(answer.refusal.code, "facts-too-large", "more than 16 MiB");
    release(&answer);
}

static void holds_out_where_memory_runs_out(void) {
    const facts_host host = {naula_provider_github(), NULL, NULL};
    int finished = 0;
    for (uint64_t attempt = 1; !finished && attempt < 4000; attempt++) {
        fact_routes world = {0};
        add_small_world(&world);
        fact_start(&world);
        FILE *notices = tmpfile();
        uint64_t before = naula_memory_live_blocks();
        naula_refusal refusal = fresh_refusal();
        naula_memory_fail_at(attempt);
        naula_status status = facts_write(&host, &profile, NAULA_TEST_SCRATCH, notices, &refusal);
        finished = naula_memory_attempts() < attempt;
        naula_memory_fail_at(0);
        CHECK(status == (finished ? NAULA_OK : NAULA_OUT_OF_MEMORY));
        CHECK(naula_memory_live_blocks() == before);
        fclose(notices);
        naula_memory_release(fact_stop(&world));
        if (check_failures > 20) {
            return;
        }
    }
    CHECK(finished);
}

int main(void) {
    naula_json_use_allocator();
    download_allow_plain_http(1);
    writes_what_the_host_says();
    says_nothing_that_is_not_public_whatever_the_login_sees();
    asks_for_no_more_than_was_asked();
    holds_an_account_once_however_it_is_reached();
    writes_what_could_not_be_read_as_unread();
    writes_what_the_host_left_out_as_unread();
    writes_the_same_bytes_in_whatever_order_the_host_answers();
    asks_a_person_with_five_organizations_in_forty_nine_requests();
    refuses_with_the_reason_once_the_budget_is_spent();
    refuses_an_asked_account_it_cannot_read();
    refuses_a_provider_that_answers_no_facts();
    refuses_to_be_asked_for_nobody();
    refuses_a_folder_that_is_not_there();
    has_a_schema_that_refuses_another_form();
    reads_on_while_the_host_names_a_next_page();
    writes_no_repo_that_turned_private_while_the_list_was_read();
    writes_no_repo_that_turned_private_while_its_releases_were_read();
    writes_the_repos_as_unread_when_nobody_can_say_whether_one_is_still_public();
    writes_a_count_exactly_or_as_unread();
    writes_the_name_that_answered();
    says_that_a_login_answers_under_another_name();
    a_refused_run_leaves_the_older_file_and_says_so();
    refuses_more_than_a_job_may_be_given();
    holds_out_where_memory_runs_out();
    asks_without_a_login();
    return check_summary("facts_test");
}
