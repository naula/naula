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

/** One gathering. `out_of_memory` is set by whatever ran out and judged once, before the text is made. */
typedef struct facts_draft {
    const facts_host *host;
    const facts_request *request;
    FILE *notices;
    cJSON *accounts;
    int out_of_memory;
} facts_draft;

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static void say_unread(facts_draft *draft, const char *subject, const naula_refusal *why) {
    cli_print_plain_format(draft->notices, "naula: facts: %s could not be read: %s: %s", subject, why->code,
                           why->detail);
    fputs("\n", draft->notices);
}

/** The reason a call left, or that memory ran out, which is no fact of the host's and ends the gathering. */
static cJSON *unread(facts_draft *draft, naula_status status, const char *subject, const naula_refusal *why) {
    if (status == NAULA_OUT_OF_MEMORY) {
        draft->out_of_memory = 1;
        return NULL;
    }
    say_unread(draft, subject, why);
    return facts_form_unread(why->code);
}

static void say_not_stated(facts_draft *draft, const char *fact, const char *account, const char *repository) {
    cli_print_plain_format(draft->notices, "naula: facts: the %s of %s%s%s is not known: %s", fact, account,
                           repository == NULL ? "" : "/", repository == NULL ? "" : repository, FACTS_NOT_STATED);
    fputs("\n", draft->notices);
}

static int is_same_name(const char *left, const char *right) {
    return naula_resolver_equals_ignoring_case(left, right);
}

static int holds_account(const facts_draft *draft, const char *name) {
    const cJSON *account = NULL;
    cJSON_ArrayForEach(account, draft->accounts) {
        const char *held = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(account, "name"));
        if (held != NULL && is_same_name(held, name)) {
            return 1;
        }
    }
    return 0;
}

