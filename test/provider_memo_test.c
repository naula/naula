#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "naula/memory.h"
#include "naula/provider.h"

#define BRANCH "development"
#define WHOLE_COMMIT "0123456789012345678901234567890123456789"

/** What the counted host shows now, and how often it was asked for it. */
static const char *shown_name;
static const char *shown_file;
static int is_listed_whole;
static int is_silent;
static int looks_up_anyone;
static unsigned lookups;
static unsigned file_reads;
static unsigned known_file_reads;

static void start_host(void) {
    shown_name = "before";
    shown_file = "old";
    is_listed_whole = 1;
    is_silent = 0;
    looks_up_anyone = 1;
    lookups = 0;
    file_reads = 0;
    known_file_reads = 0;
}

static naula_status counted_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    (void)context;
    *supported = NAULA_OP_LOOKUP | NAULA_OP_RENAME;
    *anonymous_lookup = looks_up_anyone;
    return NAULA_OK;
}

static naula_status fill(uint64_t number, naula_repository *out) {
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->number = number;
    out->visibility = NAULA_VISIBILITY_PUBLIC;
    out->account = naula_memory_duplicate_text("alpha");
    out->name = naula_memory_duplicate_text(shown_name);
    return out->account == NULL || out->name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status keep_silent(naula_refusal *refusal) {
    naula_refuse(refusal, "timed_out", "try again", "the counted host does not answer");
    return NAULA_TIMED_OUT;
}

static naula_status counted_lookup(void *context, const char *host, uint64_t number, const char *token,
                                   naula_repository *out, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    lookups++;
    return is_silent ? keep_silent(refusal) : fill(number, out);
}

static naula_status unused(naula_refusal *refusal) {
    naula_refuse(refusal, "unsupported_operation", "use another operation", "the counted provider lacks it");
    return NAULA_REFUSED;
}

static uint64_t found_number;
static unsigned finds;
static int is_rate_limited;

static naula_status counted_find(void *context, const char *host, const char *account, const char *name,
                                 const char *token, uint64_t *number, naula_refusal *refusal) {
    (void)context, (void)host, (void)account, (void)name, (void)token;
    finds++;
    if (is_rate_limited) {
        naula_refuse(refusal, "rate_limited", "wait", "the counted host's budget is spent");
        return NAULA_REFUSED;
    }
    *number = found_number;
    return NAULA_OK;
}

static naula_status counted_read_file(void *context, const char *host, uint64_t number, const char *ref,
                                      const char *path, const char *token, uint8_t **bytes, size_t *length,
                                      naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)ref, (void)path, (void)token;
    file_reads++;
    if (is_silent) {
        return keep_silent(refusal);
    }
    *bytes = (uint8_t *)naula_memory_duplicate_text(shown_file);
    *length = strlen(shown_file);
    return *bytes == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status counted_read_known_file(void *context, const char *host, uint64_t number, const char *ref,
                                            const char *path, const char *token, uint8_t **bytes, size_t *length,
                                            naula_refusal *refusal) {
    known_file_reads++;
    return counted_read_file(context, host, number, ref, path, token, bytes, length, refusal);
}

static naula_status counted_contains(void *context, const char *host, uint64_t number, const char *ref,
                                     const char *commit, const char *token, int *contained, naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)ref, (void)commit, (void)token, (void)contained;
    return unused(refusal);
}

static naula_status counted_commit(void *context, const char *host, uint64_t number, const char *ref,
                                   const char *token, naula_commit *out, naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)ref, (void)token, (void)out;
    return unused(refusal);
}

static naula_status counted_list(void *context, const char *host, const char *account, const char *token,
                                 naula_repository **out, size_t *count, naula_refusal *refusal) {
    (void)context, (void)host, (void)account, (void)token, (void)refusal;
    *count = 0;
    *out = naula_memory_allocate(sizeof **out);
    if (*out == NULL || fill(7, *out) != NAULA_OK) {
        return NAULA_OUT_OF_MEMORY;
    }
    (*out)->is_whole = is_listed_whole;
    *count = 1;
    return NAULA_OK;
}

