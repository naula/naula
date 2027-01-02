#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

#include "check.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "naula/reconcile.h"
#include "naula/session.h"

#define REPO_LIMIT 8
#define ACCOUNT_LIMIT 8

typedef struct forge_repo {
    uint64_t number;
    char account[64];
    char name[64];
} forge_repo;

typedef struct forge_account {
    char name[64];
    uint32_t role;
} forge_account;

/** One in-memory host: its repos, the accounts it knows beyond those holding a repo, and every write it took. */
static struct {
    forge_repo repos[REPO_LIMIT];
    size_t repo_count;
    forge_account accounts[ACCOUNT_LIMIT];
    size_t account_count;
    int renames_accounts;
    int creates_accounts;
    uint64_t refuse_transfer_once;
    uint64_t moved_by_hand;
    unsigned moved_after_lookup;
    unsigned lookups;
    char log[4096];
} host;

static int asked = 1;

static void reset_host(void) {
    memset(&host, 0, sizeof host);
    host.renames_accounts = 1;
    host.creates_accounts = 1;
    asked = 1;
}

static void add_repo(uint64_t number, const char *account, const char *name) {
    forge_repo *repo = &host.repos[host.repo_count++];
    repo->number = number;
    snprintf(repo->account, sizeof repo->account, "%s", account);
    snprintf(repo->name, sizeof repo->name, "%s", name);
}

static void set_role(const char *account, uint32_t role) {
    for (size_t index = 0; index < host.account_count; index++) {
        if (strcmp(host.accounts[index].name, account) == 0) {
            host.accounts[index].role = role;
            return;
        }
    }
    forge_account *entry = &host.accounts[host.account_count++];
    snprintf(entry->name, sizeof entry->name, "%s", account);
    entry->role = role;
}

static forge_repo *repo_numbered(uint64_t number) {
    for (size_t index = 0; index < host.repo_count; index++) {
        if (host.repos[index].number == number) {
            return &host.repos[index];
        }
    }
    return NULL;
}

static const char *account_of(uint64_t number) {
    const forge_repo *repo = repo_numbered(number);
    return repo == NULL ? "" : repo->account;
}

static void logged(const char *format, const char *one, const char *two) {
    size_t used = strlen(host.log);
    snprintf(host.log + used, sizeof host.log - used, format, one, two);
}

static naula_status refuse(naula_refusal *refusal, const char *code) {
    naula_refuse(refusal, code, "fix", "the forge refused: %s", code);
    return NAULA_REFUSED;
}

static naula_status forge_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    (void)context;
    *supported = NAULA_OP_LOOKUP | NAULA_OP_FIND | NAULA_OP_TRANSFER | NAULA_OP_ACCOUNT_ROLE |
                 (host.renames_accounts ? NAULA_OP_RENAME_ACCOUNT : 0u) |
                 (host.creates_accounts ? NAULA_OP_CREATE_ACCOUNT : 0u);
    *anonymous_lookup = 1;
    return NAULA_OK;
}

/** Somebody moves the repo to a stranger once the lookup of that count is answered, seen by all that is asked after it. */
static void count_lookup(void) {
    if (++host.lookups == host.moved_after_lookup && repo_numbered(host.moved_by_hand) != NULL) {
        snprintf(repo_numbered(host.moved_by_hand)->account, sizeof host.repos[0].account, "stranger");
        logged("by hand %s%s;", repo_numbered(host.moved_by_hand)->name, "");
    }
}

static naula_status forge_lookup(void *context, const char *where, uint64_t number, const char *token,
                                 naula_repository *out, naula_refusal *refusal) {
    (void)context;
    (void)where;
    (void)token;
    const forge_repo *repo = repo_numbered(number);
    if (repo == NULL) {
        refuse(refusal, "not_found");
        return NAULA_NOT_FOUND;
    }
    out->number = number;
    out->account = naula_memory_duplicate_text(repo->account);
    out->name = naula_memory_duplicate_text(repo->name);
    out->default_branch = naula_memory_duplicate_text("main");
    count_lookup();
    return NAULA_OK;
}

