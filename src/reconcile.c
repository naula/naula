#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "disk.h"
#include "download/sha256.h"
#include "naula/git.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/org.h"
#include "naula/reconcile.h"
#include "naula/repo_file.h"
#include "resolve_internal.h"
#include "shape.h"

#define HISTORY_LIMIT 64
#define HINT_LIMIT 32
#define ACCEPTED_LIMIT 64
#define LINE_SIZE 1400

static const char *const TEMPORARY_REFS = "refs/naula-reconcile/";

typedef struct home_hint {
    char *provider;
    char *host;
    char *account;
    uint64_t number;
} home_hint;

/** An account a run of this checkout wrote to while it was held or accepted: later runs may write there again. */
typedef struct accepted_account {
    char *provider;
    char *host;
    char *account;
} accepted_account;

/** A repo a host holds that shows it is this one: its number, what the provider says, and its own repo.json. */
typedef struct found_home {
    uint64_t number;
    naula_repository repository;
    char *branch;
    naula_repo_file file;
    int has_file;
} found_home;

/** The writes planned for one home before any is sent; a dry run says them and a real run sends them. */
typedef struct planned_writes {
    int rename;
    int transfer;
    int create;
    int push;
    uint32_t metadata;
} planned_writes;

/**
 * One home of the file, and where it was found: under its account, under `old_account` (a transfer), or nowhere.
 * `label` names it in every line said about it, its place where it was found, else its account and name, so a dry
 * run and a real run say the same words for a home the real run creates. `left_out` is set once the home was not where
 * the plan found it, or its host did not say, and it takes no write after that.
 */
typedef struct planned_home {
    const naula_home *wanted;
    const naula_provider *provider;
    found_home found;
    char *old_account;
    char *label;
    planned_writes writes;
    int failed;
    int wrote;
    int moved;
    int left_out;
} planned_home;

typedef struct reconciler {
    naula_session *session;
    const char *repository;
    const naula_reconcile_options *options;
    naula_reconcile_report *report;
    char id_text[80];
    char commit[65];
    int id_is_root;
    naula_repo_file *history;
    size_t history_count;
    int is_searching;
    home_hint hints[HINT_LIMIT];
    size_t hint_count;
    accepted_account accepted[ACCEPTED_LIMIT];
    size_t accepted_count;
    char hint_name[160];
    found_home serving;
    const naula_provider *serving_provider;
    char *serving_word;
    char *serving_host;
    char tip[65];
    naula_resolution resolution;
    naula_repo_file file;
    planned_home *planned;
    size_t planned_count;
    int refs_fetched;
    char *serving_refs;
    int dry_run;
} reconciler;

static void say(const reconciler *subject, const char *format, ...) {
    if (subject->options == NULL || subject->options->say == NULL) {
        return;
    }
    char line[LINE_SIZE];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    subject->options->say(subject->options->context, line);
}

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static naula_repository fresh_repository(void) {
    naula_repository repository;
    memset(&repository, 0, sizeof repository);
    repository.size = sizeof repository;
    return repository;
}

static void record_failure(reconciler *subject, const naula_refusal *refusal) {
    if (subject->report->failed++ == 0) {
        subject->report->first_failure = *refusal;
    }
    say(subject, "warning %s: %s", refusal->code, refusal->detail);
}

static int same_text(const char *left, const char *right) {
    return naula_resolver_equals_ignoring_case(left, right);
}

static int is_unheard(naula_status status) {
    return status != NAULA_OK && status != NAULA_NOT_FOUND && status != NAULA_OUT_OF_MEMORY;
}

static char *place_text(const char *word, const char *host, uint64_t number) {
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    place.kind = NAULA_HOME_PROVIDER;
    place.provider = (char *)word;
    place.host = (char *)host;
    place.number = number;
    return naula_place_text(&place);
}

static int url_is_allowed(const reconciler *subject, const char *url) {
    if (url == NULL) {
        return 0;
    }
    if (subject->options != NULL && subject->options->url_is_allowed != NULL) {
        return subject->options->url_is_allowed(url);
    }
    return strncmp(url, "https://", 8) == 0 && url[8] != '\0';
}

/** git's standard output when it exits 0, trailing line ends removed; a git that fails is refused `git-failed`. */
static naula_status git_output(const char *repository, const char *const *arguments, char **output,
                               naula_refusal *refusal) {
    naula_run_result result;
    *output = NULL;
    naula_status status = naula_git_run(repository, arguments, NULL, 0, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        size_t length = strlen(result.error);
        naula_refuse(refusal, "git-failed", "run the same git command by hand to see why", "git %s exited %d: %.*s",
                     arguments[0], result.exit_code, (int)(length > 600 ? 600 : length), result.error);
        naula_run_result_release(&result);
        return NAULA_REFUSED;
    }
    size_t length = result.output_length;
    while (length > 0 && (result.output[length - 1] == '\n' || result.output[length - 1] == '\r')) {
        result.output[--length] = '\0';
    }
    *output = result.output;
    result.output = NULL;
    naula_run_result_release(&result);
    return NAULA_OK;
}

static int git_succeeds(const char *repository, const char *const *arguments) {
    naula_run_result result;
    naula_refusal refusal = fresh_refusal();
    if (naula_git_run(repository, arguments, NULL, 0, &result, &refusal) != NAULA_OK) {
        return 0;
    }
    int succeeded = result.exit_code == 0;
    naula_run_result_release(&result);
    return succeeded;
}