static naula_status counted_release_index(void *context, const char *host, uint64_t number, const char *tag,
                                          const char *asset, const char *token, naula_release_index *out,
                                          naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)tag, (void)asset, (void)token, (void)out;
    return unused(refusal);
}

static naula_status counted_create(void *context, const char *host, const char *account, const char *name,
                                   const naula_metadata *metadata, const char *token, uint64_t *number,
                                   naula_refusal *refusal) {
    (void)context, (void)host, (void)account, (void)name, (void)metadata, (void)token, (void)number;
    return unused(refusal);
}

static naula_status counted_rename(void *context, const char *host, uint64_t number, const char *name,
                                   const char *token, naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)name, (void)token, (void)refusal;
    return NAULA_OK;
}

static naula_status counted_transfer(void *context, const char *host, uint64_t number, const char *account,
                                     const char *token, naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)account, (void)token;
    return unused(refusal);
}

static naula_status counted_archive(void *context, const char *host, uint64_t number, const char *token,
                                    naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)token;
    return unused(refusal);
}

static naula_status counted_read_metadata(void *context, const char *host, uint64_t number, const char *token,
                                          naula_metadata *out, naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)token, (void)out;
    return unused(refusal);
}

static naula_status counted_write_metadata(void *context, const char *host, uint64_t number,
                                           const naula_metadata *wanted, const char *token, uint32_t *applied,
                                           naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)wanted, (void)token, (void)applied;
    return unused(refusal);
}

static naula_status counted_account(void *context, const char *host, const char *account, const char *token,
                                    naula_refusal *refusal) {
    (void)context, (void)host, (void)account, (void)token;
    return unused(refusal);
}

static naula_status counted_role(void *context, const char *host, const char *account, const char *token,
                                 uint32_t *role, naula_refusal *refusal) {
    (void)role;
    return counted_account(context, host, account, token, refusal);
}

static naula_status counted_rename_account(void *context, const char *host, const char *account, const char *name,
                                           const char *token, naula_refusal *refusal) {
    (void)name;
    return counted_account(context, host, account, token, refusal);
}

static naula_status counted_checks(void *context, const char *host, uint64_t number, const char *commit,
                                   const char *token, naula_check **out, size_t *count, naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)commit, (void)token, (void)out, (void)count;
    return unused(refusal);
}

static naula_status counted_rerun(void *context, const char *host, uint64_t number, uint64_t check, const char *token,
                                  naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)check, (void)token;
    return unused(refusal);
}

static const naula_provider counted = {
    sizeof(naula_provider), "counted", NULL, counted_describe, counted_lookup, counted_find,
    counted_read_file, counted_contains, counted_commit, counted_list, counted_release_index, counted_create,
    counted_rename, counted_transfer, counted_archive, counted_read_metadata, counted_write_metadata, counted_role,
    counted_account, counted_rename_account, counted_checks, counted_rerun, NULL, NULL, NULL, NULL,
    NULL, NULL, counted_read_known_file, NULL,
};

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

/** The counted host behind a memory, and, for a dry run, a rehearsal above it as the command line builds them. */
static const naula_provider *open_counted(naula_providers **providers, int is_rehearsed) {
    naula_refusal refusal = fresh_refusal();
    start_host();
    CHECK(naula_providers_open(providers) == NAULA_OK);
    CHECK(naula_providers_register(*providers, &counted, &refusal) == NAULA_OK);
    CHECK(naula_providers_remember(*providers) == NAULA_OK);
    CHECK(!is_rehearsed || naula_providers_rehearse(*providers) == NAULA_OK);
    const naula_provider *provider = naula_providers_find(*providers, "counted", &refusal);
    CHECK(provider != NULL);
    return provider;
}

