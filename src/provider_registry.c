#include <stddef.h>
#include <string.h>

#include "naula/memory.h"
#include "naula/provider.h"
#include "provider_memo_internal.h"
#include "provider_rehearsal_internal.h"

struct naula_providers {
    naula_provider **entries;
    size_t count;
    size_t capacity;
    void **rehearsals;
    void **memos;
};

static int covers_first_shape(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, release_index) + sizeof provider->release_index;
}

int naula_provider_offers_writes(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, write_metadata) + sizeof provider->write_metadata;
}

static int has_every_write(const naula_provider *provider) {
    return provider->create != NULL && provider->rename != NULL && provider->transfer != NULL &&
           provider->archive != NULL && provider->read_metadata != NULL && provider->write_metadata != NULL;
}

int naula_provider_offers_accounts(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, rename_account) + sizeof provider->rename_account;
}

int naula_provider_tells_hiding(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, listing_may_hide) + sizeof provider->listing_may_hide &&
           provider->listing_may_hide != NULL;
}

int naula_provider_completes_facts(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, complete_facts) + sizeof provider->complete_facts &&
           provider->complete_facts != NULL;
}

int naula_provider_reads_known_files(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, read_known_file) + sizeof provider->read_known_file &&
           provider->read_known_file != NULL;
}

int naula_provider_offers_facts(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, public_reader) + sizeof provider->public_reader &&
           provider->public_reader != NULL &&
           provider->public_reader->size >=
               offsetof(naula_public_reader, lookup) + sizeof provider->public_reader->lookup;
}

int naula_provider_writes_ci(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, ci_made) + sizeof provider->ci_made && provider->ci_files != NULL &&
           provider->ci_made != NULL;
}

const char *const *naula_provider_ci_protected(const naula_provider *provider) {
    static const char *const none[] = {NULL};
    int is_covered = provider->size >= offsetof(naula_provider, ci_protected) + sizeof provider->ci_protected;
    return is_covered && provider->ci_protected != NULL ? provider->ci_protected : none;
}

void naula_ci_file_list_release(naula_ci_file *files, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(files[index].path);
        naula_memory_release(files[index].bytes);
    }
    naula_memory_release(files);
}

static int has_every_account_call(const naula_provider *provider) {
    return provider->account_role != NULL && provider->create_account != NULL && provider->rename_account != NULL;
}

int naula_provider_offers_checks(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, rerun) + sizeof provider->rerun;
}

int naula_provider_marks_commits(const naula_provider *provider) {
    return provider->size >= offsetof(naula_provider, mark_commit) + sizeof provider->mark_commit &&
           provider->mark_commit != NULL;
}

static int has_every_check_call(const naula_provider *provider) {
    return provider->read_checks != NULL && provider->rerun != NULL;
}

static naula_status refuse_older_provider(naula_refusal *refusal) {
    naula_refuse(refusal, "unsupported_operation", "install a newer version of the provider's plugin",
                 "the provider was built before naula could read a commit's checks");
    return NAULA_REFUSED;
}

static naula_status older_provider_read_checks(void *context, const char *host, uint64_t number, const char *commit,
                                               const char *token, naula_check **out, size_t *count,
                                               naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)number;
    (void)commit;
    (void)token;
    *out = NULL;
    *count = 0;
    return refuse_older_provider(refusal);
}

static naula_status older_provider_rerun(void *context, const char *host, uint64_t number, uint64_t check,
                                         const char *token, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)number;
    (void)check;
    (void)token;
    return refuse_older_provider(refusal);
}

static int has_every_function(const naula_provider *provider) {
    return provider->describe != NULL && provider->lookup != NULL && provider->find != NULL &&
           provider->read_file != NULL && provider->contains != NULL && provider->commit != NULL &&
           provider->list_repos != NULL && provider->release_index != NULL &&
           (!naula_provider_offers_writes(provider) || has_every_write(provider)) &&
           (!naula_provider_offers_accounts(provider) || has_every_account_call(provider)) &&
           (!naula_provider_offers_checks(provider) || has_every_check_call(provider));
}

static const naula_provider *entry_for(const naula_providers *providers, const char *word) {
    for (size_t index = 0; index < providers->count; index++) {
        if (strcmp(providers->entries[index]->word, word) == 0) {
            return providers->entries[index];
        }
    }
    return NULL;
}

static int make_room(naula_providers *providers) {
    if (providers->count < providers->capacity) {
        return 1;
    }
    size_t capacity = providers->capacity == 0 ? 8 : providers->capacity * 2;
    naula_provider **entries = naula_memory_reallocate(providers->entries, capacity * sizeof *entries);
    if (entries == NULL) {
        return 0;
    }
    providers->entries = entries;
    providers->capacity = capacity;
    return 1;
}

naula_status naula_providers_register(naula_providers *providers, const naula_provider *provider,
                                      naula_refusal *refusal) {
    if (!covers_first_shape(provider) || !has_every_function(provider) || provider->word == NULL ||
        provider->word[0] == '\0') {
        naula_refuse(refusal, "invalid_provider", "fill every function the provider's size covers and name its word",
                     "the provider is smaller than its first shape or names no word");
        return NAULA_REFUSED;
    }
    if (providers->rehearsals != NULL || providers->memos != NULL) {
        naula_refuse(refusal, "providers-rehearsed", "register every provider before the registry is rehearsed",
                     "the registry is a dry run's rehearsal, and a provider added now would send its writes");
        return NAULA_REFUSED;
    }
    if (entry_for(providers, provider->word) != NULL) {
        naula_refuse(refusal, "provider_word_taken", "register one provider per word, or name another word",
                     "a provider for %s is already registered", provider->word);
        return NAULA_REFUSED;
    }
    naula_provider *copy = naula_memory_allocate(sizeof *copy);
    if (copy == NULL || !make_room(providers)) {
        naula_memory_release(copy);
        return NAULA_OUT_OF_MEMORY;
    }
    memset(copy, 0, sizeof *copy);
    uint32_t kept = provider->size < sizeof *copy ? provider->size : (uint32_t)sizeof *copy;
    memcpy(copy, provider, kept);
    copy->size = kept;
    if (!naula_provider_offers_checks(copy)) {
        copy->read_checks = older_provider_read_checks;
        copy->rerun = older_provider_rerun;
    }
    providers->entries[providers->count++] = copy;
    return NAULA_OK;
}

