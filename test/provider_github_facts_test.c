#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "fact_routes.h"
#include "hooks.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/provider.h"

#define NUMBER 12u
#define PUBLISHED "\"draft\":false,\"prerelease\":false"
#define ADDRESS "\"html_url\":\"https://git.example/r\","
#define DAY "\"2026-10-01T08:00:00Z\""

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static const naula_provider *github(void) {
    return naula_provider_github();
}

static naula_status read_account(const naula_provider *provider, const char *name, naula_account_kind kind,
                                 naula_public_account *out, naula_refusal *refusal) {
    memset(out, 0, sizeof *out);
    return provider->public_reader->account(provider->public_reader->context, NULL, name, kind, FACT_TOKEN, out, refusal);
}

static void an_account_says_what_it_is(void) {
    fact_routes world = {0};
    naula_refusal refusal = fresh_refusal();
    naula_public_account account;
    fact_person(&world, "mira");
    fact_organization(&world, "loomwork");
    fact_answer(&world, "/users/blank", 200,
                "{\"login\":\"blank\",\"type\":\"User\",\"html_url\":\"https://git.example/blank\",\"name\":\" \",\"bio\":\"\"}");
    fact_start(&world);
    CHECK(read_account(github(), "mira", NAULA_ACCOUNT_KIND_UNKNOWN, &account, &refusal) == NAULA_OK);
    CHECK(account.kind == NAULA_ACCOUNT_PERSON && account.description == NULL);
    CHECK(account.stated == (NAULA_PUBLIC_TITLE | NAULA_PUBLIC_DESCRIPTION));
    check_text(account.title, "mira Example", "title");
    naula_public_account_release(&account);
    CHECK(read_account(github(), "blank", NAULA_ACCOUNT_KIND_UNKNOWN, &account, &refusal) == NAULA_OK);
    CHECK(account.title == NULL && account.stated == (NAULA_PUBLIC_TITLE | NAULA_PUBLIC_DESCRIPTION));
    naula_public_account_release(&account);
    for (int known = 0; known < 2; known++) {
        naula_account_kind kind = known ? NAULA_ACCOUNT_ORGANIZATION : NAULA_ACCOUNT_KIND_UNKNOWN;
        CHECK(read_account(github(), "loomwork", kind, &account, &refusal) == NAULA_OK);
        CHECK(account.kind == NAULA_ACCOUNT_ORGANIZATION && account.title == NULL);
        check_text(account.description, "The work of loomwork.", "description");
        naula_public_account_release(&account);
    }
    char *log = fact_stop(&world);
    CHECK(fact_requests(log) == 2 + 2 + 1);
    naula_memory_release(log);
}

static void an_account_out_of_shape_is_refused(void) {
    static const char *const answers[] = {
        "[]", "{\"type\":\"User\",\"html_url\":\"https://git.example/a\"}",
        "{\"login\":\"odd\",\"type\":\"Robot\",\"html_url\":\"https://git.example/a\"}",
        "{\"login\":\"odd\",\"type\":\"User\"}",
        "{\"login\":\"odd\",\"type\":\"User\",\"html_url\":\"javascript:1\"}"};
    for (size_t index = 0; index < sizeof answers / sizeof answers[0]; index++) {
        fact_routes world = {0};
        naula_refusal refusal = fresh_refusal();
        naula_public_account account;
        fact_answer(&world, "/users/odd", 200, "%s", answers[index]);
        fact_start(&world);
        CHECK(read_account(github(), "odd", NAULA_ACCOUNT_KIND_UNKNOWN, &account, &refusal) == NAULA_MALFORMED);
        CHECK(account.name == NULL && account.address == NULL);
        naula_public_account_release(&account);
        naula_memory_release(fact_stop(&world));
    }
}

static void a_name_that_is_no_name_is_never_sent(void) {
    static const char *const names[] = {"", "..", "a/b", "a?b", "-a"};
    fact_routes world = {0};
    fact_start(&world);
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        naula_refusal refusal = fresh_refusal();
        naula_public_account account;
        char **organizations = NULL;
        naula_public_repository *repositories = NULL;
        size_t count = 0;
        CHECK(read_account(github(), names[index], NAULA_ACCOUNT_PERSON, &account, &refusal) == NAULA_REFUSED);
        CHECK(github()->public_reader->memberships(NULL, NULL, names[index], NULL, &organizations, &count, &refusal) ==
              NAULA_REFUSED);
        CHECK(github()->public_reader->repositories(NULL, NULL, names[index], NAULA_ACCOUNT_PERSON, NULL, &repositories, &count,
                                            &refusal) == NAULA_REFUSED);
        check_text(refusal.code, "invalid_request", "a name that is no name");
    }
    char *log = fact_stop(&world);
    CHECK(fact_requests(log) == 0);
    naula_memory_release(log);
}