static naula_status look_up_as(const naula_provider *provider, const char *token, uint64_t number, char name[64]) {
    naula_repository repository;
    memset(&repository, 0, sizeof repository);
    repository.size = sizeof repository;
    naula_refusal refusal = fresh_refusal();
    naula_status status = provider->lookup(provider->context, NULL, number, token, &repository, &refusal);
    CHECK(status != NAULA_OK || repository.visibility == NAULA_VISIBILITY_PUBLIC);
    snprintf(name, 64, "%s", repository.name == NULL ? "" : repository.name);
    naula_repository_release(&repository);
    return status;
}

static void expect_name(const naula_provider *provider, const char *name, const char *what) {
    char found[64];
    CHECK(look_up_as(provider, NULL, 7, found) == NAULA_OK);
    check_text(found, name, what);
}

static void expect_file(const naula_provider *provider, const char *ref, const char *text, const char *what) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    char found[64];
    naula_refusal refusal = fresh_refusal();
    CHECK(provider->read_file(provider->context, NULL, 7, ref, "repo.json", NULL, &bytes, &length, &refusal) == NAULA_OK);
    snprintf(found, sizeof found, "%.*s", (int)length, bytes == NULL ? "" : (const char *)bytes);
    check_text(found, text, what);
    naula_memory_release(bytes);
}

static void list(const naula_provider *provider, const char *token) {
    naula_repository *listed = NULL;
    size_t count = 0;
    naula_refusal refusal = fresh_refusal();
    CHECK(provider->list_repos(provider->context, NULL, "alpha", token, &listed, &count, &refusal) == NAULA_OK);
    CHECK(count == 1);
    naula_repository_list_release(listed, count);
}

static void rename_to(const naula_provider *provider, const char *name) {
    naula_refusal refusal = fresh_refusal();
    CHECK(provider->rename(provider->context, "example.org", 7, name, NULL, &refusal) == NAULA_OK);
}

/** A write through a provider forgets every answer, whichever spelling of a host either was asked with. */
static void a_write_forgets_every_answer(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    expect_name(provider, "before", "the first lookup");
    expect_name(provider, "before", "the same lookup again");
    CHECK(lookups == 1);
    shown_name = "after";
    rename_to(provider, "after");
    expect_name(provider, "after", "the lookup after the rename");
    CHECK(lookups == 2);
    naula_providers_close(providers);
}

static void a_listing_answers_the_lookups_of_what_it_told_whole(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    list(provider, NULL);
    expect_name(provider, "before", "a listed repo");
    CHECK(lookups == 0);
    shown_name = "after";
    rename_to(provider, "after");
    expect_name(provider, "after", "a listed repo after a write");
    CHECK(lookups == 1);
    naula_providers_close(providers);
}

static void a_newer_listing_replaces_an_older_answer(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    expect_name(provider, "before", "a repo looked up");
    shown_name = "after";
    list(provider, NULL);
    expect_name(provider, "after", "the repo as the listing showed it since");
    CHECK(lookups == 1);
    naula_providers_close(providers);
}

static void a_gap_in_a_listing_is_asked_about(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    is_listed_whole = 0;
    list(provider, NULL);
    expect_name(provider, "before", "a repo listed in part");
    CHECK(lookups == 1);
    naula_providers_close(providers);
}

/** A number no listing showed is asked about, and one the host keeps silent on stays unanswered, now and the next time. */
static void what_no_listing_showed_is_asked_of_the_host(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    char name[64];
    list(provider, NULL);
    is_silent = 1;
    CHECK(look_up_as(provider, NULL, 8, name) == NAULA_TIMED_OUT);
    CHECK(look_up_as(provider, NULL, 8, name) == NAULA_TIMED_OUT);
    CHECK(lookups == 2);
    is_silent = 0;
    CHECK(look_up_as(provider, NULL, 8, name) == NAULA_OK);
    naula_providers_close(providers);
}