static naula_status forge_find(void *context, const char *where, const char *account, const char *name,
                               const char *token, uint64_t *number, naula_refusal *refusal) {
    (void)context;
    (void)where;
    (void)token;
    (void)refusal;
    *number = 0;
    for (size_t index = 0; index < host.repo_count; index++) {
        if (strcmp(host.repos[index].account, account) == 0 && strcmp(host.repos[index].name, name) == 0) {
            *number = host.repos[index].number;
        }
    }
    return NAULA_OK;
}

static naula_status unused_read(void *context, const char *where, uint64_t number, const char *ref, const char *path,
                                const char *token, uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)ref, (void)path, (void)token, (void)bytes, (void)length;
    return refuse(refusal, "unused");
}

static naula_status unused_contains(void *context, const char *where, uint64_t number, const char *ref,
                                    const char *commit, const char *token, int *contained, naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)ref, (void)commit, (void)token, (void)contained;
    return refuse(refusal, "unused");
}

static naula_status unused_commit(void *context, const char *where, uint64_t number, const char *ref,
                                  const char *token, naula_commit *out, naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)ref, (void)token, (void)out;
    return refuse(refusal, "unused");
}

static naula_status unused_list(void *context, const char *where, const char *account, const char *token,
                                naula_repository **out, size_t *count, naula_refusal *refusal) {
    (void)context, (void)where, (void)account, (void)token, (void)out, (void)count;
    return refuse(refusal, "unused");
}

static naula_status unused_index(void *context, const char *where, uint64_t number, const char *tag,
                                 const char *asset, const char *token, naula_release_index *out,
                                 naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)tag, (void)asset, (void)token, (void)out;
    return refuse(refusal, "unused");
}

static naula_status unused_create(void *context, const char *where, const char *account, const char *name,
                                  const naula_metadata *metadata, const char *token, uint64_t *number,
                                  naula_refusal *refusal) {
    (void)context, (void)where, (void)account, (void)name, (void)metadata, (void)token, (void)number;
    return refuse(refusal, "unused");
}

static naula_status unused_rename(void *context, const char *where, uint64_t number, const char *name,
                                  const char *token, naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)name, (void)token;
    return refuse(refusal, "unused");
}

static naula_status forge_transfer(void *context, const char *where, uint64_t number, const char *account,
                                   const char *token, naula_refusal *refusal) {
    (void)context;
    (void)where;
    (void)token;
    forge_repo *repo = repo_numbered(number);
    if (repo == NULL || number == host.refuse_transfer_once) {
        host.refuse_transfer_once = 0;
        return refuse(refusal, "not_permitted");
    }
    snprintf(repo->account, sizeof repo->account, "%s", account);
    logged("transfer %s %s;", repo->name, account);
    return NAULA_OK;
}

static naula_status unused_archive(void *context, const char *where, uint64_t number, const char *token,
                                   naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)token;
    return refuse(refusal, "unused");
}

static naula_status unused_read_metadata(void *context, const char *where, uint64_t number, const char *token,
                                         naula_metadata *out, naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)token, (void)out;
    return refuse(refusal, "unused");
}

static naula_status unused_write_metadata(void *context, const char *where, uint64_t number,
                                          const naula_metadata *wanted, const char *token, uint32_t *applied,
                                          naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)wanted, (void)token, (void)applied;
    return refuse(refusal, "unused");
}

static naula_status unused_read_checks(void *context, const char *where, uint64_t number, const char *commit,
                                       const char *token, naula_check **out, size_t *count, naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)commit, (void)token, (void)out, (void)count;
    return refuse(refusal, "unused");
}

static naula_status unused_rerun(void *context, const char *where, uint64_t number, uint64_t check, const char *token,
                                 naula_refusal *refusal) {
    (void)context, (void)where, (void)number, (void)check, (void)token;
    return refuse(refusal, "unused");
}

static naula_status forge_account_role(void *context, const char *where, const char *account, const char *token,
                                       uint32_t *role, naula_refusal *refusal) {
    (void)context;
    (void)where;
    (void)token;
    (void)refusal;
    for (size_t index = 0; index < host.account_count; index++) {
        if (strcmp(host.accounts[index].name, account) == 0) {
            *role = host.accounts[index].role;
            return NAULA_OK;
        }
    }
    *role = NAULA_ACCOUNT_ABSENT;
    for (size_t index = 0; index < host.repo_count; index++) {
        if (strcmp(host.repos[index].account, account) == 0) {
            *role = NAULA_ACCOUNT_OWNER;
        }
    }
    return NAULA_OK;
}

