#include <string.h>

#include "forge_common.h"
#include "naula/memory.h"
#include "provider_memo_internal.h"
#include "resolve_internal.h"

typedef enum memo_kind { MEMO_LOOKUP, MEMO_FIND, MEMO_FILE, MEMO_ROLE, MEMO_HIDING } memo_kind;

/**
 * One answer a host gave in this run, keyed by what was asked and the token it was asked with. `repositories` holds
 * a lookup's one repository; `found` a find's answer, `bytes` a file, `role` a role, `may_hide` what a token may miss.
 */
typedef struct memo_entry {
    memo_kind kind;
    char *host;
    char *token;
    uint64_t number;
    char *first;
    char *second;
    naula_repository *repositories;
    size_t repository_count;
    uint8_t *bytes;
    size_t length;
    uint64_t found;
    uint32_t role;
    int may_hide;
} memo_entry;

/** The host whose request budget ran out in this run, and the refusal it gave, which every later read is given. */
typedef struct spent_host {
    char *host;
    naula_refusal refusal;
} spent_host;

typedef struct memo {
    naula_provider real;
    memo_entry *entries;
    size_t count;
    spent_host *spent;
    size_t spent_count;
} memo;

static int same_text(const char *left, const char *right) {
    return left == NULL || right == NULL ? left == right : strcmp(left, right) == 0;
}

static int same_host(const memo *subject, const char *left, const char *right) {
    return naula_resolver_same_host(subject->real.word, left, right);
}

static void release_entry(memo_entry *entry) {
    naula_memory_release(entry->host);
    if (entry->token != NULL) {
        naula_overwrite(entry->token, strlen(entry->token));
    }
    naula_memory_release(entry->token);
    naula_memory_release(entry->first);
    naula_memory_release(entry->second);
    naula_repository_list_release(entry->repositories, entry->repository_count);
    naula_memory_release(entry->bytes);
}

static memo_entry *find_entry(memo *subject, memo_kind kind, const char *host, const char *token, uint64_t number,
                              const char *first, const char *second) {
    for (size_t index = 0; index < subject->count; index++) {
        memo_entry *entry = &subject->entries[index];
        if (entry->kind == kind && entry->number == number && same_host(subject, entry->host, host) &&
            same_text(entry->token, token) && same_text(entry->first, first) && same_text(entry->second, second)) {
            return entry;
        }
    }
    return NULL;
}

static int duplicate(const char *text, char **slot) {
    *slot = NULL;
    return text == NULL || (*slot = naula_memory_duplicate_text(text)) != NULL;
}

