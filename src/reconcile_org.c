#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "disk.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "naula/reconcile.h"
#include "resolve_internal.h"

#define JOURNAL_FOLDER ".naula-journal"
#define LINE_SIZE 1024

/** What preflight found of one move: whether it runs, waits, or is done, and what each repo needs. */
typedef enum move_state { MOVE_RUNS = 0, MOVE_WAITS = 1, MOVE_DONE = 2 } move_state;

typedef enum move_write { WRITE_CREATE_ACCOUNT, WRITE_RENAME_ACCOUNT, WRITE_TRANSFER } move_write;

typedef struct planned_move {
    const naula_org_move *move;
    const naula_provider *provider;
    const char *token;
    move_state state;
    int create_account;
    int rename_account;
    unsigned char *moves_repo;
} planned_move;

typedef struct org_run {
    naula_session *session;
    const char *root;
    const char *org;
    const naula_reconcile_options *options;
    naula_reconcile_report *report;
    planned_move *planned;
    size_t count;
    cJSON *journal;
} org_run;

static void say(const org_run *run, const char *format, ...) {
    char line[LINE_SIZE];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    if (run->options->say != NULL) {
        run->options->say(run->options->context, line);
    }
}

static int same_text(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    return naula_resolver_equals_ignoring_case(left, right);
}

static int is_set(const char *name) {
    const char *value = getenv(name);
    return value != NULL && value[0] != '\0';
}

/** @implNote GitHub Actions and Gitea and Forgejo Actions all set both; either one is enough to refuse. */
int naula_org_moves_run_here(void) {
    return !is_set("CI") && !is_set("GITHUB_ACTIONS");
}

static void account_text(const naula_org_move *move, const char *account, char *text, size_t capacity) {
    snprintf(text, capacity, "%s%s%s:%s", move->provider, move->host == NULL ? "" : "@",
             move->host == NULL ? "" : move->host, account);
}

static int is_accepted(const org_run *run, const naula_org_move *move) {
    char text[400];
    account_text(move, move->to_account, text, sizeof text);
    for (size_t index = 0; index < run->options->accepted_account_count; index++) {
        if (same_text(run->options->accepted_accounts[index], text)) {
            return 1;
        }
    }
    return 0;
}

static int still_asked(const org_run *run, const naula_org_move *move) {
    return run->options->still_asked != NULL && run->options->still_asked(run->options->context, move);
}

static const char *kind_word(int kind) {
    return kind == NAULA_ORG_MOVE_RENAME ? "rename" : kind == NAULA_ORG_MOVE_TOGGLE ? "toggle" : "transfer";
}

static naula_status refuse_pending(const org_run *run, naula_refusal *refusal, const char *why) {
    char list[LINE_SIZE] = "";
    for (size_t index = 0; index < run->options->org_move_count; index++) {
        const naula_org_move *move = &run->options->org_moves[index];
        size_t used = strlen(list);
        snprintf(list + used, sizeof list - used, "%s%s %s:%s to %s (%zu repos)", index == 0 ? "" : "; ",
                 kind_word(move->kind), move->provider, move->from_account, move->to_account, move->repo_count);
    }
    naula_refuse(refusal, "org-move-pending",
                 "run naula sync <org> --accept-account <provider>[@<host>]:<account> on your own machine, or sign "
                 "the change with naula org commit",
                 "org %s waits to move, %s: %s", run->org, why, list);
    return NAULA_REFUSED;
}

static int move_is_shaped(const naula_org_move *move) {
    return move != NULL && move->size >= offsetof(naula_org_move, repo_count) + sizeof move->repo_count &&
           move->provider != NULL && move->from_account != NULL && move->to_account != NULL &&
           (move->repo_count == 0 || (move->numbers != NULL && move->names != NULL));
}