static int is_left_out(const facts_request *request, const char *name) {
    for (size_t index = 0; index < request->left_out_count; index++) {
        if (is_same_name(request->left_out[index], name)) {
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

/** Without its topics nobody can say whether the releases of a repo were asked for, so they are unread too. */
static void add_unknown_releases(facts_draft *draft, cJSON *form) {
    facts_form_add(form, "downloads", facts_form_unread(FACTS_NOT_STATED), &draft->out_of_memory);
    facts_form_add(form, "releases", facts_form_unread(FACTS_NOT_STATED), &draft->out_of_memory);
}

static void say_what_is_not_stated(facts_draft *draft, const naula_public_repository *repository) {
    static const struct {
        uint32_t fact;
        const char *name;
    } facts[] = {{NAULA_FACT_TOPICS, "topics"}, {NAULA_FACT_DESCRIPTION, "description"}, {NAULA_FACT_STARS, "stars"}};
    for (size_t index = 0; index < sizeof facts / sizeof facts[0]; index++) {
        if ((repository->stated & facts[index].fact) == 0) {
            say_not_stated(draft, facts[index].name, repository->repository.account, repository->repository.name);
        }
    }
}

static cJSON *repository_form(facts_draft *draft, const naula_public_repository *repository) {
    const char *topic = draft->request->release_topic;
    cJSON *form = facts_form_repository(repository, &draft->out_of_memory);
    say_what_is_not_stated(draft, repository);
    if (topic != NULL && (repository->stated & NAULA_FACT_TOPICS) == 0) {
        add_unknown_releases(draft, form);
    } else if (topic != NULL && has_topic(repository, topic)) {
        add_releases(draft, repository, form);
    }
    return form;
}

/** Names no repo that is not public, since what is printed here may stand in a public log. */
static void say_unstated(facts_draft *draft, const char *account, size_t count) {
    if (count > 0) {
        cli_print_plain_format(draft->notices, "naula: facts: %zu repo%s of %s %s not say whether %s public, so %s left out",
                               count, count == 1 ? "" : "s", account, count == 1 ? "does" : "do",
                               count == 1 ? "it is" : "they are", count == 1 ? "it is" : "they are");
        fputs("\n", draft->notices);
    }
}

static cJSON *public_repositories_form(facts_draft *draft, const char *account, naula_public_repository *repositories,
                                       size_t count) {
    size_t unstated = 0;
    cJSON *list = cJSON_CreateArray();
    facts_form_order_repositories(repositories, count);
    for (size_t index = 0; index < count && !draft->out_of_memory; index++) {
        uint32_t visibility = repositories[index].repository.visibility;
        unstated += visibility == NAULA_VISIBILITY_UNKNOWN;
        if (visibility == NAULA_VISIBILITY_PUBLIC) {
            cJSON *form = repository_form(draft, &repositories[index]);
            if (form == NULL || !cJSON_AddItemToArray(list, form)) {
                cJSON_Delete(form);
                draft->out_of_memory = 1;
            }
        }
    }
    say_unstated(draft, account, unstated);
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

/** The names a person is shown under, without those the asker leaves out. */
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
    facts_form_order_names(names, count);
    cJSON *form = facts_form_names(names, count, &draft->out_of_memory);
    naula_name_list_release(names, count);
    for (cJSON *name = form == NULL ? NULL : form->child; name != NULL;) {
        cJSON *next = name->next;
        if (is_left_out(draft->request, name->valuestring)) {
            cJSON_Delete(cJSON_DetachItemViaPointer(form, name));
        }
        name = next;
    }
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
    if ((account.stated & NAULA_FACT_TITLE) == 0) {
        say_not_stated(draft, "title", account.name, NULL);
    }
    if ((account.stated & NAULA_FACT_DESCRIPTION) == 0) {
        say_not_stated(draft, "description", account.name, NULL);
    }
    if (draft->request->memberships && account.kind == NAULA_ACCOUNT_PERSON) {
        facts_form_add(form, "memberships", memberships_form(draft, account.name), &draft->out_of_memory);
    }
    facts_form_add(form, "repos", repositories_form(draft, &account), &draft->out_of_memory);
    naula_public_account_release(&account);
    if (form == NULL || !cJSON_AddItemToArray(draft->accounts, form)) {
        cJSON_Delete(form);
        return NAULA_OUT_OF_MEMORY;
    }
    return draft->out_of_memory ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/**
 * Adds the organisations of a person's memberships. One the host says is not there is public to nobody and leaves the list.
 * One that could not be read makes the memberships unread, since the list may name no account the file does not hold.
 */
static naula_status follow_memberships(facts_draft *draft, cJSON *person) {
    cJSON *memberships = cJSON_GetObjectItemCaseSensitive(person, "memberships");
    cJSON *name = cJSON_IsArray(memberships) ? memberships->child : NULL;
    while (name != NULL) {
        char subject[SUBJECT_SIZE];
        cJSON *next = name->next;
        naula_refusal why = fresh_refusal();
        naula_status status = holds_account(draft, name->valuestring)
                                  ? NAULA_OK
                                  : add_account(draft, name->valuestring, NAULA_ACCOUNT_ORGANIZATION, &why);
        snprintf(subject, sizeof subject, "the organization %s", name->valuestring);
        if (status == NAULA_NOT_FOUND) {
            say_unread(draft, subject, &why);
            cJSON_Delete(cJSON_DetachItemViaPointer(memberships, name));
        } else if (status != NAULA_OK) {
            cJSON *form = unread(draft, status, subject, &why);
            if (form == NULL || !cJSON_ReplaceItemInObjectCaseSensitive(person, "memberships", form)) {
                cJSON_Delete(form);
                return NAULA_OUT_OF_MEMORY;
            }
            return NAULA_OK;
        }
        name = next;
    }
    return NAULA_OK;
}

static naula_status gather(facts_draft *draft, naula_refusal *refusal) {
    const facts_request *request = draft->request;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < request->account_count; index++) {
        if (!holds_account(draft, request->accounts[index])) {
            status = add_account(draft, request->accounts[index], NAULA_ACCOUNT_KIND_UNKNOWN, refusal);
        }
    }
    int asked = cJSON_GetArraySize(draft->accounts);
    for (int index = 0; status == NAULA_OK && index < asked; index++) {
        status = follow_memberships(draft, cJSON_GetArrayItem(draft->accounts, index));
    }
    return status == NAULA_OK && draft->out_of_memory ? NAULA_OUT_OF_MEMORY : status;
}

/** The text with a line end behind it, in a block of naula's own. */
static naula_status print_text(const cJSON *document, char **text, naula_refusal *refusal) {
    char *printed = cJSON_Print(document);
    size_t length = printed == NULL ? 0 : strlen(printed);
    naula_status status = printed == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (length > TEXT_LIMIT) {
        naula_refuse(refusal, "facts-too-large", "ask for fewer accounts or for releases of fewer repos",
                     "the facts take %zu bytes, more than the %u a job may be given", length, TEXT_LIMIT);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        *text = naula_memory_allocate(length + 2);
        status = *text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (status == NAULA_OK) {
        memcpy(*text, printed, length);
        memcpy(*text + length, "\n", 2);
    }
    cJSON_free(printed);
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

naula_status facts_text(const facts_host *host, const facts_request *request, const char *day, FILE *notices,
                        char **text, naula_refusal *refusal) {
    facts_draft draft = {host, request, notices, NULL, 0};
    *text = NULL;
    naula_status status = check_request(host, request, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    cJSON *document = cJSON_CreateObject();
    facts_form_add(document, "format", cJSON_CreateNumber(FORMAT), &draft.out_of_memory);
    facts_form_add(document, "measured", cJSON_CreateString(day), &draft.out_of_memory);
    facts_form_add(document, "accounts", cJSON_CreateArray(), &draft.out_of_memory);
    draft.accounts = cJSON_GetObjectItemCaseSensitive(document, "accounts");
    status = draft.out_of_memory ? NAULA_OUT_OF_MEMORY : gather(&draft, refusal);
    if (status == NAULA_OK) {
        status = print_text(document, text, refusal);
    }
    cJSON_Delete(document);
    return status;
}

static void write_today(char day[11]) {
    char stamp[17];
    disk_utc_stamp(stamp);
    snprintf(day, 11, "%.4s-%.2s-%.2s", stamp, stamp + 4, stamp + 6);
}

naula_status facts_write(const facts_host *host, const facts_request *request, const char *folder,
                         naula_refusal *refusal) {
    char day[11];
    char *text = NULL;
    write_today(day);
    naula_status status = facts_text(host, request, day, stderr, &text, refusal);
    if (status == NAULA_OK) {
        unsigned long error = 0;
        status = disk_file_replace(folder, FACTS_FILE_NAME, (const uint8_t *)text, strlen(text), DISK_FOR_NAULA_FILE,
                                   &error);
        if (status == NAULA_REFUSED || status == NAULA_NOT_FOUND) {
            char reason[256];
            disk_error_text(error, reason, sizeof reason);
            naula_refuse(refusal, "facts-not-written", "check that the folder is there and may be written",
                         "%s/%s could not be written: %s", folder, FACTS_FILE_NAME, reason);
            status = NAULA_REFUSED;
        }
    }
    naula_memory_release(text);
    return status;
}
