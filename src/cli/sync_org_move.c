#include <stdio.h>
#include <string.h>

#include "disk.h"
#include "layout_internal.h"
#include "naula/memory.h"
#include "naula/org.h"
#include "naula/reconcile.h"
#include "resolve_internal.h"
#include "sync_internal.h"
#include "sync_shown.h"

#define MOVE_LIMIT 32
#define READ_FOLDER "org-move-read"

/**
 * The moves one org change asks for, each owning the repos it lists at its source account. `overflowed` says the
 * change asks for more than MOVE_LIMIT moves, which no run carries, and `may_lack` that a source's listing may hide
 * repos the move would take too.
 */
typedef struct org_moves {
    naula_org_move moves[MOVE_LIMIT];
    naula_repository *listed[MOVE_LIMIT];
    size_t listed_count[MOVE_LIMIT];
    uint64_t *numbers[MOVE_LIMIT];
    const char **names[MOVE_LIMIT];
    const char *suborgs[MOVE_LIMIT];
    int may_lack[MOVE_LIMIT];
    size_t count;
    int overflowed;
    char *consumer;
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

/** What naula_reconcile_org's callbacks read: the moves this run computed, where its lines go, and the run's context. */
typedef struct move_context {
    const struct org_moves *planned;
    FILE *say;
    cli_context *run;
} move_context;

static void print_line(void *opaque, const char *line) {
    const move_context *context = opaque;
    cli_print_plain_lines_format(context->say, "%s\n", line);
}

static naula_status hear_write(void *opaque, const char *line, naula_refusal *refusal) {
    const move_context *context = opaque;
    return sync_shown_hear_write(context->run, line, refusal);
}

static const naula_placement *placement_at(const naula_org_declaration *org, size_t index) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    return placements != NULL && index < count ? &placements[index] : NULL;
}

static int is_on_host(const naula_home *account, const naula_home *wanted) {
    return account->kind == NAULA_HOME_PROVIDER && same_word(account->provider, wanted->provider) &&
           same_word(account->host, wanted->host);
}

static int lists_account(const naula_org_declaration *org, const naula_home *wanted) {
    for (size_t index = 0; index < org->account_count; index++) {
        if (is_on_host(&org->accounts[index], wanted) && same_word(org->accounts[index].account, wanted->account)) {
            return 1;
        }
    }
    return 0;
}

/** Whether entry `index` of `org` names an account on its provider and host that `other` does not list. */
static int is_unmatched(const naula_org_declaration *org, size_t index, const naula_org_declaration *other) {
    return org->accounts[index].kind == NAULA_HOME_PROVIDER && !lists_account(other, &org->accounts[index]);
}

/** How many unmatched entries of `org` before `index` are on the provider and host entry `index` names. */
static size_t unmatched_rank(const naula_org_declaration *org, size_t index, const naula_org_declaration *other) {
    size_t rank = 0;
    for (size_t earlier = 0; earlier < index; earlier++) {
        rank += is_unmatched(org, earlier, other) && is_on_host(&org->accounts[earlier], &org->accounts[index]);
    }
    return rank;
}

