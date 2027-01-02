#include <stdlib.h>
#include <string.h>

#include "naula/memory.h"
#include "provider_rehearsal_internal.h"
#include "repository_internal.h"
#include "resolve_internal.h"
#include "shape.h"

/** Numbers of repos a rehearsal creates start here, far above any a host gives, so they never meet a real one. */
#define REHEARSED_NUMBER_BASE 0x7fff000000000000ull

/**
 * What the rehearsal has written to one repo instead of sending it: its new account or name, or that it made it. Both are
 * NULL where only its metadata was written; `written` holds the facts that changed, the others unread.
 */
typedef struct rehearsed_repo {
    char *host;
    uint64_t number;
    char *account;
    char *name;
    int created;
    int archived;
    naula_repository written;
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
    repo->written = naula_repository_fresh();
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
    if (*found != NULL && (*found)->account != NULL && (*found)->name != NULL) {
        return NAULA_OK;
    }
    naula_repository shown = naula_repository_fresh();
    naula_status status = subject->real.lookup(subject->real.context, host, number, token, &shown, refusal);
    if (status == NAULA_OK) {
        *found = *found == NULL ? add_repo(subject, host, number) : *found;
        status = *found == NULL ? NAULA_OUT_OF_MEMORY : replace_text(&(*found)->account, shown.account);
    }
    if (status == NAULA_OK) {
        status = replace_text(&(*found)->name, shown.name);
    }
    naula_repository_release(&shown);
    return status;
}

/** Shows a repository as it stands after the rehearsed writes: its account, name, archived state and facts. */
static naula_status patch(const rehearsed_repo *repo, naula_repository *out) {
    naula_status status = NAULA_OK;
    if (repo->account != NULL) {
        status = replace_text(&out->account, repo->account);
    }
    if (status == NAULA_OK && repo->name != NULL) {
        status = replace_text(&out->name, repo->name);
    }
    out->archived = out->archived || repo->archived;
    uint32_t written = NAULA_FACTS_ALL & ~naula_repository_unread(&repo->written);
    return status == NAULA_OK ? naula_repository_take_facts(out, &repo->written, written) : status;
}