static naula_status refuse_unheard(naula_refusal *refusal, const naula_org_move *move, const naula_refusal *heard) {
    naula_refuse(refusal, "home-unheard", "run naula sync again once the host answers",
                 "%s could not be heard while checking the move of %s to %s: %s: %s", move->provider,
                 move->from_account, move->to_account, heard->code, heard->detail);
    return NAULA_REFUSED;
}

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static naula_status role_of(const planned_move *planned, const char *account, uint32_t *role,
                            naula_refusal *refusal) {
    naula_refusal heard = fresh_refusal();
    naula_status status = planned->provider->account_role(planned->provider->context, planned->move->host, account,
                                                          planned->token, role, &heard);
    return status == NAULA_OK ? NAULA_OK : refuse_unheard(refusal, planned->move, &heard);
}

/** Where each repo is now: at the source it is to move, at the target it is left alone, anywhere else refuses. */
static naula_status place_repos(planned_move *planned, size_t *at_target, naula_refusal *refusal) {
    const naula_org_move *move = planned->move;
    *at_target = 0;
    for (size_t index = 0; index < move->repo_count; index++) {
        naula_repository found;
        memset(&found, 0, sizeof found);
        found.size = sizeof found;
        naula_refusal heard = fresh_refusal();
        naula_status status = planned->provider->lookup(planned->provider->context, move->host, move->numbers[index],
                                                        planned->token, &found, &heard);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (status != NAULA_OK) {
            return refuse_unheard(refusal, move, &heard);
        }
        int at_source = same_text(found.account, move->from_account);
        int at_target_now = same_text(found.account, move->to_account);
        if (!at_source && !at_target_now) {
            naula_refuse(refusal, "repo-elsewhere", "move the repo back by hand, or take it out of the org",
                         "%s (%llu) is at %s, neither %s nor %s", move->names[index],
                         (unsigned long long)move->numbers[index], found.account, move->from_account,
                         move->to_account);
            naula_repository_release(&found);
            return NAULA_REFUSED;
        }
        planned->moves_repo[index] = (unsigned char)at_source;
        *at_target += (size_t)at_target_now;
        naula_repository_release(&found);
    }
    return NAULA_OK;
}

static naula_status refuse_account_taken(const naula_org_move *move, naula_refusal *refusal) {
    naula_refuse(refusal, "account-name-taken", "choose a name no one else holds on that provider",
                 "the account %s on %s is taken by someone else, so org %s cannot move there", move->to_account,
                 move->provider, move->from_account);
    return NAULA_REFUSED;
}

