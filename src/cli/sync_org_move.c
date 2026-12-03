#include <stdio.h>
#include <string.h>

#include "naula/memory.h"
#include "naula/org.h"
#include "naula/reconcile.h"
#include "sync_internal.h"

#define MOVE_LIMIT 32

/** The moves one org change asks for, each owning the repos it lists at its source account. */
typedef struct org_moves {
    naula_org_move moves[MOVE_LIMIT];
    naula_repository *listed[MOVE_LIMIT];
    size_t listed_count[MOVE_LIMIT];
    uint64_t *numbers[MOVE_LIMIT];
    const char **names[MOVE_LIMIT];
    size_t count;
} org_moves;

static int same_word(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        char one = (*left >= 'A' && *left <= 'Z') ? (char)(*left + 32) : *left;
        char other = (*right >= 'A' && *right <= 'Z') ? (char)(*right + 32) : *right;
        if (one != other) {
            return 0;
        }
    }
    return *left == *right;
}

static void print_line(void *context, const char *line) {
    (void)context;
    printf("%s\n", line);
}

static const naula_placement *placement_at(const naula_org_declaration *org, size_t index) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    return placements != NULL && index < count ? &placements[index] : NULL;
}

/** The applied placement on the provider and host of the tip's `index`th, the first per provider and host. */
static int applied_index(const naula_org_declaration *applied, const naula_home *wanted, size_t *found) {
    for (size_t index = 0; index < applied->account_count; index++) {
        const naula_home *account = &applied->accounts[index];
        if (account->kind == NAULA_HOME_PROVIDER && same_word(account->provider, wanted->provider) &&
            same_word(account->host, wanted->host)) {
            *found = index;
            return 1;
        }
    }
    return 0;
}

static int already_planned(const org_moves *planned, const naula_home *from, const naula_home *to) {
    for (size_t index = 0; index < planned->count; index++) {
        const naula_org_move *move = &planned->moves[index];
        if (same_word(move->provider, to->provider) && same_word(move->host, to->host) &&
            same_word(move->from_account, from->account) && same_word(move->to_account, to->account)) {
            return 1;
        }
    }
    return 0;
}

static int kind_of(const naula_placement *before, const naula_placement *after) {
    if (before != NULL && after != NULL && before->in_parent != after->in_parent) {
        return NAULA_ORG_MOVE_TOGGLE;
    }
    return after != NULL && after->rename == NAULA_PLACEMENT_RENAME_TRANSFER ? NAULA_ORG_MOVE_TRANSFER
                                                                             : NAULA_ORG_MOVE_RENAME;
}

/** Every placement of `tip` whose account differs from the applied one on its provider and host is one move. */
static void plan_level(org_moves *planned, const naula_org_declaration *applied, const naula_org_declaration *tip) {
    for (size_t index = 0; index < tip->account_count && planned->count < MOVE_LIMIT; index++) {
        const naula_home *to = &tip->accounts[index];
        size_t before = 0;
        if (to->kind != NAULA_HOME_PROVIDER || !applied_index(applied, to, &before)) {
            continue;
        }
        const naula_home *from = &applied->accounts[before];
        if (same_word(from->account, to->account) || already_planned(planned, from, to)) {
            continue;
        }
        naula_org_move *move = &planned->moves[planned->count++];
        memset(move, 0, sizeof *move);
        move->size = sizeof *move;
        move->provider = to->provider;
        move->host = to->host;
        move->from_account = from->account;
        move->to_account = to->account;
        move->kind = kind_of(placement_at(applied, before), placement_at(tip, index));
    }
}

static void plan_org(org_moves *planned, const naula_org_declaration *applied, const naula_org_declaration *tip) {
    plan_level(planned, applied, tip);
    for (size_t index = 0; index < tip->suborg_count; index++) {
        const naula_org_declaration *after = &tip->suborgs[index];
        for (size_t other = 0; other < applied->suborg_count; other++) {
            if (same_word(applied->suborgs[other].name, after->name)) {
                plan_level(planned, &applied->suborgs[other], after);
            }
        }
    }
}

/**
 * The repos a move takes: every repo its source account lists. A source account that no longer answers (renamed on
 * the website) lists none, and the move is then found done by number.
 */
