#include "facts.h"

#include <string.h>

#include "cli.h"
#include "disk.h"
#include "facts_form.h"
#include "naula/memory.h"
#include "resolve_internal.h"

#define FORMAT 1
#define TEXT_LIMIT (16u * 1024u * 1024u)
#define SUBJECT_SIZE 256

/** One gathering. `out_of_memory` and `is_spent` end it, and are judged before anything is written. */
typedef struct facts_draft {
    const facts_host *host;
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

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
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

static cJSON *unread(facts_draft *draft, naula_status status, const char *subject, const naula_refusal *why) {
    if (!ends_gathering(draft, status, why)) {
        cli_print_plain_format(draft->notices, "naula: facts: %s could not be read: %s: %s", subject, why->code,
                               why->detail);
        fputs("\n", draft->notices);
    }
    return facts_form_unread(why->code);
}

/** Says each of `facts` that `stated` lacks. */
static void say_not_stated(facts_draft *draft, uint32_t facts, uint32_t stated, const char *account,
                           const char *repository) {
    static const char *const names[] = {"title", "description", "topics", "stars"};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        if ((facts & ~stated & (1u << index)) != 0) {
            cli_print_plain_format(draft->notices, "naula: facts: the %s of %s%s%s could not be read: %s", names[index],
                                   account, repository == NULL ? "" : "/", repository == NULL ? "" : repository,
                                   FACTS_NOT_STATED);
            fputs("\n", draft->notices);
        }
    }
}

static int holds_account(const facts_draft *draft, const char *name) {
    const cJSON *account = NULL;
    cJSON_ArrayForEach(account, draft->accounts) {
        const char *held = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(account, "name"));
        if (held != NULL && naula_resolver_equals_ignoring_case(held, name)) {
            return 1;
        }
    }
    return 0;
}

static int has_topic(const naula_public_repository *repository, const char *topic) {
    for (size_t index = 0; index < repository->topic_count; index++) {
        if (strcmp(repository->topics[index], topic) == 0) {
            return 1;
        }
    }
    return 0;
}

static void add_releases(facts_draft *draft, const naula_public_repository *repository, cJSON *form) {
    const facts_host *host = draft->host;
    char subject[SUBJECT_SIZE];
    naula_public_releases releases;
    naula_refusal why = fresh_refusal();
    memset(&releases, 0, sizeof releases);
    naula_status status = host->provider->public_releases(
        host->provider->context, host->host, repository->repository.number, host->token, &releases, &why);
    if (status == NAULA_OK) {
        facts_form_add(form, "downloads", cJSON_CreateNumber((double)releases.downloads), &draft->out_of_memory);
        facts_form_add(form, "releases", facts_form_releases(&releases, &draft->out_of_memory), &draft->out_of_memory);
    } else {
        snprintf(subject, sizeof subject, "the releases of %s/%s", repository->repository.account,
                 repository->repository.name);
        facts_form_add(form, "downloads", facts_form_unread(why.code), &draft->out_of_memory);
        facts_form_add(form, "releases", unread(draft, status, subject, &why), &draft->out_of_memory);
    }
    naula_public_releases_release(&releases);
}

/** @implNote Without its topics nobody can say whether the releases of a repo were asked for, so they are unread too. */
static cJSON *repository_form(facts_draft *draft, const naula_public_repository *repository) {
    const char *topic = draft->request->release_topic;
    cJSON *form = facts_form_repository(repository, &draft->out_of_memory);
    say_not_stated(draft, NAULA_FACT_TOPICS | NAULA_FACT_DESCRIPTION | NAULA_FACT_STARS, repository->stated,
                   repository->repository.account, repository->repository.name);
    if (topic != NULL && (repository->stated & NAULA_FACT_TOPICS) == 0) {
        facts_form_add(form, "downloads", facts_form_unread(FACTS_NOT_STATED), &draft->out_of_memory);
        facts_form_add(form, "releases", facts_form_unread(FACTS_NOT_STATED), &draft->out_of_memory);
    } else if (topic != NULL && has_topic(repository, topic)) {
        add_releases(draft, repository, form);
    }
    return form;
}

/** Counts what is left out and never names it, since what is printed here may stand in a public log. */
static void say_left_out(facts_draft *draft, size_t count, const char *what, const char *account, const char *why) {
    if (count > 0) {
        cli_print_plain_format(draft->notices, "naula: facts: left out of %s: %zu %s, %s", account, count, what, why);
        fputs("\n", draft->notices);
    }
}

static cJSON *public_repositories_form(facts_draft *draft, const char *account, naula_public_repository *repositories,
                                       size_t count) {
    size_t unstated = 0;
    cJSON *list = cJSON_CreateArray();
    facts_form_order_repositories(repositories, count);
    for (size_t index = 0; index < count && ending_of(draft) == NAULA_OK; index++) {
        uint32_t visibility = repositories[index].repository.visibility;
        unstated += visibility == NAULA_VISIBILITY_UNKNOWN;
        if (visibility == NAULA_VISIBILITY_PUBLIC) {
            facts_form_append(list, repository_form(draft, &repositories[index]), &draft->out_of_memory);
        }
    }
    say_left_out(draft, unstated, "repo(s)", account, "which the host does not state to be public or not");
    return list;
}