/** A repo of another number already holding a moved repo's name under the target account refuses before any write. */
static naula_status check_names_free(const planned_move *planned, naula_refusal *refusal) {
    const naula_org_move *move = planned->move;
    for (size_t index = 0; index < move->repo_count; index++) {
        if (!planned->moves_repo[index]) {
            continue;
        }
        uint64_t number = 0;
        naula_refusal heard = fresh_refusal();
        naula_status status = planned->provider->find(planned->provider->context, move->host, move->to_account,
                                                      move->names[index], planned->token, &number, &heard);
        if (status != NAULA_OK) {
            return refuse_unheard(refusal, move, &heard);
        }
        if (number != 0 && number != move->numbers[index]) {
            naula_refuse(refusal, "name-taken", "rename one of the two repos first",
                         "%s/%s on %s is another repo (%llu), so %s cannot move there", move->to_account,
                         move->names[index], move->provider, (unsigned long long)number, move->names[index]);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static void wait_with(org_run *run, planned_move *planned, const char *code, const char *why) {
    planned->state = MOVE_WAITS;
    run->report->moves_waiting++;
    say(run, "note %s: %s %s:%s to %s waits: %s", code, kind_word(planned->move->kind), planned->move->provider,
        planned->move->from_account, planned->move->to_account, why);
}

static naula_status plan_rename(org_run *run, planned_move *planned, uint32_t supported, size_t at_target,
                                naula_refusal *refusal) {
    const naula_org_move *move = planned->move;
    if (at_target == move->repo_count) {
        planned->state = MOVE_DONE;
        return NAULA_OK;
    }
    if (at_target != 0) {
        naula_refuse(refusal, "repo-elsewhere", "move the repos by hand to one account, then run naula sync again",
                     "some repos of %s are already at %s and some are not, which an account rename cannot leave",
                     move->from_account, move->to_account);
        return NAULA_REFUSED;
    }
    if ((supported & NAULA_OP_RENAME_ACCOUNT) == 0) {
        wait_with(run, planned, "account-rename-unsupported",
                  "the provider cannot rename an account; rename it on the host's website, or choose \"rename\": "
                  "\"transfer\", and the next naula sync finds every repo there by number");
        return NAULA_OK;
    }
    uint32_t role = NAULA_ACCOUNT_ABSENT;
    naula_status status = role_of(planned, move->to_account, &role, refusal);
    if (status == NAULA_OK && role != NAULA_ACCOUNT_ABSENT) {
        return refuse_account_taken(move, refusal);
    }
    if (status == NAULA_OK) {
        status = role_of(planned, move->from_account, &role, refusal);
    }
    if (status == NAULA_OK && role != NAULA_ACCOUNT_OWNER) {
        naula_refuse(refusal, "account-not-owned", "rename it with the credential of an owner of the account",
                     "%s on %s is not yours to rename", move->from_account, move->provider);
        return NAULA_REFUSED;
    }
    planned->rename_account = 1;
    return status;
}

static naula_status plan_transfer(org_run *run, planned_move *planned, uint32_t supported, size_t at_target,
                                  naula_refusal *refusal) {
    const naula_org_move *move = planned->move;
    int toggle = move->kind == NAULA_ORG_MOVE_TOGGLE;
    if (at_target == move->repo_count) {
        planned->state = MOVE_DONE;
        return NAULA_OK;
    }
    uint32_t role = NAULA_ACCOUNT_ABSENT;
    naula_status status = role_of(planned, move->to_account, &role, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (role == NAULA_ACCOUNT_ABSENT && (supported & NAULA_OP_CREATE_ACCOUNT) != 0) {
        planned->create_account = 1;
        return NAULA_OK;
    }
    if (role == NAULA_ACCOUNT_ABSENT) {
        wait_with(run, planned, toggle ? "own-account-unavailable" : "account-missing",
                  "the account does not exist and the provider creates none; create it on the host's website");
        return NAULA_OK;
    }
    if (role != NAULA_ACCOUNT_OWNER && toggle) {
        wait_with(run, planned, "own-account-unavailable", "the account is not yours, so no repo moves into it");
        return NAULA_OK;
    }
    if (role != NAULA_ACCOUNT_OWNER) {
        return refuse_account_taken(move, refusal);
    }
    return check_names_free(planned, refusal);
}

static naula_status plan_move(org_run *run, planned_move *planned, naula_refusal *refusal) {
    const naula_org_move *move = planned->move;
    naula_refusal found = fresh_refusal();
    planned->provider = naula_providers_find(run->session->providers, move->provider, &found);
    uint32_t supported = 0;
    int anonymous = 0;
    if (planned->provider == NULL || !naula_provider_offers_writes(planned->provider) ||
        !naula_provider_offers_accounts(planned->provider) ||
        planned->provider->describe(planned->provider->context, &supported, &anonymous) != NAULA_OK ||
        (supported & NAULA_OP_ACCOUNT_ROLE) == 0) {
        wait_with(run, planned, move->kind == NAULA_ORG_MOVE_RENAME ? "account-rename-unsupported" : "account-missing",
                  "the provider cannot say who owns an account, so naula moves nothing there");
        return NAULA_OK;
    }
    planned->token = naula_session_token(run->session, move->provider, move->host);
    planned->moves_repo = naula_memory_allocate(move->repo_count + 1);
    if (planned->moves_repo == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(planned->moves_repo, 0, move->repo_count + 1);
    size_t at_target = 0;
    naula_status status = place_repos(planned, &at_target, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    return move->kind == NAULA_ORG_MOVE_RENAME ? plan_rename(run, planned, supported, at_target, refusal)
                                                : plan_transfer(run, planned, supported, at_target, refusal);
}

static int same_move(const cJSON *entry, const naula_org_move *move) {
    const char *host = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "host"));
    return same_text(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "provider")), move->provider) &&
           same_text(host, move->host) &&
           same_text(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "from")), move->from_account) &&
           same_text(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "to")), move->to_account);
}

