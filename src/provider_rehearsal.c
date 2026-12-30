#include <stdlib.h>
#include <string.h>

#include "naula/memory.h"
#include "provider_rehearsal_internal.h"
#include "resolve_internal.h"

/** Numbers of repos a rehearsal creates start here, far above any a host gives, so they never meet a real one. */
#define REHEARSED_NUMBER_BASE 0x7fff000000000000ull

/** What the rehearsal has written to one repo instead of sending it: its new account or name, or that it made it. */
typedef struct rehearsed_repo {
    char *host;
    uint64_t number;
    char *account;
    char *name;
    int created;
    int archived;
} rehearsed_repo;

/** An account the rehearsal made (`from` NULL) or renamed from `from` to `account`, instead of sending it. */
typedef struct rehearsed_account {
    char *host;
    char *from;
    char *account;
} rehearsed_account;

typedef struct rehearsal {
    naula_provider real;
    rehearsed_repo *repos;
    size_t count;
    uint64_t next_number;
    rehearsed_account *accounts;
    size_t account_count;
} rehearsal;

static int same_host(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    return naula_resolver_equals_ignoring_case(left, right);
}

static int same_account(const char *left, const char *right) {
    return left != NULL && right != NULL && naula_resolver_equals_ignoring_case(left, right);
}

static rehearsed_repo *find_number(rehearsal *subject, const char *host, uint64_t number) {
    for (size_t index = 0; index < subject->count; index++) {
        if (subject->repos[index].number == number && same_host(subject->repos[index].host, host)) {
            return &subject->repos[index];
        }
    }
    return NULL;
}

