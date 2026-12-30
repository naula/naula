#include "facts.h"

#include <string.h>

#include "cli.h"
#include "disk.h"
#include "facts_form.h"
#include "naula/memory.h"
#include "resolve_internal.h"

#define FORMAT 1
#define TEXT_LIMIT (16u * 1024u * 1024u)

/** What the host said of a repo's releases, and `why` it did not. */
typedef struct releases_answer {
    naula_status status;
    naula_refusal why;
    naula_public_releases releases;
} releases_answer;

/** One gathering. `out_of_memory` and `is_spent` end it, and are judged before anything is written. */
typedef struct facts_draft {
    const facts_host *host;
    const naula_public_reader *reader;
    const facts_request *request;
    FILE *notices;
    naula_refusal *refusal;
    cJSON *accounts;
    int out_of_memory;
    int is_spent;
} facts_draft;

static naula_status ending_of(const facts_draft *draft) {
    return draft->is_spent ? NAULA_REFUSED : draft->out_of_memory ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Whether a call's failure ends the whole gathering, rather than leaving one fact unread. */
static int ends_gathering(facts_draft *draft, naula_status status, const naula_refusal *why) {
    if (status == NAULA_OUT_OF_MEMORY) {
        draft->out_of_memory = 1;
    } else if (strcmp(why->code, "rate_limited") == 0) {
        *draft->refusal = *why;
        draft->is_spent = 1;
    }
    return ending_of(draft) != NAULA_OK;
}

/** Says what of an account, or of its `repository`, is written as unread. `detail` may be empty. */
static void say_unread(facts_draft *draft, const char *what, const char *account, const char *repository,
                       const char *code, const char *detail) {
    cli_print_plain_format(draft->notices, "naula: facts: the %s of %s%s%s could not be read: %s%s%s", what, account,
                           repository == NULL ? "" : "/", repository == NULL ? "" : repository, code,
                           detail[0] == '\0' ? "" : ": ", detail);
    fputs("\n", draft->notices);
}

static cJSON *unread(facts_draft *draft, naula_status status, const char *what, const char *account,
                     const char *repository, const naula_refusal *why) {
    if (!ends_gathering(draft, status, why)) {
        say_unread(draft, what, account, repository, why->code, why->detail);
    }
    return facts_form_unread(why->code);
}

/** Says each of `facts` that `stated` lacks. */
static void say_not_stated(facts_draft *draft, uint32_t facts, uint32_t stated, const char *account,
                           const char *repository) {
    static const char *const names[] = {"title", "description", "topics", "stars"};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        if ((facts & ~stated & (1u << index)) != 0) {
            say_unread(draft, names[index], account, repository, FACTS_NOT_STATED, "");
        }
    }
}

static char *name_of(const cJSON *account) {
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(account, "name"));
}

static cJSON *held_account(const facts_draft *draft, const char *name) {
    cJSON *account = NULL;
    cJSON_ArrayForEach(account, draft->accounts) {
        const char *held = name_of(account);
        if (held != NULL && naula_resolver_equals_ignoring_case(held, name)) {
            return account;
        }
    }
    return NULL;
}