static void journal_below(const org_run *run, char *below, size_t capacity) {
    snprintf(below, capacity, JOURNAL_FOLDER "/org-move-%s.json", run->org);
}

static naula_status journal_refuse(naula_refusal *refusal, const char *root, unsigned long error) {
    naula_refuse(refusal, "org-move-journal", "check that the root is writable",
                 "the org move journal under %s could not be kept (error %lu)", root, error);
    return NAULA_REFUSED;
}

static naula_status journal_write(org_run *run, naula_refusal *refusal) {
    if (run->options->dry_run) {
        return NAULA_OK;
    }
    char below[400];
    char path[2048];
    unsigned long error = 0;
    disk_kind kind = DISK_MISSING;
    journal_below(run, below, sizeof below);
    snprintf(path, sizeof path, "%s/" JOURNAL_FOLDER, run->root);
    naula_status status = disk_kind_of(path, &kind, &error);
    if (status == NAULA_OK && kind == DISK_MISSING) {
        status = disk_folder_make(run->root, JOURNAL_FOLDER, DISK_FOR_NAULA_FILE, &error);
    }
    char *text = status == NAULA_OK ? cJSON_PrintUnformatted(run->journal) : NULL;
    if (status == NAULA_OK && text == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK) {
        status = disk_file_replace(run->root, below, (const uint8_t *)text, strlen(text), DISK_FOR_NAULA_FILE, &error);
    }
    cJSON_free(text);
    return status == NAULA_OK ? status : journal_refuse(refusal, run->root, error);
}

static naula_status journal_read(org_run *run, naula_refusal *refusal) {
    char below[400];
    char path[2048];
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    journal_below(run, below, sizeof below);
    snprintf(path, sizeof path, "%s/%s", run->root, below);
    naula_status status = disk_file_read(path, &bytes, &length, &error);
    if (status == NAULA_NOT_FOUND) {
        run->journal = cJSON_CreateObject();
        return run->journal != NULL && cJSON_AddArrayToObject(run->journal, "moves") != NULL ? NAULA_OK
                                                                                           : NAULA_OUT_OF_MEMORY;
    }
    const char *reason = NULL;
    if (status == NAULA_OK) {
        status = naula_json_parse(bytes, length, &run->journal, &reason);
    }
    naula_memory_release(bytes);
    if (status == NAULA_OK && !cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(run->journal, "moves"))) {
        status = NAULA_REFUSED;
    }
    return status == NAULA_OK || status == NAULA_OUT_OF_MEMORY ? status : journal_refuse(refusal, run->root, error);
}

static const naula_org_move *asked_move(const org_run *run, const cJSON *entry) {
    for (size_t index = 0; index < run->options->org_move_count; index++) {
        if (same_move(entry, &run->options->org_moves[index])) {
            return still_asked(run, &run->options->org_moves[index]) ? &run->options->org_moves[index] : NULL;
        }
    }
    return NULL;
}