static void a_listing_speaks_for_its_own_token_alone(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    char name[64];
    list(provider, "one");
    CHECK(look_up_as(provider, "one", 7, name) == NAULA_OK && lookups == 0);
    CHECK(look_up_as(provider, "other", 7, name) == NAULA_OK && lookups == 1);
    CHECK(look_up_as(provider, NULL, 7, name) == NAULA_OK && lookups == 2);
    naula_providers_forget(providers);
    looks_up_anyone = 0;
    list(provider, NULL);
    CHECK(look_up_as(provider, NULL, 7, name) == NAULA_OK && lookups == 3);
    naula_providers_close(providers);
}

static void a_file_read_by_branch_is_kept_until_a_write(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    expect_file(provider, BRANCH, "old", "the first read");
    expect_file(provider, BRANCH, "old", "the same read again");
    CHECK(file_reads == 1);
    shown_file = "new";
    rename_to(provider, "after");
    expect_file(provider, BRANCH, "new", "the read after a write");
    shown_file = "pushed";
    naula_providers_forget(providers);
    expect_file(provider, BRANCH, "pushed", "the read after a push");
    CHECK(file_reads == 3);
    naula_providers_close(providers);
}

static uint64_t find_it(const naula_provider *provider) {
    uint64_t number = 0;
    naula_refusal refusal = fresh_refusal();
    CHECK(provider->find(provider->context, NULL, "alpha", "tool", NULL, &number, &refusal) == NAULA_OK);
    return number;
}

/** Somebody may make the repo a moment later, so that a name was free is never answered from memory. */
static void a_name_nobody_held_is_asked_for_again(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    finds = 0;
    found_number = 0;
    CHECK(find_it(provider) == 0);
    found_number = 7;
    CHECK(find_it(provider) == 7 && finds == 2);
    CHECK(find_it(provider) == 7 && finds == 2);
    naula_providers_close(providers);
}

/** The counted listing holds `before`, number 7, and is kept as lacking nothing for `token`. */
static void keep_names(naula_providers *providers, const char *token) {
    naula_repository listed;
    CHECK(fill(7, &listed) == NAULA_OK);
    naula_providers_keep_names(providers, "counted", NULL, "alpha", token, &listed, 1);
    naula_repository_release(&listed);
}

static int lacks(const naula_providers *providers, const char *account, const char *name, const char *token) {
    return naula_providers_lacks_name(providers, "counted", NULL, account, name, token);
}

static void a_kept_listing_says_which_names_it_lacks(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    CHECK(!lacks(providers, "alpha", "tool", NULL));
    keep_names(providers, NULL);
    CHECK(naula_providers_keeps_names(providers, "counted", NULL, "alpha", NULL));
    CHECK(lacks(providers, "alpha", "tool", NULL));
    CHECK(!lacks(providers, "alpha", "before", NULL) && !lacks(providers, "alpha", "BEFORE", NULL));
    CHECK(!lacks(providers, "beta", "tool", NULL) && !lacks(providers, "alpha", "tool", "other"));
    rename_to(provider, "after");
    CHECK(!naula_providers_keeps_names(providers, "counted", NULL, "alpha", NULL));
    CHECK(!lacks(providers, "alpha", "tool", NULL));
    naula_providers_close(providers);
}

/** A repo is made where a find answers nothing, so a kept listing never answers that for the host. */
static void a_find_of_a_name_a_kept_listing_lacks_is_asked(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    keep_names(providers, NULL);
    finds = 0;
    found_number = 9;
    CHECK(find_it(provider) == 9 && finds == 1);
    naula_providers_close(providers);
}

/** A host that is asked nothing more has not answered, so a search there must hear that and not what was kept. */
static void a_kept_listing_of_a_spent_host_lacks_no_name(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    uint64_t number = 0;
    naula_refusal refusal = fresh_refusal();
    keep_names(providers, NULL);
    CHECK(lacks(providers, "alpha", "tool", NULL));
    is_rate_limited = 1;
    CHECK(provider->find(provider->context, NULL, "alpha", "tool", NULL, &number, &refusal) == NAULA_REFUSED);
    is_rate_limited = 0;
    CHECK(!lacks(providers, "alpha", "tool", NULL));
    naula_providers_close(providers);
}