/** A page of `count` releases numbered from `first`. */
static void add_release_page(fact_routes *world, unsigned page, unsigned first, unsigned count, unsigned limit) {
    char path[128];
    char *items = calloc(1, 65536);
    snprintf(path, sizeof path, "/repositories/%u/releases?per_page=100&page=%u", NUMBER, page);
    size_t used = 0;
    for (unsigned index = 0; index < count; index++) {
        used += (size_t)snprintf(items + used, 65536 - used, "%s%s", index == 0 ? "" : ",",
                                 fact_release(first + index, "v", DAY, PUBLISHED, 2));
    }
    fact_answer(world, path, 200, "[%s]", items);
    world->routes[world->count - 1].answer_limit = limit;
    free(items);
}

static naula_status read_releases(const naula_provider *provider, naula_public_releases *out, naula_refusal *refusal) {
    memset(out, 0, sizeof *out);
    return provider->public_reader->releases(provider->public_reader->context, NULL, NUMBER, FACT_TOKEN, out, refusal);
}

static void releases_are_read_to_the_last_page(void) {
    fact_routes world = {0};
    naula_refusal refusal = fresh_refusal();
    naula_public_releases releases;
    add_release_page(&world, 1, 1, 100, 0);
    add_release_page(&world, 2, 101, 7, 0);
    fact_start(&world);
    CHECK(read_releases(github(), &releases, &refusal) == NAULA_OK);
    CHECK(releases.count == 107 && releases.downloads == 107 * 3);
    naula_public_releases_release(&releases);
    char *log = fact_stop(&world);
    CHECK(fact_requests(log) == 3);
    naula_memory_release(log);
}