static naula_status forge_create_account(void *context, const char *where, const char *account, const char *token,
                                         naula_refusal *refusal) {
    (void)context;
    (void)where;
    (void)token;
    (void)refusal;
    set_role(account, NAULA_ACCOUNT_OWNER);
    logged("create-account %s%s;", account, "");
    return NAULA_OK;
}

static naula_status forge_rename_account(void *context, const char *where, const char *account, const char *name,
                                         const char *token, naula_refusal *refusal) {
    (void)context;
    (void)where;
    (void)token;
    (void)refusal;
    for (size_t index = 0; index < host.repo_count; index++) {
        if (strcmp(host.repos[index].account, account) == 0) {
            snprintf(host.repos[index].account, sizeof host.repos[index].account, "%s", name);
        }
    }
    set_role(account, NAULA_ACCOUNT_ABSENT);
    set_role(name, NAULA_ACCOUNT_OWNER);
    logged("rename-account %s %s;", account, name);
    return NAULA_OK;
}

static const naula_provider forge = {
    sizeof(naula_provider), "forge",          NULL,           forge_describe, forge_lookup,         forge_find,
    unused_read,            unused_contains,  unused_commit,  unused_list,    unused_index,         unused_create,
    unused_rename,          forge_transfer,   unused_archive, unused_read_metadata, unused_write_metadata,
    forge_account_role,     forge_create_account, forge_rename_account, unused_read_checks, unused_rerun,
    NULL,                   NULL,             NULL,           NULL,           NULL,                 NULL,
    NULL,                   NULL,
};

static const char *token_for(void *context, const char *provider, const char *where) {
    (void)context;
    (void)provider;
    (void)where;
    return "token";
}

static int still_asked(void *context, const naula_org_move *move) {
    (void)context;
    (void)move;
    return asked;
}

static char said[4096];

static void say(void *context, const char *line) {
    (void)context;
    size_t used = strlen(said);
    snprintf(said + used, sizeof said - used, "%s\n", line);
}

static char root[1024];

static void make_root(const char *name) {
    snprintf(root, sizeof root, "%s/reconcile_org", NAULA_TEST_SCRATCH);
#ifdef _WIN32
    _mkdir(root);
    snprintf(root, sizeof root, "%s/reconcile_org/%s", NAULA_TEST_SCRATCH, name);
    _mkdir(root);
#else
    mkdir(root, 0700);
    snprintf(root, sizeof root, "%s/reconcile_org/%s", NAULA_TEST_SCRATCH, name);
    mkdir(root, 0700);
#endif
    char journal[1200];
    snprintf(journal, sizeof journal, "%s/.naula-journal/org-move-spisor.json", root);
    remove(journal);
}

static const uint64_t numbers[] = {11, 12, 13};
static const char *const names[] = {"library", "docs", "runtime"};

static naula_org_move move_of(int kind, const char *from, const char *to, size_t count) {
    naula_org_move move;
    memset(&move, 0, sizeof move);
    move.size = sizeof move;
    move.provider = "forge";
    move.from_account = from;
    move.to_account = to;
    move.kind = kind;
    move.numbers = numbers;
    move.names = names;
    move.repo_count = count;
    return move;
}

static void add_org_repos(const char *account, size_t count) {
    for (size_t index = 0; index < count; index++) {
        add_repo(numbers[index], account, names[index]);
    }
}

typedef struct org_call {
    naula_reconcile_options options;
    naula_reconcile_report report;
    naula_refusal refusal;
} org_call;

static void prepare(org_call *call, const naula_org_move *moves, size_t count) {
    memset(call, 0, sizeof *call);
    call->options.size = sizeof call->options;
    call->options.say = say;
    call->options.org_moves = moves;
    call->options.org_move_count = count;
    call->options.signed_change = 1;
    call->options.still_asked = still_asked;
    call->report.size = sizeof call->report;
    call->refusal.size = sizeof call->refusal;
    said[0] = '\0';
}