/** A new entry for the question, or NULL when memory ran out; the run then simply asks again next time. */
static memo_entry *add_entry(memo *subject, memo_kind kind, const char *host, const char *token, uint64_t number,
                             const char *first, const char *second) {
    memo_entry *grown = naula_memory_reallocate(subject->entries, (subject->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NULL;
    }
    subject->entries = grown;
    memo_entry *entry = &grown[subject->count];
    memset(entry, 0, sizeof *entry);
    entry->kind = kind;
    entry->number = number;
    if (!duplicate(host, &entry->host) || !duplicate(token, &entry->token) || !duplicate(first, &entry->first) ||
        !duplicate(second, &entry->second)) {
        release_entry(entry);
        return NULL;
    }
    subject->count++;
    return entry;
}

/**
 * Forgets every answer: a write may change any of them, and two spellings of one host (none and `github.com`) are one
 * host, so no answer is kept on the strength of a host's name.
 */
static void forget_all(memo *subject) {
    for (size_t index = 0; index < subject->count; index++) {
        release_entry(&subject->entries[index]);
    }
    subject->count = 0;
}

static const spent_host *spent_for(const memo *subject, const char *host) {
    for (size_t index = 0; index < subject->spent_count; index++) {
        if (same_host(subject, subject->spent[index].host, host)) {
            return &subject->spent[index];
        }
    }
    return NULL;
}

/** Answers a read on a host whose budget ran out with the refusal it gave, sending nothing; 0 for any other host. */
static int refuse_spent(const memo *subject, const char *host, naula_status *status, naula_refusal *refusal) {
    const spent_host *spent = spent_for(subject, host);
    if (spent == NULL) {
        return 0;
    }
    if (refusal != NULL) {
        *refusal = spent->refusal;
    }
    *status = NAULA_REFUSED;
    return 1;
}

/** Keeps a `rate_limited` answer, so the rest of the run asks that host nothing more. */
static naula_status heard(memo *subject, const char *host, naula_status status, const naula_refusal *refusal) {
    if (status != NAULA_REFUSED || refusal == NULL || strcmp(refusal->code, "rate_limited") != 0 ||
        spent_for(subject, host) != NULL) {
        return status;
    }
    spent_host *grown = naula_memory_reallocate(subject->spent, (subject->spent_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return status;
    }
    subject->spent = grown;
    spent_host *spent = &grown[subject->spent_count];
    if (!duplicate(host, &spent->host)) {
        return status;
    }
    spent->refusal = *refusal;
    subject->spent_count++;
    return status;
}

static naula_status copy_repository(const naula_repository *from, naula_repository *to) {
    memset(to, 0, sizeof *to);
    to->size = sizeof *to;
    to->number = from->number;
    to->archived = from->archived;
    to->fork_parent = from->fork_parent;
    to->visibility = from->visibility;
    if (!duplicate(from->account, &to->account) || !duplicate(from->name, &to->name) ||
        !duplicate(from->default_branch, &to->default_branch) || !duplicate(from->clone_url, &to->clone_url) ||
        !duplicate(from->etag, &to->etag)) {
        naula_repository_release(to);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static naula_status copy_repositories(const naula_repository *from, size_t count, naula_repository **to) {
    *to = naula_memory_allocate((count + 1) * sizeof **to);
    if (*to == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < count; index++) {
        if (copy_repository(&from[index], &(*to)[index]) != NAULA_OK) {
            naula_repository_list_release(*to, index);
            *to = NULL;
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

static naula_status memo_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    memo *subject = context;
    return subject->real.describe(subject->real.context, supported, anonymous_lookup);
}

static naula_status memo_lookup(void *context, const char *host, uint64_t number, const char *token,
                                naula_repository *out, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    const memo_entry *kept = find_entry(subject, MEMO_LOOKUP, host, token, number, NULL, NULL);
    if (kept != NULL) {
        return copy_repository(kept->repositories, out);
    }
    status = heard(subject, host, subject->real.lookup(subject->real.context, host, number, token, out, refusal),
                   refusal);
    memo_entry *entry = status == NAULA_OK ? add_entry(subject, MEMO_LOOKUP, host, token, number, NULL, NULL) : NULL;
    if (entry != NULL && copy_repositories(out, 1, &entry->repositories) == NAULA_OK) {
        entry->repository_count = 1;
    }
    return status;
}

static naula_status memo_find(void *context, const char *host, const char *account, const char *name,
                              const char *token, uint64_t *number, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    const memo_entry *kept = find_entry(subject, MEMO_FIND, host, token, 0, account, name);
    if (kept != NULL) {
        *number = kept->found;
        return NAULA_OK;
    }
    status = heard(subject, host,
                   subject->real.find(subject->real.context, host, account, name, token, number, refusal), refusal);
    memo_entry *entry = status == NAULA_OK ? add_entry(subject, MEMO_FIND, host, token, 0, account, name) : NULL;
    if (entry != NULL) {
        entry->found = *number;
    }
    return status;
}

/** @implNote Only a file at a whole commit id is kept, since no push can change it. */
static naula_status memo_read_file(void *context, const char *host, uint64_t number, const char *ref,
                                   const char *path, const char *token, uint8_t **bytes, size_t *length,
                                   naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    int keeps = naula_forge_is_whole_commit(ref);
    const memo_entry *kept = keeps ? find_entry(subject, MEMO_FILE, host, token, number, ref, path) : NULL;
    if (kept != NULL) {
        *bytes = naula_memory_allocate(kept->length + 1);
        if (*bytes == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        memcpy(*bytes, kept->bytes, kept->length);
        *length = kept->length;
        return NAULA_OK;
    }
    status = heard(subject, host,
                   subject->real.read_file(subject->real.context, host, number, ref, path, token, bytes, length,
                                           refusal),
                   refusal);
    memo_entry *entry =
        status == NAULA_OK && keeps ? add_entry(subject, MEMO_FILE, host, token, number, ref, path) : NULL;
    if (entry != NULL && (entry->bytes = naula_memory_allocate(*length + 1)) != NULL) {
        memcpy(entry->bytes, *bytes, *length);
        entry->length = *length;
    }
    return status;
}

static naula_status memo_contains(void *context, const char *host, uint64_t number, const char *ref,
                                  const char *commit, const char *token, int *contained, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host,
                 subject->real.contains(subject->real.context, host, number, ref, commit, token, contained, refusal),
                 refusal);
}

static naula_status memo_commit(void *context, const char *host, uint64_t number, const char *ref, const char *token,
                                naula_commit *out, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host, subject->real.commit(subject->real.context, host, number, ref, token, out, refusal),
                 refusal);
}

/**
 * @implNote A listing is always asked again: an org move's preflight must see the account as it stands before its
 * first write, never a listing an earlier step of the run took.
 */
static naula_status memo_list_repos(void *context, const char *host, const char *account, const char *token,
                                    naula_repository **out, size_t *count, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host,
                 subject->real.list_repos(subject->real.context, host, account, token, out, count, refusal), refusal);
}

static naula_status memo_release_index(void *context, const char *host, uint64_t number, const char *tag,
                                       const char *asset, const char *token, naula_release_index *out,
                                       naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host,
                 subject->real.release_index(subject->real.context, host, number, tag, asset, token, out, refusal),
                 refusal);
}

static naula_status memo_create(void *context, const char *host, const char *account, const char *name,
                                const naula_metadata *metadata, const char *token, uint64_t *number,
                                naula_refusal *refusal) {
    memo *subject = context;
    forget_all(subject);
    return subject->real.create(subject->real.context, host, account, name, metadata, token, number, refusal);
}

static naula_status memo_rename(void *context, const char *host, uint64_t number, const char *name,
                                const char *token, naula_refusal *refusal) {
    memo *subject = context;
    forget_all(subject);
    return subject->real.rename(subject->real.context, host, number, name, token, refusal);
}

static naula_status memo_transfer(void *context, const char *host, uint64_t number, const char *account,
                                  const char *token, naula_refusal *refusal) {
    memo *subject = context;
    forget_all(subject);
    return subject->real.transfer(subject->real.context, host, number, account, token, refusal);
}

static naula_status memo_archive(void *context, const char *host, uint64_t number, const char *token,
                                 naula_refusal *refusal) {
    memo *subject = context;
    forget_all(subject);
    return subject->real.archive(subject->real.context, host, number, token, refusal);
}

static naula_status memo_read_metadata(void *context, const char *host, uint64_t number, const char *token,
                                       naula_metadata *out, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host, subject->real.read_metadata(subject->real.context, host, number, token, out, refusal),
                 refusal);
}

static naula_status memo_write_metadata(void *context, const char *host, uint64_t number,
                                        const naula_metadata *wanted, const char *token, uint32_t *applied,
                                        naula_refusal *refusal) {
    memo *subject = context;
    forget_all(subject);
    return subject->real.write_metadata(subject->real.context, host, number, wanted, token, applied, refusal);
}

static naula_status memo_account_role(void *context, const char *host, const char *account, const char *token,
                                      uint32_t *role, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    const memo_entry *kept = find_entry(subject, MEMO_ROLE, host, token, 0, account, NULL);
    if (kept != NULL) {
        *role = kept->role;
        return NAULA_OK;
    }
    status = heard(subject, host,
                   subject->real.account_role(subject->real.context, host, account, token, role, refusal), refusal);
    memo_entry *entry = status == NAULA_OK ? add_entry(subject, MEMO_ROLE, host, token, 0, account, NULL) : NULL;
    if (entry != NULL) {
        entry->role = *role;
    }
    return status;
}

static naula_status memo_listing_may_hide(void *context, const char *host, const char *token, int *may_hide,
                                          naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    const memo_entry *kept = find_entry(subject, MEMO_HIDING, host, token, 0, NULL, NULL);
    if (kept != NULL) {
        *may_hide = kept->may_hide;
        return NAULA_OK;
    }
    status = heard(subject, host, subject->real.listing_may_hide(subject->real.context, host, token, may_hide, refusal),
                   refusal);
    memo_entry *entry = status == NAULA_OK ? add_entry(subject, MEMO_HIDING, host, token, 0, NULL, NULL) : NULL;
    if (entry != NULL) {
        entry->may_hide = *may_hide;
    }
    return status;
}

static naula_status memo_create_account(void *context, const char *host, const char *account, const char *token,
                                        naula_refusal *refusal) {
    memo *subject = context;
    forget_all(subject);
    return subject->real.create_account(subject->real.context, host, account, token, refusal);
}

static naula_status memo_rename_account(void *context, const char *host, const char *account, const char *name,
                                        const char *token, naula_refusal *refusal) {
    memo *subject = context;
    forget_all(subject);
    return subject->real.rename_account(subject->real.context, host, account, name, token, refusal);
}

/** @implNote Never kept: the checks of a commit go on while a run waits for them, and an old answer would end the wait. */
static naula_status memo_read_checks(void *context, const char *host, uint64_t number, const char *commit,
                                     const char *token, naula_check **out, size_t *count, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    *out = NULL;
    *count = 0;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host,
                 subject->real.read_checks(subject->real.context, host, number, commit, token, out, count, refusal),
                 refusal);
}

static naula_status memo_rerun(void *context, const char *host, uint64_t number, uint64_t check, const char *token,
                               naula_refusal *refusal) {
    memo *subject = context;
    forget_all(subject);
    return subject->real.rerun(subject->real.context, host, number, check, token, refusal);
}

/** @implNote No answer of these is kept: one gathering asks each once. */
static naula_status memo_public_account(void *context, const char *host, const char *account, naula_account_kind kind,
                                        const char *token, naula_public_account *out, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    memset(out, 0, sizeof *out);
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host,
                 subject->real.public_account(subject->real.context, host, account, kind, token, out, refusal),
                 refusal);
}