static void a_kept_listing_is_forgotten_alone(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    expect_name(provider, "before", "a repo looked up");
    keep_names(providers, NULL);
    naula_providers_forget_names(providers);
    CHECK(!lacks(providers, "alpha", "tool", NULL));
    expect_name(provider, "before", "the lookup still");
    CHECK(lookups == 1);
    naula_providers_close(providers);
}

static void an_unread_file_is_asked_for_again(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal refusal = fresh_refusal();
    is_silent = 1;
    CHECK(provider->read_file(provider->context, NULL, 7, BRANCH, "repo.json", NULL, &bytes, &length, &refusal) ==
          NAULA_TIMED_OUT);
    is_silent = 0;
    expect_file(provider, BRANCH, "old", "the read once the host answers");
    CHECK(file_reads == 2);
    naula_providers_close(providers);
}

/** What a branch held and what a listing told may be old by the next write; a commit's file and an asked lookup are kept. */
static void what_passes_is_forgotten_alone(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    expect_file(provider, BRANCH, "old", "a file by branch");
    expect_file(provider, WHOLE_COMMIT, "old", "a file by commit");
    expect_name(provider, "before", "a repo looked up");
    shown_file = "new";
    naula_providers_forget_passing(providers);
    expect_file(provider, BRANCH, "new", "the branch since");
    expect_file(provider, WHOLE_COMMIT, "old", "the commit still");
    expect_name(provider, "before", "the repo still");
    CHECK(file_reads == 3 && lookups == 1);
    list(provider, NULL);
    shown_name = "after";
    naula_providers_forget_passing(providers);
    expect_name(provider, "after", "a listed repo since");
    CHECK(lookups == 2);
    naula_providers_close(providers);
}

static void a_file_of_a_known_repo_is_read_in_one_request(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 0);
    expect_file(provider, BRANCH, "old", "a file of a repo not looked up");
    CHECK(file_reads == 1 && known_file_reads == 0);
    naula_providers_forget(providers);
    expect_name(provider, "before", "the repo");
    expect_file(provider, BRANCH, "old", "a file of a repo looked up");
    CHECK(file_reads == 2 && known_file_reads == 1);
    rename_to(provider, "after");
    expect_file(provider, BRANCH, "old", "a file after a write");
    CHECK(file_reads == 3 && known_file_reads == 1);
    naula_providers_close(providers);
}

/** No rehearsed write reaches the host, so its answers stand, and the rehearsal shows the write over them. */
static void a_rehearsed_write_keeps_what_the_host_answered(void) {
    naula_providers *providers = NULL;
    const naula_provider *provider = open_counted(&providers, 1);
    expect_name(provider, "before", "the name before");
    expect_file(provider, BRANCH, "old", "the file before");
    naula_refusal refusal = fresh_refusal();
    CHECK(provider->rename(provider->context, NULL, 7, "after", NULL, &refusal) == NAULA_OK);
    expect_name(provider, "after", "the rehearsed name");
    expect_file(provider, BRANCH, "old", "the file after");
    CHECK(lookups == 1 && file_reads == 1);
    naula_providers_close(providers);
}

int main(void) {
    a_write_forgets_every_answer();
    a_listing_answers_the_lookups_of_what_it_told_whole();
    a_newer_listing_replaces_an_older_answer();
    a_gap_in_a_listing_is_asked_about();
    what_no_listing_showed_is_asked_of_the_host();
    a_listing_speaks_for_its_own_token_alone();
    a_file_read_by_branch_is_kept_until_a_write();
    a_name_nobody_held_is_asked_for_again();
    a_kept_listing_says_which_names_it_lacks();
    a_find_of_a_name_a_kept_listing_lacks_is_asked();
    a_kept_listing_of_a_spent_host_lacks_no_name();
    a_kept_listing_is_forgotten_alone();
    an_unread_file_is_asked_for_again();
    what_passes_is_forgotten_alone();
    a_file_of_a_known_repo_is_read_in_one_request();
    a_rehearsed_write_keeps_what_the_host_answered();
    return check_summary("provider_memo_test");
}