static naula_status run_org(org_call *call) {
    naula_providers *providers = NULL;
    naula_session *session = NULL;
    naula_session_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.token_for = token_for;
    CHECK(naula_providers_open(&providers) == NAULA_OK);
    CHECK(naula_providers_register(providers, &forge, NULL) == NAULA_OK);
    options.providers = providers;
    CHECK(naula_session_open(&options, &session, NULL) == NAULA_OK);
    naula_status status = naula_reconcile_org(session, root, "spisor", &call->options, &call->report, &call->refusal);
    naula_session_close(session);
    naula_providers_close(providers);
    return status;
}

static void set_variable(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (value[0] == '\0') {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}

static void set_ci(const char *value) {
    set_variable("CI", value);
}

static void rename_renames_the_account_where_supported(void) {
    reset_host();
    make_root("rename_renames");
    add_org_repos("spisor", 3);
    naula_org_move move = move_of(NAULA_ORG_MOVE_RENAME, "spisor", "weivel", 3);
    org_call call;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    check_text(host.log, "rename-account spisor weivel;", "only the account is renamed");
    CHECK(call.report.moves_waiting == 0 && call.report.changed == 1);
    CHECK(strcmp(account_of(12), "weivel") == 0);
}

static void rename_transfers_every_repo_when_chosen(void) {
    reset_host();
    make_root("rename_transfers");
    add_org_repos("spisor", 3);
    naula_org_move move = move_of(NAULA_ORG_MOVE_TRANSFER, "spisor", "weivel", 3);
    org_call call;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    check_text(host.log,
               "create-account weivel;transfer library weivel;transfer docs weivel;transfer runtime weivel;",
               "the account is made, then every repo moves");
    CHECK(call.report.moves_waiting == 0);
}

static void rename_refuses_a_taken_account_name_before_anything(void) {
    reset_host();
    make_root("rename_taken");
    add_org_repos("spisor", 3);
    set_role("weivel", NAULA_ACCOUNT_NONE);
    naula_org_move moves[] = {move_of(NAULA_ORG_MOVE_RENAME, "spisor", "weivel", 3)};
    org_call call;
    prepare(&call, moves, 1);
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "account-name-taken", "a rename onto a taken name");
    set_role("weivel", NAULA_ACCOUNT_OWNER);
    prepare(&call, moves, 1);
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "account-name-taken", "a rename onto an account that exists, even his");
    check_text(host.log, "", "nothing is written");
}

static void rename_refuses_while_a_literal_consumer_exists(void) {
    reset_host();
    make_root("rename_literal");
    add_org_repos("spisor", 3);
    naula_org_move move = move_of(NAULA_ORG_MOVE_RENAME, "spisor", "weivel", 3);
    const char *const consumers[] = {"workflows"};
    org_call call;
    prepare(&call, &move, 1);
    call.options.literal_consumers = consumers;
    call.options.literal_consumer_count = 1;
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "literal-consumers", "a literal consumer refuses");
    CHECK(strstr(call.refusal.detail, "workflows") != NULL);
    check_text(host.log, "", "nothing is written");
}

static void rename_never_runs_in_ci_or_from_a_fetch(void) {
    reset_host();
    make_root("rename_ci");
    add_org_repos("spisor", 3);
    naula_org_move move = move_of(NAULA_ORG_MOVE_TRANSFER, "spisor", "weivel", 3);
    org_call call;
    prepare(&call, &move, 1);
    set_ci("true");
    CHECK(run_org(&call) == NAULA_REFUSED);
    set_ci("");
    check_text(call.refusal.code, "org-move-pending", "CI only reports the move");
    CHECK(strstr(call.refusal.detail, "spisor") != NULL && strstr(call.refusal.detail, "weivel") != NULL);
    check_text(host.log, "", "nothing is written in CI, even signed");
}

static void rename_needs_acceptance_naming_the_account_in_that_run(void) {
    reset_host();
    make_root("rename_acceptance");
    add_org_repos("spisor", 3);
    naula_org_move move = move_of(NAULA_ORG_MOVE_RENAME, "spisor", "weivel", 3);
    const char *const old_name[] = {"forge:spisor"};
    const char *const new_name[] = {"forge:weivel"};
    org_call call;
    prepare(&call, &move, 1);
    call.options.signed_change = 0;
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "org-move-pending", "unsigned and unaccepted");
    call.options.accepted_accounts = old_name;
    call.options.accepted_account_count = 1;
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "org-move-pending", "accepting the old account is not accepting the move");
    check_text(host.log, "", "nothing is written before acceptance");
    call.options.accepted_accounts = new_name;
    CHECK(run_org(&call) == NAULA_OK);
    check_text(host.log, "rename-account spisor weivel;", "accepted by the account it renames to");
}