static naula_status memo_public_memberships(void *context, const char *host, const char *person, const char *token,
                                            char ***names, size_t *count, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    *names = NULL;
    *count = 0;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host,
                 subject->real.public_memberships(subject->real.context, host, person, token, names, count, refusal),
                 refusal);
}

static naula_status memo_public_repositories(void *context, const char *host, const char *account,
                                             naula_account_kind kind, const char *token,
                                             naula_public_repository **out, size_t *count, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    *out = NULL;
    *count = 0;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host,
                 subject->real.public_repositories(subject->real.context, host, account, kind, token, out, count, refusal),
                 refusal);
}

static naula_status memo_public_releases(void *context, const char *host, uint64_t number, const char *token,
                                         naula_public_releases *out, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    memset(out, 0, sizeof *out);
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host,
                 subject->real.public_releases(subject->real.context, host, number, token, out, refusal),
                 refusal);
}

void naula_memo_release(void *owned) {
    memo *subject = owned;
    if (subject == NULL) {
        return;
    }
    for (size_t index = 0; index < subject->count; index++) {
        release_entry(&subject->entries[index]);
    }
    naula_memory_release(subject->entries);
    for (size_t index = 0; index < subject->spent_count; index++) {
        naula_memory_release(subject->spent[index].host);
    }
    naula_memory_release(subject->spent);
    naula_memory_release(subject);
}