static rehearsed_repo *add_repo(rehearsal *subject, const char *host, uint64_t number) {
    rehearsed_repo *grown = naula_memory_reallocate(subject->repos, (subject->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NULL;
    }
    subject->repos = grown;
    rehearsed_repo *repo = &grown[subject->count];
    memset(repo, 0, sizeof *repo);
    repo->number = number;
    if (host != NULL && (repo->host = naula_memory_duplicate_text(host)) == NULL) {
        return NULL;
    }
    subject->count++;
    return repo;
}


static naula_status replace_text(char **slot, const char *text) {
    char *copy = naula_memory_duplicate_text(text);
    if (copy == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_memory_release(*slot);
    *slot = copy;
    return NAULA_OK;
}

/**
 * The record of a real repo, made on its first rehearsed write with the account and name the host shows, so every
 * later read can tell where the repo stands without asking the host again.
 */
static naula_status repo_for(rehearsal *subject, const char *host, uint64_t number, const char *token,
                             rehearsed_repo **found, naula_refusal *refusal) {
    *found = find_number(subject, host, number);
    if (*found != NULL) {
        return NAULA_OK;
    }
    naula_repository shown;
    memset(&shown, 0, sizeof shown);
    shown.size = sizeof shown;
    naula_status status = subject->real.lookup(subject->real.context, host, number, token, &shown, refusal);
    if (status == NAULA_OK) {
        *found = add_repo(subject, host, number);
        status = *found == NULL ? NAULA_OUT_OF_MEMORY : replace_text(&(*found)->account, shown.account);
    }
    if (status == NAULA_OK) {
        status = replace_text(&(*found)->name, shown.name);
    }
    naula_repository_release(&shown);
    return status;
}

/** Shows a repository as it stands after the rehearsed writes: its account, name and archived state. */
static naula_status patch(const rehearsed_repo *repo, naula_repository *out) {
    naula_status status = NAULA_OK;
    if (repo->account != NULL) {
        status = replace_text(&out->account, repo->account);
    }
    if (status == NAULA_OK && repo->name != NULL) {
        status = replace_text(&out->name, repo->name);
    }
    out->archived = out->archived || repo->archived;
    return status;
}

static naula_status made_repository(const rehearsed_repo *repo, naula_repository *out) {
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->number = repo->number;
    out->account = naula_memory_duplicate_text(repo->account);
    out->name = naula_memory_duplicate_text(repo->name);
    out->default_branch = naula_memory_duplicate_text("main");
    if (out->account == NULL || out->name == NULL || out->default_branch == NULL) {
        naula_repository_release(out);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static naula_status refuse_made(naula_refusal *refusal) {
    naula_refuse(refusal, "rehearsed", "run without --dry-run to make it",
                 "the repo exists only in this dry run, so nothing can be read from it");
    return NAULA_NOT_FOUND;
}

static naula_status rehearse_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    rehearsal *subject = context;
    return subject->real.describe(subject->real.context, supported, anonymous_lookup);
}

static naula_status rehearse_lookup(void *context, const char *host, uint64_t number, const char *token,
                                    naula_repository *out, naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_repo *repo = find_number(subject, host, number);
    if (repo != NULL && repo->created) {
        return made_repository(repo, out);
    }
    naula_status status = subject->real.lookup(subject->real.context, host, number, token, out, refusal);
    status = status == NAULA_OK && repo != NULL ? patch(repo, out) : status;
    for (size_t index = 0; status == NAULA_OK && index < subject->account_count; index++) {
        const rehearsed_account *account = &subject->accounts[index];
        if (account->from != NULL && same_host(account->host, host) && same_account(account->from, out->account)) {
            status = replace_text(&out->account, account->account);
        }
    }
    return status;
}

static int is_named(const rehearsed_repo *repo, const char *account, const char *name) {
    return same_account(repo->account, account) && same_account(repo->name, name);
}

static naula_status rehearse_find(void *context, const char *host, const char *account, const char *name,
                                  const char *token, uint64_t *number, naula_refusal *refusal) {
    rehearsal *subject = context;
    for (size_t index = 0; index < subject->count; index++) {
        const rehearsed_repo *repo = &subject->repos[index];
        if (same_host(repo->host, host) && is_named(repo, account, name)) {
            *number = repo->number;
            return NAULA_OK;
        }
    }
    naula_status status = subject->real.find(subject->real.context, host, account, name, token, number, refusal);
    const rehearsed_repo *moved = status == NAULA_OK && *number != 0 ? find_number(subject, host, *number) : NULL;
    if (moved != NULL && !is_named(moved, account, name)) {
        *number = 0;
    }
    return status;
}

static naula_status rehearse_read_file(void *context, const char *host, uint64_t number, const char *ref,
                                       const char *path, const char *token, uint8_t **bytes, size_t *length,
                                       naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_repo *repo = find_number(subject, host, number);
    if (repo != NULL && repo->created) {
        return refuse_made(refusal);
    }
    return subject->real.read_file(subject->real.context, host, number, ref, path, token, bytes, length, refusal);
}

static naula_status rehearse_contains(void *context, const char *host, uint64_t number, const char *ref,
                                      const char *commit, const char *token, int *contained, naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_repo *repo = find_number(subject, host, number);
    if (repo != NULL && repo->created) {
        return refuse_made(refusal);
    }
    return subject->real.contains(subject->real.context, host, number, ref, commit, token, contained, refusal);
}

static naula_status rehearse_commit(void *context, const char *host, uint64_t number, const char *ref,
                                    const char *token, naula_commit *out, naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_repo *repo = find_number(subject, host, number);
    if (repo != NULL && repo->created) {
        return refuse_made(refusal);
    }
    return subject->real.commit(subject->real.context, host, number, ref, token, out, refusal);
}

static naula_status append_repository(naula_repository **list, size_t *count, naula_repository *added) {
    naula_repository *grown = naula_memory_reallocate(*list, (*count + 1) * sizeof *grown);
    if (grown == NULL) {
        naula_repository_release(added);
        return NAULA_OUT_OF_MEMORY;
    }
    grown[(*count)++] = *added;
    *list = grown;
    return NAULA_OK;
}

static int is_listed(const naula_repository *list, size_t count, uint64_t number) {
    for (size_t index = 0; index < count; index++) {
        if (list[index].number == number) {
            return 1;
        }
    }
    return 0;
}

/** Drops every repo a rehearsed transfer moved out of the account and patches the names a rename changed. */
static naula_status patch_listing(rehearsal *subject, const char *host, const char *account, naula_repository *list,
                                  size_t *count) {
    for (size_t index = 0; index < *count;) {
        const rehearsed_repo *repo = find_number(subject, host, list[index].number);
        if (repo != NULL && repo->account != NULL && !same_account(repo->account, account)) {
            naula_repository_release(&list[index]);
            memmove(&list[index], &list[index + 1], (*count - index - 1) * sizeof *list);
            (*count)--;
            continue;
        }
        naula_status status = repo == NULL ? NAULA_OK : patch(repo, &list[index]);
        if (status != NAULA_OK) {
            return status;
        }
        index++;
    }
    return NAULA_OK;
}

/** Adds every repo a rehearsed write put into the account: one transferred there, or one made there. */
static naula_status add_arrivals(rehearsal *subject, const char *host, const char *account, const char *token,
                                 naula_repository **list, size_t *count, naula_refusal *refusal) {
    for (size_t index = 0; index < subject->count; index++) {
        const rehearsed_repo *repo = &subject->repos[index];
        if (!same_host(repo->host, host) || !same_account(repo->account, account) ||
            is_listed(*list, *count, repo->number)) {
            continue;
        }
        naula_repository arrived;
        memset(&arrived, 0, sizeof arrived);
        arrived.size = sizeof arrived;
        naula_status status = rehearse_lookup(subject, host, repo->number, token, &arrived, refusal);
        if (status == NAULA_OK) {
            status = append_repository(list, count, &arrived);
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status rehearse_list_repos(void *context, const char *host, const char *account, const char *token,
                                        naula_repository **out, size_t *count, naula_refusal *refusal) {
    rehearsal *subject = context;
    naula_status status = subject->real.list_repos(subject->real.context, host, account, token, out, count, refusal);
    if (status == NAULA_NOT_FOUND) {
        *out = NULL;
        *count = 0;
        status = NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = patch_listing(subject, host, account, *out, count);
    }
    if (status == NAULA_OK) {
        status = add_arrivals(subject, host, account, token, out, count, refusal);
    }
    if (status != NAULA_OK) {
        naula_repository_list_release(*out, *count);
        *out = NULL;
        *count = 0;
    }
    return status;
}

static naula_status rehearse_release_index(void *context, const char *host, uint64_t number, const char *tag,
                                           const char *asset, const char *token, naula_release_index *out,
                                           naula_refusal *refusal) {
    rehearsal *subject = context;
    return subject->real.release_index(subject->real.context, host, number, tag, asset, token, out, refusal);
}

static naula_status rehearse_create(void *context, const char *host, const char *account, const char *name,
                                    const naula_metadata *metadata, const char *token, uint64_t *number,
                                    naula_refusal *refusal) {
    (void)metadata;
    (void)token;
    (void)refusal;
    rehearsal *subject = context;
    rehearsed_repo *repo = add_repo(subject, host, REHEARSED_NUMBER_BASE + subject->next_number);
    if (repo == NULL || replace_text(&repo->account, account) != NAULA_OK || replace_text(&repo->name, name) != NAULA_OK) {
        return NAULA_OUT_OF_MEMORY;
    }
    repo->created = 1;
    *number = repo->number;
    subject->next_number++;
    return NAULA_OK;
}

static naula_status rehearse_rename(void *context, const char *host, uint64_t number, const char *name,
                                    const char *token, naula_refusal *refusal) {
    rehearsed_repo *repo = NULL;
    naula_status status = repo_for(context, host, number, token, &repo, refusal);
    return status == NAULA_OK ? replace_text(&repo->name, name) : status;
}

static naula_status rehearse_transfer(void *context, const char *host, uint64_t number, const char *account,
                                      const char *token, naula_refusal *refusal) {
    rehearsed_repo *repo = NULL;
    naula_status status = repo_for(context, host, number, token, &repo, refusal);
    return status == NAULA_OK ? replace_text(&repo->account, account) : status;
}

static naula_status rehearse_archive(void *context, const char *host, uint64_t number, const char *token,
                                     naula_refusal *refusal) {
    rehearsed_repo *repo = NULL;
    naula_status status = repo_for(context, host, number, token, &repo, refusal);
    if (status == NAULA_OK) {
        repo->archived = 1;
    }
    return status;
}

static naula_status rehearse_read_metadata(void *context, const char *host, uint64_t number, const char *token,
                                           naula_metadata *out, naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_repo *repo = find_number(subject, host, number);
    if (repo != NULL && repo->created) {
        return NAULA_OK;
    }
    return subject->real.read_metadata(subject->real.context, host, number, token, out, refusal);
}

/** Every member is taken as written: a dry run cannot know which members a host keeps. */
static naula_status rehearse_write_metadata(void *context, const char *host, uint64_t number,
                                            const naula_metadata *wanted, const char *token, uint32_t *applied,
                                            naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)number;
    (void)token;
    (void)refusal;
    *applied = wanted->present;
    return NAULA_OK;
}

static const rehearsed_account *rehearsed_account_named(const rehearsal *subject, const char *host,
                                                       const char *account, int as_old_name) {
    for (size_t index = 0; index < subject->account_count; index++) {
        const rehearsed_account *entry = &subject->accounts[index];
        const char *name = as_old_name ? entry->from : entry->account;
        if (same_host(entry->host, host) && same_account(name, account)) {
            return entry;
        }
    }
    return NULL;
}

static naula_status rehearse_account_role(void *context, const char *host, const char *account, const char *token,
                                          uint32_t *role, naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_account *made = rehearsed_account_named(subject, host, account, 0);
    if (made != NULL && made->from == NULL) {
        *role = NAULA_ACCOUNT_OWNER;
        return NAULA_OK;
    }
    if (made == NULL && rehearsed_account_named(subject, host, account, 1) != NULL) {
        *role = NAULA_ACCOUNT_ABSENT;
        return NAULA_OK;
    }
    return subject->real.account_role(subject->real.context, host, made != NULL ? made->from : account, token, role,
                                      refusal);
}

static naula_status rehearse_listing_may_hide(void *context, const char *host, const char *token, int *may_hide,
                                              naula_refusal *refusal) {
    rehearsal *subject = context;
    return subject->real.listing_may_hide(subject->real.context, host, token, may_hide, refusal);
}

/** @implNote The public facts are the host's own answer, also after a rehearsed write: no dry run writes them anywhere. */
static naula_status rehearse_public_account(void *context, const char *host, const char *account,
                                            naula_account_kind kind, const char *token, naula_public_account *out,
                                            naula_refusal *refusal) {
    rehearsal *subject = context;
    return subject->real.public_account(subject->real.context, host, account, kind, token, out, refusal);
}

static naula_status rehearse_public_memberships(void *context, const char *host, const char *person, const char *token,
                                                char ***names, size_t *count, naula_refusal *refusal) {
    rehearsal *subject = context;
    return subject->real.public_memberships(subject->real.context, host, person, token, names, count, refusal);
}

static naula_status rehearse_public_repositories(void *context, const char *host, const char *account,
                                                 naula_account_kind kind, const char *token,
                                                 naula_public_repository **out, size_t *count, naula_refusal *refusal) {
    rehearsal *subject = context;
    return subject->real.public_repositories(subject->real.context, host, account, kind, token, out, count, refusal);
}

static naula_status rehearse_public_releases(void *context, const char *host, uint64_t number, const char *token,
                                             naula_public_releases *out, naula_refusal *refusal) {
    rehearsal *subject = context;
    return subject->real.public_releases(subject->real.context, host, number, token, out, refusal);
}

static naula_status keep_account(rehearsal *subject, const char *host, const char *from, const char *account) {
    rehearsed_account *grown =
        naula_memory_reallocate(subject->accounts, (subject->account_count + 1) * sizeof *subject->accounts);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    subject->accounts = grown;
    rehearsed_account *entry = &grown[subject->account_count];
    memset(entry, 0, sizeof *entry);
    entry->host = host == NULL ? NULL : naula_memory_duplicate_text(host);
    entry->from = from == NULL ? NULL : naula_memory_duplicate_text(from);
    entry->account = naula_memory_duplicate_text(account);
    subject->account_count++;
    if ((host != NULL && entry->host == NULL) || (from != NULL && entry->from == NULL) || entry->account == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static naula_status rehearse_create_account(void *context, const char *host, const char *account, const char *token,
                                            naula_refusal *refusal) {
    (void)token;
    (void)refusal;
    return keep_account(context, host, NULL, account);
}

static naula_status rehearse_rename_account(void *context, const char *host, const char *account, const char *name,
                                            const char *token, naula_refusal *refusal) {
    (void)token;
    (void)refusal;
    return keep_account(context, host, account, name);
}

/** Always the host's own answer: no rehearsed write changes what ran on a commit. */
static naula_status rehearse_read_checks(void *context, const char *host, uint64_t number, const char *commit,
                                         const char *token, naula_check **out, size_t *count, naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_repo *repo = find_number(subject, host, number);
    if (repo != NULL && repo->created) {
        *out = NULL;
        *count = 0;
        return refuse_made(refusal);
    }
    return subject->real.read_checks(subject->real.context, host, number, commit, token, out, count, refusal);
}

/** Refuses what the host would refuse before any request: a dry run must not say a check was started that cannot be. */
static naula_status rehearse_rerun(void *context, const char *host, uint64_t number, uint64_t check, const char *token,
                                   naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_repo *repo = find_number(subject, host, number);
    uint32_t supported = 0;
    int anonymous = 0;
    naula_status status = subject->real.describe(subject->real.context, &supported, &anonymous);
    if (status == NAULA_OK && !(supported & NAULA_OP_RERUN)) {
        naula_refuse(refusal, "unsupported_operation", "run the workflow again on the host's website",
                     "the %s provider cannot run a check again", subject->real.word);
        return NAULA_REFUSED;
    }
    if (status == NAULA_OK && (number == 0 || check == 0)) {
        naula_refuse(refusal, "invalid_request", "pass a check that has a number",
                     "the repository number or the check number is not usable");
        return NAULA_REFUSED;
    }
    if (status == NAULA_OK && token == NULL) {
        naula_refuse(refusal, "token_needed", "give a token that may write to the repository",
                     "a check is run again only with a token");
        return NAULA_REFUSED;
    }
    return status == NAULA_OK && repo != NULL && repo->created ? refuse_made(refusal) : status;
}

void naula_rehearsal_release(void *owned) {
    rehearsal *subject = owned;
    if (subject == NULL) {
        return;
    }
    for (size_t index = 0; index < subject->count; index++) {
        naula_memory_release(subject->repos[index].host);
        naula_memory_release(subject->repos[index].account);
        naula_memory_release(subject->repos[index].name);
    }
    naula_memory_release(subject->repos);
    for (size_t index = 0; index < subject->account_count; index++) {
        naula_memory_release(subject->accounts[index].host);
        naula_memory_release(subject->accounts[index].from);
        naula_memory_release(subject->accounts[index].account);
    }
    naula_memory_release(subject->accounts);
    naula_memory_release(subject);
}

void naula_rehearsal_unwrap(naula_provider *entry, void *owned) {
    rehearsal *subject = owned;
    *entry = subject->real;
    naula_rehearsal_release(owned);
}

naula_status naula_rehearsal_wrap(naula_provider *entry, void **owned) {
    rehearsal *subject = naula_memory_allocate(sizeof *subject);
    if (subject == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(subject, 0, sizeof *subject);
    subject->real = *entry;
    entry->context = subject;
    entry->describe = rehearse_describe;
    entry->lookup = rehearse_lookup;
    entry->find = rehearse_find;
    entry->read_file = rehearse_read_file;
    entry->contains = rehearse_contains;
    entry->commit = rehearse_commit;
    entry->list_repos = rehearse_list_repos;
    entry->release_index = rehearse_release_index;
    if (naula_provider_offers_writes(entry)) {
        entry->create = rehearse_create;
        entry->rename = rehearse_rename;
        entry->transfer = rehearse_transfer;
        entry->archive = rehearse_archive;
        entry->read_metadata = rehearse_read_metadata;
        entry->write_metadata = rehearse_write_metadata;
    }
    if (naula_provider_offers_accounts(entry)) {
        entry->account_role = rehearse_account_role;
        entry->create_account = rehearse_create_account;
        entry->rename_account = rehearse_rename_account;
    }
    if (naula_provider_offers_checks(entry)) {
        entry->read_checks = rehearse_read_checks;
        entry->rerun = rehearse_rerun;
    }
    if (naula_provider_tells_hiding(entry)) {
        entry->listing_may_hide = rehearse_listing_may_hide;
    }
    if (naula_provider_offers_facts(entry)) {
        entry->public_account = rehearse_public_account;
        entry->public_memberships = rehearse_public_memberships;
        entry->public_repositories = rehearse_public_repositories;
        entry->public_releases = rehearse_public_releases;
    }
    *owned = subject;
    return NAULA_OK;
}