static char heard[1024];

/** Hears every planned write, and refuses the one that moves docs. */
static naula_status refuse_docs(void *context, const char *write, naula_refusal *refusal) {
    (void)context;
    size_t length = strlen(heard);
    snprintf(heard + length, sizeof heard - length, "%s;", write);
    if (strstr(write, "docs") == NULL) {
        return NAULA_OK;
    }
    naula_refuse(refusal, "not-this-one", "ask for another", "docs stays");
    return NAULA_REFUSED;
}

static void every_write_is_heard_before_the_first_and_may_be_refused(void) {
    reset_host();
    make_root("writes_heard");
    add_org_repos("spisor", 3);
    naula_org_move move = move_of(NAULA_ORG_MOVE_TRANSFER, "spisor", "weivel", 3);
    org_call call;
    prepare(&call, &move, 1);
    call.options.planned = refuse_docs;
    heard[0] = '\0';
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "not-this-one", "the refusal of the one who heard");
    check_text(heard,
               "created account weivel on forge;transferred library (11) from spisor to weivel on forge;"
               "transferred docs (12) from spisor to weivel on forge;",
               "the lines a real run says");
    check_text(host.log, "", "nothing was sent, not even what was heard before");
}

static void transfer_preflights_every_repo_before_the_first_write(void) {
    reset_host();
    make_root("transfer_preflight");
    add_org_repos("spisor", 2);
    add_repo(13, "forebay", "runtime");
    add_repo(99, "weivel", "runtime");
    naula_org_move moves[] = {move_of(NAULA_ORG_MOVE_TRANSFER, "spisor", "weivel", 2),
                              move_of(NAULA_ORG_MOVE_TRANSFER, "forebay", "weivel", 3)};
    moves[1].numbers = numbers + 2;
    moves[1].names = names + 2;
    moves[1].repo_count = 1;
    org_call call;
    prepare(&call, moves, 2);
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "name-taken", "the second move's repo name is another repo's there");
    check_text(host.log, "", "the first move sent nothing either");
    CHECK(strcmp(account_of(11), "spisor") == 0);
}

static void transfer_resumes_after_a_refusal_halfway_and_changes_nothing_that_matches(void) {
    reset_host();
    make_root("transfer_resumes");
    add_org_repos("spisor", 3);
    set_role("weivel", NAULA_ACCOUNT_OWNER);
    host.refuse_transfer_once = 12;
    naula_org_move move = move_of(NAULA_ORG_MOVE_TRANSFER, "spisor", "weivel", 3);
    org_call call;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "reconcile-incomplete", "a refusal halfway");
    check_text(host.log, "transfer library weivel;", "the repo before the refusal moved and the rest stayed");
    CHECK(strcmp(account_of(13), "spisor") == 0 && call.report.moves_waiting == 1);
    host.log[0] = '\0';
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    check_text(host.log, "transfer docs weivel;transfer runtime weivel;", "the next run moves only what is left");
    CHECK(call.report.moves_waiting == 0);
    host.log[0] = '\0';
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    check_text(host.log, "", "a converged org changes nothing");
}

static void transfer_never_targets_an_account_the_person_does_not_own(void) {
    reset_host();
    make_root("transfer_unowned");
    add_org_repos("spisor", 3);
    set_role("weivel", NAULA_ACCOUNT_MEMBER);
    naula_org_move move = move_of(NAULA_ORG_MOVE_TRANSFER, "spisor", "weivel", 3);
    org_call call;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "account-name-taken", "a member's account is not his to fill");
    check_text(host.log, "", "nothing moves into it");
}

static void unsupported_rename_is_reported_and_the_next_sync_follows_by_number(void) {
    reset_host();
    make_root("rename_unsupported");
    add_org_repos("spisor", 3);
    host.renames_accounts = 0;
    naula_org_move move = move_of(NAULA_ORG_MOVE_RENAME, "spisor", "weivel", 3);
    org_call call;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    CHECK(strstr(said, "account-rename-unsupported") != NULL && call.report.moves_waiting == 1);
    check_text(host.log, "", "nothing is written");
    for (size_t index = 0; index < host.repo_count; index++) {
        snprintf(host.repos[index].account, sizeof host.repos[index].account, "weivel");
    }
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    CHECK(call.report.moves_waiting == 0 && call.report.changed == 0);
    check_text(host.log, "", "renamed on the website, every repo is found there by number");
}