const naula_provider *naula_provider_built_in(size_t index) {
    const naula_provider *const built_in[] = {naula_provider_github(), naula_provider_gitea(), naula_provider_forgejo(),
                                              naula_provider_web()};
    return index < sizeof built_in / sizeof built_in[0] ? built_in[index] : NULL;
}

naula_status naula_providers_open(naula_providers **providers) {
    naula_providers *opened = naula_memory_allocate(sizeof *opened);
    if (opened == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(opened, 0, sizeof *opened);
    for (size_t index = 0; naula_provider_built_in(index) != NULL; index++) {
        naula_status status = naula_providers_register(opened, naula_provider_built_in(index), NULL);
        if (status != NAULA_OK) {
            naula_providers_close(opened);
            return status;
        }
    }
    *providers = opened;
    return NAULA_OK;
}

const naula_provider *naula_providers_find(const naula_providers *providers, const char *word,
                                           naula_refusal *refusal) {
    const naula_provider *found = entry_for(providers, word);
    if (found == NULL) {
        naula_refuse(refusal, "unknown_provider", NAULA_UNKNOWN_PROVIDER_FIX,
                     "no provider is built in or installed for %s", word);
    }
    return found;
}

void naula_providers_close(naula_providers *providers) {
    if (providers == NULL) {
        return;
    }
    for (size_t index = 0; index < providers->count; index++) {
        naula_memory_release(providers->entries[index]);
        if (providers->rehearsals != NULL) {
            naula_rehearsal_release(providers->rehearsals[index]);
        }
        if (providers->memos != NULL) {
            naula_memo_release(providers->memos[index]);
        }
    }
    naula_memory_release(providers->rehearsals);
    naula_memory_release(providers->memos);
    naula_memory_release(providers->entries);
    naula_memory_release(providers);
}

naula_status naula_providers_rehearse(naula_providers *providers) {
    if (providers->rehearsals != NULL) {
        return NAULA_OK;
    }
    void **rehearsals = naula_memory_allocate((providers->count + 1) * sizeof *rehearsals);
    if (rehearsals == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(rehearsals, 0, (providers->count + 1) * sizeof *rehearsals);
    for (size_t index = 0; index < providers->count; index++) {
        naula_status status = naula_rehearsal_wrap(providers->entries[index], &rehearsals[index]);
        if (status != NAULA_OK) {
            for (size_t wrapped = 0; wrapped < index; wrapped++) {
                naula_rehearsal_unwrap(providers->entries[wrapped], rehearsals[wrapped]);
            }
            naula_memory_release(rehearsals);
            return status;
        }
    }
    providers->rehearsals = rehearsals;
    return NAULA_OK;
}

naula_status naula_providers_remember(naula_providers *providers) {
    if (providers->memos != NULL) {
        return NAULA_OK;
    }
    void **memos = naula_memory_allocate((providers->count + 1) * sizeof *memos);
    if (memos == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(memos, 0, (providers->count + 1) * sizeof *memos);
    for (size_t index = 0; index < providers->count; index++) {
        naula_status status = naula_memo_wrap(providers->entries[index], &memos[index]);
        if (status != NAULA_OK) {
            providers->memos = memos;
            return status;
        }
    }
    providers->memos = memos;
    return NAULA_OK;
}

void naula_providers_forget(naula_providers *providers) {
    for (size_t index = 0; providers->memos != NULL && index < providers->count; index++) {
        naula_memo_forget(providers->memos[index]);
    }
}

void naula_providers_forget_passing(naula_providers *providers) {
    for (size_t index = 0; providers->memos != NULL && index < providers->count; index++) {
        naula_memo_forget_passing(providers->memos[index]);
    }
}

static void *memo_for(const naula_providers *providers, const char *word) {
    for (size_t index = 0; providers->memos != NULL && index < providers->count; index++) {
        if (strcmp(providers->entries[index]->word, word) == 0) {
            return providers->memos[index];
        }
    }
    return NULL;
}

int naula_providers_is_spent(const naula_providers *providers, const char *provider, const char *host,
                             naula_refusal *refusal) {
    return naula_memo_is_spent(memo_for(providers, provider), host, refusal);
}

void naula_providers_keep_names(naula_providers *providers, const char *provider, const char *host, const char *account,
                                const char *token, const naula_repository *listed, size_t count) {
    naula_memo_keep_names(memo_for(providers, provider), host, account, token, listed, count);
}

int naula_providers_keeps_names(const naula_providers *providers, const char *provider, const char *host,
                                const char *account, const char *token) {
    return naula_memo_keeps_names(memo_for(providers, provider), host, account, token);
}

int naula_providers_lacks_name(const naula_providers *providers, const char *provider, const char *host,
                               const char *account, const char *name, const char *token) {
    return naula_memo_lacks_name(memo_for(providers, provider), host, account, name, token);
}

void naula_providers_forget_names(naula_providers *providers) {
    for (size_t index = 0; providers->memos != NULL && index < providers->count; index++) {
        naula_memo_forget_names(providers->memos[index]);
    }
}