static naula_status made_repository(const rehearsed_repo *repo, naula_repository *out) {
    naula_shape_clear(out, sizeof *out);
    out->number = repo->number;
    out->account = naula_memory_duplicate_text(repo->account);
    out->name = naula_memory_duplicate_text(repo->name);
    out->default_branch = naula_memory_duplicate_text("main");
    if (out->account == NULL || out->name == NULL || out->default_branch == NULL ||
        naula_repository_take_facts(out, &repo->written, NAULA_FACTS_ALL) != NAULA_OK) {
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

/** @implNote No dry run gathers public facts, so a rehearsed provider offers none. */
static naula_status rehearse_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    rehearsal *subject = context;
    naula_status status = subject->real.describe(subject->real.context, supported, anonymous_lookup);
    *supported &= ~NAULA_OP_PUBLIC_FACTS;
    return status;
}

static naula_status rehearse_lookup(void *context, const char *host, uint64_t number, const char *token,
                                    naula_repository *out, naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_repo *repo = find_number(subject, host, number);
    if (repo != NULL && repo->created) {
        return made_repository(repo, out);
    }
    naula_shape_clear(out, sizeof *out);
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
    if (moved != NULL && moved->name != NULL && !is_named(moved, account, name)) {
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
        naula_repository arrived = naula_repository_fresh();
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
        status = naula_repository_list_fit(out, count, refusal);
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

/** The visibility the metadata asks for, UNKNOWN for none; a word that is not public counts as private. */
static naula_visibility visibility_of(const naula_metadata *metadata) {
    const cJSON *visibility = metadata->present & NAULA_METADATA_SETTINGS
                                  ? cJSON_GetObjectItemCaseSensitive(metadata->settings, "visibility")
                                  : NULL;
    return !cJSON_IsString(visibility)                       ? NAULA_VISIBILITY_UNKNOWN
           : strcmp(visibility->valuestring, "public") == 0 ? NAULA_VISIBILITY_PUBLIC
                                                            : NAULA_VISIBILITY_PRIVATE;
}

/** What a host shows of a repo it just made: private unless public is asked for, and nothing of what is pushed to it. */
static naula_status state_made(const naula_metadata *metadata, naula_repository *made) {
    int is_public = metadata != NULL && visibility_of(metadata) == NAULA_VISIBILITY_PUBLIC;
    naula_repository_state_fork(made, 0);
    naula_repository_state_visibility(made, is_public ? NAULA_VISIBILITY_PUBLIC : NAULA_VISIBILITY_PRIVATE);
    naula_status status = naula_repository_state_text(made, NAULA_FACT_DESCRIPTION, NULL);
    return status == NAULA_OK ? naula_repository_state_topics(made, NULL, 0) : status;
}

static naula_status rehearse_create(void *context, const char *host, const char *account, const char *name,
                                    const naula_metadata *metadata, const char *token, uint64_t *number,
                                    naula_refusal *refusal) {
    (void)token;
    (void)refusal;
    rehearsal *subject = context;
    rehearsed_repo *repo = add_repo(subject, host, REHEARSED_NUMBER_BASE + subject->next_number);
    if (repo == NULL || replace_text(&repo->account, account) != NAULA_OK || replace_text(&repo->name, name) != NAULA_OK ||
        state_made(metadata, &repo->written) != NAULA_OK) {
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

static naula_status state_written(const naula_metadata *wanted, naula_repository *written) {
    naula_visibility visibility = visibility_of(wanted);
    naula_status status = NAULA_OK;
    if (wanted->present & NAULA_METADATA_DESCRIPTION) {
        status = naula_repository_state_text(written, NAULA_FACT_DESCRIPTION, wanted->description);
    }
    if (status == NAULA_OK && (wanted->present & NAULA_METADATA_TOPICS)) {
        status = naula_repository_state_topics(written, wanted->topics, wanted->topic_count);
    }
    if (visibility != NAULA_VISIBILITY_UNKNOWN) {
        naula_repository_state_visibility(written, visibility);
    }
    return status;
}

/** Every member is taken as written: a dry run cannot know which members a host keeps. */
static naula_status rehearse_write_metadata(void *context, const char *host, uint64_t number,
                                            const naula_metadata *wanted, const char *token, uint32_t *applied,
                                            naula_refusal *refusal) {
    (void)token;
    (void)refusal;
    rehearsed_repo *repo = find_number(context, host, number);
    repo = repo == NULL ? add_repo(context, host, number) : repo;
    *applied = 0;
    if (repo == NULL || state_written(wanted, &repo->written) != NAULA_OK) {
        return NAULA_OUT_OF_MEMORY;
    }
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

/**
 * Asks by the names the host has, not by those a rehearsed write gave the repo. A repo only made in the rehearsal has
 * nothing to ask for.
 */
static naula_status rehearse_complete_facts(void *context, const char *host, const char *token,
                                            naula_repository *repository, naula_refusal *refusal) {
    rehearsal *subject = context;
    const rehearsed_repo *repo = find_number(subject, host, repository->number);
    if (repo != NULL && repo->created) {
        return refuse_made(refusal);
    }
    if (naula_repository_unread(repository) == 0) {
        return NAULA_OK;
    }
    naula_repository real = naula_repository_fresh();
    int keeps_its_names = subject->account_count == 0 && (repo == NULL || repo->name == NULL);
    if (keeps_its_names) {
        return subject->real.complete_facts(subject->real.context, host, token, repository, refusal);
    }
    naula_status status =
        subject->real.lookup(subject->real.context, host, repository->number, token, &real, refusal);
    if (status == NAULA_OK) {
        status = subject->real.complete_facts(subject->real.context, host, token, &real, refusal);
    }
    if (status == NAULA_OK) {
        status = naula_repository_take_facts(repository, &real, naula_repository_unread(repository));
    }
    naula_repository_release(&real);
    return status;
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

static naula_status rehearse_mark_commit(void *context, const char *host, uint64_t number, const char *commit,
                                         const char *check, const char *token, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)number;
    (void)commit;
    (void)check;
    (void)token;
    (void)refusal;
    return NAULA_OK;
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
        naula_repository_release(&subject->repos[index].written);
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
        entry->mark_commit = naula_provider_marks_commits(entry) ? rehearse_mark_commit : NULL;
    }
    if (naula_provider_tells_hiding(entry)) {
        entry->listing_may_hide = rehearse_listing_may_hide;
    }
    if (naula_provider_completes_facts(entry)) {
        entry->complete_facts = rehearse_complete_facts;
    }
    if (naula_provider_offers_facts(entry)) {
        entry->public_reader = NULL;
    }
    if (naula_provider_reads_known_files(entry)) {
        entry->read_known_file = NULL;
    }
    *owned = subject;
    return NAULA_OK;
}