static void a_journalled_move_stops_when_the_true_tip_no_longer_asks_for_it(void) {
    reset_host();
    make_root("journal_stops");
    add_org_repos("spisor", 3);
    set_role("weivel", NAULA_ACCOUNT_OWNER);
    host.refuse_transfer_once = 12;
    naula_org_move move = move_of(NAULA_ORG_MOVE_TRANSFER, "spisor", "weivel", 3);
    org_call call;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_REFUSED);
    host.log[0] = '\0';
    asked = 0;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    check_text(host.log, "", "a move the tip no longer asks for is not resumed");
    CHECK(strstr(said, "ended") != NULL);
    CHECK(strcmp(account_of(11), "weivel") == 0 && strcmp(account_of(12), "spisor") == 0);
    char journal[1200];
    snprintf(journal, sizeof journal, "%s/.naula-journal/org-move-spisor.json", root);
    FILE *file = fopen(journal, "rb");
    char text[512] = "";
    if (file != NULL) {
        size_t length = fread(text, 1, sizeof text - 1, file);
        text[length] = '\0';
        fclose(file);
    }
    CHECK(strstr(text, "weivel") == NULL);
}

static void toggle_off_moves_every_repo_into_the_own_account_once_allowed(void) {
    reset_host();
    make_root("toggle_moves");
    add_org_repos("spisor", 3);
    set_role("forebay", NAULA_ACCOUNT_OWNER);
    naula_org_move move = move_of(NAULA_ORG_MOVE_TOGGLE, "spisor", "forebay", 2);
    const char *const accepted[] = {"forge:forebay"};
    org_call call;
    prepare(&call, &move, 1);
    call.options.signed_change = 0;
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(call.refusal.code, "org-move-pending", "a toggle neither signed nor accepted waits");
    check_text(host.log, "", "nothing moves before it is allowed");
    call.options.accepted_accounts = accepted;
    call.options.accepted_account_count = 1;
    CHECK(run_org(&call) == NAULA_OK);
    check_text(host.log, "transfer library forebay;transfer docs forebay;", "the sub-org's repos move, alone");
    CHECK(strcmp(account_of(13), "spisor") == 0);
}

static void toggle_waits_with_a_note_while_the_own_account_is_missing_or_not_owned(void) {
    reset_host();
    make_root("toggle_waits");
    add_org_repos("spisor", 3);
    host.creates_accounts = 0;
    naula_org_move move = move_of(NAULA_ORG_MOVE_TOGGLE, "spisor", "forebay", 2);
    org_call call;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    CHECK(strstr(said, "own-account-unavailable") != NULL && call.report.moves_waiting == 1);
    set_role("forebay", NAULA_ACCOUNT_NONE);
    host.creates_accounts = 1;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    CHECK(strstr(said, "own-account-unavailable") != NULL && call.report.moves_waiting == 1);
    check_text(host.log, "", "no repo moves into a missing account or someone else's");
}

static void toggle_never_runs_from_ci(void) {
    reset_host();
    make_root("toggle_ci");
    add_org_repos("spisor", 3);
    set_role("forebay", NAULA_ACCOUNT_OWNER);
    naula_org_move move = move_of(NAULA_ORG_MOVE_TOGGLE, "spisor", "forebay", 2);
    org_call call;
    prepare(&call, &move, 1);
    set_ci("true");
    CHECK(run_org(&call) == NAULA_REFUSED);
    set_ci("");
    check_text(call.refusal.code, "org-move-pending", "CI only reports a toggle");
    check_text(host.log, "", "CI moves nothing");
}

static void toggle_resumes_after_a_refusal_halfway(void) {
    reset_host();
    make_root("toggle_resumes");
    add_org_repos("spisor", 3);
    host.creates_accounts = 1;
    host.refuse_transfer_once = 12;
    naula_org_move move = move_of(NAULA_ORG_MOVE_TOGGLE, "spisor", "forebay", 3);
    org_call call;
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_REFUSED);
    check_text(host.log, "create-account forebay;transfer library forebay;", "created, then moved to the refusal");
    host.log[0] = '\0';
    prepare(&call, &move, 1);
    CHECK(run_org(&call) == NAULA_OK);
    check_text(host.log, "transfer docs forebay;transfer runtime forebay;", "resumed without creating again");
}