/** repo.json at `commit` of the local repository, `present` 0 when that commit holds none. */
static naula_status file_at(const char *repository, const char *commit, naula_repo_file *file, int *present,
                            naula_refusal *refusal) {
    memset(file, 0, sizeof *file);
    file->size = sizeof *file;
    *present = 0;
    char object[128];
    snprintf(object, sizeof object, "%s:repo.json", commit);
    const char *arguments[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    naula_status status = naula_git_run(repository, arguments, NULL, 0, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code == 0) {
        naula_refusal ignored = fresh_refusal();
        status = naula_repo_file_parse_past((const uint8_t *)result.output, result.output_length, file, &ignored);
        *present = status == NAULA_OK;
        status = status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    naula_run_result_release(&result);
    return status;
}

static void release_history(reconciler *subject) {
    for (size_t index = 0; index < subject->history_count; index++) {
        naula_repo_file_release(&subject->history[index]);
    }
    naula_memory_release(subject->history);
    subject->history = NULL;
    subject->history_count = 0;
}

/** Each repo.json naula reads on the first-parent line of `ref`, newest first: the names and homes the repo had. */
static naula_status read_history(reconciler *subject, const char *ref, naula_refusal *refusal) {
    release_history(subject);
    char limit[16];
    snprintf(limit, sizeof limit, "%d", HISTORY_LIMIT);
    const char *arguments[] = {"log", "--first-parent", "--format=%H", "-n", limit, "--end-of-options", ref, "--",
                               "repo.json", NULL};
    char *output = NULL;
    naula_status status = git_output(subject->repository, arguments, &output, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    subject->history = naula_memory_allocate(HISTORY_LIMIT * sizeof *subject->history);
    status = subject->history == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (char *line = output; status == NAULA_OK && line != NULL && *line != '\0';) {
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        size_t length = strcspn(line, "\r");
        line[length] = '\0';
        int present = 0;
        naula_refusal ignored = fresh_refusal();
        naula_repo_file *file = &subject->history[subject->history_count];
        naula_status read = file_at(subject->repository, line, file, &present, &ignored);
        if (read == NAULA_OUT_OF_MEMORY) {
            status = read;
        } else if (present && subject->history_count < HISTORY_LIMIT) {
            subject->history_count++;
        } else {
            naula_repo_file_release(file);
        }
        line = end == NULL ? NULL : end + 1;
    }
    naula_memory_release(output);
    return status;
}

static void release_found(found_home *found) {
    naula_repository_release(&found->repository);
    naula_memory_release(found->branch);
    naula_repo_file_release(&found->file);
    memset(found, 0, sizeof *found);
}

static char *hint_path(const reconciler *subject) {
    if (subject->options == NULL || subject->options->cache_directory == NULL) {
        return NULL;
    }
    size_t length = strlen(subject->options->cache_directory) + sizeof subject->hint_name + 16;
    char *path = naula_memory_allocate(length);
    if (path != NULL) {
        snprintf(path, length, "%s/homes/%s.json", subject->options->cache_directory, subject->hint_name);
    }
    return path;
}

static char *copy_or_null(const char *text) {
    return text == NULL ? NULL : naula_memory_duplicate_text(text);
}

static void read_hints(reconciler *subject) {
    char *path = hint_path(subject);
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    cJSON *json = NULL;
    const char *reason = NULL;
    if (path != NULL && disk_file_read(path, &bytes, &length, &error) == NAULA_OK &&
        naula_json_parse(bytes, length, &json, &reason) == NAULA_OK) {
        const cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, cJSON_GetObjectItemCaseSensitive(json, "homes")) {
            const cJSON *provider = cJSON_GetObjectItemCaseSensitive(entry, "provider");
            const cJSON *host = cJSON_GetObjectItemCaseSensitive(entry, "host");
            const cJSON *account = cJSON_GetObjectItemCaseSensitive(entry, "account");
            const cJSON *number = cJSON_GetObjectItemCaseSensitive(entry, "number");
            if (subject->hint_count == HINT_LIMIT || !cJSON_IsString(provider) || !cJSON_IsString(account) ||
                !cJSON_IsNumber(number) || number->valuedouble < 1) {
                continue;
            }
            home_hint *hint = &subject->hints[subject->hint_count];
            hint->provider = copy_or_null(provider->valuestring);
            hint->host = cJSON_IsString(host) ? copy_or_null(host->valuestring) : NULL;
            hint->account = copy_or_null(account->valuestring);
            hint->number = (uint64_t)number->valuedouble;
            subject->hint_count += hint->provider != NULL && hint->account != NULL;
        }
        cJSON_ArrayForEach(entry, cJSON_GetObjectItemCaseSensitive(json, "accepted")) {
            const cJSON *provider = cJSON_GetObjectItemCaseSensitive(entry, "provider");
            const cJSON *host = cJSON_GetObjectItemCaseSensitive(entry, "host");
            const cJSON *account = cJSON_GetObjectItemCaseSensitive(entry, "account");
            if (subject->accepted_count == ACCEPTED_LIMIT || !cJSON_IsString(provider) || !cJSON_IsString(account)) {
                continue;
            }
            accepted_account *accepted = &subject->accepted[subject->accepted_count];
            accepted->provider = copy_or_null(provider->valuestring);
            accepted->host = cJSON_IsString(host) ? copy_or_null(host->valuestring) : NULL;
            accepted->account = copy_or_null(account->valuestring);
            if (accepted->provider != NULL && accepted->account != NULL) {
                subject->accepted_count++;
            } else {
                naula_memory_release(accepted->provider);
                naula_memory_release(accepted->host);
                naula_memory_release(accepted->account);
            }
        }
    }
    cJSON_Delete(json);
    naula_memory_release(bytes);
    naula_memory_release(path);
}

static uint64_t hint_for(const reconciler *subject, const char *word, const char *host, const char *account) {
    for (size_t index = 0; index < subject->hint_count; index++) {
        const home_hint *hint = &subject->hints[index];
        if (strcmp(hint->provider, word) == 0 && same_text(hint->host, host) && same_text(hint->account, account)) {
            return hint->number;
        }
    }
    return 0;
}

static int is_recorded(const reconciler *subject, const char *word, const char *host, const char *account) {
    for (size_t index = 0; index < subject->accepted_count; index++) {
        const accepted_account *accepted = &subject->accepted[index];
        if (strcmp(accepted->provider, word) == 0 && same_text(accepted->host, host) &&
            same_text(accepted->account, account)) {
            return 1;
        }
    }
    return 0;
}

static void account_text(char text[300], const char *word, const char *host, const char *account) {
    snprintf(text, 300, "%s%s%s:%s", word, host == NULL ? "" : "@", host == NULL ? "" : host, account);
}

/**
 * Whether a run may write to a home under this account: an org of the root holds it, the run accepted it, or an
 * earlier run of this checkout wrote there while it was held or accepted. A home merely found, hinted or listed in
 * the file's history is none of these.
 */
static int account_is_allowed(const reconciler *subject, const char *word, const char *host, const char *account) {
    const naula_reconcile_options *options = subject->options;
    for (size_t index = 0; options != NULL && index < options->held_account_count; index++) {
        const naula_home *held = &options->held_accounts[index];
        if (held->kind == NAULA_HOME_PROVIDER && strcmp(held->provider, word) == 0 && same_text(held->host, host) &&
            same_text(held->account, account)) {
            return 1;
        }
    }
    char text[300];
    account_text(text, word, host, account);
    for (size_t index = 0; options != NULL && index < options->accepted_home_count; index++) {
        if (same_text(options->accepted_homes[index], text)) {
            return 1;
        }
    }
    return is_recorded(subject, word, host, account);
}

static naula_status add_accepted(cJSON *accepted, const char *word, const char *host, const char *account) {
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, accepted) {
        const cJSON *kept_host = cJSON_GetObjectItemCaseSensitive(entry, "host");
        if (strcmp(cJSON_GetObjectItemCaseSensitive(entry, "provider")->valuestring, word) == 0 &&
            same_text(cJSON_IsString(kept_host) ? kept_host->valuestring : NULL, host) &&
            same_text(cJSON_GetObjectItemCaseSensitive(entry, "account")->valuestring, account)) {
            return NAULA_OK;
        }
    }
    cJSON *added = cJSON_CreateObject();
    if (added == NULL || !cJSON_AddItemToArray(accepted, added) ||
        cJSON_AddStringToObject(added, "provider", word) == NULL ||
        (host != NULL && cJSON_AddStringToObject(added, "host", host) == NULL) ||
        cJSON_AddStringToObject(added, "account", account) == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

/** The accounts kept before, and every account this run wrote to, each of them held or accepted when it did. */
static naula_status add_every_accepted(const reconciler *subject, cJSON *accepted) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < subject->accepted_count; index++) {
        const accepted_account *kept = &subject->accepted[index];
        status = add_accepted(accepted, kept->provider, kept->host, kept->account);
    }
    for (size_t index = 0; status == NAULA_OK && index < subject->planned_count; index++) {
        const planned_home *home = &subject->planned[index];
        if (home->wrote) {
            status = add_accepted(accepted, home->wanted->provider, home->wanted->host, home->wanted->account);
        }
        if (status == NAULA_OK && home->moved) {
            status = add_accepted(accepted, home->wanted->provider, home->wanted->host, home->old_account);
        }
    }
    return status;
}

static naula_status add_hint(cJSON *homes, const char *word, const char *host, const char *account, uint64_t number) {
    cJSON *entry = cJSON_CreateObject();
    if (entry == NULL || !cJSON_AddItemToArray(homes, entry) || cJSON_AddStringToObject(entry, "provider", word) == NULL ||
        (host != NULL && cJSON_AddStringToObject(entry, "host", host) == NULL) ||
        cJSON_AddStringToObject(entry, "account", account) == NULL ||
        cJSON_AddNumberToObject(entry, "number", (double)number) == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

/**
 * A home left out may already have its new name, which the checkout does not know. One made by this run and left out is
 * empty and proves no id.
 */
static int is_worth_a_hint(const planned_home *home) {
    int is_left_as_found = home->left_out && !home->writes.create;
    return home->found.number != 0 && (!home->failed || is_left_as_found);
}

/** Keeps where each home was found for the next run; a hint that cannot be kept only costs that run a search. */
static void write_hints(const reconciler *subject) {
    if (subject->options == NULL || subject->options->cache_directory == NULL) {
        return;
    }
    cJSON *json = cJSON_CreateObject();
    cJSON *homes = json == NULL ? NULL : cJSON_AddArrayToObject(json, "homes");
    cJSON *accepted = homes == NULL ? NULL : cJSON_AddArrayToObject(json, "accepted");
    naula_status status = accepted == NULL ? NAULA_OUT_OF_MEMORY : add_every_accepted(subject, accepted);
    for (size_t index = 0; status == NAULA_OK && index < subject->planned_count; index++) {
        const planned_home *home = &subject->planned[index];
        if (is_worth_a_hint(home)) {
            status = add_hint(homes, home->wanted->provider, home->wanted->host, home->wanted->account,
                              home->found.number);
        }
        if (status == NAULA_OK && home->found.number != 0 && home->old_account != NULL) {
            status = add_hint(homes, home->wanted->provider, home->wanted->host, home->old_account,
                              home->found.number);
        }
    }
    char *text = status == NAULA_OK ? cJSON_PrintUnformatted(json) : NULL;
    const char *cache = subject->options->cache_directory;
    char below[sizeof subject->hint_name + 16];
    snprintf(below, sizeof below, "homes/%s.json", subject->hint_name);
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    char *folder = text == NULL ? NULL : naula_memory_allocate(strlen(cache) + 8);
    if (folder != NULL) {
        snprintf(folder, strlen(cache) + 8, "%s/homes", cache);
        if (disk_kind_of(folder, &kind, &error) == NAULA_OK && kind == DISK_MISSING) {
            disk_folder_make(cache, "homes", DISK_FOR_NAULA_FILE, &error);
        }
        disk_file_replace(cache, below, (const uint8_t *)text, strlen(text), DISK_FOR_NAULA_FILE, &error);
    }
    naula_memory_release(folder);
    cJSON_free(text);
    cJSON_Delete(json);
}

/**
 * Whether the repo at `number` is this one, the resolver's way: its working branch holds the id's commit, and the
 * commit has no parents or the repo's own repo.json states the id; a repo stating another id is another repo.
 */
static naula_status examine(reconciler *subject, const naula_provider *provider, const char *word, const char *host,
                            uint64_t number, found_home *found, int *ours, naula_refusal *refusal) {
    *ours = 0;
    memset(found, 0, sizeof *found);
    found->repository.size = sizeof found->repository;
    found->file.size = sizeof found->file;
    found->number = number;
    const char *token = naula_session_token(subject->session, word, host);
    naula_status status = provider->lookup(provider->context, host, number, token, &found->repository, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    place.kind = NAULA_HOME_PROVIDER;
    place.provider = (char *)word;
    place.host = (char *)host;
    place.number = number;
    const naula_history *history = &subject->session->history;
    int contained = 0;
    const char *branch = "development";
    status = history->contains(history->context, &place, branch, subject->commit, &contained, refusal);
    if (status == NAULA_REFUSED && strcmp(refusal->code, "missing_commit_or_ref") == 0) {
        branch = found->repository.default_branch;
        status = branch == NULL ? NAULA_REFUSED
                                : history->contains(history->context, &place, branch, subject->commit, &contained,
                                                    refusal);
        if (status == NAULA_REFUSED && strcmp(refusal->code, "missing_commit_or_ref") == 0) {
            contained = 0;
            status = NAULA_OK;
        }
    }
    if (status != NAULA_OK) {
        return status;
    }
    found->branch = copy_or_null(branch);
    if (found->branch == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    status = provider->read_file(provider->context, host, number, branch, "repo.json", token, &bytes, &length, refusal);
    if (status == NAULA_OK) {
        naula_refusal ignored = fresh_refusal();
        naula_status parsed = naula_repo_file_parse_past(bytes, length, &found->file, &ignored);
        found->has_file = parsed == NAULA_OK;
        status = parsed == NAULA_OUT_OF_MEMORY ? parsed : NAULA_OK;
    } else if (status == NAULA_REFUSED && strcmp(refusal->code, "missing_file_or_ref") == 0) {
        status = NAULA_OK;
    }
    naula_memory_release(bytes);
    if (status != NAULA_OK) {
        return status;
    }
    const char *stated = found->has_file ? found->file.id : NULL;
    *ours = contained && (stated != NULL ? strcmp(stated, subject->id_text) == 0 : subject->id_is_root);
    return NAULA_OK;
}

/**
 * Finds this repo under `account`: at the number the last run found it at, else under the file's name or any name its
 * history gave it. A repo found that is not this one is passed over; a home that cannot be heard stops the search.
 * Only while `is_searching` may a kept listing say that an account lacks a name: elsewhere a repo is created on it.
 */
static naula_status locate(reconciler *subject, const naula_provider *provider, const char *word, const char *host,
                           const char *account, found_home *found, int *located, naula_refusal *refusal) {
    *located = 0;
    memset(found, 0, sizeof *found);
    const char *token = naula_session_token(subject->session, word, host);
    uint64_t hinted = hint_for(subject, word, host, account);
    int ours = 0;
    if (hinted != 0) {
        naula_status status = examine(subject, provider, word, host, hinted, found, &ours, refusal);
        if (status == NAULA_OK && ours && same_text(found->repository.account, account)) {
            *located = 1;
            return NAULA_OK;
        }
        release_found(found);
        if (status != NAULA_OK && status != NAULA_NOT_FOUND) {
            return status;
        }
    }
    for (size_t index = 0; index < subject->history_count; index++) {
        const char *name = subject->history[index].name;
        int seen = 0;
        for (size_t earlier = 0; earlier < index; earlier++) {
            seen = seen || same_text(subject->history[earlier].name, name);
        }
        uint64_t number = 0;
        int is_passed_over = seen || (subject->is_searching && naula_providers_lacks_name(subject->session->providers, word,
                                                                                          host, account, name, token));
        naula_status status = is_passed_over ? NAULA_OK
                                             : provider->find(provider->context, host, account, name, token, &number,
                                                              refusal);
        if (status != NAULA_OK) {
            return status;
        }
        if (number == 0 || number == hinted) {
            continue;
        }
        status = examine(subject, provider, word, host, number, found, &ours, refusal);
        if (status == NAULA_OK && ours) {
            *located = 1;
            return NAULA_OK;
        }
        release_found(found);
        if (status != NAULA_OK && status != NAULA_NOT_FOUND) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status refuse_unheard(const char *word, const char *account, naula_status status,
                                   naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    naula_refusal heard = *refusal;
    naula_refuse(refusal, "home-unheard", "run again once the home answers; nothing was changed",
                 "%s account %s could not be heard, so nothing is decided from it: %s: %s", word, account, heard.code,
                 heard.detail);
    return NAULA_REFUSED;
}

static naula_status local_identity(reconciler *subject, char **branch, naula_refusal *refusal) {
    const char *development[] = {"rev-parse", "--verify", "--quiet", "refs/heads/development", NULL};
    const char *current[] = {"symbolic-ref", "--quiet", "--short", "HEAD", NULL};
    naula_status status = NAULA_OK;
    if (git_succeeds(subject->repository, development)) {
        *branch = naula_memory_duplicate_text("development");
        status = *branch == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else {
        status = git_output(subject->repository, current, branch, refusal);
    }
    naula_repo_file local;
    memset(&local, 0, sizeof local);
    int present = 0;
    if (status == NAULA_OK) {
        status = file_at(subject->repository, *branch, &local, &present, refusal);
    }
    if (status == NAULA_OK && !present) {
        naula_refuse(refusal, "unadopted", "run naula adopt, commit and push first",
                     "the working branch %s holds no repo.json naula reads", *branch);
        status = NAULA_REFUSED;
    }
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    if (status == NAULA_OK) {
        status = naula_git_repository_id(subject->repository, *branch, local.id, &id, refusal);
        naula_repo_file_release(&local);
    }
    if (status != NAULA_OK) {
        return status;
    }
    snprintf(subject->commit, sizeof subject->commit, "%s", id.commit);
    snprintf(subject->id_text, sizeof subject->id_text, "git:%s", id.commit);
    naula_id_release(&id);
    size_t parents = 0;
    status = naula_git_parent_count(subject->repository, subject->commit, &parents, refusal);
    subject->id_is_root = parents == 0;
    return status;
}

static int by_text(const void *left, const void *right) {
    return strcmp(*(const char *const *)left, *(const char *const *)right);
}

/**
 * Hints are kept per checkout identity, the way the resolver keys its cache by a consumer's `at`: the id and every
 * provider home the checkout's own repo.json history listed, each `<provider>@<host>:<account>` lowercased, sorted,
 * joined by newlines and hashed. Another checkout of the id, a fork naming its own homes, never reads or writes them.
 */
static naula_status name_the_hints(reconciler *subject) {
    size_t total = 0;
    for (size_t index = 0; index < subject->history_count; index++) {
        total += subject->history[index].home_count;
    }
    char **entries = naula_memory_allocate((total + 1) * sizeof *entries);
    if (entries == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t count = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < subject->history_count; index++) {
        const naula_repo_file *file = &subject->history[index];
        for (size_t entry = 0; status == NAULA_OK && entry < file->home_count; entry++) {
            const naula_home *home = &file->homes[entry];
            if (home->kind != NAULA_HOME_PROVIDER) {
                continue;
            }
            size_t length = strlen(home->provider) + (home->host == NULL ? 0 : strlen(home->host)) +
                            strlen(home->account) + 3;
            char *text = naula_memory_allocate(length);
            if (text == NULL) {
                status = NAULA_OUT_OF_MEMORY;
                break;
            }
            snprintf(text, length, "%s@%s:%s", home->provider, home->host == NULL ? "" : home->host, home->account);
            for (char *letter = text; *letter != '\0'; letter++) {
                *letter = (*letter >= 'A' && *letter <= 'Z') ? (char)(*letter + ('a' - 'A')) : *letter;
            }
            int repeated = 0;
            for (size_t other = 0; other < count && !repeated; other++) {
                repeated = strcmp(entries[other], text) == 0;
            }
            if (repeated) {
                naula_memory_release(text);
            } else {
                entries[count++] = text;
            }
        }
    }
    if (status == NAULA_OK) {
        qsort(entries, count, sizeof *entries, by_text);
        download_sha256 hash;
        char key[DOWNLOAD_SHA256_HEX_SIZE];
        download_sha256_start(&hash);
        for (size_t index = 0; index < count; index++) {
            if (index > 0) {
                download_sha256_add(&hash, (const uint8_t *)"\n", 1);
            }
            download_sha256_add(&hash, (const uint8_t *)entries[index], strlen(entries[index]));
        }
        download_sha256_hex(&hash, key);
        snprintf(subject->hint_name, sizeof subject->hint_name, "%s-%s", subject->commit, key);
    }
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(entries[index]);
    }
    naula_memory_release(entries);
    return status;
}

static naula_status try_serving(reconciler *subject, const char *word, const char *host, const char *account,
                                int *located, naula_refusal *refusal) {
    *located = 0;
    const naula_provider *provider = naula_providers_find(subject->session->providers, word, refusal);
    if (provider == NULL) {
        return NAULA_OK;
    }
    naula_status status = locate(subject, provider, word, host, account, &subject->serving, located, refusal);
    if (is_unheard(status) || status == NAULA_OUT_OF_MEMORY) {
        return refuse_unheard(word, account, status, refusal);
    }
    if (*located) {
        subject->serving_provider = provider;
        subject->serving_word = naula_memory_duplicate_text(word);
        subject->serving_host = copy_or_null(host);
        return subject->serving_word == NULL || (host != NULL && subject->serving_host == NULL) ? NAULA_OUT_OF_MEMORY
                                                                                                : NAULA_OK;
    }
    return NAULA_OK;
}

static int history_lists(const reconciler *subject, const char *word, const char *host, const char *account) {
    for (size_t index = 0; index < subject->history_count; index++) {
        const naula_repo_file *file = &subject->history[index];
        for (size_t entry = 0; entry < file->home_count; entry++) {
            const naula_home *home = &file->homes[entry];
            if (home->kind == NAULA_HOME_PROVIDER && strcmp(home->provider, word) == 0 &&
                same_text(home->host, host) && same_text(home->account, account)) {
                return 1;
            }
        }
    }
    return 0;
}

/**
 * The repo at a hinted number, taken as the serving home once it holds the id: the hint's account must be one the
 * checkout's own repo.json history listed, which is what lets a home transferred since the last pull still be found.
 */
static naula_status try_hinted_serving(reconciler *subject, const home_hint *hint, int *located,
                                       naula_refusal *refusal) {
    *located = 0;
    const naula_provider *provider = naula_providers_find(subject->session->providers, hint->provider, refusal);
    if (provider == NULL) {
        return NAULA_OK;
    }
    int ours = 0;
    naula_status status =
        examine(subject, provider, hint->provider, hint->host, hint->number, &subject->serving, &ours, refusal);
    if (status == NAULA_NOT_FOUND || (status == NAULA_OK && !ours)) {
        release_found(&subject->serving);
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        release_found(&subject->serving);
        return refuse_unheard(hint->provider, hint->account, status, refusal);
    }
    *located = 1;
    subject->serving_provider = provider;
    subject->serving_word = naula_memory_duplicate_text(hint->provider);
    subject->serving_host = copy_or_null(hint->host);
    return subject->serving_word == NULL || (hint->host != NULL && subject->serving_host == NULL) ? NAULA_OUT_OF_MEMORY
                                                                                                  : NAULA_OK;
}

static int file_lists(const naula_repo_file *file, const char *word, const char *host, const char *account);

/**
 * A place of the checkout's own `remote.origin.naula-at`, the `at` naula cloned it with, taken as the serving home
 * once it holds the id under an account the local file no longer states and a run may write to: the reader's own
 * trust anchor, which finds a repo whose every `homes` version names only an account it has not moved into yet
 * (spec 7.2). A place under an account the file still states is found by the file's homes or not at all.
 */
static naula_status try_at_serving(reconciler *subject, const naula_repo_file *local, int *located,
                                   naula_refusal *refusal) {
    *located = 0;
    const char *list[] = {"config", "--get-all", "remote.origin.naula-at", NULL};
    char *output = NULL;
    naula_refusal ignored = fresh_refusal();
    if (git_output(subject->repository, list, &output, &ignored) != NAULA_OK) {
        return NAULA_OK;
    }
    naula_status status = NAULA_OK;
    for (char *line = output; status == NAULA_OK && !*located && line != NULL && *line != 0;) {
        char *end = strchr(line, 10);
        if (end != NULL) {
            *end = 0;
        }
        line[strcspn(line, "\r")] = 0;
        naula_place place;
        memset(&place, 0, sizeof place);
        place.size = sizeof place;
        const naula_provider *provider = NULL;
        if (naula_place_parse(line, &place, NULL) == NAULA_OK && place.kind == NAULA_HOME_PROVIDER && place.number != 0) {
            provider = naula_providers_find(subject->session->providers, place.provider, NULL);
        }
        int ours = 0;
        if (provider != NULL) {
            status = examine(subject, provider, place.provider, place.host, place.number, &subject->serving, &ours,
                             refusal);
            const char *account = status == NAULA_OK && ours ? subject->serving.repository.account : NULL;
            int moving_away = account != NULL && !file_lists(local, place.provider, place.host, account) &&
                              account_is_allowed(subject, place.provider, place.host, account);
            if (status == NAULA_NOT_FOUND || (status == NAULA_OK && !moving_away)) {
                release_found(&subject->serving);
                status = NAULA_OK;
            } else if (status != NAULA_OK) {
                release_found(&subject->serving);
                status = refuse_unheard(place.provider, line, status, refusal);
            } else {
                *located = 1;
                subject->serving_provider = provider;
                subject->serving_word = naula_memory_duplicate_text(place.provider);
                subject->serving_host = copy_or_null(place.host);
                status = subject->serving_word == NULL || (place.host != NULL && subject->serving_host == NULL)
                             ? NAULA_OUT_OF_MEMORY
                             : NAULA_OK;
            }
        }
        naula_place_release(&place);
        line = end == NULL ? NULL : end + 1;
    }
    naula_memory_release(output);
    return status;
}

static int states_provider_homes(const naula_repo_file *file) {
    for (size_t index = 0; index < file->home_count; index++) {
        if (file->homes[index].kind == NAULA_HOME_PROVIDER) {
            return 1;
        }
    }
    return 0;
}

static int derives_homes(const naula_reconcile_options *options) {
    return options != NULL &&
           options->size >= offsetof(naula_reconcile_options, derive_homes) + sizeof options->derive_homes &&
           options->derive_homes != NULL;
}

static naula_home serving_account(const reconciler *subject) {
    naula_home served;
    memset(&served, 0, sizeof served);
    served.size = sizeof served;
    served.kind = NAULA_HOME_PROVIDER;
    served.provider = subject->serving_word;
    served.host = subject->serving_host;
    served.account = subject->serving.repository.account;
    return served;
}

static naula_status take_located(reconciler *subject, const naula_provider *provider, const char *word,
                                 const char *host, found_home *found) {
    subject->serving = *found;
    subject->serving_provider = provider;
    subject->serving_word = naula_memory_duplicate_text(word);
    subject->serving_host = copy_or_null(host);
    return subject->serving_word == NULL || (host != NULL && subject->serving_host == NULL) ? NAULA_OUT_OF_MEMORY
                                                                                            : NAULA_OK;
}

static naula_status refuse_held_contest(reconciler *subject, const char *word, const char *host, uint64_t number,
                                        naula_refusal *refusal) {
    char *first = place_text(subject->serving_word, subject->serving_host, subject->serving.number);
    char *second = place_text(word, host, number);
    naula_status status = first == NULL || second == NULL ? NAULA_OUT_OF_MEMORY : NAULA_REFUSED;
    if (status == NAULA_REFUSED) {
        naula_refuse(refusal, "id-contested",
                     "delete or rename the repo that is not ours, or state the repo's homes in its repo.json",
                     "%s and %s carry %s under accounts of the root's orgs, and its repo.json states no homes to tell "
                     "which serves it, so neither does",
                     first, second, subject->id_text);
    }
    naula_memory_release(first);
    naula_memory_release(second);
    return status;
}

/**
 * Whether the repo is served where its org places it: a held account that is not its placement holds only a copy or
 * a repo the org change has not moved, and serving from it would steer writes from there.
 */
static naula_status confirm_placement(reconciler *subject, const naula_repo_file *local, naula_refusal *refusal) {
    naula_home served = serving_account(subject);
    naula_home *homes = NULL;
    size_t count = 0;
    naula_status status = subject->options->derive_homes(subject->options->context, subject->id_text, local, &served,
                                                         &homes, &count, refusal);
    int placed = 0;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        placed = placed || naula_home_same_account(&homes[index], &served);
    }
    naula_homes_release(homes, count);
    if (status == NAULA_OK && !placed) {
        char *place = place_text(served.provider, served.host, subject->serving.number);
        naula_refuse(refusal, "serving-misplaced", "move the repo to the account its org places it in, then run again",
                     "%s carries %s under account %s, where its org does not place it",
                     place == NULL ? "(place)" : place, subject->id_text, served.account);
        naula_memory_release(place);
        status = NAULA_REFUSED;
    }
    return status;
}

static size_t named_account_count(const naula_reconcile_options *options) {
    return options->size >= offsetof(naula_reconcile_options, named_account_count) +
                                sizeof options->named_account_count
               ? options->named_account_count
               : 0;
}

/** The held accounts, then every named one not already among them, so each account is searched once. */
static const naula_home *searched_account(const naula_reconcile_options *options, size_t index) {
    if (index < options->held_account_count) {
        return &options->held_accounts[index];
    }
    const naula_home *named = &options->named_accounts[index - options->held_account_count];
    for (size_t earlier = 0; earlier < index; earlier++) {
        const naula_home *seen = earlier < options->held_account_count
                                     ? &options->held_accounts[earlier]
                                     : &options->named_accounts[earlier - options->held_account_count];
        if (naula_home_same_account(seen, named)) {
            return NULL;
        }
    }
    return named;
}

static void tell_searching(const naula_reconcile_options *options, const naula_home *account) {
    if (options->size >= offsetof(naula_reconcile_options, searching) + sizeof options->searching &&
        options->searching != NULL) {
        options->searching(options->context, account);
    }
}

static naula_status refuse_unaccepted_serving(reconciler *subject, naula_refusal *refusal) {
    char *place = place_text(subject->serving_word, subject->serving_host, subject->serving.number);
    char account[300];
    account_text(account, subject->serving_word, subject->serving_host, subject->serving.repository.account);
    naula_refuse(refusal, "serving-unaccepted",
                 "if that account is meant to hold the repo, run again with --accept-home <the account named>",
                 "%s is the only repo carrying %s, under an account the root's orgs name but none holds and no run "
                 "accepted: --accept-home %s",
                 place == NULL ? "(place)" : place, subject->id_text, account);
    naula_memory_release(place);
    return place == NULL ? NAULA_OUT_OF_MEMORY : NAULA_REFUSED;
}

/**
 * The repo under every account the root's orgs hold or name, found by the file's name or a name its history gave it
 * and taken only once it holds the id: the homes of a file that states none derive from the account serving it (spec
 * 8.2.1), so they cannot find it. A named account is searched although it may not serve, since a copy of the repo in
 * it is a rival as much as one in a held account. The repo serves only where exactly one account holds it
 * (`id-contested` otherwise), once every account answered (`home-unheard` otherwise, as an unheard one may hold
 * another), under an account a run may write to (`serving-unaccepted` otherwise) and where its org places it
 * (`serving-misplaced` otherwise).
 */
static naula_status search_the_orgs_accounts(reconciler *subject, const naula_repo_file *local, int *located,
                                             naula_refusal *refusal) {
    *located = 0;
    const naula_reconcile_options *options = subject->options;
    if (!derives_homes(options)) {
        return NAULA_OK;
    }
    size_t total = options->held_account_count + named_account_count(options);
    naula_refusal unheard = fresh_refusal();
    size_t unheard_count = 0;
    int allowed = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < total; index++) {
        const naula_home *account = searched_account(options, index);
        const naula_provider *provider =
            account != NULL && account->kind == NAULA_HOME_PROVIDER
                ? naula_providers_find(subject->session->providers, account->provider, NULL)
                : NULL;
        if (provider == NULL) {
            continue;
        }
        found_home found;
        int holds = 0;
        naula_refusal heard = fresh_refusal();
        tell_searching(options, account);
        subject->is_searching = 1;
        status = locate(subject, provider, account->provider, account->host, account->account, &found, &holds, &heard);
        subject->is_searching = 0;
        if (is_unheard(status)) {
            if (unheard_count++ == 0) {
                refuse_unheard(account->provider, account->account, status, &heard);
                unheard = heard;
            }
            status = NAULA_OK;
        } else if (status == NAULA_NOT_FOUND) {
            status = NAULA_OK;
        } else if (status == NAULA_OK && holds && *located) {
            status = refuse_held_contest(subject, account->provider, account->host, found.number, refusal);
            release_found(&found);
        } else if (status == NAULA_OK && holds) {
            *located = 1;
            allowed = account_is_allowed(subject, account->provider, account->host, account->account);
            status = take_located(subject, provider, account->provider, account->host, &found);
        }
    }
    if (status == NAULA_OK && unheard_count > 0) {
        *refusal = unheard;
        status = NAULA_REFUSED;
    } else if (status == NAULA_OK && *located && !allowed) {
        status = refuse_unaccepted_serving(subject, refusal);
    } else if (status == NAULA_OK && *located) {
        status = confirm_placement(subject, local, refusal);
    }
    return status;
}

/** The first few accounts the search looked under, each `<provider>[@<host>]:<account>`, then how many more. */
static void searched_accounts_text(const reconciler *subject, char *out, size_t capacity) {
    enum { SHOWN_LIMIT = 3 };
    const naula_reconcile_options *options = subject->options;
    size_t total = options == NULL ? 0 : options->held_account_count + named_account_count(options);
    size_t shown = 0;
    size_t more = 0;
    size_t length = 0;
    out[0] = '\0';
    for (size_t index = 0; index < total; index++) {
        const naula_home *account = searched_account(options, index);
        if (account == NULL || account->kind != NAULA_HOME_PROVIDER) {
            continue;
        }
        if (shown == SHOWN_LIMIT) {
            more++;
            continue;
        }
        char text[300];
        account_text(text, account->provider, account->host, account->account);
        length += (size_t)snprintf(out + length, capacity - length, "%s%s", shown == 0 ? "" : ", ", text);
        length = length < capacity ? length : capacity - 1;
        shown++;
    }
    if (shown == 0) {
        snprintf(out, capacity, "none");
    } else if (more > 0) {
        snprintf(out + length, capacity - length, " and %zu more", more);
    }
}

/**
 * The first home of the local file found holding this repo, else a place of the checkout's own `naula-at`, else a
 * hinted home of an account the checkout's history listed and a run may write to, since a checkout not pulled since a
 * transfer still names the old account, else, for a file that states no homes, the one repo holding it under the
 * accounts of the root's orgs, where its org places it (search_the_orgs_accounts). A hint for any other account is
 * never a serving home (`serving-unproven`): the file it serves would steer every write, and an account the history
 * listed once and dropped since proves nothing on its own.
 */
static naula_status find_serving(reconciler *subject, const naula_repo_file *local, naula_refusal *refusal) {
    int located = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && !located && index < local->home_count; index++) {
        const naula_home *home = &local->homes[index];
        if (home->kind == NAULA_HOME_PROVIDER) {
            status = try_serving(subject, home->provider, home->host, home->account, &located, refusal);
        }
    }
    if (status == NAULA_OK && !located) {
        status = try_at_serving(subject, local, &located, refusal);
    }
    size_t unproven = 0;
    for (size_t index = 0; status == NAULA_OK && !located && index < subject->hint_count; index++) {
        const home_hint *hint = &subject->hints[index];
        if (history_lists(subject, hint->provider, hint->host, hint->account) &&
            account_is_allowed(subject, hint->provider, hint->host, hint->account)) {
            status = try_hinted_serving(subject, hint, &located, refusal);
        } else {
            unproven++;
        }
    }
    int homeless = !states_provider_homes(local);
    if (status == NAULA_OK && !located && homeless) {
        status = search_the_orgs_accounts(subject, local, &located, refusal);
    }
    if (status == NAULA_OK && !located && unproven > 0) {
        naula_refuse(refusal, "serving-unproven", "pull the working branch into the checkout, then run again",
                     "no home the checkout's repo.json lists holds %s, and a hint serves only for an account its "
                     "history listed that an org of the root holds or a run accepted",
                     subject->id_text);
        status = NAULA_REFUSED;
    } else if (status == NAULA_OK && !located && homeless) {
        char searched[600];
        searched_accounts_text(subject, searched, sizeof searched);
        naula_refuse(refusal, "no-home-found", "push the repo to the account its org places it in, then run again",
                     "the local repo.json states no homes, and no account the root's orgs hold or name serves %s; "
                     "searched: %s",
                     subject->id_text, searched);
        status = NAULA_REFUSED;
    } else if (status == NAULA_OK && !located) {
        naula_refuse(refusal, "no-home-found", "push the repo to a home its repo.json lists, then run again",
                     "no home the local repo.json lists holds %s", subject->id_text);
        status = NAULA_REFUSED;
    }
    return status;
}

static int serves_the_true_tip(const naula_verdict *verdict) {
    return verdict->admitted && (strcmp(verdict->code, "admitted") == 0 || strcmp(verdict->code, "rename-pending") == 0 ||
                                 strcmp(verdict->code, "move-pending") == 0);
}

static naula_status take_serving(reconciler *subject, const naula_provider *provider, const naula_place *home,
                                 found_home *found) {
    release_found(&subject->serving);
    subject->serving = *found;
    subject->serving_provider = provider;
    naula_memory_release(subject->serving_word);
    naula_memory_release(subject->serving_host);
    subject->serving_word = naula_memory_duplicate_text(home->provider);
    subject->serving_host = copy_or_null(home->host);
    return subject->serving_word == NULL || (home->host != NULL && subject->serving_host == NULL) ? NAULA_OUT_OF_MEMORY
                                                                                                  : NAULA_OK;
}

/** An admitted home serving the true tip, made the serving home: the one whose tip every other home is brought to. */
static naula_status serve_from_the_true_tip(reconciler *subject, naula_refusal *refusal) {
    for (size_t index = 0; index < subject->resolution.verdict_count; index++) {
        const naula_verdict *verdict = &subject->resolution.verdicts[index];
        if (verdict->home.kind != NAULA_HOME_PROVIDER || !serves_the_true_tip(verdict)) {
            continue;
        }
        const naula_provider *provider = naula_providers_find(subject->session->providers, verdict->home.provider, NULL);
        found_home found;
        memset(&found, 0, sizeof found);
        int ours = 0;
        naula_status status = provider == NULL ? NAULA_REFUSED
                                               : examine(subject, provider, verdict->home.provider, verdict->home.host,
                                                         verdict->home.number, &found, &ours, refusal);
        if (status == NAULA_OK && ours) {
            return take_serving(subject, provider, &verdict->home, &found);
        }
        release_found(&found);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
    }
    for (size_t index = 0; index < subject->resolution.verdict_count; index++) {
        const naula_verdict *verdict = &subject->resolution.verdicts[index];
        if (verdict->home.number == subject->serving.number && strcmp(verdict->code, "number-changed") == 0) {
            naula_refuse(refusal, "number-changed", NAULA_MOVED_BY_HAND_FIX, "no home of %s is admitted: %s",
                         subject->id_text, verdict->detail);
            return NAULA_REFUSED;
        }
    }
    naula_refuse(refusal, "home-unheard", "run again once a home serving the true tip answers; nothing was changed",
                 "no admitted home serving the true tip %s of %s could be read", subject->resolution.true_tip,
                 subject->id_text);
    return NAULA_REFUSED;
}

/**
 * The true tip by custody (spec 5.3, 7), started from the home found serving the id: the file it holds is what every
 * home is brought to. While two admitted homes diverge nothing is written (`homes-diverged`).
 */
static naula_status resolve_true_tip(reconciler *subject, naula_refusal *refusal) {
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    place.kind = NAULA_HOME_PROVIDER;
    place.provider = subject->serving_word;
    place.host = subject->serving_host;
    place.number = subject->serving.number;
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = subject->id_text;
    reference.at = &place;
    reference.at_count = 1;
    subject->resolution.size = sizeof subject->resolution;
    naula_status status = naula_resolve(subject->session, &reference, NULL, &subject->resolution, refusal);
    if (status == NAULA_OK && subject->resolution.state != NAULA_CURRENT) {
        naula_refuse(refusal, "home-unheard", "run again once the homes answer; nothing was changed",
                     "no admitted home of %s could be heard, so its true tip is unknown", subject->id_text);
        status = NAULA_REFUSED;
    }
    for (size_t index = 0; status == NAULA_OK && index < subject->resolution.verdict_count; index++) {
        const naula_verdict *verdict = &subject->resolution.verdicts[index];
        if (strcmp(verdict->code, "homes-diverged") == 0) {
            naula_refuse(refusal, "homes-diverged", "merge the two tips and push the merge through the helper", "%s",
                         verdict->detail);
            status = NAULA_REFUSED;
        }
    }
    return status == NAULA_OK ? serve_from_the_true_tip(subject, refusal) : status;
}

/** Names the account the repo is served in already, which no org holds for writing, in a report with room for it. */
static void report_unheld(reconciler *subject, const char *account) {
    naula_reconcile_report *report = subject->report;
    if (report->size >= offsetof(naula_reconcile_report, unheld_account) + sizeof report->unheld_account) {
        snprintf(report->unheld_account, sizeof report->unheld_account, "%s", account);
    }
}

/** The homes a true file that states none has in its org, from the account serving it (spec 8.2.1). */
static naula_status derive_wanted_homes(reconciler *subject, naula_refusal *refusal) {
    const naula_reconcile_options *options = subject->options;
    if (!derives_homes(options) || subject->serving.repository.account == NULL) {
        return NAULA_OK;
    }
    naula_home served = serving_account(subject);
    naula_home *homes = NULL;
    size_t count = 0;
    naula_status status = options->derive_homes(options->context, subject->id_text, &subject->file, &served, &homes, &count,
                                                 refusal);
    if (status == NAULA_OK) {
        subject->file.homes = homes;
        subject->file.home_count = count;
    } else if (status == NAULA_REFUSED && refusal != NULL && strcmp(refusal->code, "homes-underivable") == 0) {
        char text[300];
        account_text(text, served.provider, served.host, served.account);
        report_unheld(subject, text);
    }
    return status;
}

/** Fetches the serving home's working branch into the checkout and reads the file its tip holds. */
static naula_status read_wanted(reconciler *subject, naula_refusal *refusal) {
    const char *url = subject->serving.repository.clone_url;
    if (!url_is_allowed(subject, url)) {
        naula_refuse(refusal, "clone-url-refused", "ask the host for an https url",
                     "the serving home answers no url naula hands to git");
        return NAULA_REFUSED;
    }
    char refspec[300];
    snprintf(refspec, sizeof refspec, "refs/heads/%s", subject->serving.branch);
    const char *fetch[] = {"fetch", "--quiet", "--no-tags", "--end-of-options", url, refspec, NULL};
    const char *head[] = {"rev-parse", "--verify", "FETCH_HEAD^{commit}", NULL};
    char *output = NULL;
    naula_status status = git_output(subject->repository, fetch, &output, refusal);
    naula_memory_release(output);
    output = NULL;
    if (status == NAULA_OK) {
        status = git_output(subject->repository, head, &output, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    snprintf(subject->tip, sizeof subject->tip, "%s", output);
    naula_memory_release(output);
    if (strcmp(subject->tip, subject->resolution.true_tip) != 0) {
        naula_refuse(refusal, "true-tip-moved", "run again; a home moved while naula read it",
                     "the serving home now serves %s, not the true tip %s", subject->tip,
                     subject->resolution.true_tip);
        return NAULA_REFUSED;
    }
    int present = 0;
    status = file_at(subject->repository, subject->tip, &subject->file, &present, refusal);
    if (status == NAULA_OK && !present) {
        naula_refuse(refusal, "true-file-invalid", "push a valid repo.json of format 4 through the helper",
                     "the true tip holds no valid repo.json naula reads");
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && subject->file.home_count == 0) {
        status = derive_wanted_homes(subject, refusal);
    }
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    if (status == NAULA_OK) {
        status = naula_git_repository_id(subject->repository, subject->tip, subject->file.id, &id, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    int same = strcmp(id.commit, subject->commit) == 0;
    naula_id_release(&id);
    if (!same) {
        naula_refuse(refusal, "id-changed", "push the working branch the checkout holds, or make a fresh checkout",
                     "the serving home's working branch is not %s", subject->id_text);
        return NAULA_REFUSED;
    }
    return read_history(subject, subject->tip, refusal);
}

static int file_lists(const naula_repo_file *file, const char *word, const char *host, const char *account) {
    for (size_t index = 0; index < file->home_count; index++) {
        const naula_home *home = &file->homes[index];
        if (home->kind == NAULA_HOME_PROVIDER && strcmp(home->provider, word) == 0 && same_text(home->host, host) &&
            same_text(home->account, account)) {
            return 1;
        }
    }
    return 0;
}

static int number_is_planned(const reconciler *subject, uint64_t number, const char *word, size_t before) {
    for (size_t index = 0; index < before; index++) {
        const planned_home *home = &subject->planned[index];
        if (home->found.number == number && strcmp(home->wanted->provider, word) == 0) {
            return 1;
        }
    }
    return 0;
}

/** A home the file no longer lists under its account, of the same provider and host: where a transfer starts. */
static naula_status locate_transferred(reconciler *subject, planned_home *home, size_t index, int *located,
                                       naula_refusal *refusal) {
    const naula_home *wanted = home->wanted;
    for (size_t entry = 0; entry < subject->history_count && !*located; entry++) {
        const naula_repo_file *file = &subject->history[entry];
        for (size_t other = 0; other < file->home_count && !*located; other++) {
            const naula_home *was = &file->homes[other];
            if (was->kind != NAULA_HOME_PROVIDER || strcmp(was->provider, wanted->provider) != 0 ||
                !same_text(was->host, wanted->host) ||
                file_lists(&subject->file, was->provider, was->host, was->account)) {
                continue;
            }
            naula_status status = locate(subject, home->provider, wanted->provider, wanted->host, was->account,
                                         &home->found, located, refusal);
            if (status != NAULA_OK) {
                return status == NAULA_NOT_FOUND ? NAULA_OK : refuse_unheard(was->provider, was->account, status, refusal);
            }
            if (*located && number_is_planned(subject, home->found.number, wanted->provider, index)) {
                release_found(&home->found);
                *located = 0;
            }
            if (*located) {
                home->old_account = naula_memory_duplicate_text(was->account);
                return home->old_account == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
            }
        }
    }
    return NAULA_OK;
}

/**
 * A home custody keeps admitted as `move-pending` toward this account, of the same provider and host: where a transfer
 * starts when no version of the file ever listed the account it moves from, as when a repo adopts and moves in one
 * version (spec 7.2). Only custody's verdict names it, never the file or a hint.
 */
static naula_status locate_pending_move(reconciler *subject, planned_home *home, size_t index, int *located,
                                        naula_refusal *refusal) {
    const naula_home *wanted = home->wanted;
    for (size_t entry = 0; entry < subject->resolution.verdict_count && !*located; entry++) {
        const naula_verdict *verdict = &subject->resolution.verdicts[entry];
        if (verdict->home.kind != NAULA_HOME_PROVIDER || strcmp(verdict->code, "move-pending") != 0 ||
            !same_text(verdict->moves_to, wanted->account) ||
            strcmp(verdict->home.provider, wanted->provider) != 0 || !same_text(verdict->home.host, wanted->host) ||
            number_is_planned(subject, verdict->home.number, wanted->provider, index)) {
            continue;
        }
        int ours = 0;
        naula_status status = examine(subject, home->provider, wanted->provider, wanted->host, verdict->home.number,
                                      &home->found, &ours, refusal);
        if (status != NAULA_OK && status != NAULA_NOT_FOUND) {
            return refuse_unheard(wanted->provider, wanted->account, status, refusal);
        }
        if (status == NAULA_OK && ours && home->found.repository.account != NULL &&
            !same_text(home->found.repository.account, wanted->account)) {
            home->old_account = naula_memory_duplicate_text(home->found.repository.account);
            *located = 1;
            return home->old_account == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
        release_found(&home->found);
    }
    return NAULA_OK;
}

static naula_status plan_homes(reconciler *subject, naula_refusal *refusal) {
    subject->planned = naula_memory_allocate((subject->file.home_count + 1) * sizeof *subject->planned);
    if (subject->planned == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < subject->file.home_count; index++) {
        const naula_home *wanted = &subject->file.homes[index];
        if (wanted->kind != NAULA_HOME_PROVIDER) {
            say(subject, "note home-not-reconciled: homes[%zu] is a %s home, which naula reads and never writes", index,
                wanted->kind == NAULA_HOME_WEB ? "web" : "url");
            continue;
        }
        planned_home *home = &subject->planned[subject->planned_count++];
        memset(home, 0, sizeof *home);
        home->wanted = wanted;
        home->provider = naula_providers_find(subject->session->providers, wanted->provider, refusal);
        if (home->provider == NULL) {
            return NAULA_REFUSED;
        }
        int located = 0;
        naula_status status =
            locate(subject, home->provider, wanted->provider, wanted->host, wanted->account, &home->found, &located,
                   refusal);
        if (status != NAULA_OK && status != NAULA_NOT_FOUND) {
            return refuse_unheard(wanted->provider, wanted->account, status, refusal);
        }
        if (located && number_is_planned(subject, home->found.number, wanted->provider, subject->planned_count - 1)) {
            release_found(&home->found);
            located = 0;
        }
        if (!located) {
            status = locate_transferred(subject, home, subject->planned_count - 1, &located, refusal);
            if (status != NAULA_OK) {
                return status;
            }
        }
        if (!located) {
            status = locate_pending_move(subject, home, subject->planned_count - 1, &located, refusal);
            if (status != NAULA_OK) {
                return status;
            }
        }
    }
    return NAULA_OK;
}

static int is_serving_home(const reconciler *subject, const planned_home *home) {
    return home->found.number != 0 && home->found.number == subject->serving.number &&
           strcmp(home->wanted->provider, subject->serving_word) == 0 &&
           same_text(home->wanted->host, subject->serving_host);
}

static int is_admitted_number(const reconciler *subject, const char *word, const char *host, uint64_t number) {
    for (size_t index = 0; index < subject->resolution.home_count; index++) {
        const naula_place *place = &subject->resolution.homes[index];
        if (place->kind == NAULA_HOME_PROVIDER && place->number == number && strcmp(place->provider, word) == 0 &&
            same_text(place->host, host)) {
            return 1;
        }
    }
    return 0;
}

/**
 * Every home found must be admitted at the true tip by custody (spec 5.3): a repo holding the id under an account the
 * true version states, but that custody did not admit, is a copy and takes no write.
 */
static naula_status check_admitted(reconciler *subject, naula_refusal *refusal) {
    for (size_t index = 0; index < subject->planned_count; index++) {
        const planned_home *home = &subject->planned[index];
        if (home->found.number == 0 ||
            is_admitted_number(subject, home->wanted->provider, home->wanted->host, home->found.number)) {
            continue;
        }
        char *text = place_text(home->wanted->provider, home->wanted->host, home->found.number);
        naula_refuse(refusal, "not-admitted", "find out why that home serves this id, or drop it from homes",
                     "%s holds %s but custody does not admit it at the true tip %s", text == NULL ? "a home" : text,
                     subject->id_text, subject->resolution.true_tip);
        naula_memory_release(text);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static int needs_rename(const reconciler *subject, const planned_home *home) {
    return home->found.number != 0 && home->found.repository.name != NULL && strcmp(home->found.repository.name, subject->file.name) != 0;
}

static int path_is_workflow(const char *path) {
    size_t length = strlen(path);
    return (length > 4 && strcmp(path + length - 4, ".yml") == 0) ||
           (length > 5 && strcmp(path + length - 5, ".yaml") == 0);
}

static naula_status holds_reusable_workflow(reconciler *subject, char *found, size_t capacity, naula_refusal *refusal) {
    const char *list[] = {"ls-tree", "-r", "--name-only", subject->tip, "--", ".github/workflows", NULL};
    char *output = NULL;
    naula_status status = git_output(subject->repository, list, &output, refusal);
    for (char *line = output; status == NAULA_OK && line != NULL && *line != '\0' && found[0] == '\0';) {
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        line[strcspn(line, "\r")] = '\0';
        if (path_is_workflow(line)) {
            char object[600];
            snprintf(object, sizeof object, "%s:%s", subject->tip, line);
            const char *show[] = {"cat-file", "blob", object, NULL};
            char *text = NULL;
            status = git_output(subject->repository, show, &text, refusal);
            if (status == NAULA_OK && strstr(text, "workflow_call") != NULL) {
                snprintf(found, capacity, "%s holds a workflow_call workflow, which callers reach by owner and name",
                         line);
            }
            naula_memory_release(text);
        }
        line = end == NULL ? NULL : end + 1;
    }
    naula_memory_release(output);
    return status;
}

/**
 * github-gradle names a release's assets after the repo, so a Gradle build whose serving home has a release is reached
 * by name; a serving home that cannot say whether it has one is counted as having one.
 */
static naula_status publishes_by_name(reconciler *subject, char *found, size_t capacity, naula_refusal *refusal) {
    char groovy[96];
    char kotlin[96];
    snprintf(groovy, sizeof groovy, "%s:build.gradle", subject->tip);
    snprintf(kotlin, sizeof kotlin, "%s:build.gradle.kts", subject->tip);
    const char *has_groovy[] = {"cat-file", "-e", groovy, NULL};
    const char *has_kotlin[] = {"cat-file", "-e", kotlin, NULL};
    if (!git_succeeds(subject->repository, has_groovy) && !git_succeeds(subject->repository, has_kotlin)) {
        return NAULA_OK;
    }
    const naula_provider *provider = subject->serving_provider;
    naula_release_index index;
    memset(&index, 0, sizeof index);
    index.size = sizeof index;
    naula_refusal answer = fresh_refusal();
    naula_status status = provider->release_index(
        provider->context, subject->serving_host, subject->serving.number, NULL, "naula-release-probe",
        naula_session_token(subject->session, subject->serving_word, subject->serving_host), &index, &answer);
    naula_release_index_release(&index);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status == NAULA_REFUSED && strcmp(answer.code, "missing_release") == 0) {
        return NAULA_OK;
    }
    snprintf(found, capacity, "it has a Gradle build and %s, and github-gradle names release assets after the repo",
             status == NAULA_OK || strcmp(answer.code, "no_index_asset") == 0 ? "a release"
                                                                               : "its serving home cannot say it has no release");
    (void)refusal;
    return NAULA_OK;
}

static naula_status check_literal_consumers(reconciler *subject, naula_refusal *refusal) {
    int renames = 0;
    for (size_t index = 0; index < subject->planned_count; index++) {
        renames = renames || needs_rename(subject, &subject->planned[index]) || subject->planned[index].old_account != NULL;
    }
    if (!renames) {
        return NAULA_OK;
    }
    char found[700] = "";
    naula_status status = holds_reusable_workflow(subject, found, sizeof found, refusal);
    if (status == NAULA_OK && found[0] == '\0') {
        status = publishes_by_name(subject, found, sizeof found, refusal);
    }
    if (status == NAULA_OK && found[0] != '\0') {
        naula_refuse(refusal, "literal-consumers",
                     "update the consumers that name this repo by owner and name first, then rename it",
                     "%s is renamed or transferred and %s", subject->file.name, found);
        status = NAULA_REFUSED;
    }
    return status;
}

/** Another repo already holding the file's name under a home's account refuses the whole run before any write. */
static naula_status check_names_free(reconciler *subject, naula_refusal *refusal) {
    for (size_t index = 0; index < subject->planned_count; index++) {
        const planned_home *home = &subject->planned[index];
        if (home->found.number != 0 && !needs_rename(subject, home) && home->old_account == NULL) {
            continue;
        }
        uint64_t number = 0;
        const naula_home *wanted = home->wanted;
        naula_status status = home->provider->find(home->provider->context, wanted->host, wanted->account,
                                                   subject->file.name,
                                                   naula_session_token(subject->session, wanted->provider, wanted->host),
                                                   &number, refusal);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (status != NAULA_OK) {
            naula_refusal heard = *refusal;
            naula_refuse(refusal, "name-unverifiable", "run again once the home answers; nothing was changed",
                         "whether %s account %s holds a repository named %s is unknown: %s: %s", wanted->provider,
                         wanted->account, subject->file.name, heard.code, heard.detail);
            return NAULA_REFUSED;
        }
        if (number != 0 && number != home->found.number) {
            naula_refuse(refusal, "name-taken", "choose another name, or retire the repo holding it",
                         "%s account %s already holds a repository named %s (number %llu) that is not this repo; "
                         "nothing was changed",
                         wanted->provider, wanted->account, subject->file.name, (unsigned long long)number);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static const char *home_token(const reconciler *subject, const planned_home *home) {
    return naula_session_token(subject->session, home->wanted->provider, home->wanted->host);
}

static void members_text(uint32_t members, char *out, size_t capacity) {
    snprintf(out, capacity, "%s%s%s%s", (members & NAULA_METADATA_DESCRIPTION) ? " description" : "",
             (members & NAULA_METADATA_TOPICS) ? " topics" : "", (members & NAULA_METADATA_HOMEPAGE) ? " homepage" : "",
             (members & NAULA_METADATA_SETTINGS) ? " settings" : "");
}

typedef enum write_kind { WRITE_RENAME, WRITE_TRANSFER, WRITE_CREATE, WRITE_PUSH, WRITE_METADATA } write_kind;

static void write_text(const reconciler *subject, const planned_home *home, write_kind kind, uint32_t members,
                       char line[LINE_SIZE]) {
    if (kind == WRITE_RENAME) {
        snprintf(line, LINE_SIZE, "rename %s %s to %s", home->label, home->found.repository.name, subject->file.name);
    } else if (kind == WRITE_TRANSFER) {
        snprintf(line, LINE_SIZE, "transfer %s from %s to %s", home->label, home->old_account, home->wanted->account);
    } else if (kind == WRITE_CREATE) {
        snprintf(line, LINE_SIZE, "create %s", home->label);
    } else if (kind == WRITE_PUSH) {
        snprintf(line, LINE_SIZE, "push %s", home->label);
    } else {
        char named[80];
        members_text(members, named, sizeof named);
        snprintf(line, LINE_SIZE, "metadata %s%s", home->label, named);
    }
}

/**
 * The one line said for a planned write: a real run says it once the host took the write, a dry run says it with
 * `would ` before it instead of sending the write.
 */
static void say_write(const reconciler *subject, const planned_home *home, write_kind kind, uint32_t members_said) {
    char line[LINE_SIZE];
    write_text(subject, home, kind, members_said, line);
    say(subject, "%s%s", subject->dry_run ? "would " : "", line);
}

static int is_planned(const planned_writes *writes, write_kind kind) {
    const int planned[] = {writes->rename, writes->transfer, writes->create, writes->push, writes->metadata != 0};
    return planned[kind];
}

static naula_status tell_planned(const reconciler *subject, naula_refusal *refusal) {
    const naula_reconcile_options *options = subject->options;
    if (options == NULL || options->size < offsetof(naula_reconcile_options, planned) + sizeof options->planned ||
        options->planned == NULL) {
        return NAULA_OK;
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; index < subject->planned_count; index++) {
        const planned_home *home = &subject->planned[index];
        for (int kind = WRITE_RENAME; status == NAULA_OK && kind <= WRITE_METADATA; kind++) {
            char line[LINE_SIZE];
            if (is_planned(&home->writes, (write_kind)kind)) {
                write_text(subject, home, (write_kind)kind, home->writes.metadata, line);
                status = options->planned(options->context, line, refusal);
            }
        }
    }
    return status;
}

/**
 * Whether `account` is where the plan proved the home to be: the one it is transferred out of, else the one the file
 * states.
 *
 * @implNote A host may take a transfer and show the old account for a while, so after one both are the home's.
 */
static int is_planned_account(const planned_home *home, const char *account) {
    int is_wanted = same_text(account, home->wanted->account);
    if (home->old_account == NULL) {
        return is_wanted;
    }
    return same_text(account, home->old_account) || (home->moved && is_wanted);
}

/** Looks the number up afresh. `*refusal` names the home where its host does not answer. */
static naula_status look_afresh(reconciler *subject, const naula_provider *provider, const char *word, const char *host,
                                uint64_t number, naula_repository *found, naula_refusal *refusal) {
    naula_providers_forget(subject->session->providers);
    naula_status status = provider->lookup(provider->context, host, number,
                                           naula_session_token(subject->session, word, host), found, refusal);
    if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    naula_refusal heard = *refusal;
    char *text = place_text(word, host, number);
    naula_refuse(refusal, "home-unheard", "run naula sync again once the host answers",
                 "where %s is could not be heard right before a write, so it takes none: %s: %s",
                 text == NULL ? "a home" : text, heard.code, heard.detail);
    naula_memory_release(text);
    return NAULA_REFUSED;
}

static naula_status refuse_moved(const char *word, const char *host, const naula_repository *found, const char *planned,
                                 naula_refusal *refusal) {
    char *text = place_text(word, host, found->number);
    naula_refuse(refusal, "home-moved",
                 "run naula sync again if it is where the file wants it, else move it back or state its account first",
                 "%s was in account %s when this run planned its writes and is in %s now, so it takes none",
                 text == NULL ? "a home" : text, planned, found->account == NULL ? "an unnamed one" : found->account);
    naula_memory_release(text);
    return NAULA_REFUSED;
}

/** Looks a home up right before a write: only one still in the account the plan proved it in is answered. */
static naula_status look_where_planned(reconciler *subject, const planned_home *home, naula_repository *found,
                                       naula_refusal *refusal) {
    const naula_home *wanted = home->wanted;
    naula_status status =
        look_afresh(subject, home->provider, wanted->provider, wanted->host, home->found.number, found, refusal);
    if (status != NAULA_OK || is_planned_account(home, found->account)) {
        return status;
    }
    return refuse_moved(wanted->provider, wanted->host, found,
                        home->old_account == NULL ? wanted->account : home->old_account, refusal);
}

static void leave_out(reconciler *subject, planned_home *home, const naula_refusal *refusal) {
    home->left_out = 1;
    home->failed = 1;
    record_failure(subject, refusal);
}

/** Whether the home may take its next write. One that may not is named once and left out, and the others go on. */
static int may_write(reconciler *subject, planned_home *home) {
    if (subject->dry_run || home->left_out) {
        return !home->left_out;
    }
    naula_refusal refusal = fresh_refusal();
    naula_repository found = fresh_repository();
    if (look_where_planned(subject, home, &found, &refusal) != NAULA_OK) {
        leave_out(subject, home, &refusal);
    }
    naula_repository_release(&found);
    return !home->left_out;
}

static void rename_home(reconciler *subject, planned_home *home) {
    if (!home->writes.rename || !may_write(subject, home)) {
        return;
    }
    naula_refusal refusal = fresh_refusal();
    naula_status status = home->provider->rename(home->provider->context, home->wanted->host, home->found.number,
                                                 subject->file.name, home_token(subject, home), &refusal);
    char *text = place_text(home->wanted->provider, home->wanted->host, home->found.number);
    if (status == NAULA_OK) {
        subject->report->changed++;
        home->wrote = 1;
        say_write(subject, home, WRITE_RENAME, 0);
        char *name = naula_memory_duplicate_text(subject->file.name);
        if (name != NULL) {
            naula_memory_release(home->found.repository.name);
            home->found.repository.name = name;
        }
    } else {
        naula_refusal heard = refusal;
        naula_refuse(&refusal, "rename-refused", "the next naula sync tries again",
                     "%s refused renaming it from %s to %s: %s: %s", text == NULL ? "a home" : text,
                     home->found.repository.name, subject->file.name, heard.code, heard.detail);
        home->failed = 1;
        record_failure(subject, &refusal);
    }
    naula_memory_release(text);
}

static void transfer_home(reconciler *subject, planned_home *home) {
    if (!home->writes.transfer || home->failed || !may_write(subject, home)) {
        return;
    }
    naula_refusal refusal = fresh_refusal();
    naula_status status = home->provider->transfer(home->provider->context, home->wanted->host, home->found.number,
                                                   home->wanted->account, home_token(subject, home), &refusal);
    char *text = place_text(home->wanted->provider, home->wanted->host, home->found.number);
    if (status == NAULA_OK) {
        subject->report->changed++;
        home->wrote = 1;
        home->moved = 1;
        say_write(subject, home, WRITE_TRANSFER, 0);
    } else {
        naula_refusal heard = refusal;
        naula_refuse(&refusal, "transfer-refused", "the next naula sync tries again",
                     "%s refused moving from %s to %s: %s: %s", text == NULL ? "a home" : text, home->old_account,
                     home->wanted->account, heard.code, heard.detail);
        home->failed = 1;
        record_failure(subject, &refusal);
    }
    naula_memory_release(text);
}

static naula_status run_quietly(reconciler *subject, const char *const *arguments, naula_refusal *refusal) {
    char *output = NULL;
    naula_status status = git_output(subject->repository, arguments, &output, refusal);
    naula_memory_release(output);
    return status;
}

/** Removes every ref naula keeps below refs/naula-reconcile/, which only a run of its own puts there. */
static void drop_temporary_refs(reconciler *subject) {
    const char *list[] = {"for-each-ref", "--format=%(refname)", TEMPORARY_REFS, NULL};
    char *output = NULL;
    naula_refusal refusal = fresh_refusal();
    if (git_output(subject->repository, list, &output, &refusal) != NAULA_OK) {
        return;
    }
    for (char *line = output; line != NULL && *line != '\0';) {
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        line[strcspn(line, "\r")] = '\0';
        const char *remove[] = {"update-ref", "-d", line, NULL};
        run_quietly(subject, remove, &refusal);
        line = end == NULL ? NULL : end + 1;
    }
    naula_memory_release(output);
}

/** Looks the serving home up afresh: only one still where the plan found it is answered. */
static naula_status look_at_the_source(reconciler *subject, naula_repository *found, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    const planned_home *planned = NULL;
    for (size_t index = 0; index < subject->planned_count && planned == NULL; index++) {
        planned = is_serving_home(subject, &subject->planned[index]) ? &subject->planned[index] : NULL;
    }
    if (planned != NULL) {
        return look_where_planned(subject, planned, found, refusal);
    }
    status = look_afresh(subject, subject->serving_provider, subject->serving_word, subject->serving_host,
                         subject->serving.number, found, refusal);
    if (status == NAULA_OK && !same_text(found->account, subject->serving.repository.account)) {
        return refuse_moved(subject->serving_word, subject->serving_host, found, subject->serving.repository.account,
                            refusal);
    }
    return status;
}

/** Whether the serving home still answers the address its branches came from: another repo may stand there by now. */
static naula_status check_the_source_kept(reconciler *subject, const char *url, naula_refusal *refusal) {
    naula_repository found = fresh_repository();
    naula_status status = look_at_the_source(subject, &found, refusal);
    if (status == NAULA_OK && (found.clone_url == NULL || strcmp(found.clone_url, url) != 0)) {
        char *text = place_text(subject->serving_word, subject->serving_host, subject->serving.number);
        naula_refuse(refusal, "home-moved", "run naula sync again",
                     "%s got another address while its branches were fetched, so they are sent nowhere",
                     text == NULL ? "the serving home" : text);
        naula_memory_release(text);
        status = NAULA_REFUSED;
    }
    naula_repository_release(&found);
    return status;
}

static naula_status check_git_url(const reconciler *subject, const naula_repository *repository, naula_refusal *refusal) {
    if (url_is_allowed(subject, repository->clone_url)) {
        return NAULA_OK;
    }
    naula_refuse(refusal, "clone-url-refused", "ask the host for an https url",
                 "the home answers no url naula hands to git");
    return NAULA_REFUSED;
}

static naula_status fetch_every_ref_from(reconciler *subject, const char *url, naula_refusal *refusal) {
    drop_temporary_refs(subject);
    const char *fetch[] = {"fetch", "--quiet", "--no-tags", "--end-of-options", url,
                           "+refs/heads/*:refs/naula-reconcile/heads/*", "+refs/tags/*:refs/naula-reconcile/tags/*",
                           NULL};
    return run_quietly(subject, fetch, refusal);
}

/**
 * Fetches the serving home's branches and tags once a run, from the address it has now, so what a push sends never came
 * from a repo somebody else holds or one that took its old address.
 */
static naula_status fetch_every_ref(reconciler *subject, naula_refusal *refusal) {
    if (subject->refs_fetched) {
        return NAULA_OK;
    }
    naula_repository source = fresh_repository();
    naula_status status = look_at_the_source(subject, &source, refusal);
    if (status == NAULA_OK) {
        status = check_git_url(subject, &source, refusal);
    }
    if (status == NAULA_OK) {
        status = fetch_every_ref_from(subject, source.clone_url, refusal);
    }
    if (status == NAULA_OK) {
        status = check_the_source_kept(subject, source.clone_url, refusal);
    }
    subject->refs_fetched = status == NAULA_OK;
    naula_repository_release(&source);
    return status;
}

/** @implNote An empty home whose push never came would hold its name against the next run, so the branches come first. */
static void create_home(reconciler *subject, planned_home *home) {
    if (!home->writes.create) {
        return;
    }
    naula_refusal refusal = fresh_refusal();
    if (!subject->dry_run && fetch_every_ref(subject, &refusal) != NAULA_OK) {
        leave_out(subject, home, &refusal);
        return;
    }
    uint64_t number = 0;
    naula_status status = home->provider->create(home->provider->context, home->wanted->host, home->wanted->account,
                                                 subject->file.name, &subject->file.metadata,
                                                 home_token(subject, home), &number, &refusal);
    if (status != NAULA_OK) {
        naula_refusal heard = refusal;
        naula_refuse(&refusal, "create-refused", "the next naula sync tries again",
                     "%s account %s refused creating %s: %s: %s", home->wanted->provider, home->wanted->account,
                     subject->file.name, heard.code, heard.detail);
        home->failed = 1;
        record_failure(subject, &refusal);
        return;
    }
    home->found.number = number;
    home->found.repository.size = sizeof home->found.repository;
    subject->report->changed++;
    home->wrote = 1;
    say_write(subject, home, WRITE_CREATE, 0);
    if (!subject->dry_run) {
        char *text = place_text(home->wanted->provider, home->wanted->host, number);
        say(subject, "note created: %s is %s", home->label, text == NULL ? "(home)" : text);
        naula_memory_release(text);
    }
}

static void rehearse_push(reconciler *subject, planned_home *home) {
    naula_refusal refusal = fresh_refusal();
    naula_repository repository = fresh_repository();
    naula_status status = NAULA_OK;
    if (!home->writes.create) {
        status = home->provider->lookup(home->provider->context, home->wanted->host, home->found.number,
                                        home_token(subject, home), &repository, &refusal);
        status = status == NAULA_OK ? check_git_url(subject, &repository, &refusal) : status;
    }
    if (status == NAULA_OK) {
        say_write(subject, home, WRITE_PUSH, 0);
    } else {
        home->failed = 1;
        record_failure(subject, &refusal);
    }
    naula_repository_release(&repository);
}

/** @implNote The branches are fetched first, so nothing slow stands between the lookup of the home and the push to it. */
static naula_status send_branches(reconciler *subject, planned_home *home, naula_run_result *result,
                                  naula_refusal *refusal) {
    naula_repository repository = fresh_repository();
    naula_status status = fetch_every_ref(subject, refusal);
    if (status == NAULA_OK) {
        status = look_where_planned(subject, home, &repository, refusal);
        home->left_out = status != NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = check_git_url(subject, &repository, refusal);
    }
    if (status == NAULA_OK) {
        const char *push[] = {"push", "--porcelain", "--end-of-options", repository.clone_url,
                              "refs/naula-reconcile/heads/*:refs/heads/*", "refs/naula-reconcile/tags/*:refs/tags/*",
                              NULL};
        status = naula_git_push(subject->repository, repository.clone_url, push, NULL, result, refusal);
        naula_providers_forget(subject->session->providers);
    }
    naula_repository_release(&repository);
    return status;
}

/** Pushes every branch and tag of the serving home, never forcing: a home ahead of it is reported, never rewound. */
static void push_home(reconciler *subject, planned_home *home) {
    if (!home->writes.push || home->found.number == 0 || home->left_out) {
        return;
    }
    if (subject->dry_run) {
        rehearse_push(subject, home);
        return;
    }
    naula_refusal refusal = fresh_refusal();
    naula_run_result result;
    memset(&result, 0, sizeof result);
    naula_status status = send_branches(subject, home, &result, &refusal);
    char *text = place_text(home->wanted->provider, home->wanted->host, home->found.number);
    if (status == NAULA_OK && result.exit_code == 0) {
        home->wrote = 1;
        subject->report->changed++;
        say_write(subject, home, WRITE_PUSH, 0);
    } else {
        if (status == NAULA_OK) {
            size_t length = strlen(result.error);
            naula_refuse(&refusal, "push-failed", "the next naula sync tries again",
                         "pushing to %s failed: %.*s", text == NULL ? "a home" : text,
                         (int)(length > 600 ? 600 : length), result.error);
        }
        home->failed = 1;
        record_failure(subject, &refusal);
    }
    naula_run_result_release(&result);
    naula_memory_release(text);
}

static int same_topics(const naula_metadata *left, const naula_metadata *right) {
    if (left->topic_count != right->topic_count) {
        return 0;
    }
    for (size_t index = 0; index < left->topic_count; index++) {
        int found = 0;
        for (size_t other = 0; other < right->topic_count && !found; other++) {
            found = strcmp(left->topics[index], right->topics[other]) == 0;
        }
        if (!found) {
            return 0;
        }
    }
    return 1;
}

static int same_optional(const char *left, const char *right) {
    return (left == NULL ? "" : left)[0] == '\0' ? (right == NULL || right[0] == '\0')
                                                 : right != NULL && strcmp(left, right) == 0;
}

static int settings_hold(const cJSON *wanted, const cJSON *shown) {
    const cJSON *member = NULL;
    cJSON_ArrayForEach(member, wanted) {
        const cJSON *other = cJSON_GetObjectItemCaseSensitive(shown, member->string);
        if (other == NULL || !cJSON_Compare(member, other, 1)) {
            return 0;
        }
    }
    return 1;
}

static uint32_t differing_members(const naula_metadata *wanted, const naula_metadata *shown) {
    uint32_t differing = 0;
    if ((wanted->present & NAULA_METADATA_DESCRIPTION) && !same_optional(wanted->description, shown->description)) {
        differing |= NAULA_METADATA_DESCRIPTION;
    }
    if ((wanted->present & NAULA_METADATA_TOPICS) && !same_topics(wanted, shown)) {
        differing |= NAULA_METADATA_TOPICS;
    }
    if ((wanted->present & NAULA_METADATA_HOMEPAGE) && !same_optional(wanted->homepage, shown->homepage)) {
        differing |= NAULA_METADATA_HOMEPAGE;
    }
    if ((wanted->present & NAULA_METADATA_SETTINGS) && !settings_hold(wanted->settings, shown->settings)) {
        differing |= NAULA_METADATA_SETTINGS;
    }
    return differing;
}

/**
 * Answers `differing` from the lookup that found the home, or 0 where that leaves open a member the file states. Settings
 * are left to read_metadata: a lookup counts a repo its org's members alone see as private, where the setting says public.
 */
static int differs_by_the_lookup(const naula_metadata *wanted, const naula_repository *looked_up, uint32_t *differing) {
    const uint32_t told = NAULA_METADATA_DESCRIPTION | NAULA_METADATA_TOPICS;
    if ((wanted->present & ~told) != 0 ||
        naula_repository_fact_state(looked_up, NAULA_FACT_DESCRIPTION) == NAULA_FACT_UNREAD ||
        naula_repository_fact_state(looked_up, NAULA_FACT_TOPICS) == NAULA_FACT_UNREAD) {
        return 0;
    }
    const naula_metadata shown = {sizeof shown,           looked_up->description, looked_up->topics,
                                  looked_up->topic_count, NULL,                   NULL,
                                  told};
    *differing = differing_members(wanted, &shown);
    return 1;
}

/** The members of the file's metadata the home does not show yet: every one it states when the host reads none. */
static naula_status metadata_differing(const reconciler *subject, const planned_home *home, uint32_t *differing,
                                       naula_refusal *refusal) {
    const naula_metadata *wanted = &subject->file.metadata;
    uint32_t supported = 0;
    int anonymous = 0;
    home->provider->describe(home->provider->context, &supported, &anonymous);
    *differing = wanted->present;
    if (!(supported & NAULA_OP_READ_METADATA)) {
        return NAULA_OK;
    }
    if (subject->dry_run && differs_by_the_lookup(wanted, &home->found.repository, differing)) {
        return NAULA_OK;
    }
    naula_metadata shown;
    memset(&shown, 0, sizeof shown);
    shown.size = sizeof shown;
    naula_status status = home->provider->read_metadata(home->provider->context, home->wanted->host,
                                                        home->found.number, home_token(subject, home), &shown, refusal);
    if (status == NAULA_OK) {
        *differing = differing_members(wanted, &shown);
    }
    naula_metadata_release(&shown);
    return status;
}

/** The heads and tags a place serves, one `<commit>\t<ref>` line each, as ls-remote prints them. */
static naula_status served_refs(const reconciler *subject, const char *url, char **refs, naula_refusal *refusal) {
    const char *list[] = {"ls-remote", "--refs", "--end-of-options", url, "refs/heads/*", "refs/tags/*", NULL};
    return git_output(subject->repository, list, refs, refusal);
}

static int holds_line(const char *lines, const char *line, size_t length) {
    for (const char *at = lines; at != NULL && *at != '\0';) {
        size_t own = strcspn(at, "\r\n");
        if (own == length && strncmp(at, line, length) == 0) {
            return 1;
        }
        at += own;
        at += strspn(at, "\r\n");
    }
    return 0;
}

/** Whether a push would change the home: the serving home has a branch or tag the home lacks or holds elsewhere. */
static int lacks_a_served_ref(const char *served, const char *held) {
    for (const char *at = served; *at != '\0';) {
        size_t length = strcspn(at, "\r\n");
        if (length > 0 && !holds_line(held, at, length)) {
            return 1;
        }
        at += length;
        at += strspn(at, "\r\n");
    }
    return 0;
}

/** A home the run cannot read is planned for the push, which is what the run would then try. */
static int needs_push(reconciler *subject, const planned_home *home) {
    if (home->found.number == 0) {
        return 1;
    }
    if (is_serving_home(subject, home)) {
        return 0;
    }
    naula_refusal refusal = fresh_refusal();
    if (subject->serving_refs == NULL &&
        served_refs(subject, subject->serving.repository.clone_url, &subject->serving_refs, &refusal) != NAULA_OK) {
        return 1;
    }
    naula_repository repository;
    memset(&repository, 0, sizeof repository);
    repository.size = sizeof repository;
    char *held = NULL;
    naula_status status = home->provider->lookup(home->provider->context, home->wanted->host, home->found.number,
                                                 home_token(subject, home), &repository, &refusal);
    if (status == NAULA_OK && url_is_allowed(subject, repository.clone_url)) {
        status = served_refs(subject, repository.clone_url, &held, &refusal);
    } else {
        status = NAULA_REFUSED;
    }
    int needed = status != NAULA_OK || lacks_a_served_ref(subject->serving_refs, held);
    naula_memory_release(held);
    naula_repository_release(&repository);
    return needed;
}

/** A home that cannot be read is planned to take every member the file states. */
static uint32_t metadata_to_write(const reconciler *subject, const planned_home *home) {
    const naula_metadata *wanted = &subject->file.metadata;
    if (wanted->present == 0 || home->found.number == 0) {
        return wanted->present;
    }
    uint32_t differing = 0;
    naula_refusal ignored = fresh_refusal();
    return metadata_differing(subject, home, &differing, &ignored) == NAULA_OK ? differing : wanted->present;
}

static naula_status label_home(const reconciler *subject, planned_home *home) {
    const naula_home *wanted = home->wanted;
    if (home->found.number != 0) {
        home->label = place_text(wanted->provider, wanted->host, home->found.number);
        return home->label == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    char text[LINE_SIZE];
    snprintf(text, sizeof text, "%s%s%s %s/%s", wanted->provider, wanted->host == NULL ? "" : "@",
             wanted->host == NULL ? "" : wanted->host, wanted->account, subject->file.name);
    home->label = naula_memory_duplicate_text(text);
    return home->label == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/**
 * Plans every write of the run from what the hosts show now, before any is sent: the gate below and a dry run read
 * this plan, and a real run sends exactly it, so what a dry run says is what the run would do.
 */
static naula_status plan_writes(reconciler *subject) {
    for (size_t index = 0; index < subject->planned_count; index++) {
        planned_home *home = &subject->planned[index];
        naula_status status = label_home(subject, home);
        if (status != NAULA_OK) {
            return status;
        }
        home->writes.rename = needs_rename(subject, home);
        home->writes.transfer = home->old_account != NULL;
        home->writes.create = home->found.number == 0;
        home->writes.push = needs_push(subject, home);
        home->writes.metadata = metadata_to_write(subject, home);
    }
    return NAULA_OK;
}

static int is_written(const planned_writes *writes) {
    return writes->rename || writes->transfer || writes->create || writes->push || writes->metadata != 0;
}

static naula_status refuse_target(reconciler *subject, const planned_home *home, naula_refusal *refusal) {
    const naula_home *target = home->wanted;
    const char *act = home->writes.create     ? "create the repo in"
                      : home->writes.transfer ? "transfer the repo into"
                                              : "write to the home in";
    char text[300];
    account_text(text, target->provider, target->host, target->account);
    if (!home->writes.create && !home->writes.transfer) {
        report_unheld(subject, text);
    }
    naula_refuse(refusal, "home-unaccepted",
                 "if that account is meant to hold the repo, run again with --accept-home <the home named>",
                 "the file asks to %s %s, an account no org of this root holds and no run accepted; nothing was sent", act,
                 text);
    return NAULA_REFUSED;
}

/**
 * A home to create, write to or transfer into, or a transfer's source, under an account no run may write to refuses
 * the whole run before anything is sent: whoever can push the file could otherwise name any account, or pre-create a
 * repo there holding the id and listing the serving home, and have every branch pushed there with the user's
 * credentials for as long as the file lists it. A repo to bring into such an account is named before a write to one it
 * is in already, so the greater request is never passed over for the lesser.
 */
static naula_status check_targets(reconciler *subject, naula_refusal *refusal) {
    const planned_home *written = NULL;
    const planned_home *entered = NULL;
    for (size_t index = 0; index < subject->planned_count; index++) {
        const planned_home *home = &subject->planned[index];
        const naula_home *target = home->wanted;
        if (home->old_account != NULL &&
            !account_is_allowed(subject, target->provider, target->host, home->old_account)) {
            char text[300];
            account_text(text, target->provider, target->host, home->old_account);
            naula_refuse(refusal, "transfer-source-unaccepted",
                         "if the repo there is this one's to move, run again with --accept-home <the home named>",
                         "the file asks to move the repo found under %s, an account no org of this root holds and "
                         "no run accepted; nothing was sent",
                         text);
            return NAULA_REFUSED;
        }
        if (is_written(&home->writes) &&
            !account_is_allowed(subject, target->provider, target->host, target->account)) {
            const planned_home **first = home->writes.create || home->writes.transfer ? &entered : &written;
            *first = *first == NULL ? home : *first;
        }
    }
    const planned_home *refused = entered != NULL ? entered : written;
    return refused == NULL ? NAULA_OK : refuse_target(subject, refused, refusal);
}

/** Writes the members planned, never more: a host that shows other metadata by now is caught up by the next run. */
static void write_metadata(reconciler *subject, planned_home *home) {
    if (home->found.number == 0 || home->writes.metadata == 0 || !may_write(subject, home)) {
        return;
    }
    naula_refusal refusal = fresh_refusal();
    naula_metadata asked = subject->file.metadata;
    asked.present = home->writes.metadata;
    uint32_t applied = 0;
    naula_status status = home->provider->write_metadata(home->provider->context, home->wanted->host,
                                                         home->found.number, &asked, home_token(subject, home),
                                                         &applied, &refusal);
    if (status == NAULA_OK) {
        subject->report->changed += applied != 0;
        home->wrote = applied != 0;
        if (applied != 0) {
            say_write(subject, home, WRITE_METADATA, applied);
        }
        if (applied != home->writes.metadata) {
            char members[80];
            members_text(home->writes.metadata & ~applied, members, sizeof members);
            say(subject, "note metadata-not-shown: %s does not keep%s", home->label, members);
        }
    } else {
        naula_refusal heard = refusal;
        naula_refuse(&refusal, "metadata-refused", "the next naula sync tries again", "%s refused its metadata: %s: %s",
                     home->label, heard.code, heard.detail);
        record_failure(subject, &refusal);
    }
}

static void write_hosts(reconciler *subject) {
    for (size_t index = 0; index < subject->planned_count; index++) {
        rename_home(subject, &subject->planned[index]);
    }
    for (size_t index = 0; index < subject->planned_count; index++) {
        transfer_home(subject, &subject->planned[index]);
    }
    for (size_t index = 0; index < subject->planned_count; index++) {
        create_home(subject, &subject->planned[index]);
    }
    for (size_t index = 0; index < subject->planned_count; index++) {
        push_home(subject, &subject->planned[index]);
    }
    for (size_t index = 0; index < subject->planned_count; index++) {
        write_metadata(subject, &subject->planned[index]);
    }
}

static void release_reconciler(reconciler *subject) {
    release_history(subject);
    for (size_t index = 0; index < subject->hint_count; index++) {
        naula_memory_release(subject->hints[index].provider);
        naula_memory_release(subject->hints[index].host);
        naula_memory_release(subject->hints[index].account);
    }
    for (size_t index = 0; index < subject->accepted_count; index++) {
        naula_memory_release(subject->accepted[index].provider);
        naula_memory_release(subject->accepted[index].host);
        naula_memory_release(subject->accepted[index].account);
    }
    for (size_t index = 0; index < subject->planned_count; index++) {
        release_found(&subject->planned[index].found);
        naula_memory_release(subject->planned[index].old_account);
        naula_memory_release(subject->planned[index].label);
    }
    naula_memory_release(subject->planned);
    naula_memory_release(subject->serving_refs);
    release_found(&subject->serving);
    naula_memory_release(subject->serving_word);
    naula_memory_release(subject->serving_host);
    naula_repo_file_release(&subject->file);
    if (subject->resolution.size != 0) {
        naula_resolution_release(&subject->resolution);
    }
}

static naula_status prepare(reconciler *subject, naula_refusal *refusal) {
    char *branch = NULL;
    naula_status status = local_identity(subject, &branch, refusal);
    if (status == NAULA_OK) {
        status = read_history(subject, branch, refusal);
    }
    naula_memory_release(branch);
    if (status != NAULA_OK) {
        return status;
    }
    status = name_the_hints(subject);
    if (status != NAULA_OK) {
        return status;
    }
    read_hints(subject);
    if (subject->history_count == 0) {
        naula_refuse(refusal, "unadopted", "run naula adopt, commit and push first", "no repo.json naula reads is committed");
        return NAULA_REFUSED;
    }
    status = find_serving(subject, &subject->history[0], refusal);
    if (status == NAULA_OK) {
        status = resolve_true_tip(subject, refusal);
    }
    if (status == NAULA_OK) {
        status = read_wanted(subject, refusal);
    }
    if (status == NAULA_OK) {
        status = plan_homes(subject, refusal);
    }
    if (status == NAULA_OK) {
        status = check_admitted(subject, refusal);
    }
    if (status == NAULA_OK) {
        status = plan_writes(subject);
    }
    if (status == NAULA_OK) {
        status = check_targets(subject, refusal);
    }
    if (status == NAULA_OK) {
        status = check_literal_consumers(subject, refusal);
    }
    if (status == NAULA_OK) {
        status = check_names_free(subject, refusal);
    }
    return status == NAULA_OK ? tell_planned(subject, refusal) : status;
}

naula_status naula_reconcile(naula_session *session, const char *repository, const naula_reconcile_options *options,
                             naula_reconcile_report *report, naula_refusal *refusal) {
    if (report == NULL || report->size < offsetof(naula_reconcile_report, first_failure) + sizeof report->first_failure) {
        naula_refuse(refusal, "invalid_options", "set size to sizeof(naula_reconcile_report)",
                     "the report is smaller than its first shape");
        return NAULA_REFUSED;
    }
    naula_shape_clear(report, sizeof *report);
    report->first_failure.size = sizeof report->first_failure;
    if (options != NULL &&
        options->size < offsetof(naula_reconcile_options, accepted_home_count) + sizeof options->accepted_home_count) {
        naula_refuse(refusal, "invalid_options", "set size to sizeof(naula_reconcile_options)",
                     "the options are smaller than their first shape");
        return NAULA_REFUSED;
    }
    reconciler subject;
    memset(&subject, 0, sizeof subject);
    subject.session = session;
    subject.repository = repository;
    subject.options = options;
    subject.report = report;
    subject.file.size = sizeof subject.file;
    subject.dry_run = options != NULL &&
                      options->size >= offsetof(naula_reconcile_options, dry_run) + sizeof options->dry_run &&
                      options->dry_run;
    naula_status status = subject.dry_run ? naula_providers_rehearse(session->providers) : NAULA_OK;
    if (status == NAULA_OK) {
        status = prepare(&subject, refusal);
    }
    if (status == NAULA_OK) {
        write_hosts(&subject);
        if (!subject.dry_run) {
            write_hints(&subject);
        }
        if (report->failed > 0) {
            *refusal = report->first_failure;
            const char *fix = report->first_failure.fix;
            naula_refuse(refusal, "reconcile-incomplete", fix == NULL ? "run naula sync again once the hosts answer" : fix,
                         "%zu of the changes %s's file asks for failed; the first: %s: %s", report->failed,
                         subject.file.name, report->first_failure.code, report->first_failure.detail);
            status = NAULA_REFUSED;
        }
    }
    if (!subject.dry_run) {
        drop_temporary_refs(&subject);
    }
    release_reconciler(&subject);
    return status;
}