static int wants_releases(const facts_draft *draft, const naula_public_repository *repository) {
    const char *topic = draft->request->release_topic;
    for (size_t index = 0; topic != NULL && index < repository->topic_count; index++) {
        if (strcmp(repository->topics[index], topic) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * Reads the releases, then who may read the repo by now, since one made private meanwhile still gave them to a login. A
 * repo with no release has nothing more to show than its listing had, and is not asked for again.
 *
 * @implNote The detail of a failure names the number of a repo that may be private, so it is dropped.
 */
static naula_status read_releases(facts_draft *draft, uint64_t number, releases_answer *answer, uint32_t *visibility,
                                  naula_refusal *why) {
    const naula_public_reader *reader = draft->reader;
    const facts_host *host = draft->host;
    naula_repository now = {.size = sizeof now};
    answer->status = reader->releases(reader->context, host->host, number, host->token, &answer->releases, &answer->why);
    if (ends_gathering(draft, answer->status, &answer->why) ||
        (answer->status == NAULA_OK && answer->releases.count == 0)) {
        return NAULA_OK;
    }
    naula_status status = reader->lookup(reader->context, host->host, number, host->token, &now, why);
    *visibility = status == NAULA_OK ? now.visibility : NAULA_VISIBILITY_PRIVATE;
    naula_repository_release(&now);
    if (status != NAULA_OK && !ends_gathering(draft, status, why)) {
        why->detail[0] = '\0';
    }
    return status == NAULA_NOT_FOUND ? NAULA_OK : status;
}

static void add_releases(facts_draft *draft, const naula_public_repository *repository, releases_answer *answer,
                         cJSON *form) {
    const char *account = repository->repository.account;
    const char *name = repository->repository.name;
    cJSON *downloads = NULL;
    cJSON *releases = NULL;
    if (answer->status != NAULA_OK) {
        downloads = facts_form_unread(answer->why.code);
        releases = unread(draft, answer->status, "releases", account, name, &answer->why);
    } else {
        if (answer->releases.downloads_too_large) {
            say_unread(draft, "downloads", account, name, FACTS_TOO_LARGE, "");
            downloads = facts_form_unread(FACTS_TOO_LARGE);
        } else {
            downloads = facts_form_count(answer->releases.downloads);
        }
        releases = facts_form_releases(&answer->releases, &draft->out_of_memory);
    }
    facts_form_add(form, "downloads", downloads, &draft->out_of_memory);
    facts_form_add(form, "releases", releases, &draft->out_of_memory);
}

/**
 * `answer` is NULL for a repo whose releases were not asked for.
 *
 * @implNote Without its topics nobody can say whether the releases of a repo were asked for, so they are unread too.
 */
static cJSON *repository_form(facts_draft *draft, const naula_public_repository *repository, releases_answer *answer) {
    cJSON *form = facts_form_repository(repository, &draft->out_of_memory);
    say_not_stated(draft, NAULA_PUBLIC_TOPICS | NAULA_PUBLIC_DESCRIPTION | NAULA_PUBLIC_STARS, repository->stated,
                   repository->repository.account, repository->repository.name);
    if (answer != NULL) {
        add_releases(draft, repository, answer, form);
    } else if (draft->request->release_topic != NULL && (repository->stated & NAULA_PUBLIC_TOPICS) == 0) {
        facts_form_add(form, "downloads", facts_form_unread(FACTS_NOT_STATED), &draft->out_of_memory);
        facts_form_add(form, "releases", facts_form_unread(FACTS_NOT_STATED), &draft->out_of_memory);
    }
    return form;
}

/** Appends the repo if it is public, and answers a failure where nobody can say whether it still is. */
static naula_status append_repository(facts_draft *draft, const naula_public_repository *repository, cJSON *list,
                                      size_t *unstated, naula_refusal *why) {
    releases_answer answer = {.why = cli_fresh_refusal()};
    uint32_t visibility = repository->repository.visibility;
    int is_asked = visibility == NAULA_VISIBILITY_PUBLIC && wants_releases(draft, repository);
    naula_status status =
        is_asked ? read_releases(draft, repository->repository.number, &answer, &visibility, why) : NAULA_OK;
    *unstated += visibility == NAULA_VISIBILITY_UNKNOWN;
    if (visibility == NAULA_VISIBILITY_PUBLIC && ending_of(draft) == NAULA_OK) {
        facts_form_append(list, repository_form(draft, repository, is_asked ? &answer : NULL), &draft->out_of_memory);
    }
    naula_public_releases_release(&answer.releases);
    return status;
}

/** Counts the repos left out and never names one, since what is printed here may stand in a public log. */
static naula_status append_public_repositories(facts_draft *draft, const char *account,
                                               naula_public_repository *repositories, size_t count, cJSON *list,
                                               naula_refusal *why) {
    size_t unstated = 0;
    naula_status status = NAULA_OK;
    facts_form_order_repositories(repositories, count);
    for (size_t index = 0; index < count && status == NAULA_OK && ending_of(draft) == NAULA_OK; index++) {
        status = append_repository(draft, &repositories[index], list, &unstated, why);
    }
    if (unstated > 0) {
        cli_print_plain_format(draft->notices,
                               "naula: facts: left out of %s: %zu repo(s), which the host does not state to be public or not",
                               account, unstated);
        fputs("\n", draft->notices);
    }
    return status;
}

static cJSON *repositories_form(facts_draft *draft, const naula_public_account *account) {
    const facts_host *host = draft->host;
    naula_public_repository *repositories = NULL;
    size_t count = 0;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = draft->reader->repositories(draft->reader->context, host->host, account->name, account->kind,
                                                      host->token, &repositories, &count, &why);
    cJSON *list = cJSON_CreateArray();
    if (status == NAULA_OK) {
        status = append_public_repositories(draft, account->name, repositories, count, list, &why);
    }
    naula_public_repository_list_release(repositories, count);
    if (status != NAULA_OK) {
        cJSON_Delete(list);
        return unread(draft, status, "repos", account->name, NULL, &why);
    }
    return list;
}

static cJSON *memberships_form(facts_draft *draft, const char *person) {
    const facts_host *host = draft->host;
    char **names = NULL;
    size_t count = 0;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = draft->reader->memberships(draft->reader->context, host->host, person, host->token, &names,
                                                     &count, &why);
    cJSON *form = status == NAULA_OK ? facts_form_names(names, count)
                                     : unread(draft, status, "memberships", person, NULL, &why);
    naula_name_list_release(names, count);
    return form;
}

/** Reads the account and its repos into the file, under the name the host writes. */
static void append_account(facts_draft *draft, const naula_public_account *account) {
    cJSON *form = facts_form_account(account, &draft->out_of_memory);
    say_not_stated(draft, NAULA_PUBLIC_TITLE | NAULA_PUBLIC_DESCRIPTION, account->stated, account->name, NULL);
    if (draft->request->memberships && account->kind == NAULA_ACCOUNT_PERSON) {
        facts_form_add(form, "memberships", memberships_form(draft, account->name), &draft->out_of_memory);
    }
    if (ending_of(draft) == NAULA_OK) {
        facts_form_add(form, "repos", repositories_form(draft, account), &draft->out_of_memory);
    }
    facts_form_append(draft->accounts, form, &draft->out_of_memory);
}

/**
 * Answers in `held` the account as the file holds it, read now unless it is there. One that answers under another name is
 * told, an organisation without the login it was listed under, since the file lacks that.
 */
static naula_status hold_account(facts_draft *draft, const char *name, int is_asked, cJSON **held,
                                 naula_refusal *refusal) {
    const facts_host *host = draft->host;
    naula_public_account account;
    *held = held_account(draft, name);
    if (*held != NULL) {
        return NAULA_OK;
    }
    naula_status status = draft->reader->account(draft->reader->context, host->host, name,
                                                 is_asked ? NAULA_ACCOUNT_KIND_UNKNOWN : NAULA_ACCOUNT_ORGANIZATION,
                                                 host->token, &account, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (!naula_resolver_equals_ignoring_case(account.name, name)) {
        cli_print_plain_format(draft->notices, "naula: facts: %s answers under another name: %s",
                               is_asked ? name : "an organization", account.name);
        fputs("\n", draft->notices);
    }
    if (held_account(draft, account.name) == NULL) {
        append_account(draft, &account);
    }
    *held = held_account(draft, account.name);
    naula_public_account_release(&account);
    return ending_of(draft);
}

static void replace_memberships(facts_draft *draft, cJSON *person, cJSON *form) {
    if (form == NULL || !cJSON_ReplaceItemInObjectCaseSensitive(person, "memberships", form)) {
        cJSON_Delete(form);
        draft->out_of_memory = 1;
    }
}

/** An organisation is named nowhere when it fails, since the file then lacks it: its reason is the code without the address. */
static void make_memberships_unread(facts_draft *draft, cJSON *person, naula_status status, const naula_refusal *why) {
    if (!ends_gathering(draft, status, why)) {
        cli_print_plain_format(draft->notices, "naula: facts: an organization of %s could not be read: %s",
                               name_of(person), why->code);
        fputs("\n", draft->notices);
        replace_memberships(draft, person, facts_form_unread(why->code));
    }
}

/**
 * Adds the organisations of a person's memberships, which then name each as it answered. One that could not be read makes
 * the memberships unread, since the list may name no account the file does not hold, nor lack one without a word.
 */
static naula_status follow_memberships(facts_draft *draft, cJSON *person) {
    const cJSON *memberships = cJSON_GetObjectItemCaseSensitive(person, "memberships");
    const cJSON *name = NULL;
    size_t count = 0;
    naula_status status = NAULA_OK;
    naula_refusal why = cli_fresh_refusal();
    if (!cJSON_IsArray(memberships)) {
        return NAULA_OK;
    }
    char **answered = naula_memory_allocate(((size_t)cJSON_GetArraySize(memberships) + 1) * sizeof *answered);
    if (answered == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cJSON_ArrayForEach(name, memberships) {
        cJSON *held = NULL;
        status = hold_account(draft, name->valuestring, 0, &held, &why);
        if (status != NAULA_OK) {
            break;
        }
        answered[count++] = name_of(held);
    }
    if (status == NAULA_OK) {
        replace_memberships(draft, person, facts_form_names(answered, count));
    } else {
        make_memberships_unread(draft, person, status, &why);
    }
    naula_memory_release(answered);
    return ending_of(draft);
}

static naula_status gather(facts_draft *draft) {
    const facts_request *request = draft->request;
    cJSON *held = NULL;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < request->account_count; index++) {
        status = hold_account(draft, request->accounts[index], 1, &held, draft->refusal);
    }
    int asked = cJSON_GetArraySize(draft->accounts);
    for (int index = 0; status == NAULA_OK && index < asked; index++) {
        status = follow_memberships(draft, cJSON_GetArrayItem(draft->accounts, index));
    }
    return status;
}

static naula_status write_file(const char *folder, char *text, naula_refusal *refusal) {
    size_t length = strlen(text);
    unsigned long error = 0;
    char reason[256];
    if (length >= TEXT_LIMIT) {
        naula_refuse(refusal, "facts-too-large", "ask for fewer accounts or for releases of fewer repos",
                     "the facts take %zu bytes, more than the %u a job may be given", length, TEXT_LIMIT);
        return NAULA_REFUSED;
    }
    text[length] = '\n';
    naula_status status =
        disk_file_replace(folder, FACTS_FILE_NAME, (const uint8_t *)text, length + 1, DISK_FOR_NAULA_FILE, &error);
    if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
        disk_error_text(error, reason, sizeof reason);
        naula_refuse(refusal, "facts-not-written", "check that the folder is there and may be written",
                     "%s/%s could not be written: %s", folder, FACTS_FILE_NAME, reason);
        return NAULA_REFUSED;
    }
    return status;
}

static naula_status check_request(const facts_host *host, const facts_request *request, naula_refusal *refusal) {
    if (!naula_provider_offers_facts(host->provider)) {
        naula_refuse(refusal, "unsupported_operation", "ask a host whose provider answers public facts",
                     "the %s provider answers no public facts of an account", host->provider->word);
        return NAULA_REFUSED;
    }
    if (request->account_count == 0) {
        naula_refuse(refusal, "facts-no-account", "name the account the facts are about", "no account was asked for");
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static cJSON *today(void) {
    char stamp[17];
    char day[11];
    disk_utc_stamp(stamp);
    snprintf(day, sizeof day, "%.4s-%.2s-%.2s", stamp, stamp + 4, stamp + 6);
    return cJSON_CreateString(day);
}

static naula_status gather_and_write(const facts_host *host, const facts_request *request, const char *folder,
                                     FILE *notices, naula_refusal *refusal) {
    facts_draft draft = {.host = host,
                         .reader = host->provider->public_reader,
                         .request = request,
                         .notices = notices,
                         .refusal = refusal};
    cJSON *document = cJSON_CreateObject();
    facts_form_add(document, "format", cJSON_CreateNumber(FORMAT), &draft.out_of_memory);
    facts_form_add(document, "measured", today(), &draft.out_of_memory);
    facts_form_add(document, "accounts", cJSON_CreateArray(), &draft.out_of_memory);
    draft.accounts = cJSON_GetObjectItemCaseSensitive(document, "accounts");
    naula_status status = draft.out_of_memory ? NAULA_OUT_OF_MEMORY : gather(&draft);
    char *text = status == NAULA_OK ? cJSON_Print(document) : NULL;
    cJSON_Delete(document);
    if (text != NULL) {
        status = write_file(folder, text, refusal);
    } else if (status == NAULA_OK) {
        status = NAULA_OUT_OF_MEMORY;
    }
    cJSON_free(text);
    return status;
}

/** A program started after a refused run would read the older file as this run's, so the refusal says that it is there. */
static void tell_older_file(const char *folder, naula_refusal *refusal) {
    char *path = cli_join(folder, FACTS_FILE_NAME);
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    if (path != NULL && disk_kind_of(path, &kind, &error) == NAULA_OK && kind == DISK_FILE) {
        size_t used = strlen(refusal->detail);
        snprintf(refusal->detail + used, sizeof refusal->detail - used, "; the older %s is left as it was",
                 FACTS_FILE_NAME);
    }
    naula_memory_release(path);
}

naula_status facts_write(const facts_host *host, const facts_request *request, const char *folder, FILE *notices,
                         naula_refusal *refusal) {
    naula_status status = check_request(host, request, refusal);
    if (status == NAULA_OK) {
        status = gather_and_write(host, request, folder, notices, refusal);
    }
    if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
        tell_older_file(folder, refusal);
    }
    return status;
}