/** Moves the org while somebody moves its docs away after the lookup numbered `at`; answers whether it came to that. */
static int move_org_while_docs_leave(int kind, unsigned at, org_call *call) {
    reset_host();
    make_root("docs_leave");
    add_org_repos("spisor", 3);
    host.moved_by_hand = 12;
    host.moved_after_lookup = at;
    naula_org_move move = move_of(kind, "spisor", "weivel", 3);
    prepare(call, &move, 1);
    run_org(call);
    return host.lookups >= at;
}

/** The one lookup after which the repo may still be moved is its own last one, right before its transfer. */
static void an_org_move_leaves_a_repo_that_moved_meanwhile(void) {
    org_call call;
    unsigned left = 0;
    for (unsigned at = 1; move_org_while_docs_leave(NAULA_ORG_MOVE_TRANSFER, at, &call); at++) {
        const char *moved = strstr(host.log, "by hand docs");
        int was_sent = moved != NULL && strstr(moved, "transfer docs weivel") != NULL;
        left += !was_sent && call.report.failed == 1 && call.report.moves_waiting == 1 &&
                strstr(host.log, "transfer library weivel") != NULL && strstr(host.log, "transfer runtime weivel") != NULL &&
                strcmp(call.report.first_failure.code, "repo-elsewhere") == 0 &&
                strstr(said, "refused transferred docs (12)") != NULL;
        CHECK(!was_sent || at == 5);
    }
    CHECK(left == 3);
}

static void an_account_a_repo_left_meanwhile_is_not_renamed(void) {
    org_call call;
    CHECK(move_org_while_docs_leave(NAULA_ORG_MOVE_RENAME, 3, &call));
    check_text(host.log, "by hand docs;", "the account keeps its name");
    CHECK(call.report.failed == 1 && call.report.moves_waiting == 1);
    check_text(call.report.first_failure.code, "repo-elsewhere", "the repo that left is why");
}

static void provider_account_calls_are_offered_by_size(void) {
    naula_provider first = forge;
    first.size = (uint32_t)(offsetof(naula_provider, write_metadata) + sizeof first.write_metadata);
    CHECK(!naula_provider_offers_accounts(&first));
    CHECK(naula_provider_offers_accounts(&forge));
    naula_provider missing = forge;
    missing.word = "missing";
    missing.rename_account = NULL;
    naula_providers *providers = NULL;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    CHECK(naula_providers_open(&providers) == NAULA_OK);
    CHECK(naula_providers_register(providers, &missing, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "invalid_provider", "an account call left NULL");
    naula_providers_close(providers);
}

int main(void) {
    naula_json_use_allocator();
    set_ci("");
    set_variable("GITHUB_ACTIONS", "");
    rename_renames_the_account_where_supported();
    rename_transfers_every_repo_when_chosen();
    rename_refuses_a_taken_account_name_before_anything();
    rename_refuses_while_a_literal_consumer_exists();
    rename_never_runs_in_ci_or_from_a_fetch();
    rename_needs_acceptance_naming_the_account_in_that_run();
    every_write_is_heard_before_the_first_and_may_be_refused();
    transfer_preflights_every_repo_before_the_first_write();
    transfer_resumes_after_a_refusal_halfway_and_changes_nothing_that_matches();
    transfer_never_targets_an_account_the_person_does_not_own();
    unsupported_rename_is_reported_and_the_next_sync_follows_by_number();
    a_journalled_move_stops_when_the_true_tip_no_longer_asks_for_it();
    toggle_off_moves_every_repo_into_the_own_account_once_allowed();
    toggle_waits_with_a_note_while_the_own_account_is_missing_or_not_owned();
    toggle_never_runs_from_ci();
    toggle_resumes_after_a_refusal_halfway();
    an_org_move_leaves_a_repo_that_moved_meanwhile();
    an_account_a_repo_left_meanwhile_is_not_renamed();
    provider_account_calls_are_offered_by_size();
    return check_summary("reconcile_org_test");
}