static naula_status list_sources(cli_context *context, org_moves *planned) {
    for (size_t index = 0; index < planned->count; index++) {
        naula_org_move *move = &planned->moves[index];
        const naula_provider *provider = naula_providers_find(context->providers, move->provider, NULL);
        const char *token = cli_credentials_token(context->credentials, move->provider, move->host);
        naula_repository *listed = NULL;
        size_t count = 0;
        if (provider != NULL &&
            provider->list_repos(provider->context, move->host, move->from_account, token, &listed, &count, NULL) !=
                NAULA_OK) {
            listed = NULL;
            count = 0;
        }
        planned->listed[index] = listed;
        planned->listed_count[index] = count;
        planned->numbers[index] = naula_memory_allocate((count + 1) * sizeof(uint64_t));
        planned->names[index] = naula_memory_allocate((count + 1) * sizeof(const char *));
        if (planned->numbers[index] == NULL || planned->names[index] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        for (size_t repo = 0; repo < count; repo++) {
            planned->numbers[index][repo] = listed[repo].number;
            planned->names[index][repo] = listed[repo].name;
        }
        move->numbers = planned->numbers[index];
        move->names = planned->names[index];
        move->repo_count = count;
    }
    return NAULA_OK;
}

static void release_moves(org_moves *planned) {
    for (size_t index = 0; index < planned->count; index++) {
        naula_repository_list_release(planned->listed[index], planned->listed_count[index]);
        naula_memory_release(planned->numbers[index]);
        naula_memory_release(planned->names[index]);
    }
}

/** The moves were computed from the tip judged this run, so a move is asked for exactly while it is among them. */
static int asked_this_run(void *opaque, const naula_org_move *move) {
    const org_moves *planned = opaque;
    for (size_t index = 0; index < planned->count; index++) {
        const naula_org_move *wanted = &planned->moves[index];
        if (same_word(wanted->provider, move->provider) && same_word(wanted->host, move->host) &&
            same_word(wanted->from_account, move->from_account) && same_word(wanted->to_account, move->to_account)) {
            return 1;
        }
    }
    return 0;
}

static naula_status move_org(cli_context *context, const sync_request *request, const char *declaring_id,
                             const char *name, org_moves *planned, int signed_change, int *incomplete) {
    naula_reconcile_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.say = print_line;
    options.context = planned;
    options.dry_run = context->arguments->dry_run;
    options.accepted_accounts = context->arguments->accept_account;
    options.accepted_account_count = context->arguments->accept_account_count;
    options.signed_change = signed_change;
    options.org_moves = planned->moves;
    options.org_move_count = planned->count;
    options.still_asked = asked_this_run;
    naula_reconcile_report report;
    memset(&report, 0, sizeof report);
    report.size = sizeof report;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = naula_reconcile_org(context->session, request->root, name, &options, &report, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status == NAULA_OK && report.moves_waiting == 0) {
        return NAULA_OK;
    }
    if (status != NAULA_OK && strcmp(refusal.code, "org-move-pending") == 0) {
        printf("note org-move-pending: %s\n", refusal.detail);
    } else if (status != NAULA_OK) {
        *incomplete = 1;
        fprintf(stderr, "naula: org %s: %s: %s\n", name, refusal.code, refusal.detail);
        if (refusal.fix != NULL) {
            fprintf(stderr, "  fix: %s\n", refusal.fix);
        }
    }
    return sync_gate_hold_back(request->gate, declaring_id);
}

naula_status sync_org_moves(cli_context *context, const sync_request *request, int *incomplete) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < sync_gate_org_count(request->gate); index++) {
        const char *declaring_id = NULL;
        const naula_org_declaration *applied = NULL;
        const naula_org_declaration *tip = NULL;
        int signed_change = 0;
        if (!sync_gate_moving(request->gate, index, &declaring_id, &applied, &tip, &signed_change)) {
            continue;
        }
        org_moves planned;
        memset(&planned, 0, sizeof planned);
        plan_org(&planned, applied, tip);
        if (planned.count > 0) {
            status = list_sources(context, &planned);
        }
        if (status == NAULA_OK && planned.count > 0) {
            status = move_org(context, request, declaring_id, applied->name, &planned, signed_change, incomplete);
        }
        release_moves(&planned);
    }
    return status;
}