/** Ends every journalled move the declaring repo's tip no longer asks for, where it stands. */
static naula_status end_unasked(org_run *run, naula_refusal *refusal) {
    cJSON *moves = cJSON_GetObjectItemCaseSensitive(run->journal, "moves");
    int ended = 0;
    for (cJSON *entry = moves->child; entry != NULL;) {
        cJSON *next = entry->next;
        if (asked_move(run, entry) == NULL) {
            say(run, "ended: the org move of %s to %s on %s is no longer asked for by the declaring repo's tip, "
                     "and stays where it stands",
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "from")),
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "to")),
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "provider")));
            cJSON_Delete(cJSON_DetachItemViaPointer(moves, entry));
            ended = 1;
        }
        entry = next;
    }
    return ended ? journal_write(run, refusal) : NAULA_OK;
}

static cJSON *journal_entry(org_run *run, const naula_org_move *move) {
    cJSON *moves = cJSON_GetObjectItemCaseSensitive(run->journal, "moves");
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, moves) {
        if (same_move(entry, move)) {
            return entry;
        }
    }
    entry = cJSON_CreateObject();
    if (entry == NULL || cJSON_AddStringToObject(entry, "provider", move->provider) == NULL ||
        (move->host != NULL && cJSON_AddStringToObject(entry, "host", move->host) == NULL) ||
        cJSON_AddStringToObject(entry, "from", move->from_account) == NULL ||
        cJSON_AddStringToObject(entry, "to", move->to_account) == NULL ||
        cJSON_AddStringToObject(entry, "kind", kind_word(move->kind)) == NULL ||
        cJSON_AddArrayToObject(entry, "sent") == NULL) {
        cJSON_Delete(entry);
        return NULL;
    }
    cJSON_AddItemToArray(moves, entry);
    return entry;
}

/** Journals the write `what` before it is sent, so a run cut short knows every write it may have made. */
static naula_status journal_send(org_run *run, const naula_org_move *move, const char *what,
                                 naula_refusal *refusal) {
    cJSON *entry = journal_entry(run, move);
    cJSON *sent = entry == NULL ? NULL : cJSON_GetObjectItemCaseSensitive(entry, "sent");
    cJSON *line = cJSON_CreateString(what);
    if (sent == NULL || line == NULL) {
        cJSON_Delete(line);
        return NAULA_OUT_OF_MEMORY;
    }
    cJSON_AddItemToArray(sent, line);
    return journal_write(run, refusal);
}

static naula_status journal_finish(org_run *run, const naula_org_move *move, naula_refusal *refusal) {
    cJSON *moves = cJSON_GetObjectItemCaseSensitive(run->journal, "moves");
    for (cJSON *entry = moves->child; entry != NULL; entry = entry->next) {
        if (same_move(entry, move)) {
            cJSON_Delete(cJSON_DetachItemViaPointer(moves, entry));
            return journal_write(run, refusal);
        }
    }
    return NAULA_OK;
}

static void record_failure(org_run *run, const naula_refusal *failure) {
    if (run->report->failed++ == 0) {
        run->report->first_failure = *failure;
    }
}

/** What came of one write: it was sent, its repo is left where it is and the others go on, or the move ends here. */
typedef enum sent_write { WRITE_SENT, WRITE_LEFT_OUT, WRITE_ENDED_THE_MOVE } sent_write;

static sent_write report_refused(org_run *run, const planned_move *planned, const char *what, const naula_refusal *failure,
                                 sent_write outcome) {
    record_failure(run, failure);
    say(run, "refused %s on %s: %s: %s", what, planned->move->provider, failure->code, failure->detail);
    return outcome;
}