static cJSON *repositories_form(facts_draft *draft, const naula_public_account *account) {
    const facts_host *host = draft->host;
    char subject[SUBJECT_SIZE];
    naula_public_repository *repositories = NULL;
    size_t count = 0;
    naula_refusal why = fresh_refusal();
    naula_status status =
        host->provider->public_repositories(host->provider->context, host->host, account->name, account->kind,
                                            host->token, &repositories, &count, &why);
    if (status != NAULA_OK) {
        snprintf(subject, sizeof subject, "the repos of %s", account->name);
        return unread(draft, status, subject, &why);
    }
    cJSON *form = public_repositories_form(draft, account->name, repositories, count);
    naula_public_repository_list_release(repositories, count);
    return form;
}

static cJSON *memberships_form(facts_draft *draft, const char *person) {
    const facts_host *host = draft->host;
    char subject[SUBJECT_SIZE];
    char **names = NULL;
    size_t count = 0;
    naula_refusal why = fresh_refusal();
    naula_status status = host->provider->public_memberships(host->provider->context, host->host, person, host->token,
                                                              &names, &count, &why);
    if (status != NAULA_OK) {
        snprintf(subject, sizeof subject, "the memberships of %s", person);
        return unread(draft, status, subject, &why);
    }
    cJSON *form = facts_form_names(names, count);
    naula_name_list_release(names, count);
    return form;
}

/** Reads the account and its repos into the file, unless it is there already under the name the host writes. */
static naula_status add_account(facts_draft *draft, const char *name, naula_account_kind kind, naula_refusal *refusal) {
    const facts_host *host = draft->host;
    naula_public_account account;
    naula_status status = host->provider->public_account(host->provider->context, host->host, name, kind, host->token,
                                                         &account, refusal);
    if (status != NAULA_OK || holds_account(draft, account.name)) {
        naula_public_account_release(&account);
        return status;
    }
    cJSON *form = facts_form_account(&account, &draft->out_of_memory);
    say_not_stated(draft, NAULA_FACT_TITLE | NAULA_FACT_DESCRIPTION, account.stated, account.name, NULL);
    if (draft->request->memberships && account.kind == NAULA_ACCOUNT_PERSON) {
        facts_form_add(form, "memberships", memberships_form(draft, account.name), &draft->out_of_memory);
    }
    if (ending_of(draft) == NAULA_OK) {
        facts_form_add(form, "repos", repositories_form(draft, &account), &draft->out_of_memory);
    }
    naula_public_account_release(&account);
    facts_form_append(draft->accounts, form, &draft->out_of_memory);
    return ending_of(draft);
}

/** An organisation is named nowhere when it fails, since the file then lacks it: its reason is the code without the address. */
static naula_status make_memberships_unread(facts_draft *draft, cJSON *person, naula_status status,
                                            const naula_refusal *why) {
    if (!ends_gathering(draft, status, why)) {
        cli_print_plain_format(draft->notices, "naula: facts: an organization of %s could not be read: %s",
                               cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(person, "name")), why->code);
        fputs("\n", draft->notices);
        cJSON_DeleteItemFromObjectCaseSensitive(person, "memberships");
        facts_form_add(person, "memberships", facts_form_unread(why->code), &draft->out_of_memory);
    }
    return ending_of(draft);
}

/**
 * Adds the organisations of a person's memberships. One the host says is not there is public to nobody and leaves the list.
 * One that could not be read makes the memberships unread, since the list may name no account the file does not hold.
 */
static naula_status follow_memberships(facts_draft *draft, cJSON *person) {
    cJSON *memberships = cJSON_GetObjectItemCaseSensitive(person, "memberships");
    size_t missing = 0;
    for (cJSON *next = NULL, *name = cJSON_IsArray(memberships) ? memberships->child : NULL; name != NULL; name = next) {
        next = name->next;
        naula_refusal why = fresh_refusal();
        naula_status status = holds_account(draft, name->valuestring)
                                  ? NAULA_OK
                                  : add_account(draft, name->valuestring, NAULA_ACCOUNT_ORGANIZATION, &why);
        if (status == NAULA_NOT_FOUND) {
            missing++;
            cJSON_Delete(cJSON_DetachItemViaPointer(memberships, name));
        } else if (status != NAULA_OK) {
            return ending_of(draft) != NAULA_OK ? ending_of(draft)
                                                : make_memberships_unread(draft, person, status, &why);
        }
    }
    say_left_out(draft, missing, "organization(s)", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(person, "name")),
                 "which the host answers with not_found");
    return NAULA_OK;
}

static naula_status gather(facts_draft *draft) {
    const facts_request *request = draft->request;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < request->account_count; index++) {
        if (!holds_account(draft, request->accounts[index])) {
            status = add_account(draft, request->accounts[index], NAULA_ACCOUNT_KIND_UNKNOWN, draft->refusal);
        }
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

naula_status facts_write(const facts_host *host, const facts_request *request, const char *folder, FILE *notices,
                         naula_refusal *refusal) {
    facts_draft draft = {.host = host, .request = request, .notices = notices, .refusal = refusal};
    naula_status status = check_request(host, request, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    cJSON *document = cJSON_CreateObject();
    facts_form_add(document, "format", cJSON_CreateNumber(FORMAT), &draft.out_of_memory);
    facts_form_add(document, "measured", today(), &draft.out_of_memory);
    facts_form_add(document, "accounts", cJSON_CreateArray(), &draft.out_of_memory);
    draft.accounts = cJSON_GetObjectItemCaseSensitive(document, "accounts");
    status = draft.out_of_memory ? NAULA_OUT_OF_MEMORY : gather(&draft);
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
