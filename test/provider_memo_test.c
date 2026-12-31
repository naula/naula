#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "naula/memory.h"
#include "naula/provider.h"

static unsigned lookups;

static naula_status counted_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    (void)context;
    *supported = NAULA_OP_LOOKUP | NAULA_OP_RENAME;
    *anonymous_lookup = 1;
    return NAULA_OK;
}

static naula_status counted_lookup(void *context, const char *host, uint64_t number, const char *token,
                                   naula_repository *out, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    (void)refusal;
    lookups++;
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->number = number;
    out->visibility = NAULA_VISIBILITY_PUBLIC;
    out->account = naula_memory_duplicate_text("alpha");
    out->name = naula_memory_duplicate_text(lookups == 1 ? "before" : "after");
    return out->account == NULL || out->name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status unused(naula_refusal *refusal) {
    naula_refuse(refusal, "unsupported_operation", "use another operation", "the counted provider lacks it");
    return NAULA_REFUSED;
}

static naula_status counted_find(void *context, const char *host, const char *account, const char *name,
                                 const char *token, uint64_t *number, naula_refusal *refusal) {
    (void)context, (void)host, (void)account, (void)name, (void)token, (void)number;
    return unused(refusal);
}

static naula_status counted_read_file(void *context, const char *host, uint64_t number, const char *ref,
                                      const char *path, const char *token, uint8_t **bytes, size_t *length,
                                      naula_refusal *refusal) {
    (void)context, (void)host, (void)number, (void)ref, (void)path, (void)token, (void)bytes, (void)length;
    return unused(refusal);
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
    (void)context, (void)host, (void)account, (void)token, (void)out, (void)count;
    return unused(refusal);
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

static const naula_provider counted = {
    offsetof(naula_provider, account_role), "counted", NULL, counted_describe, counted_lookup, counted_find,
    counted_read_file, counted_contains, counted_commit, counted_list, counted_release_index, counted_create,
    counted_rename, counted_transfer, counted_archive, counted_read_metadata, counted_write_metadata, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
};

static void look_up(const naula_provider *provider, const char *host, char *name, size_t capacity) {
    naula_repository repository;
    memset(&repository, 0, sizeof repository);
    repository.size = sizeof repository;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    CHECK(provider->lookup(provider->context, host, 7, NULL, &repository, &refusal) == NAULA_OK);
    CHECK(repository.visibility == NAULA_VISIBILITY_PUBLIC);
    snprintf(name, capacity, "%s", repository.name == NULL ? "" : repository.name);
    naula_repository_release(&repository);
}

/** A write through a provider forgets every answer, whichever spelling of a host either was asked with. */
static void a_write_forgets_every_answer(void) {
    naula_providers *providers = NULL;
    CHECK(naula_providers_open(&providers) == NAULA_OK);
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    CHECK(naula_providers_register(providers, &counted, &refusal) == NAULA_OK);
    CHECK(naula_providers_remember(providers) == NAULA_OK);
    const naula_provider *provider = naula_providers_find(providers, "counted", &refusal);
    CHECK(provider != NULL);
    if (provider == NULL) {
        naula_providers_close(providers);
        return;
    }
    char name[64];
    look_up(provider, NULL, name, sizeof name);
    look_up(provider, NULL, name, sizeof name);
    CHECK(lookups == 1);
    CHECK(provider->rename(provider->context, "example.org", 7, "after", NULL, &refusal) == NAULA_OK);
    look_up(provider, NULL, name, sizeof name);
    CHECK(lookups == 2);
    check_text(name, "after", "the lookup after the rename");
    naula_providers_close(providers);
}

int main(void) {
    a_write_forgets_every_answer();
    return check_summary("provider_memo_test");
}