/** Whether the repo is still in the account the plan found it in, asked of the host at this moment. */
static naula_status check_at_source(org_run *run, const planned_move *planned, size_t repo, naula_refusal *refusal) {
    const naula_org_move *move = planned->move;
    naula_repository found;
    memset(&found, 0, sizeof found);
    found.size = sizeof found;
    naula_refusal heard = fresh_refusal();
    naula_providers_forget(run->session->providers);
    naula_status status = planned->provider->lookup(planned->provider->context, move->host, move->numbers[repo],
                                                    planned->token, &found, &heard);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        refuse_unheard(refusal, move, &heard);
        return NAULA_UNREACHABLE;
    }
    if (!same_text(found.account, move->from_account)) {
        naula_refuse(refusal, "repo-elsewhere",
                     "run naula sync again if the repo is where it goes, else move it back or take it out of the org",
                     "%s (%llu) was at %s when this run planned the move and is at %s now", move->names[repo],
                     (unsigned long long)move->numbers[repo], move->from_account, found.account);
        status = NAULA_REFUSED;
    }
    naula_repository_release(&found);
    return status;
}

/** A transfer needs its own repo where it was, an account's rename every repo, since it takes all of them along. */
static naula_status check_before(org_run *run, const planned_move *planned, move_write write, size_t repo,
                                 naula_refusal *refusal) {
    if (run->options->dry_run || write == WRITE_CREATE_ACCOUNT) {
        return NAULA_OK;
    }
    if (write == WRITE_TRANSFER) {
        return check_at_source(run, planned, repo, refusal);
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < planned->move->repo_count; index++) {
        status = check_at_source(run, planned, index, refusal);
    }
    return status;
}

/** Sends one write unless the tip stopped asking or a repo left; a refusal of the host ends the move where it stands. */
static sent_write send_one(org_run *run, planned_move *planned, const char *what, move_write write, size_t repo) {
    const naula_org_move *move = planned->move;
    naula_refusal failure = fresh_refusal();
    if (!still_asked(run, move)) {
        say(run, "ended: the declaring repo's tip no longer asks to move %s to %s", move->from_account,
            move->to_account);
        return WRITE_ENDED_THE_MOVE;
    }
    naula_status status = check_before(run, planned, write, repo, &failure);
    if (status != NAULA_OK) {
        int others_go_on = status == NAULA_REFUSED && write == WRITE_TRANSFER;
        return report_refused(run, planned, what, &failure, others_go_on ? WRITE_LEFT_OUT : WRITE_ENDED_THE_MOVE);
    }
    status = journal_send(run, move, what, &failure);
    if (status == NAULA_OK && write == WRITE_CREATE_ACCOUNT) {
        status = planned->provider->create_account(planned->provider->context, move->host, move->to_account,
                                                   planned->token, &failure);
    } else if (status == NAULA_OK && write == WRITE_RENAME_ACCOUNT) {
        status = planned->provider->rename_account(planned->provider->context, move->host, move->from_account,
                                                   move->to_account, planned->token, &failure);
    } else if (status == NAULA_OK) {
        status = planned->provider->transfer(planned->provider->context, move->host, move->numbers[repo],
                                             move->to_account, planned->token, &failure);
    }
    if (status != NAULA_OK) {
        return report_refused(run, planned, what, &failure, WRITE_ENDED_THE_MOVE);
    }
    run->report->changed++;
    say(run, "%s%s on %s", run->options->dry_run ? "would " : "", what, move->provider);
    return WRITE_SENT;
}

static void write_text(const naula_org_move *move, move_write write, size_t repo, char what[LINE_SIZE]) {
    if (write == WRITE_CREATE_ACCOUNT) {
        snprintf(what, LINE_SIZE, "created account %s", move->to_account);
    } else if (write == WRITE_RENAME_ACCOUNT) {
        snprintf(what, LINE_SIZE, "renamed account %s to %s", move->from_account, move->to_account);
    } else {
        snprintf(what, LINE_SIZE, "transferred %s (%llu) from %s to %s", move->names[repo],
                 (unsigned long long)move->numbers[repo], move->from_account, move->to_account);
    }
}