naula_status naula_memo_wrap(naula_provider *entry, void **owned) {
    memo *subject = naula_memory_allocate(sizeof *subject);
    if (subject == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(subject, 0, sizeof *subject);
    subject->real = *entry;
    entry->context = subject;
    entry->describe = memo_describe;
    entry->lookup = memo_lookup;
    entry->find = memo_find;
    entry->read_file = memo_read_file;
    entry->contains = memo_contains;
    entry->commit = memo_commit;
    entry->list_repos = memo_list_repos;
    entry->release_index = memo_release_index;
    if (naula_provider_offers_writes(entry)) {
        entry->create = memo_create;
        entry->rename = memo_rename;
        entry->transfer = memo_transfer;
        entry->archive = memo_archive;
        entry->read_metadata = memo_read_metadata;
        entry->write_metadata = memo_write_metadata;
    }
    if (naula_provider_offers_accounts(entry)) {
        entry->account_role = memo_account_role;
        entry->create_account = memo_create_account;
        entry->rename_account = memo_rename_account;
    }
    if (naula_provider_offers_checks(entry)) {
        entry->read_checks = memo_read_checks;
        entry->rerun = memo_rerun;
    }
    if (naula_provider_tells_hiding(entry)) {
        entry->listing_may_hide = memo_listing_may_hide;
    }
    if (naula_provider_offers_facts(entry)) {
        entry->public_account = memo_public_account;
        entry->public_memberships = memo_public_memberships;
        entry->public_repositories = memo_public_repositories;
        entry->public_releases = memo_public_releases;
    }
    *owned = subject;
    return NAULA_OK;
}