/** The unmatched entry of `org` that is the `rank`th on the provider and host `wanted` names. */
static int unmatched_ranked(const naula_org_declaration *org, const naula_org_declaration *other,
                            const naula_home *wanted, size_t rank, size_t *found) {
    for (size_t index = 0; index < org->account_count; index++) {
        if (is_unmatched(org, index, other) && is_on_host(&org->accounts[index], wanted) && rank-- == 0) {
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

/**
 * Every account entry of `tip` the applied state does not list moves from the applied entry it replaces: the applied
 * entry, on the same provider and host, that `tip` no longer lists, taken in order. So the second account of an org
 * on one host is renamed or transferred like the first, and an account only added moves nothing.
 */
static void plan_level(org_moves *planned, const naula_org_declaration *applied, const naula_org_declaration *tip,
                       const char *suborg) {
    for (size_t index = 0; index < tip->account_count; index++) {
        const naula_home *to = &tip->accounts[index];
        size_t before = 0;
        if (!is_unmatched(tip, index, applied) ||
            !unmatched_ranked(applied, tip, to, unmatched_rank(tip, index, applied), &before)) {
            continue;
        }
        const naula_home *from = &applied->accounts[before];
        if (same_word(from->account, to->account) || already_planned(planned, from, to)) {
            continue;
        }
        if (planned->count == MOVE_LIMIT) {
            planned->overflowed = 1;
            return;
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

static naula_home source_of(const naula_org_move *move) {
    naula_home source;
    memset(&source, 0, sizeof source);
    source.size = sizeof source;
    source.kind = NAULA_HOME_PROVIDER;
    source.provider = (char *)move->provider;
    source.host = (char *)move->host;
    source.account = (char *)move->from_account;
    return source;
}

/**
 * Every repo the move's source account lists. A source account that no longer exists, as after a rename on the website,
 * lists none, and the move is then found done by number; one the host does not answer for refuses `home-unheard`, so a
 * move is never found done from a listing that failed. A provider the session lacks lists none, and the move waits for
 * it. `may_lack` receives whether the listing may hide repos.
 */
static naula_status list_source(cli_context *context, const naula_org_move *move, naula_repository **listed,
                                size_t *count, int *may_lack, naula_refusal *refusal) {
    *listed = NULL;
    *count = 0;
    *may_lack = 0;
    const naula_provider *provider = naula_providers_find(context->providers, move->provider, NULL);
    if (provider == NULL) {
        return NAULA_OK;
    }
    const naula_home source = source_of(move);
    const char *token = cli_credentials_token(context->credentials, move->provider, move->host);
    naula_refusal heard = cli_fresh_refusal();
    naula_status listing =
        provider->list_repos(provider->context, move->host, move->from_account, token, listed, count, &heard);
    if (listing == NAULA_OUT_OF_MEMORY) {
        return listing;
    }
    cli_listing_doubt doubt = CLI_LISTING_WHOLE;
    naula_refusal unheard = cli_fresh_refusal();
    naula_status status = NAULA_OK;
    if (listing == NAULA_OK) {
        status = cli_listing_doubt_of(context, &source, &doubt, &unheard);
    } else {
        *listed = NULL;
        *count = 0;
    }
    int is_gone = 0;
    if (status == NAULA_OK && *count == 0 && (listing != NAULA_OK || doubt != CLI_LISTING_WHOLE)) {
        status = cli_account_is_absent(context, &source, &is_gone);
    }
    *may_lack = doubt != CLI_LISTING_WHOLE && !is_gone;
    if (status != NAULA_OK || listing == NAULA_OK || is_gone) {
        return status;
    }
    naula_refuse(refusal, "home-unheard", "run naula sync again once the host answers",
                 "%s could not list the repos of %s that the move to %s takes: %s: %s", move->provider,
                 move->from_account, move->to_account, heard.code, heard.detail);
    return NAULA_REFUSED;
}

static int may_lack_any(const org_moves *planned) {
    int lacks = 0;
    for (size_t index = 0; index < planned->count; index++) {
        lacks |= planned->may_lack[index];
    }
    return lacks;
}

/**
 * What the numbers this root knows say of a move whose source lists nothing it takes: the first still at the source, the
 * first the host does not know, and the first answer that was neither, which says nothing of where the repo is.
 */
typedef struct known_numbers {
    cli_context *context;
    const naula_org_move *move;
    uint64_t at_source;
    uint64_t missing;
    int is_unheard;
    naula_refusal unheard;
} known_numbers;

/** One move as the known repos are asked about it, `suborg` naming the sub-org it is of, NULL for the org itself. */
typedef struct judged_move {
    const char *root;
    const sync_model *model;
    const naula_org_declaration *tip;
    const char *suborg;
    naula_home source;
} judged_move;

static int is_on_the_moves_host(const naula_place *place, const naula_org_move *move) {
    return place->kind == NAULA_HOME_PROVIDER && place->number != 0 && same_word(place->provider, move->provider) &&
           naula_resolver_same_host(move->provider, place->host, move->host);
}

static void look_up_known(void *opaque, const naula_place *place) {
    known_numbers *known = opaque;
    const naula_org_move *move = known->move;
    const naula_provider *provider = naula_providers_find(known->context->providers, move->provider, NULL);
    if (place == NULL || provider == NULL || known->at_source != 0 || !is_on_the_moves_host(place, move)) {
        return;
    }
    naula_repository found;
    memset(&found, 0, sizeof found);
    found.size = sizeof found;
    naula_refusal refusal = cli_fresh_refusal();
    const char *token = cli_credentials_token(known->context->credentials, move->provider, move->host);
    naula_status status = provider->lookup(provider->context, move->host, place->number, token, &found, &refusal);
    if (status == NAULA_OK) {
        known->at_source = same_word(found.account, move->from_account) ? place->number : 0;
        naula_repository_release(&found);
    } else if (status == NAULA_NOT_FOUND) {
        known->missing = known->missing == 0 ? place->number : known->missing;
    } else if (!known->is_unheard) {
        known->is_unheard = 1;
        known->unheard = refusal;
    }
}

static void look_up_homes(known_numbers *known, const naula_resolution *resolution) {
    for (size_t home = 0; home < resolution->home_count; home++) {
        look_up_known(known, &resolution->homes[home]);
    }
}

/**
 * Whether the parent keeps repos of its own at the source, as where a sub-org leaves its parent's account: only the
 * sub-org's members are then part of the move, and every other repo there stays by design.
 */
static int takes_members_alone(const judged_move *judged, const naula_org_move *move) {
    return move->kind == NAULA_ORG_MOVE_TOGGLE && lists_account(judged->tip, &judged->source);
}

static int is_listed_member(const judged_move *judged, const naula_id *id) {
    char text[80];
    snprintf(text, sizeof text, "git:%s", id->commit);
    for (size_t index = 0; index < judged->tip->suborg_count; index++) {
        const naula_org_declaration *suborg = &judged->tip->suborgs[index];
        size_t count = 0;
        char *const *members = naula_org_members(suborg, &count);
        for (size_t each = 0; same_word(suborg->name, judged->suborg) && each < count; each++) {
            if (strcmp(members[each], text) == 0) {
                return 1;
            }
        }
    }
    return 0;
}

/** Whether the org whose folder the checkout lies in names the source, so its repo may be one the move takes. */
static naula_status is_in_an_org_of_the_source(const judged_move *judged, const char *checkout, int *is_in) {
    const sync_model *model = judged->model;
    *is_in = 0;
    const naula_org_declaration **orgs = naula_memory_allocate(model->org_count * sizeof *orgs);
    char *folder = sync_org_folder_of(checkout);
    const naula_home **accounts = NULL;
    size_t count = 0;
    naula_status status = orgs == NULL || folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 1; status == NAULA_OK && index < model->org_count; index++) {
        orgs[index - 1] = model->orgs[index].declaration;
    }
    if (status == NAULA_OK) {
        status = sync_accounts_of_folder(judged->root, folder, model->orgs[0].declaration, orgs, model->org_count - 1,
                                         &accounts, &count);
    }
    for (size_t index = 0; index < count; index++) {
        *is_in |= cli_same_account(accounts[index], &judged->source);
    }
    naula_memory_release(accounts);
    naula_memory_release(folder);
    naula_memory_release(orgs);
    return status;
}

/** Asks the checkouts' numbers of the repos no listing of this run showed. */
static naula_status ask_checkouts(const judged_move *judged, known_numbers *known) {
    const sync_model *model = judged->model;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < model->checkout_count; index++) {
        const sync_checkout *checkout = &model->checkouts[index];
        int asks = 0;
        if (sync_model_holds(model, &checkout->id)) {
            continue;
        }
        if (takes_members_alone(judged, known->move)) {
            asks = is_listed_member(judged, &checkout->id);
        } else {
            status = is_in_an_org_of_the_source(judged, checkout->path, &asks);
        }
        if (asks) {
            sync_visit_kept_places(checkout->path, look_up_known, known);
        }
    }
    return status;
}

/**
 * Asks every number the root knows of a repo the move may take whether it still answers under the source. The repos of
 * an org that does not name the source, and those a parent keeps, are no part of the question.
 */
static naula_status ask_known_numbers(const judged_move *judged, known_numbers *known) {
    const sync_model *model = judged->model;
    int members_alone = takes_members_alone(judged, known->move);
    for (size_t index = 0; !members_alone && index < model->org_count; index++) {
        const sync_org *org = &model->orgs[index];
        if (org->owns_resolution && lists_account(org->declaration, &judged->source)) {
            look_up_homes(known, &org->resolution);
        }
    }
    for (size_t index = 0; index < model->repo_count; index++) {
        const sync_repo *repo = &model->repos[index];
        if (repo->resolved && layout_repo_homed_in(&repo->layout, &judged->source) &&
            (!members_alone || is_member(model, judged->tip, judged->suborg, known->move,
                                         number_at_source(repo, known->move)))) {
            look_up_homes(known, &repo->resolution);
        }
    }
    return ask_checkouts(judged, known);
}

static naula_status refuse_hiding_source(const naula_org_move *move, const known_numbers *known,
                                         cli_listing_doubt doubt, naula_refusal *refusal) {
    char number[128] = "";
    if (known->at_source != 0) {
        snprintf(number, sizeof number, ", and %s:%llu still answers there", move->provider,
                 (unsigned long long)known->at_source);
    } else if (known->missing != 0) {
        snprintf(number, sizeof number, ", and it is not shown %s:%llu, which this root holds", move->provider,
                 (unsigned long long)known->missing);
    }
    naula_refuse(refusal, "listing-may-hide",
                 doubt == CLI_LISTING_LIMITED ? cli_listing_doubt_fix(doubt)
                                              : "run it with a credential of the account's owner",
                 "the listing of %s may hide repos from the credential in use%s, so the move to %s could leave some behind",
                 move->from_account, number, move->to_account);
    return NAULA_REFUSED;
}

static naula_status refuse_unheard_number(const naula_org_move *move, const naula_refusal *unheard,
                                          naula_refusal *refusal) {
    naula_refuse(refusal, "home-unheard",
                 "run naula sync again once the host answers, or with a credential it answers for that repo",
                 "whether a repo this root knows is still at %s is unknown, so the move to %s is not found done: %s: %s",
                 move->from_account, move->to_account, unheard->code, unheard->detail);
    return NAULA_REFUSED;
}

/**
 * Naming a move may lack repos, carrying one may not: the ones its source's listing hides would stay behind. Where that
 * listing shows nothing to take, the move may be made already, by hand or by the org's owner, and who does not own the
 * old account can never list it whole: it is then refused only while a repo this root knows still answers there. The
 * owner himself, with a token that shows him less, has a better one to give, so a repo it is not shown refuses too.
 */
static naula_status judge_hiding_source(cli_context *context, const judged_move *judged, const naula_org_move *move,
                                        FILE *say, naula_refusal *refusal) {
    known_numbers known;
    memset(&known, 0, sizeof known);
    known.context = context;
    known.move = move;
    cli_listing_doubt doubt = CLI_LISTING_WHOLE;
    cli_ownership ownership = CLI_OWNERSHIP_NONE;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = cli_listing_doubt_of(context, &judged->source, &doubt, &why);
    if (status == NAULA_OK && move->repo_count == 0) {
        status = ask_known_numbers(judged, &known);
    }
    if (status == NAULA_OK && doubt == CLI_LISTING_LIMITED && known.missing != 0) {
        status = cli_account_ownership(context, &judged->source, &ownership, &why);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (move->repo_count > 0 || known.at_source != 0 || ownership == CLI_OWNERSHIP_HELD) {
        return refuse_hiding_source(move, &known, doubt, refusal);
    }
    if (known.is_unheard || ownership == CLI_OWNERSHIP_UNHEARD) {
        return refuse_unheard_number(move, known.is_unheard ? &known.unheard : &why, refusal);
    }
    cli_print_plain_lines_format(say, "warning org-move-unproven: %s lists nothing the move takes and no such repo "
                                 "this root knows answers there, so the move to %s counts as made; the listing may "
                                 "hide others that stayed behind\n", move->from_account, move->to_account);
    return NAULA_OK;
}

static naula_status judge_hiding_sources(cli_context *context, const char *root, const sync_model *model,
                                         const naula_org_declaration *tip, const org_moves *planned, FILE *say,
                                         naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < planned->count; index++) {
        const naula_org_move *move = &planned->moves[index];
        const judged_move judged = {root, model, tip, planned->suborgs[index], source_of(move)};
        if (planned->may_lack[index]) {
            status = judge_hiding_source(context, &judged, move, say, refusal);
        }
    }
    return status;
}

/** The repos each move takes: every repo its source account lists, and for a toggle only those of the sub-org. */
static naula_status list_sources(cli_context *context, org_moves *planned, const sync_model *model,
                                 const naula_org_declaration *tip, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < planned->count; index++) {
        naula_org_move *move = &planned->moves[index];
        size_t count = 0;
        status = list_source(context, move, &planned->listed[index], &count, &planned->may_lack[index], refusal);
        planned->listed_count[index] = count;
        if (status != NAULA_OK) {
            break;
        }
        const naula_repository *listed = planned->listed[index];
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
    return status;
}

static int is_workflow_name(const char *name, size_t length) {
    return (length > 4 && strncmp(name + length - 4, ".yml", 4) == 0) ||
           (length > 5 && strncmp(name + length - 5, ".yaml", 5) == 0);
}

/** Whether the blob `object` in `repository` names `workflow_call`, which callers reach by owner and name. */
static naula_status blob_is_reusable(const char *repository, const char *object, int *reusable,
                                     naula_refusal *refusal) {
    const char *show[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    naula_status status = cli_git(repository, show, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *text = naula_memory_allocate(result.output_length + 1);
    if (text != NULL) {
        memcpy(text, result.output, result.output_length);
        text[result.output_length] = '\0';
        *reusable = *reusable || strstr(text, "workflow_call") != NULL;
    }
    naula_memory_release(text);
    naula_run_result_release(&result);
    return text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/**
 * Whether the workflows at `commit` in `repository` hold a `workflow_call` one (spec 7.5). A workflow that is not a
 * file, such as a link to another commit, cannot be read, and refuses as the listing of the folder does.
 */
static naula_status workflows_at(const char *repository, const char *commit, int *reusable, naula_refusal *refusal) {
    *reusable = 0;
    const char *list[] = {"ls-tree", "--end-of-options", commit, ".github/workflows/", NULL};
    naula_run_result result;
    naula_status status = cli_git(repository, list, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (char *line = result.output; status == NAULA_OK && line != NULL && *line != '\0';) {
        char *end = strchr(line, '\n');
        char *tab = strchr(line, '\t');
        size_t length = end == NULL ? strlen(line) : (size_t)(end - line);
        if (tab != NULL && (end == NULL || tab < end)) {
            size_t name_length = length - (size_t)(tab + 1 - line);
            char mode[16] = "";
            char type[16] = "";
            char object[80] = "";
            int fields = sscanf(line, "%15s %15s %79s", mode, type, object);
            if (is_workflow_name(tab + 1, name_length) && (fields != 3 || strcmp(type, "blob") != 0)) {
                naula_refuse(refusal, "workflow-unreadable", "make every workflow a file",
                             "%.*s is a %s, not a file naula can read", (int)name_length, tab + 1, type);
                status = NAULA_REFUSED;
            } else if (is_workflow_name(tab + 1, name_length)) {
                status = blob_is_reusable(repository, object, reusable, refusal);
            }
        }
        line = end == NULL ? NULL : end + 1;
    }
    naula_run_result_release(&result);
    return status;
}

/** Reads the workflows at every ref `lines` names, as ls-remote prints them, in the bare repository `folder`. */
static naula_status workflows_at_every_ref(const char *folder, char *lines, int *reusable, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (char *line = lines; status == NAULA_OK && !*reusable && line != NULL && *line != '\0';) {
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        char *tab = strchr(line, '\t');
        size_t length = tab == NULL ? 0 : strlen(tab + 1);
        if (length > 0 && tab[length] == '\r') {
            tab[length] = '\0';
        }
        if (tab != NULL) {
            status = workflows_at(folder, tab + 1, reusable, refusal);
        }
        line = end == NULL ? NULL : end + 1;
    }
    return status;
}

/**
 * Reads the workflows of every branch head and tag the host lists for `listed`, since a caller may pin any of them;
 * the heads are fetched into a folder of naula's cache that is removed again whatever the read found. A checkout's
 * unpushed branches are never read, since a caller reaches only what the host serves.
 */
static naula_status workflows_on_host(cli_context *context, const naula_repository *listed, int *reusable,
                                      naula_refusal *refusal) {
    if (!cli_clone_url_is_allowed(listed->clone_url)) {
        naula_refuse(refusal, "clone-url-refused", "serve the repo over https",
                     "the host gives %s no clone url naula fetches from", listed->name);
        return NAULA_REFUSED;
    }
    char below[100];
    snprintf(below, sizeof below, READ_FOLDER "/%llu", (unsigned long long)listed->number);
    char *folder = cli_join(context->cache_directory, below);
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    if (folder != NULL && cli_exists(folder)) {
        disk_tree_remove(context->cache_directory, below, &reason, &error);
    }
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : cli_make_folders(folder, refusal);
    naula_run_result result;
    naula_run_result heads;
    memset(&heads, 0, sizeof heads);
    const char *init[] = {"init", "--quiet", "--bare", NULL};
    const char *list[] = {"ls-remote", "--heads", "--tags", "--refs", "--end-of-options", listed->clone_url, NULL};
    const char *fetch[] = {"fetch", "--quiet", "--no-tags", "--depth", "1", "--end-of-options", listed->clone_url,
                           "+refs/heads/*:refs/heads/*", "+refs/tags/*:refs/tags/*", NULL};
    if (status == NAULA_OK && (status = cli_git(folder, init, &result, refusal)) == NAULA_OK) {
        naula_run_result_release(&result);
        status = cli_git(folder, list, &heads, refusal);
    }
    if (status == NAULA_OK && (status = cli_git(folder, fetch, &result, refusal)) == NAULA_OK) {
        naula_run_result_release(&result);
        status = workflows_at_every_ref(folder, heads.output, reusable, refusal);
    }
    if (heads.output != NULL) {
        naula_run_result_release(&heads);
    }
    if (folder != NULL) {
        disk_tree_remove(context->cache_directory, below, &reason, &error);
    }
    naula_memory_release(folder);
    return status;
}

static naula_status refuse_unread(naula_refusal *refusal, const char *name, const naula_refusal *why) {
    naula_refuse(refusal, "literal-unread",
                 "make the repo's workflows readable (its host answering, every workflow a file), then run naula "
                 "sync again",
                 "the workflows of %s could not be read, so whether consumers reach it by a literal is unknown and "
                 "nothing moves: %s: %s",
                 name, why->code, why->detail);
    return NAULA_REFUSED;
}

/**
 * The first moving repo consumers reach by a literal, by the rule the per-repo check uses for a rename or transfer: it
 * holds a `workflow_call` workflow at any branch head or tag its host serves, all read before any write. The
 * `github-gradle` coordinates spec 7.5 also names move to registries in the wave, so only `uses:` is read.
 */
static naula_status find_literal_consumer(cli_context *context, org_moves *planned, naula_refusal *refusal) {
    for (size_t index = 0; index < planned->count; index++) {
        const naula_org_move *move = &planned->moves[index];
        for (size_t repo = 0; repo < planned->listed_count[index]; repo++) {
            const naula_repository *listed = &planned->listed[index][repo];
            int moves = 0;
            for (size_t kept = 0; kept < move->repo_count; kept++) {
                moves = moves || move->numbers[kept] == listed->number;
            }
            int reusable = 0;
            naula_refusal why = cli_fresh_refusal();
            naula_status status = moves ? workflows_on_host(context, listed, &reusable, &why) : NAULA_OK;
            if (status == NAULA_OUT_OF_MEMORY) {
                return status;
            }
            if (status != NAULA_OK) {
                return refuse_unread(refusal, listed->name, &why);
            }
            if (reusable) {
                planned->consumer =
                    cli_format("%s, which holds a workflow_call workflow callers reach by owner and name", listed->name);
                return planned->consumer == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
            }
        }
    }
    return NAULA_OK;
}

static void release_moves(org_moves *planned) {
    naula_memory_release(planned->consumer);
    for (size_t index = 0; index < planned->count; index++) {
        naula_repository_list_release(planned->listed[index], planned->listed_count[index]);
        naula_memory_release(planned->numbers[index]);
        naula_memory_release(planned->names[index]);
    }
    memset(planned, 0, sizeof *planned);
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

/** Names the refusal on standard error and holds the org at its applied state, its moves not carried. */
static naula_status refuse_org(const sync_request *request, const char *declaring_id, const char *name,
                               const naula_refusal *refusal, int *incomplete) {
    *incomplete = 1;
    cli_print_plain_lines_format(stderr, "naula: org %s: %s: %s\n", name, refusal->code, refusal->detail);
    if (refusal->fix != NULL) {
        cli_print_plain_lines_format(stderr, "  fix: %s\n", refusal->fix);
    }
    return sync_gate_hold_back(request->gate, declaring_id);
}

static void start_options(naula_reconcile_options *options, move_context *callbacks) {
    memset(options, 0, sizeof *options);
    options->size = sizeof *options;
    options->say = print_line;
    options->planned = hear_write;
    options->context = callbacks;
    options->org_moves = callbacks->planned->moves;
    options->org_move_count = callbacks->planned->count;
    options->still_asked = asked_this_run;
}

static naula_status move_org(cli_context *context, const sync_request *request, const char *declaring_id,
                             const char *name, org_moves *planned, int signed_change, FILE *say, int *incomplete,
                             naula_refusal *stop) {
    move_context callbacks = {planned, say, context};
    naula_reconcile_options options;
    start_options(&options, &callbacks);
    options.dry_run = context->arguments->dry_run;
    options.accepted_accounts = context->arguments->accept_account;
    options.accepted_account_count = context->arguments->accept_account_count;
    options.signed_change = signed_change;
    const char *const consumers[] = {planned->consumer};
    options.literal_consumers = planned->consumer == NULL ? NULL : consumers;
    options.literal_consumer_count = planned->consumer == NULL ? 0 : 1;
    naula_reconcile_report report;
    memset(&report, 0, sizeof report);
    report.size = sizeof report;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = naula_reconcile_org(context->session, request->root, name, &options, &report, &refusal);
    context->host_changes += report.changed;
    if (!options.dry_run) {
        cli_account_roles_forget(context);
    }
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK && strcmp(refusal.code, "changed-since-shown") == 0) {
        *stop = refusal;
        return status;
    }
    if (status == NAULA_OK && report.moves_waiting == 0) {
        return NAULA_OK;
    }
    if (status != NAULA_OK && strcmp(refusal.code, "org-move-pending") == 0) {
        cli_print_plain_lines_format(say, "note org-move-pending: %s%s\n",
                                     refusal.detail,
                                     may_lack_any(planned) ? "; a listing may hide further repos it would take" : "");
    } else if (status != NAULA_OK) {
        return refuse_org(request, declaring_id, name, &refusal, incomplete);
    }
    return sync_gate_hold_back(request->gate, declaring_id);
}

/**
 * Ends every journalled move of the org at `index` that its declaring repo's true tip, as the gate judged it, no
 * longer asks for, whether or not the change applies this run.
 */
static naula_status forget_unasked(cli_context *context, const sync_request *request, size_t index, FILE *say) {
    const char *declaring_id = NULL;
    const naula_org_declaration *applied = NULL;
    const naula_org_declaration *tip = NULL;
    if (context->arguments->dry_run || !sync_gate_org_at(request->gate, index, &declaring_id, &applied, &tip) ||
        (applied != NULL ? applied->name : tip->name) == NULL) {
        return NAULA_OK;
    }
    org_moves planned;
    memset(&planned, 0, sizeof planned);
    if (applied != NULL) {
        plan_org(&planned, applied, tip);
    }
    move_context callbacks = {&planned, say, context};
    naula_reconcile_options options;
    start_options(&options, &callbacks);
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status =
        naula_reconcile_org_forget(request->root, applied != NULL ? applied->name : tip->name, &options, &refusal);
    if (status == NAULA_REFUSED) {
        cli_print_plain_lines_format(stderr, "naula: warning %s: %s\n", refusal.code, refusal.detail);
        status = NAULA_OK;
    }
    return status;
}

/** Gathers the root with the org read at its applied state, so its repos are seen where they are served before a move. */
static naula_status gather_applied(cli_context *context, const sync_request *request, const char *declaring_id,
                                   sync_model *model, naula_refusal *unread, int *gathered) {
    naula_status status = sync_gate_view_applied(request->gate, declaring_id, 1);
    *gathered = status == NAULA_OK && sync_gather(context, request, model, unread) == NAULA_OK;
    if (*gathered && model->held_id_count > 0) {
        *unread = model->first_held;
        *gathered = 0;
    }
    naula_status restored = sync_gate_view_applied(request->gate, declaring_id, 0);
    return status == NAULA_OK ? restored : status;
}

static const char *move_word(int kind) {
    return kind == NAULA_ORG_MOVE_RENAME ? "rename" : kind == NAULA_ORG_MOVE_TOGGLE ? "toggle" : "transfer";
}

/** The `members` the sub-org `name` lists at `tip`, which a toggle read without a gathered root names instead. */
static const naula_org_declaration *suborg_of(const naula_org_declaration *tip, const char *name) {
    for (size_t index = 0; name != NULL && index < tip->suborg_count; index++) {
        if (same_word(tip->suborgs[index].name, name)) {
            return &tip->suborgs[index];
        }
    }
    return NULL;
}

static void append(char *text, size_t capacity, const char *format, const char *first, const char *second) {
    size_t used = strlen(text);
    if (used < capacity) {
        snprintf(text + used, capacity - used, format, first, second);
    }
}

/** One planned move as the org-move-pending line names it: its kind, accounts, and the repos it takes. */
static void describe_move(const org_moves *planned, size_t index, const naula_org_declaration *tip, char *text,
                          size_t capacity) {
    const naula_org_move *move = &planned->moves[index];
    char accounts[512];
    snprintf(accounts, sizeof accounts, "%s %s%s%s:%s to %s", move_word(move->kind), move->provider,
             move->host == NULL ? "" : "@", move->host == NULL ? "" : move->host, move->from_account, move->to_account);
    append(text, capacity, "%s%s", index == 0 ? "" : "; ", accounts);
    size_t member_count = 0;
    const naula_org_declaration *suborg = suborg_of(tip, planned->suborgs[index]);
    char *const *members = suborg == NULL ? NULL : naula_org_members(suborg, &member_count);
    int by_members = move->kind == NAULA_ORG_MOVE_TOGGLE && planned->numbers[index] == NULL;
    size_t count = by_members ? member_count : move->repo_count;
    const char *hidden = planned->may_lack[index] ? "any repo its listing may hide" : "";
    append(text, capacity, "%s%s", count == 0 && hidden[0] == '\0' ? " (no repo" : " (", "");
    for (size_t repo = 0; repo < count; repo++) {
        append(text, capacity, "%s%s", repo == 0 ? "" : ", ", by_members ? members[repo] : move->names[repo]);
    }
    append(text, capacity, "%s%s)", count > 0 && hidden[0] != '\0' ? ", and " : "", hidden);
}

naula_status sync_org_move_describe(cli_context *context, const char *name, const naula_org_declaration *applied,
                                    const naula_org_declaration *tip, const sync_model *model, char **text,
                                    naula_refusal *refusal) {
    *text = NULL;
    org_moves planned;
    memset(&planned, 0, sizeof planned);
    plan_org(&planned, applied, tip);
    if (planned.count == 0 && !planned.overflowed) {
        return NAULA_OK;
    }
    naula_status status = NAULA_OK;
    if (model != NULL) {
        status = list_sources(context, &planned, model, tip, refusal);
    } else {
        for (size_t index = 0; status == NAULA_OK && index < planned.count; index++) {
            naula_org_move *move = &planned.moves[index];
            if (move->kind != NAULA_ORG_MOVE_TOGGLE) {
                status = list_source(context, move, &planned.listed[index], &planned.listed_count[index],
                                     &planned.may_lack[index], refusal);
            }
        }
        for (size_t index = 0; status == NAULA_OK && index < planned.count; index++) {
            size_t count = planned.listed_count[index];
            planned.names[index] = naula_memory_allocate((count + 1) * sizeof(const char *));
            if (planned.names[index] == NULL) {
                status = NAULA_OUT_OF_MEMORY;
                break;
            }
            for (size_t repo = 0; repo < count; repo++) {
                planned.names[index][repo] = planned.listed[index][repo].name;
            }
            planned.moves[index].names = planned.names[index];
            planned.moves[index].repo_count = count;
        }
    }
    size_t capacity = 4096;
    char *line = status == NAULA_OK ? naula_memory_allocate(capacity) : NULL;
    if (status == NAULA_OK && line == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK) {
        snprintf(line, capacity, "org %s waits to move, as no listed key signed the change and no run accepted it: ",
                 name);
        for (size_t index = 0; index < planned.count; index++) {
            describe_move(&planned, index, tip, line, capacity);
        }
        if (planned.overflowed) {
            append(line, capacity, "%s%s", "; and more than one run carries", "");
        }
        *text = line;
    }
    release_moves(&planned);
    return status;
}

/** In CI and on every machine where the change waits, says what carrying it would move (spec 7.4 gate 3). */
static naula_status describe_pending(cli_context *context, const sync_request *request, size_t index, FILE *say) {
    const char *declaring_id = NULL;
    const naula_org_declaration *applied = NULL;
    const naula_org_declaration *tip = NULL;
    if (!sync_gate_org_at(request->gate, index, &declaring_id, &applied, &tip) || applied == NULL ||
        !sync_gate_pending(request->gate, declaring_id) || applied->name == NULL) {
        return NAULA_OK;
    }
    sync_model model;
    memset(&model, 0, sizeof model);
    naula_refusal refusal = cli_fresh_refusal();
    int gathered = 0;
    naula_status status = gather_applied(context, request, declaring_id, &model, &refusal, &gathered);
    char *text = NULL;
    if (status == NAULA_OK) {
        status = sync_org_move_describe(context, applied->name, applied, tip, gathered ? &model : NULL, &text,
                                        &refusal);
    }
    if (status == NAULA_OK && text != NULL) {
        cli_print_plain_lines_format(say, "note org-move-pending: %s\n", text);
    } else if (status == NAULA_REFUSED) {
        cli_print_plain_lines_format(say, "note org-move-pending: org %s waits to move, and what it moves could not be "
                                     "read: %s: %s\n", applied->name, refusal.code, refusal.detail);
        status = NAULA_OK;
    }
    naula_memory_release(text);
    sync_model_release(&model);
    return status;
}

static naula_status carry_org(cli_context *context, const sync_request *request, size_t index, FILE *say,
                              int *incomplete, naula_refusal *stop) {
    const char *declaring_id = NULL;
    const naula_org_declaration *applied = NULL;
    const naula_org_declaration *tip = NULL;
    int signed_change = 0;
    if (!sync_gate_moving(request->gate, index, &declaring_id, &applied, &tip, &signed_change)) {
        return NAULA_OK;
    }
    org_moves planned;
    memset(&planned, 0, sizeof planned);
    plan_org(&planned, applied, tip);
    naula_refusal refusal = cli_fresh_refusal();
    if (planned.overflowed) {
        naula_refuse(&refusal, "org-move-limit", "make the change in parts of at most 32 moves, one sync each",
                     "org %s asks for more than %d account moves, more than one run carries, so none is made",
                     applied->name, MOVE_LIMIT);
        return refuse_org(request, declaring_id, applied->name, &refusal, incomplete);
    }
    if (planned.count == 0) {
        return NAULA_OK;
    }
    sync_model model;
    memset(&model, 0, sizeof model);
    int gathered = 0;
    naula_status status = gather_applied(context, request, declaring_id, &model, &refusal, &gathered);
    if (status == NAULA_OK && !gathered) {
        cli_print_plain_lines_format(say, "note org-move-pending: org %s waits to move, since its repos could not all "
                                     "be read: %s: %s\n", applied->name, refusal.code, refusal.detail);
        status = sync_gate_hold_back(request->gate, declaring_id);
    } else if (status == NAULA_OK) {
        status = list_sources(context, &planned, &model, tip, &refusal);
        if (status == NAULA_OK && naula_org_moves_run_here()) {
            status = judge_hiding_sources(context, request->root, &model, tip, &planned, say, &refusal);
            status = status == NAULA_OK ? find_literal_consumer(context, &planned, &refusal) : status;
        }
        if (status == NAULA_REFUSED) {
            status = refuse_org(request, declaring_id, applied->name, &refusal, incomplete);
        } else if (status == NAULA_OK) {
            status = move_org(context, request, declaring_id, applied->name, &planned, signed_change, say, incomplete,
                              stop);
        }
    }
    release_moves(&planned);
    sync_model_release(&model);
    return status;
}

naula_status sync_org_moves(cli_context *context, const sync_request *request, FILE *say, int *incomplete,
                            naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < sync_gate_org_count(request->gate); index++) {
        status = forget_unasked(context, request, index, say);
        if (status == NAULA_OK) {
            status = describe_pending(context, request, index, say);
        }
        if (status == NAULA_OK) {
            status = carry_org(context, request, index, say, incomplete, refusal);
        }
    }
    return status;
}

int sync_org_hosts_hold(cli_context *context, const naula_org_declaration *applied, const naula_org_declaration *tip) {
    org_moves planned;
    memset(&planned, 0, sizeof planned);
    plan_org(&planned, applied, tip);
    int held = !planned.overflowed;
    for (size_t index = 0; held && index < planned.count; index++) {
        naula_refusal ignored = cli_fresh_refusal();
        held = planned.moves[index].kind != NAULA_ORG_MOVE_TOGGLE &&
               list_source(context, &planned.moves[index], &planned.listed[index], &planned.listed_count[index],
                           &planned.may_lack[index], &ignored) == NAULA_OK &&
               planned.listed_count[index] == 0 && !planned.may_lack[index];
    }
    release_moves(&planned);
    return held;
}