static void run_move(org_run *run, planned_move *planned, naula_refusal *refusal) {
    const naula_org_move *move = planned->move;
    char what[LINE_SIZE];
    int going = 1;
    int is_whole = 1;
    if (planned->create_account) {
        write_text(move, WRITE_CREATE_ACCOUNT, 0, what);
        going = send_one(run, planned, what, WRITE_CREATE_ACCOUNT, 0) == WRITE_SENT;
        planned->create_account = 0;
    }
    if (going && planned->rename_account) {
        write_text(move, WRITE_RENAME_ACCOUNT, 0, what);
        going = send_one(run, planned, what, WRITE_RENAME_ACCOUNT, 0) == WRITE_SENT;
    }
    for (size_t index = 0; going && !planned->rename_account && index < move->repo_count; index++) {
        if (planned->moves_repo[index]) {
            write_text(move, WRITE_TRANSFER, index, what);
            sent_write sent = send_one(run, planned, what, WRITE_TRANSFER, index);
            going = sent != WRITE_ENDED_THE_MOVE;
            is_whole = is_whole && sent == WRITE_SENT;
        }
    }
    if (going && is_whole && journal_finish(run, move, refusal) == NAULA_OK) {
        planned->state = MOVE_DONE;
        return;
    }
    run->report->moves_waiting++;
}

static naula_status tell_write(const org_run *run, const naula_org_move *move, move_write write, size_t repo,
                               naula_refusal *refusal) {
    char what[LINE_SIZE];
    char line[LINE_SIZE + 64];
    write_text(move, write, repo, what);
    snprintf(line, sizeof line, "%s on %s", what, move->provider);
    return run->options->planned(run->options->context, line, refusal);
}

static naula_status tell_move(const org_run *run, const planned_move *planned, naula_refusal *refusal) {
    const naula_org_move *move = planned->move;
    naula_status status = NAULA_OK;
    if (planned->create_account) {
        status = tell_write(run, move, WRITE_CREATE_ACCOUNT, 0, refusal);
    }
    if (status == NAULA_OK && planned->rename_account) {
        status = tell_write(run, move, WRITE_RENAME_ACCOUNT, 0, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && !planned->rename_account && index < move->repo_count; index++) {
        if (planned->moves_repo[index]) {
            status = tell_write(run, move, WRITE_TRANSFER, index, refusal);
        }
    }
    return status;
}

static naula_status tell_planned(const org_run *run, naula_refusal *refusal) {
    const naula_reconcile_options *options = run->options;
    if (options->size < offsetof(naula_reconcile_options, planned) + sizeof options->planned ||
        options->planned == NULL) {
        return NAULA_OK;
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->count; index++) {
        if (run->planned[index].state == MOVE_RUNS) {
            status = tell_move(run, &run->planned[index], refusal);
        }
    }
    return status;
}

static naula_status preflight(org_run *run, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->count; index++) {
        planned_move *planned = &run->planned[index];
        planned->move = &run->options->org_moves[index];
        if (!move_is_shaped(planned->move)) {
            naula_refuse(refusal, "invalid_options", "give every org move its size, provider, accounts and repos",
                         "an org move of %s is smaller than its first shape or names no account", run->org);
            status = NAULA_REFUSED;
        } else if (!still_asked(run, planned->move)) {
            planned->state = MOVE_DONE;
        } else {
            status = plan_move(run, planned, refusal);
        }
    }
    return status;
}

static naula_status check_gates(const org_run *run, naula_refusal *refusal) {
    if (!naula_org_moves_run_here()) {
        return refuse_pending(run, refusal, "and CI never moves an org: only his own machine does");
    }
    if (run->options->literal_consumer_count > 0) {
        naula_refuse(refusal, "literal-consumers",
                     "update the consumers that name these repos by owner and name first, then move the org",
                     "org %s moves %s, which consumers reach by a literal", run->org,
                     run->options->literal_consumers[0]);
        return NAULA_REFUSED;
    }
    for (size_t index = 0; !run->options->signed_change && index < run->options->org_move_count; index++) {
        if (!is_accepted(run, &run->options->org_moves[index])) {
            return refuse_pending(run, refusal, "since no listed key signed it and this run accepted no account");
        }
    }
    return NAULA_OK;
}

