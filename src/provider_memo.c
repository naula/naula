#include <string.h>

#include "forge_common.h"
#include "naula/memory.h"
#include "provider_memo_internal.h"
#include "repository_internal.h"
#include "resolve_internal.h"

typedef enum memo_kind { MEMO_LOOKUP, MEMO_FIND, MEMO_FILE, MEMO_ROLE, MEMO_HIDING, MEMO_NAMES } memo_kind;

/**
 * One answer a host gave in this run, keyed by what was asked and the token it was asked with. `repository` holds
 * a lookup's answer, `found` a find's answer, `bytes` a file, `role` a role, `may_hide` what a token may miss.
 * A `MEMO_NAMES` entry holds nothing: it says every name of its account is kept as a find.
 * `is_passing` is set on what naula_providers_forget_passing forgets.
 */
typedef struct memo_entry {
    memo_kind kind;
    char *host;
    char *token;
    uint64_t number;
    char *first;
    char *second;
    naula_repository repository;
    uint8_t *bytes;
    size_t length;
    uint64_t found;
    uint32_t role;
    int may_hide;
    int is_passing;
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
    naula_repository_release(&entry->repository);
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
    entry->repository = naula_repository_fresh();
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

static void forget_passing(memo *subject) {
    size_t kept = 0;
    for (size_t index = 0; index < subject->count; index++) {
        if (subject->entries[index].is_passing) {
            release_entry(&subject->entries[index]);
        } else {
            subject->entries[kept++] = subject->entries[index];
        }
    }
    subject->count = kept;
}

static void forget_entry(memo *subject, memo_entry *entry) {
    release_entry(entry);
    *entry = subject->entries[--subject->count];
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

static naula_status memo_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    memo *subject = context;
    return subject->real.describe(subject->real.context, supported, anonymous_lookup);
}

/** @implNote The host is asked for the whole repository, whatever the caller's struct holds, since another may ask again. */
static naula_status memo_lookup(void *context, const char *host, uint64_t number, const char *token,
                                naula_repository *out, naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    if (!naula_repository_covers_first_shape(out)) {
        return subject->real.lookup(subject->real.context, host, number, token, out, refusal);
    }
    const memo_entry *kept = find_entry(subject, MEMO_LOOKUP, host, token, number, NULL, NULL);
    if (kept != NULL) {
        return naula_repository_copy(&kept->repository, out);
    }
    naula_repository answered = naula_repository_fresh();
    status = heard(subject, host,
                   subject->real.lookup(subject->real.context, host, number, token, &answered, refusal), refusal);
    if (status == NAULA_OK) {
        status = naula_repository_copy(&answered, out);
    }
    memo_entry *entry = status == NAULA_OK ? add_entry(subject, MEMO_LOOKUP, host, token, number, NULL, NULL) : NULL;
    if (entry == NULL) {
        naula_repository_release(&answered);
    } else {
        entry->repository = answered;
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
    int is_held = status == NAULA_OK && *number != 0;
    memo_entry *entry = is_held ? add_entry(subject, MEMO_FIND, host, token, 0, account, name) : NULL;
    if (entry != NULL) {
        entry->found = *number;
    }
    return status;
}

static naula_status ask_file(memo *subject, const char *host, uint64_t number, const char *ref, const char *path,
                             const char *token, uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    int is_known = naula_provider_reads_known_files(&subject->real) &&
                   find_entry(subject, MEMO_LOOKUP, host, token, number, NULL, NULL) != NULL;
    return heard(subject, host,
                 (is_known ? subject->real.read_known_file : subject->real.read_file)(
                     subject->real.context, host, number, ref, path, token, bytes, length, refusal),
                 refusal);
}

/** @implNote A push can change a file read by branch, never one at a whole commit id. */
static naula_status memo_read_file(void *context, const char *host, uint64_t number, const char *ref,
                                   const char *path, const char *token, uint8_t **bytes, size_t *length,
                                   naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    const memo_entry *kept = find_entry(subject, MEMO_FILE, host, token, number, ref, path);
    if (kept != NULL) {
        *bytes = naula_memory_allocate(kept->length + 1);
        if (*bytes == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        memcpy(*bytes, kept->bytes, kept->length);
        *length = kept->length;
        return NAULA_OK;
    }
    status = ask_file(subject, host, number, ref, path, token, bytes, length, refusal);
    uint8_t *copy = status == NAULA_OK ? naula_memory_allocate(*length + 1) : NULL;
    memo_entry *entry = copy != NULL ? add_entry(subject, MEMO_FILE, host, token, number, ref, path) : NULL;
    if (entry == NULL) {
        naula_memory_release(copy);
        return status;
    }
    memcpy(copy, *bytes, *length);
    entry->bytes = copy;
    entry->length = *length;
    entry->is_passing = !naula_forge_is_whole_commit(ref);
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

/** Keeps a listed repo as the lookup of its number, in place of an older one. Without memory it is simply asked again. */
static void keep_listed(memo *subject, const char *host, const char *token, const naula_repository *listed) {
    naula_repository copy = naula_repository_fresh();
    if (!listed->is_whole || naula_repository_copy(listed, &copy) != NAULA_OK) {
        return;
    }
    memo_entry *older = find_entry(subject, MEMO_LOOKUP, host, token, listed->number, NULL, NULL);
    if (older != NULL) {
        forget_entry(subject, older);
    }
    memo_entry *entry = add_entry(subject, MEMO_LOOKUP, host, token, listed->number, NULL, NULL);
    if (entry == NULL) {
        naula_repository_release(&copy);
        return;
    }
    entry->repository = copy;
    entry->is_passing = 1;
}

/** Whether the host answers a lookup with this token at all: some list without a token what they look up only with one. */
static int looks_up_with(memo *subject, const char *token) {
    uint32_t supported = 0;
    int anonymous = 0;
    return subject->real.describe(subject->real.context, &supported, &anonymous) == NAULA_OK &&
           (supported & NAULA_OP_LOOKUP) && (token != NULL || anonymous);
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
    status = heard(subject, host,
                   subject->real.list_repos(subject->real.context, host, account, token, out, count, refusal), refusal);
    status = status == NAULA_OK ? naula_repository_list_fit(out, count, refusal) : status;
    int keeps = status == NAULA_OK && looks_up_with(subject, token);
    for (size_t index = 0; keeps && index < *count; index++) {
        keep_listed(subject, host, token, &(*out)[index]);
    }
    return status;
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

static naula_status memo_complete_facts(void *context, const char *host, const char *token, naula_repository *repository,
                                        naula_refusal *refusal) {
    memo *subject = context;
    naula_status status = NAULA_OK;
    if (refuse_spent(subject, host, &status, refusal)) {
        return status;
    }
    return heard(subject, host, subject->real.complete_facts(subject->real.context, host, token, repository, refusal),
                 refusal);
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

static naula_status memo_mark_commit(void *context, const char *host, uint64_t number, const char *commit,
                                     const char *check, const char *token, naula_refusal *refusal) {
    memo *subject = context;
    forget_all(subject);
    return subject->real.mark_commit(subject->real.context, host, number, commit, check, token, refusal);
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

void naula_memo_forget(void *owned) {
    if (owned != NULL) {
        forget_all(owned);
    }
}

void naula_memo_forget_passing(void *owned) {
    if (owned != NULL) {
        forget_passing(owned);
    }
}

static int is_name_kept(memo *subject, const char *host, const char *account, const char *name,
                        const char *token) {
    for (size_t index = 0; index < subject->count; index++) {
        const memo_entry *entry = &subject->entries[index];
        if (entry->kind == MEMO_FIND && same_host(subject, entry->host, host) && same_text(entry->token, token) &&
            same_text(entry->first, account) && naula_forge_equals_ignoring_case(entry->second, name)) {
            return 1;
        }
    }
    return 0;
}

int naula_memo_keeps_names(void *owned, const char *host, const char *account, const char *token) {
    return owned != NULL && find_entry(owned, MEMO_NAMES, host, token, 0, account, NULL) != NULL;
}

int naula_memo_lacks_name(void *owned, const char *host, const char *account, const char *name, const char *token) {
    return !naula_memo_is_spent(owned, host, NULL) && naula_memo_keeps_names(owned, host, account, token) &&
           !is_name_kept(owned, host, account, name, token);
}

void naula_memo_forget_names(void *owned) {
    memo *subject = owned;
    for (size_t index = subject == NULL ? 0 : subject->count; index > 0; index--) {
        if (subject->entries[index - 1].kind == MEMO_NAMES) {
            forget_entry(subject, &subject->entries[index - 1]);
        }
    }
}

void naula_memo_keep_names(void *owned, const char *host, const char *account, const char *token,
                           const naula_repository *listed, size_t count) {
    memo *subject = owned;
    if (subject == NULL || naula_memo_keeps_names(owned, host, account, token)) {
        return;
    }
    for (size_t index = 0; index < count; index++) {
        if (listed[index].name == NULL || listed[index].number == 0) {
            return;
        }
        memo_entry *entry = find_entry(subject, MEMO_FIND, host, token, 0, account, listed[index].name);
        entry = entry != NULL ? entry : add_entry(subject, MEMO_FIND, host, token, 0, account, listed[index].name);
        if (entry == NULL) {
            return;
        }
        entry->found = listed[index].number;
    }
    add_entry(subject, MEMO_NAMES, host, token, 0, account, NULL);
}

int naula_memo_is_spent(const void *owned, const char *host, naula_refusal *refusal) {
    naula_status ignored = NAULA_OK;
    return owned != NULL && refuse_spent(owned, host, &ignored, refusal);
}

/** @implNote `public_reader` stays the provider's own, with its own context: one gathering asks each thing once. */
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
        entry->mark_commit = naula_provider_marks_commits(entry) ? memo_mark_commit : NULL;
    }
    if (naula_provider_tells_hiding(entry)) {
        entry->listing_may_hide = memo_listing_may_hide;
    }
    if (naula_provider_completes_facts(entry)) {
        entry->complete_facts = memo_complete_facts;
    }
    if (naula_provider_reads_known_files(entry)) {
        entry->read_known_file = NULL;
    }
    *owned = subject;
    return NAULA_OK;
}