static void a_list_that_moved_while_it_was_read_is_refused(void) {
    fact_routes world = {0};
    naula_refusal refusal = fresh_refusal();
    naula_public_releases releases;
    add_release_page(&world, 1, 1, 100, 1);
    add_release_page(&world, 1, 2, 100, 0);
    add_release_page(&world, 2, 102, 7, 0);
    fact_start(&world);
    CHECK(read_releases(github(), &releases, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "listing_changed", "a list that moved");
    CHECK(releases.items == NULL && releases.count == 0);
    naula_memory_release(fact_stop(&world));
}

static void a_release_that_does_not_say_enough_is_never_guessed(void) {
    static const char *const items[] = {
        "{" ADDRESS "\"id\":1,\"tag_name\":\"a\",\"published_at\":" DAY ",\"prerelease\":false,\"assets\":[]}",
        "{" ADDRESS "\"id\":1,\"tag_name\":\"a\",\"published_at\":" DAY ",\"draft\":false,\"assets\":[]}",
        "{" ADDRESS "\"id\":1,\"tag_name\":\"a\",\"published_at\":null," PUBLISHED ",\"assets\":[]}",
        "{" ADDRESS "\"id\":1,\"tag_name\":\"a\",\"published_at\":\"yesterday\"," PUBLISHED ",\"assets\":[]}",
        "{\"id\":1,\"tag_name\":\"a\",\"published_at\":" DAY "," PUBLISHED ",\"assets\":[]}",
        "{" ADDRESS "\"id\":1,\"tag_name\":\" \",\"published_at\":" DAY "," PUBLISHED ",\"assets\":[]}",
        "{" ADDRESS "\"id\":1,\"tag_name\":\"a\",\"published_at\":" DAY "," PUBLISHED "}",
        "{" ADDRESS "\"id\":1,\"tag_name\":\"a\",\"published_at\":" DAY "," PUBLISHED ",\"assets\":[{}]}",
        "{" ADDRESS "\"tag_name\":\"a\",\"published_at\":" DAY "," PUBLISHED ",\"assets\":[]}"};
    for (size_t index = 0; index < sizeof items / sizeof items[0]; index++) {
        fact_routes world = {0};
        naula_refusal refusal = fresh_refusal();
        naula_public_releases releases;
        fact_releases(&world, NUMBER, items[index]);
        fact_start(&world);
        CHECK(read_releases(github(), &releases, &refusal) == NAULA_MALFORMED);
        CHECK(releases.items == NULL);
        naula_memory_release(fact_stop(&world));
    }
}

static void check_every_call(const naula_provider *provider) {
    naula_refusal refusal = fresh_refusal();
    naula_public_account account;
    naula_public_releases releases;
    char **names = NULL;
    naula_public_repository *repositories = NULL;
    size_t count = 0;
    CHECK(naula_provider_offers_facts(provider));
    CHECK(read_account(provider, "mira", NAULA_ACCOUNT_PERSON, &account, &refusal) == NAULA_OK);
    naula_public_account_release(&account);
    CHECK(provider->public_reader->memberships(provider->public_reader->context, NULL, "mira", FACT_TOKEN, &names, &count, &refusal) ==
          NAULA_OK);
    CHECK(count == 1 && names != NULL);
    naula_name_list_release(names, count);
    CHECK(provider->public_reader->repositories(provider->public_reader->context, NULL, "mira", NAULA_ACCOUNT_PERSON, FACT_TOKEN, &repositories,
                                        &count, &refusal) == NAULA_OK);
    CHECK(count == 1 && repositories != NULL && repositories->repository.visibility == NAULA_VISIBILITY_PUBLIC);
    naula_public_repository_list_release(repositories, count);
    CHECK(read_releases(provider, &releases, &refusal) == NAULA_OK && releases.count == 0);
    naula_public_releases_release(&releases);
}

static void a_run_that_remembers_reads_them_and_a_dry_run_offers_none(void) {
    fact_routes world = {0};
    naula_providers *providers = NULL;
    fact_person(&world, "mira");
    fact_answer(&world, "/users/mira/orgs?per_page=100&page=1", 200, "[{\"login\":\"loomwork\",\"id\":2}]");
    fact_repos(&world, "users", "mira", fact_repo(NUMBER, "mira", "clock", "", 1, PUBLIC_REPO));
    fact_releases(&world, NUMBER, "");
    fact_start(&world);
    CHECK(naula_providers_open(&providers) == NAULA_OK);
    check_every_call(naula_providers_find(providers, "github", NULL));
    CHECK(naula_providers_remember(providers) == NAULA_OK);
    check_every_call(naula_providers_find(providers, "github", NULL));
    naula_memory_release(fact_stop(&world));
    uint32_t supported = 0;
    int anonymous = 0;
    CHECK(github()->describe(NULL, &supported, &anonymous) == NAULA_OK && (supported & NAULA_OP_PUBLIC_FACTS) != 0);
    CHECK(naula_providers_rehearse(providers) == NAULA_OK);
    const naula_provider *rehearsed = naula_providers_find(providers, "github", NULL);
    CHECK(!naula_provider_offers_facts(rehearsed));
    CHECK(rehearsed->describe(rehearsed->context, &supported, &anonymous) == NAULA_OK);
    CHECK(supported != 0 && (supported & NAULA_OP_PUBLIC_FACTS) == 0);
    CHECK(!naula_provider_offers_facts(naula_providers_find(providers, "gitea", NULL)));
    CHECK(!naula_provider_offers_facts(naula_providers_find(providers, "web", NULL)));
    naula_providers_close(providers);
}

static naula_status read_linked_pages(unsigned last, unsigned named_last, naula_public_releases *out,
                                      naula_refusal *refusal) {
    fact_routes world = {0};
    for (unsigned page = 1; page <= last; page++) {
        add_release_page(&world, page, page, 1, 0);
        fact_say(&world, page < named_last ? "Link: <https://git.example/next>; rel=\"next\"\r\n" : NULL);
    }
    fact_start(&world);
    naula_status status = read_releases(github(), out, refusal);
    naula_memory_release(fact_stop(&world));
    return status;
}

static void a_list_is_read_as_far_as_the_host_names_pages_and_never_cut(void) {
    naula_refusal refusal = fresh_refusal();
    naula_public_releases releases;
    CHECK(read_linked_pages(70, 70, &releases, &refusal) == NAULA_OK && releases.count == 70);
    naula_public_releases_release(&releases);
    CHECK(read_linked_pages(100, 101, &releases, &refusal) == NAULA_REFUSED && releases.count == 0);
    check_text(refusal.code, "too_many_releases", "a list with no end");
}

static void a_list_whose_page_got_shorter_is_refused(void) {
    fact_routes world = {0};
    naula_refusal refusal = fresh_refusal();
    naula_public_releases releases;
    add_release_page(&world, 1, 1, 100, 1);
    add_release_page(&world, 1, 1, 99, 0);
    add_release_page(&world, 2, 102, 7, 0);
    fact_start(&world);
    CHECK(read_releases(github(), &releases, &refusal) == NAULA_REFUSED && releases.count == 0);
    check_text(refusal.code, "listing_changed", "a page that got shorter");
    naula_memory_release(fact_stop(&world));
}

int main(void) {
    naula_json_use_allocator();
    download_allow_plain_http(1);
    an_account_says_what_it_is();
    an_account_out_of_shape_is_refused();
    a_name_that_is_no_name_is_never_sent();
    releases_are_read_to_the_last_page();
    a_list_that_moved_while_it_was_read_is_refused();
    a_release_that_does_not_say_enough_is_never_guessed();
    a_run_that_remembers_reads_them_and_a_dry_run_offers_none();
    a_list_is_read_as_far_as_the_host_names_pages_and_never_cut();
    a_list_whose_page_got_shorter_is_refused();
    return check_summary("provider_github_facts_test");
}