static int options_are_shaped(const naula_reconcile_options *options) {
    return options != NULL &&
           options->size >= offsetof(naula_reconcile_options, literal_consumer_count) +
                                sizeof options->literal_consumer_count &&
           (options->org_move_count == 0 || options->org_moves != NULL);
}

static void release_run(org_run *run) {
    for (size_t index = 0; run->planned != NULL && index < run->count; index++) {
        naula_memory_release(run->planned[index].moves_repo);
    }
    naula_memory_release(run->planned);
    cJSON_Delete(run->journal);
}

naula_status naula_reconcile_org_forget(const char *root, const char *org, const naula_reconcile_options *options,
                                        naula_refusal *refusal) {
    if (root == NULL || org == NULL || !options_are_shaped(options)) {
        naula_refuse(refusal, "invalid_options", "give the root, the org and sized options",
                     "naula_reconcile_org_forget was called without what it needs");
        return NAULA_REFUSED;
    }
    naula_reconcile_report report;
    memset(&report, 0, sizeof report);
    report.size = sizeof report;
    org_run run = {NULL, root, org, options, &report, NULL, options->org_move_count, NULL};
    naula_status status = journal_read(&run, refusal);
    if (status == NAULA_OK) {
        status = end_unasked(&run, refusal);
    }
    cJSON_Delete(run.journal);
    return status;
}

naula_status naula_reconcile_org(naula_session *session, const char *root, const char *org,
                                 const naula_reconcile_options *options, naula_reconcile_report *report,
                                 naula_refusal *refusal) {
    if (session == NULL || root == NULL || org == NULL || !options_are_shaped(options) || report == NULL ||
        report->size < offsetof(naula_reconcile_report, moves_waiting) + sizeof report->moves_waiting) {
        naula_refuse(refusal, "invalid_options", "give the session, the root, the org and sized options and report",
                     "naula_reconcile_org was called without what it needs");
        return NAULA_REFUSED;
    }
    report->changed = 0;
    report->failed = 0;
    report->moves_waiting = 0;
    org_run run = {session, root, org, options, report, NULL, options->org_move_count, NULL};
    naula_status status = check_gates(&run, refusal);
    if (status == NAULA_OK && options->dry_run) {
        status = naula_providers_rehearse(session->providers);
    }
    if (!options->dry_run) {
        naula_providers_forget(session->providers);
    }
    if (status == NAULA_OK && !options->dry_run) {
        status = journal_read(&run, refusal);
    }
    if (status == NAULA_OK && !options->dry_run) {
        status = end_unasked(&run, refusal);
    }
    if (status == NAULA_OK) {
        run.planned = naula_memory_allocate((run.count + 1) * sizeof *run.planned);
        status = run.planned == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (status == NAULA_OK) {
        memset(run.planned, 0, (run.count + 1) * sizeof *run.planned);
        status = preflight(&run, refusal);
    }
    if (status == NAULA_OK) {
        status = tell_planned(&run, refusal);
    }
    if (status == NAULA_OK && options->dry_run) {
        run.journal = cJSON_CreateObject();
        status = run.journal != NULL && cJSON_AddArrayToObject(run.journal, "moves") != NULL ? NAULA_OK
                                                                                           : NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; status == NAULA_OK && index < run.count; index++) {
        if (run.planned[index].state == MOVE_RUNS) {
            run_move(&run, &run.planned[index], refusal);
        }
    }
    release_run(&run);
    if (status == NAULA_OK && report->failed > 0) {
        const char *fix = report->first_failure.fix;
        naula_refuse(refusal, "reconcile-incomplete",
                     fix == NULL ? "run naula sync again; it resumes from what the hosts show" : fix,
                     "org %s moved part of the way: %s", org, report->first_failure.detail);
        status = NAULA_REFUSED;
    }
    return status;
}
