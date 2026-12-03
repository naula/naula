#include <stdio.h>
#include <string.h>

#include "disk.h"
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
    const char *suborgs[MOVE_LIMIT];
    size_t count;
    char *consumers[MOVE_LIMIT];
    size_t consumer_count;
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

/** What naula_reconcile_org's callbacks read: the moves this run computed, and where its lines are written. */
typedef struct move_context {
    const struct org_moves *planned;
    FILE *say;
} move_context;

static void print_line(void *opaque, const char *line) {
    const move_context *context = opaque;
    fprintf(context->say, "%s\n", line);
}

static const naula_placement *placement_at(const naula_org_declaration *org, size_t index) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    return placements != NULL && index < count ? &placements[index] : NULL;
}

/** The first entry of `org` on the provider and host `wanted` names: its placement there. */
static int first_entry(const naula_org_declaration *org, const naula_home *wanted, size_t *found) {
    for (size_t index = 0; index < org->account_count; index++) {
        const naula_home *account = &org->accounts[index];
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

/** Every placement of `tip` whose account differs from the applied placement on its provider and host is a move. */
static void plan_level(org_moves *planned, const naula_org_declaration *applied, const naula_org_declaration *tip,
                       const char *suborg) {
    for (size_t index = 0; index < tip->account_count && planned->count < MOVE_LIMIT; index++) {
        const naula_home *to = &tip->accounts[index];
        size_t before = 0;
        size_t first = index;
        if (to->kind != NAULA_HOME_PROVIDER || !first_entry(tip, to, &first) || first != index ||
            !first_entry(applied, to, &before)) {
            continue;
        }
        const naula_home *from = &applied->accounts[before];
        if (same_word(from->account, to->account) || already_planned(planned, from, to)) {
            continue;
        }
        planned->suborgs[planned->count] = suborg;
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
    plan_level(planned, applied, tip, NULL);
    for (size_t index = 0; index < tip->suborg_count; index++) {
        const naula_org_declaration *after = &tip->suborgs[index];
        for (size_t other = 0; other < applied->suborg_count; other++) {
            if (same_word(applied->suborgs[other].name, after->name)) {
                plan_level(planned, &applied->suborgs[other], after, after->name);
            }
        }
    }
}

/** The number of the home `repo` has at the move's provider, host and source account; 0 for none. */
static uint64_t number_at_source(const sync_repo *repo, const naula_org_move *move) {
    if (repo->place.kind == NAULA_HOME_PROVIDER && same_word(repo->place.provider, move->provider) &&
        same_word(repo->place.host, move->host) && repo->place.number != 0) {
        return repo->place.number;
    }
    for (size_t home = 0; repo->resolved && home < repo->resolution.home_count; home++) {
        const naula_place *place = &repo->resolution.homes[home];
        const naula_repository *found = &repo->resolution.repositories[home];
        if (place->kind == NAULA_HOME_PROVIDER && same_word(place->provider, move->provider) &&
            same_word(place->host, move->host) && same_word(found->account, move->from_account)) {
            return found->number;
        }
    }
    return 0;
}

/**
 * Whether the repo numbered `number` at the move's source is the sub-org `suborg`'s by 17d's membership (spec 8.2.1
 * rule 2): an attested own account first, then exactly one `members` list. A contested repo stays the parent's.
 */
static int is_member(const sync_model *model, const naula_org_declaration *tip, const char *suborg,
                     const naula_org_move *move, uint64_t number) {
    const naula_org_declaration *levels[] = {tip};
    naula_org_chain chain = {sizeof chain, levels, 1};
    for (size_t index = 0; model != NULL && index < model->repo_count; index++) {
        const sync_repo *repo = &model->repos[index];
        if (repo->layout.id.kind != NAULA_ID_GIT || number_at_source(repo, move) != number) {
            continue;
        }
        char id[80];
        snprintf(id, sizeof id, "git:%s", repo->layout.id.commit);
        size_t holders = 0;
        for (size_t other = 0; other < model->repo_count; other++) {
            holders += naula_id_compare(&model->repos[other].layout.id, &repo->layout.id) == 0;
        }
        naula_member_query query = {sizeof query, id, repo->layout.homes, repo->layout.home_count, holders > 1};
        naula_membership membership;
        memset(&membership, 0, sizeof membership);
        membership.size = sizeof membership;
        if (naula_org_member_of(&chain, &query, &membership, NULL) == NAULA_OK && membership.suborg != NULL &&
            (membership.findings & NAULA_MEMBER_CONTESTED) == 0 && same_word(membership.suborg->name, suborg)) {
            return 1;
        }
    }
    return 0;
}

/**
 * The repos a move takes: every repo its source account lists, and for a toggle only those the sub-org's membership
 * gives it. A source account that no longer answers (renamed on
 * the website) lists none, and the move is then found done by number.
 */
static naula_status list_sources(cli_context *context, org_moves *planned, const sync_model *model,
                                 const naula_org_declaration *tip) {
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
        size_t kept = 0;
        for (size_t repo = 0; repo < count; repo++) {
            if (move->kind == NAULA_ORG_MOVE_TOGGLE &&
                !is_member(model, tip, planned->suborgs[index], move, listed[repo].number)) {
                continue;
            }
            planned->numbers[index][kept] = listed[repo].number;
            planned->names[index][kept++] = listed[repo].name;
        }
        move->numbers = planned->numbers[index];
        move->names = planned->names[index];
        move->repo_count = kept;
    }
    return NAULA_OK;
}

static int is_workflow_name(const char *name) {
    size_t length = strlen(name);
    return (length > 4 && strcmp(name + length - 4, ".yml") == 0) ||
           (length > 5 && strcmp(name + length - 5, ".yaml") == 0);
}

/** Whether the checkout at `path` holds a `workflow_call` workflow, which callers reach by owner and name (spec 7.5). */
static int holds_reusable_workflow(const char *path) {
    char *folder = cli_format("%s/.github/workflows", path);
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    int found = 0;
    if (folder != NULL && disk_names(folder, &names, &count, &error) == NAULA_OK) {
        for (size_t index = 0; !found && index < count; index++) {
            char *file = is_workflow_name(names[index]) ? cli_join(folder, names[index]) : NULL;
            uint8_t *bytes = NULL;
            size_t length = 0;
            if (file != NULL && cli_read_file(file, &bytes, &length, NULL) == NAULA_OK) {
                char *text = naula_memory_allocate(length + 1);
                if (text != NULL) {
                    memcpy(text, bytes, length);
                    text[length] = '\0';
                    found = strstr(text, "workflow_call") != NULL;
                }
                naula_memory_release(text);
            }
            naula_memory_release(bytes);
            naula_memory_release(file);
        }
        disk_names_release(names, count);
    }
    naula_memory_release(folder);
    return found;
}

static const char *checkout_of(const sync_model *model, const naula_id *id) {
    for (size_t index = 0; index < model->checkout_count; index++) {
        if (naula_id_compare(&model->checkouts[index].id, id) == 0) {
            return model->checkouts[index].path;
        }
    }
    return NULL;
}

/**
 * Every moving repo that consumers reach by a literal, by the rule the per-repo check uses for a rename or transfer:
 * it holds a `workflow_call` workflow. The `github-gradle` coordinates spec 7.5 also names move to registries in the
 * wave, so only `uses:` is read here, from the repo's checkout under the root.
 */
static naula_status find_literal_consumers(org_moves *planned, const sync_model *model) {
    for (size_t index = 0; index < planned->count; index++) {
        const naula_org_move *move = &planned->moves[index];
        for (size_t repo = 0; repo < move->repo_count && planned->consumer_count < MOVE_LIMIT; repo++) {
            for (size_t known = 0; known < model->repo_count; known++) {
                const sync_repo *candidate = &model->repos[known];
                const char *path = number_at_source(candidate, move) == move->numbers[repo]
                                       ? checkout_of(model, &candidate->layout.id)
                                       : NULL;
                if (path != NULL && holds_reusable_workflow(path)) {
                    planned->consumers[planned->consumer_count] =
                        cli_format("%s, which holds a workflow_call workflow callers reach by owner and name",
                                   move->names[repo]);
                    if (planned->consumers[planned->consumer_count++] == NULL) {
                        return NAULA_OUT_OF_MEMORY;
                    }
                    break;
                }
            }
        }
    }
    return NAULA_OK;
}

static void release_moves(org_moves *planned) {
    for (size_t index = 0; index < planned->consumer_count; index++) {
        naula_memory_release(planned->consumers[index]);
    }
    for (size_t index = 0; index < planned->count; index++) {
        naula_repository_list_release(planned->listed[index], planned->listed_count[index]);
        naula_memory_release(planned->numbers[index]);
        naula_memory_release(planned->names[index]);
    }
}

/** The moves were computed from the tip judged this run, so a move is asked for exactly while it is among them. */
static int asked_this_run(void *opaque, const naula_org_move *move) {
    const org_moves *planned = ((const move_context *)opaque)->planned;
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
                             const char *name, org_moves *planned, int signed_change, FILE *say, int *incomplete) {
    move_context callbacks = {planned, say};
    naula_reconcile_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.say = print_line;
    options.context = &callbacks;
    options.dry_run = context->arguments->dry_run;
    options.accepted_accounts = context->arguments->accept_account;
    options.accepted_account_count = context->arguments->accept_account_count;
    options.signed_change = signed_change;
    options.org_moves = planned->moves;
    options.org_move_count = planned->count;
    options.still_asked = asked_this_run;
    options.literal_consumers = (const char *const *)planned->consumers;
    options.literal_consumer_count = planned->consumer_count;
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
        fprintf(say, "note org-move-pending: %s\n", refusal.detail);
    } else if (status != NAULA_OK) {
        *incomplete = 1;
        fprintf(stderr, "naula: org %s: %s: %s\n", name, refusal.code, refusal.detail);
        if (refusal.fix != NULL) {
            fprintf(stderr, "  fix: %s\n", refusal.fix);
        }
    }
    return sync_gate_hold_back(request->gate, declaring_id);
}

naula_status sync_org_moves(cli_context *context, const sync_request *request, FILE *say, int *incomplete) {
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
        sync_model model;
        memset(&model, 0, sizeof model);
        int gathered = 0;
        if (planned.count > 0) {
            naula_refusal unread = cli_fresh_refusal();
            status = sync_gate_view_applied(request->gate, declaring_id, 1);
            gathered = status == NAULA_OK && sync_gather(context, request, &model, &unread) == NAULA_OK;
            sync_gate_view_applied(request->gate, declaring_id, 0);
            if (status != NAULA_OK) {
                sync_model_release(&model);
                release_moves(&planned);
                break;
            }
            if (!gathered) {
                fprintf(say, "note org-move-pending: org %s waits to move, since its repos could not all be read: "
                             "%s: %s\n",
                        applied->name, unread.code, unread.detail);
                sync_model_release(&model);
                release_moves(&planned);
                status = sync_gate_hold_back(request->gate, declaring_id);
                continue;
            }
        }
        if (planned.count > 0) {
            status = list_sources(context, &planned, gathered ? &model : NULL, tip);
        }
        if (status == NAULA_OK && planned.count > 0) {
            status = find_literal_consumers(&planned, &model);
        }
        if (status == NAULA_OK && planned.count > 0) {
            status = move_org(context, request, declaring_id, applied->name, &planned, signed_change, say, incomplete);
        }
        release_moves(&planned);
        sync_model_release(&model);
    }
    return status;
}
