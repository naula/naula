#include <stdio.h>
#include <string.h>

#include "naula/memory.h"
#include "naula/reconcile.h"
#include "check_internal.h"
#include "naula/org.h"
#include "resolve_internal.h"
#include "sync_internal.h"
#include "sync_shown.h"

#define HELD_ORG_LIMIT 64
#define HELD_ACCOUNT_LIMIT 128

/**
 * The accounts the orgs of the root hold, and every account those orgs and their sub-orgs name, held or not, each
 * pointing into the resolutions of their declaring repos. `declaring_ids` is NULL for an org the root released, and
 * `has_top` says the first resolution is the top org's.
 */
struct sync_held {
    naula_resolution resolutions[HELD_ORG_LIMIT];
    const char *declaring_ids[HELD_ORG_LIMIT];
    naula_id ids[HELD_ORG_LIMIT];
    size_t resolution_count;
    int has_top;
    naula_home homes[HELD_ACCOUNT_LIMIT];
    size_t count;
    naula_home *named;
    size_t named_count;
    int out_of_memory;
};

static void print_line(void *context, const char *line) {
    (void)context;
    cli_print_plain_lines_format(stdout, "%s\n", line);
}

static naula_status hear_write(void *context, const char *line, naula_refusal *refusal) {
    return sync_shown_hear_write(context, line, refusal);
}

/** Refuses the first write, with nothing sent, so that the repo is decided again from what the hosts say now. */
static naula_status refuse_write_from_kept_answers(void *context, const char *line, naula_refusal *refusal) {
    (void)context;
    naula_refuse(refusal, "kept-answers", "decide again from the hosts", "%s was decided from kept answers", line);
    return NAULA_REFUSED;
}

static int same_text(const char *left, const char *right) {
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

static int same_account(const naula_home *left, const naula_home *right) {
    return left->kind == NAULA_HOME_PROVIDER && right->kind == NAULA_HOME_PROVIDER && left->provider != NULL &&
           right->provider != NULL && strcmp(left->provider, right->provider) == 0 && same_text(left->host, right->host) &&
           same_text(left->account, right->account);
}

int cli_home_is_allowed(const cli_context *context, const naula_home *home, const naula_home *held, size_t held_count) {
    for (size_t index = 0; index < held_count; index++) {
        if (same_account(&held[index], home)) {
            return 1;
        }
    }
    char text[300];
    snprintf(text, sizeof text, "%s%s%s:%s", home->provider, home->host == NULL ? "" : "@",
             home->host == NULL ? "" : home->host, home->account);
    for (size_t index = 0; index < context->arguments->accept_home_count; index++) {
        if (same_text(context->arguments->accept_home[index], text)) {
            return 1;
        }
    }
    return 0;
}

/**
 * The sub-org entry of a held org, as the gate judged it, that places its repos in `served` by its own placement, when
 * the root accepted that account; `parent` receives the org listing it.
 */
static const naula_org_declaration *accepted_suborg_of(cli_context *context, const naula_home *served,
                                                    const naula_org_declaration **parent) {
    for (size_t index = 0; index < sync_gate_org_count(context->gate); index++) {
        const char *declaring_id = NULL;
        const naula_org_declaration *applied = NULL;
        const naula_org_declaration *tip = NULL;
        if (!sync_gate_org_at(context->gate, index, &declaring_id, &applied, &tip)) {
            continue;
        }
        const naula_org_declaration *org = sync_gate_declaration(context->gate, declaring_id, tip);
        for (size_t entry = 0; org != NULL && entry < org->suborg_count; entry++) {
            const naula_org_declaration *suborg = &org->suborgs[entry];
            size_t placement_count = 0;
            const naula_placement *placements = naula_org_placements(suborg, &placement_count);
            for (size_t account = 0; account < suborg->account_count; account++) {
                if ((account >= placement_count || !placements[account].in_parent) &&
                    same_account(&suborg->accounts[account], served) &&
                    sync_gate_accepts(context->gate, declaring_id, suborg->name, served)) {
                    *parent = org;
                    return suborg;
                }
            }
        }
    }
    return NULL;
}

/**
 * A true file's homes from the org the account serving it places it in, never from the file's text and never from a
 * `members` list: membership never moves where a served repo's homes are written (spec 7.6, 8.2.1). Every level is the
 * gate's judged declaration, and while an org change is pending none is derived, since placements are gated.
 */
static naula_status derive_for_reconcile(void *opaque, const char *id, const naula_repo_file *file,
                                         const naula_home *served, naula_home **homes, size_t *count,
                                         naula_refusal *refusal) {
    cli_context *context = opaque;
    const cli_org_chain *orgs = NULL;
    naula_status status = cli_kept_org_of_account(context, served, &orgs);
    size_t level_count = orgs == NULL ? 0 : orgs->chain.level_count;
    const naula_org_declaration *parent = NULL;
    const naula_org_declaration *suborg =
        status == NAULA_OK && level_count == 0 ? accepted_suborg_of(context, served, &parent) : NULL;
    if (suborg != NULL) {
        const naula_org_declaration *owned_levels[] = {suborg, parent};
        naula_org_chain owned_chain = {sizeof owned_chain, owned_levels, 2};
        return naula_homes_derive(&owned_chain, file->name, homes, count, refusal);
    }
    if (status == NAULA_OK && !orgs->read) {
        naula_refuse(refusal, "home-unheard", "run again once the host answers, or name what naula check refuses there",
                     "the org of the account %s that serves %s could not be read whole, so the repo's homes are unknown",
                     served->account, id);
        status = NAULA_UNREACHABLE;
    } else if (status == NAULA_OK && level_count == 0) {
        naula_refuse(refusal, "homes-underivable", "state the repo's homes, or hold the org of the account serving it",
                     "no org of this root holds the account %s that serves %s", served->account, id);
        status = NAULA_REFUSED;
    }
    const naula_org_declaration *levels[CHECK_NAMING_DEPTH];
    for (size_t index = 0; status == NAULA_OK && index < level_count; index++) {
        levels[index] = sync_gate_declaration(context->gate, orgs->declaring_ids[index], orgs->chain.levels[index]);
    }
    naula_org_chain chain = {sizeof chain, levels, level_count};
    if (status == NAULA_OK) {
        status = naula_homes_derive(&chain, file->name, homes, count, refusal);
    }
    return status;
}

/** Reconciles from the answers kept of earlier repos, unless that leads to a write; then once more from none. */
static naula_status reconcile_without_writing_from_kept_answers(cli_context *context, const char *repository,
                                                                const naula_reconcile_options *options,
                                                                naula_reconcile_report *report,
                                                                naula_refusal *refusal) {
    if (context->kept_orgs != NULL || context->keeps_names) {
        naula_reconcile_options looking = *options;
        looking.planned = refuse_write_from_kept_answers;
        naula_status status = naula_reconcile(context->session, repository, &looking, report, refusal);
        if (status != NAULA_REFUSED || strcmp(refusal->code, "kept-answers") != 0) {
            return status;
        }
        *refusal = cli_fresh_refusal();
        cli_context_forget_hosts(context);
    }
    context->asks_afresh = 1;
    naula_status status = naula_reconcile(context->session, repository, options, report, refusal);
    context->asks_afresh = 0;
    return status;
}

/**
 * @implNote A real run decides by what each repo's homes hold now what it pushes there, so nothing an earlier repo fetched
 * answers for a later one. A dry run writes nothing, and the run that follows it starts with nothing kept.
 */
static naula_status reconcile_from_fresh_fetches(cli_context *context, const char *repository,
                                                 const naula_reconcile_options *options, naula_reconcile_report *report,
                                                 naula_refusal *refusal) {
    if (options->dry_run) {
        naula_status rehearsed = naula_reconcile(context->session, repository, options, report, refusal);
        if (report->changed > 0) {
            cli_kept_answers_forget(context);
        }
        return rehearsed;
    }
    cli_history_forget_fetches(context->history);
    naula_status status =
        reconcile_without_writing_from_kept_answers(context, repository, options, report, refusal);
    if (report->changed > 0 || report->failed > 0) {
        cli_context_forget_hosts(context);
    }
    return status;
}

static void learn_names(void *context, const naula_home *account) {
    cli_account_learn_names(context, account);
}

naula_status cli_reconcile(cli_context *context, const char *repository, const naula_home *held, size_t held_count,
                           const naula_home *named, size_t named_count, naula_reconcile_report *report,
                           naula_refusal *refusal) {
    naula_reconcile_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.cache_directory = cli_identity_cache(context);
    options.url_is_allowed = cli_clone_url_is_allowed;
    options.say = print_line;
    options.held_accounts = held;
    options.held_account_count = held_count;
    options.accepted_homes = context->arguments->accept_home;
    options.accepted_home_count = context->arguments->accept_home_count;
    options.dry_run = context->arguments->dry_run;
    options.derive_homes = derive_for_reconcile;
    options.named_accounts = named;
    options.named_account_count = named_count;
    options.planned = hear_write;
    options.searching = learn_names;
    options.context = context;
    memset(report, 0, sizeof *report);
    report->size = sizeof *report;
    naula_status status = reconcile_from_fresh_fetches(context, repository, &options, report, refusal);
    context->host_changes += report->changed;
    return status;
}

/**
 * An org holds an account only where its declaring repo is homed (spisor rev 270), by every home admitted at its true
 * tip; an account it merely lists is left out, so a home there is written to only once a run accepts it. The accounts
 * are the gate's (spec 7.6): the judged tip's, or the applied state's while a change waits.
 */
static void add_owned_accounts(sync_held *held, const naula_resolution *resolution, const naula_reference *reference,
                               const sync_request *request) {
    const naula_org_declaration *org = sync_gate_declaration(request->gate, reference->id, resolution->file.org);
    for (size_t home = 0; org != NULL && home < resolution->home_count; home++) {
        const naula_place *place = &resolution->homes[home];
        if (place->kind != NAULA_HOME_PROVIDER || resolution->repositories[home].account == NULL) {
            continue;
        }
        naula_home owned;
        memset(&owned, 0, sizeof owned);
        owned.size = sizeof owned;
        owned.kind = NAULA_HOME_PROVIDER;
        owned.provider = place->provider;
        owned.host = place->host;
        owned.account = resolution->repositories[home].account;
        for (size_t index = 0; index < org->account_count && held->count < HELD_ACCOUNT_LIMIT; index++) {
            if (same_account(&org->accounts[index], &owned)) {
                held->homes[held->count++] = owned;
                break;
            }
        }
    }
}

/**
 * A sub-org entry's own account (a placement not inside its parent) that the root accepted is held as well, as the
 * layout holds it: a toggle moves the sub-org's repos only into an account its run accepted.
 */
static void add_accepted_suborg_accounts(sync_held *held, const naula_resolution *resolution,
                                         const naula_reference *reference, const sync_request *request) {
    const naula_org_declaration *org = sync_gate_declaration(request->gate, reference->id, resolution->file.org);
    for (size_t entry = 0; org != NULL && entry < org->suborg_count; entry++) {
        const naula_org_declaration *suborg = &org->suborgs[entry];
        size_t placement_count = 0;
        const naula_placement *placements = naula_org_placements(suborg, &placement_count);
        for (size_t index = 0; index < suborg->account_count && held->count < HELD_ACCOUNT_LIMIT; index++) {
            const naula_home *account = &suborg->accounts[index];
            if ((index < placement_count && placements[index].in_parent) || account->kind != NAULA_HOME_PROVIDER ||
                !sync_gate_accepts(request->gate, reference->id, suborg->name, account)) {
                continue;
            }
            held->homes[held->count++] = *account;
        }
    }
}

static void add_named(sync_held *held, const naula_home *account) {
    for (size_t index = 0; index < held->named_count; index++) {
        if (same_account(&held->named[index], account)) {
            return;
        }
    }
    if (account->kind != NAULA_HOME_PROVIDER) {
        return;
    }
    naula_home *grown = naula_memory_reallocate(held->named, (held->named_count + 1) * sizeof *grown);
    if (grown == NULL) {
        held->out_of_memory = 1;
        return;
    }
    held->named = grown;
    held->named[held->named_count++] = *account;
}

/** Every account the org and its sub-orgs name, a sub-org's placement inside its parent aside. */
static void add_named_accounts(sync_held *held, const naula_resolution *resolution, const naula_reference *reference,
                               const sync_request *request) {
    const naula_org_declaration *org = sync_gate_declaration(request->gate, reference->id, resolution->file.org);
    for (size_t index = 0; org != NULL && index < org->account_count; index++) {
        add_named(held, &org->accounts[index]);
    }
    for (size_t entry = 0; org != NULL && entry < org->suborg_count; entry++) {
        const naula_org_declaration *suborg = &org->suborgs[entry];
        size_t placement_count = 0;
        const naula_placement *placements = naula_org_placements(suborg, &placement_count);
        for (size_t index = 0; index < suborg->account_count; index++) {
            if (index >= placement_count || !placements[index].in_parent) {
                add_named(held, &suborg->accounts[index]);
            }
        }
    }
}

static void add_accounts(sync_held *held, const naula_resolution *resolution, const naula_reference *reference,
                         const sync_request *request) {
    add_owned_accounts(held, resolution, reference, request);
    add_accepted_suborg_accounts(held, resolution, reference, request);
    add_named_accounts(held, resolution, reference, request);
}

/** Resolves one held org's declaring repo; one that does not resolve holds nothing here and refuses nothing. */
static naula_resolution *hold(cli_context *context, sync_held *held, const naula_reference *reference) {
    if (held->resolution_count == HELD_ORG_LIMIT) {
        return NULL;
    }
    naula_resolution *resolution = &held->resolutions[held->resolution_count];
    naula_refusal ignored = cli_fresh_refusal();
    if (cli_resolve(context, reference, resolution, &ignored) != NAULA_OK) {
        naula_resolution_release(resolution);
        return NULL;
    }
    naula_id *id = &held->ids[held->resolution_count];
    memset(id, 0, sizeof *id);
    id->size = sizeof *id;
    if (reference->id == NULL || naula_id_parse(reference->id, strlen(reference->id), id, &ignored) != NAULA_OK) {
        naula_resolution_release(resolution);
        return NULL;
    }
    held->declaring_ids[held->resolution_count++] = reference->id;
    return resolution;
}

static void gather_held(cli_context *context, const sync_request *request, sync_held *held) {
    naula_resolution *top = hold(context, held, &request->root_file.top);
    held->has_top = top != NULL;
    if (top != NULL) {
        add_accounts(held, top, &request->root_file.top, request);
    }
    const naula_org_declaration *declaration =
        top == NULL ? NULL : sync_gate_declaration(request->gate, request->root_file.top.id, top->file.org);
    for (size_t index = 0; declaration != NULL && index < declaration->hold_count; index++) {
        naula_resolution *org = hold(context, held, &declaration->hold[index]);
        if (org != NULL && !(org->file.org != NULL && sync_is_dropped(request, org->file.org->name))) {
            add_accounts(held, org, &declaration->hold[index], request);
        } else if (org != NULL) {
            held->declaring_ids[held->resolution_count - 1] = NULL;
        }
    }
    for (size_t index = 0; index < request->root_file.added_count; index++) {
        naula_resolution *org = hold(context, held, &request->root_file.added[index]);
        if (org != NULL) {
            add_accounts(held, org, &request->root_file.added[index], request);
        }
    }
}

sync_held *sync_held_gather(cli_context *context, const sync_request *request) {
    sync_held *held = naula_memory_allocate(sizeof *held);
    if (held != NULL) {
        memset(held, 0, sizeof *held);
        gather_held(context, request, held);
    }
    if (held != NULL && held->out_of_memory) {
        sync_held_release(held);
        held = NULL;
    }
    return held;
}

const naula_home *sync_held_homes(const sync_held *held, size_t *count) {
    *count = held->count;
    return held->homes;
}

const naula_home *sync_held_named(const sync_held *held, size_t *count) {
    *count = held->named_count;
    return held->named;
}

void sync_held_release(sync_held *held) {
    for (size_t index = 0; held != NULL && index < held->resolution_count; index++) {
        naula_resolution_release(&held->resolutions[index]);
        naula_id_release(&held->ids[index]);
    }
    if (held != NULL) {
        naula_memory_release(held->named);
    }
    naula_memory_release(held);
}

/**
 * What the hosts say of a repo no home was found for, weakest first, so the least of several holds for all. One that
 * still answers by its number is alive in an account its org does not name.
 */
typedef enum repo_absence { ABSENCE_UNPROVEN, ABSENCE_ELSEWHERE, ABSENCE_HIDDEN, ABSENCE_GONE } repo_absence;

/** Where a repo no home was found for may be: the homes its own repo.json states, else every account its org names. */
typedef struct repo_whereabouts {
    cli_context *context;
    const naula_repo_file *file;
    const naula_home *const *accounts;
    size_t count;
    repo_absence absence;
} repo_whereabouts;

/** Whether `account` lacks `number`, and whether its listing proves that; one that fails or holds it proves nothing. */
static repo_absence absence_in(cli_context *context, const naula_provider *provider, const naula_place *place,
                               const naula_home *account) {
    const char *token = cli_credentials_token(context->credentials, place->provider, place->host);
    naula_repository *listed = NULL;
    size_t count = 0;
    naula_refusal ignored = cli_fresh_refusal();
    if (provider->list_repos(provider->context, place->host, account->account, token, &listed, &count, &ignored) !=
        NAULA_OK) {
        return ABSENCE_UNPROVEN;
    }
    int holds = 0;
    for (size_t index = 0; index < count; index++) {
        holds |= listed[index].number == place->number;
    }
    naula_repository_list_release(listed, count);
    cli_listing_doubt doubt = CLI_LISTING_NOT_OWNED;
    if (holds || cli_listing_doubt_of(context, account, &doubt, &ignored) != NAULA_OK) {
        return ABSENCE_UNPROVEN;
    }
    return doubt == CLI_LISTING_WHOLE ? ABSENCE_GONE : ABSENCE_HIDDEN;
}

static repo_absence absence_by_number(cli_context *context, const naula_provider *provider, const naula_place *place) {
    naula_repository found;
    memset(&found, 0, sizeof found);
    found.size = sizeof found;
    naula_refusal refusal = cli_fresh_refusal();
    const char *token = cli_credentials_token(context->credentials, place->provider, place->host);
    naula_status status = provider->lookup(provider->context, place->host, place->number, token, &found, &refusal);
    if (status == NAULA_OK) {
        naula_repository_release(&found);
        return ABSENCE_ELSEWHERE;
    }
    if (status == NAULA_OUT_OF_MEMORY || cli_is_silence(status, &refusal)) {
        return ABSENCE_UNPROVEN;
    }
    return status == NAULA_NOT_FOUND ? ABSENCE_GONE : ABSENCE_HIDDEN;
}

static int is_on_host(const naula_home *account, const naula_place *place) {
    return account->kind == NAULA_HOME_PROVIDER && account->account != NULL &&
           strcmp(account->provider, place->provider) == 0 &&
           naula_resolver_same_host(place->provider, account->host, place->host);
}

/** Lowers the absence to what the place's number and every account the repo may be in there say. */
static void weigh_place(void *opaque, const naula_place *place) {
    repo_whereabouts *where = opaque;
    const naula_provider *provider = place == NULL || place->kind != NAULA_HOME_PROVIDER
                                         ? NULL
                                         : naula_providers_find(where->context->providers, place->provider, NULL);
    if (provider == NULL || where->absence == ABSENCE_UNPROVEN) {
        where->absence = ABSENCE_UNPROVEN;
        return;
    }
    repo_absence least = absence_by_number(where->context, provider, place);
    size_t asked = 0;
    for (size_t index = 0; where->file != NULL && index < where->file->home_count; index++) {
        if (is_on_host(&where->file->homes[index], place)) {
            repo_absence answered = absence_in(where->context, provider, place, &where->file->homes[index]);
            least = answered < least ? answered : least;
            asked++;
        }
    }
    for (size_t index = 0, stated = asked; stated == 0 && index < where->count; index++) {
        if (is_on_host(where->accounts[index], place)) {
            repo_absence answered = absence_in(where->context, provider, place, where->accounts[index]);
            least = answered < least ? answered : least;
            asked++;
        }
    }
    least = asked == 0 && least != ABSENCE_ELSEWHERE ? ABSENCE_UNPROVEN : least;
    where->absence = least < where->absence ? least : where->absence;
}

size_t sync_visit_kept_places(const char *path, void (*visit)(void *context, const naula_place *place), void *context) {
    char *places = check_git_naula_at(path);
    size_t count = 0;
    for (char *line = places; line != NULL && *line != '\0';) {
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        line[strcspn(line, "\r")] = '\0';
        naula_place place;
        memset(&place, 0, sizeof place);
        place.size = sizeof place;
        naula_status status = naula_place_parse(line, &place, NULL);
        visit(context, status == NAULA_OK ? &place : NULL);
        count++;
        if (status == NAULA_OK) {
            naula_place_release(&place);
        }
        line = end == NULL ? NULL : end + 1;
    }
    naula_memory_release(places);
    return count;
}

int sync_read_checkout_file(const char *path, naula_repo_file *file) {
    char *name = cli_join(path, "repo.json");
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal ignored = cli_fresh_refusal();
    memset(file, 0, sizeof *file);
    file->size = sizeof *file;
    int read = name != NULL && cli_read_file(name, &bytes, &length, &ignored) == NAULA_OK &&
               naula_repo_file_parse_past(bytes, length, file, &ignored) == NAULA_OK;
    naula_memory_release(bytes);
    naula_memory_release(name);
    return read;
}

/** The orgs held, each as the gate judged its file, the top's first; answers how many. */
static size_t named_orgs(const sync_held *held, const sync_request *request, sync_named_org orgs[HELD_ORG_LIMIT + 1]) {
    size_t count = 1;
    orgs[0] = (sync_named_org){NULL, NULL};
    for (size_t index = 0; index < held->resolution_count; index++) {
        const naula_org_declaration *org =
            held->declaring_ids[index] == NULL
                ? NULL
                : sync_gate_declaration(request->gate, held->declaring_ids[index], held->resolutions[index].file.org);
        sync_named_org named = {org, &held->ids[index]};
        if (index == 0 && held->has_top) {
            orgs[0] = named;
        } else if (org != NULL) {
            orgs[count++] = named;
        }
    }
    return count;
}

/** Every account the org whose folder the checkout lies in names, as the gate judged its file. */
static naula_status accounts_of_its_org(const sync_held *held, const sync_request *request, const char *path,
                                        const naula_home ***accounts, size_t *count) {
    sync_named_org orgs[HELD_ORG_LIMIT + 1];
    size_t org_count = named_orgs(held, request, orgs);
    char *folder = sync_org_folder_of(path);
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY
                                         : sync_accounts_of_folder(request->root, folder, orgs, org_count, accounts, count);
    naula_memory_release(folder);
    return status;
}

/**
 * Whether a checkout no home was found for was deleted on its host: no number its `naula-at` names answers, and every
 * account its repo may be in, listed whole, lacks it. A 404 is also what a token that lost access or a mistyped place
 * answers, so a listing that may hide repos says the repo may only be hidden, and an account that cannot be listed, or
 * an unknown provider, proves nothing.
 */
static naula_status find_absence(cli_context *context, const sync_held *held, const sync_request *request,
                                 const char *path, repo_absence *absence) {
    naula_repo_file stored;
    const naula_home **accounts = NULL;
    size_t count = 0;
    naula_status status = accounts_of_its_org(held, request, path, &accounts, &count);
    int is_read = sync_read_checkout_file(path, &stored);
    repo_whereabouts where = {context, is_read ? &stored : NULL, accounts, count, ABSENCE_GONE};
    size_t places = status == NAULA_OK ? sync_visit_kept_places(path, weigh_place, &where) : 0;
    *absence = places == 0 ? ABSENCE_UNPROVEN : where.absence;
    if (is_read) {
        naula_repo_file_release(&stored);
    }
    naula_memory_release(accounts);
    return status;
}

/** Says why a checkout with no home found is left as it is; 0 where nothing explains it, which is a failure. */
static int note_absence(const char *path, repo_absence absence) {
    if (absence == ABSENCE_GONE) {
        cli_print_plain_lines_format(stdout, "note orphaned-checkout: %s: its account, read with your credential, no "
                                     "longer holds it, and naula never deletes a checkout, which may hold the only "
                                     "copy of its work\n"
                                     "  fix: if the repo was deleted on purpose, the folder is yours to keep, or to "
                                     "move out of the root\n", path);
    } else if (absence == ABSENCE_HIDDEN) {
        cli_print_plain_lines_format(stdout, "note repo-may-be-hidden: %s: no home of it was found, and the listing of "
                                     "its account may hide it, so its checkout and its link stay\n"
                                     "  fix: run again with a credential of the account's owner; if the repo was "
                                     "deleted, remove the link by hand\n", path);
    }
    if (absence == ABSENCE_ELSEWHERE) {
        cli_print_plain_lines_format(stdout, "note repo-elsewhere: %s: its repo still answers by its number, in an "
                                     "account its org does not name, so its checkout is left as it is\n"
                                     "  fix: list that account in the org's file, or move the repo back\n", path);
    }
    return absence != ABSENCE_UNPROVEN;
}

/** The accounts laid out because their owner owns the org, where no run may write: each is refused once a run. */
typedef struct layout_only_accounts {
    char names[HELD_ACCOUNT_LIMIT][300];
    size_t counts[HELD_ACCOUNT_LIMIT];
    size_t count;
} layout_only_accounts;

/** Whether an org of the root holds `name` for the layout alone, through its owner. */
static naula_status is_layout_only(cli_context *context, const sync_held *held, const sync_request *request,
                                   const char *name, int *layout_only) {
    *layout_only = 0;
    for (size_t index = 0; index < held->resolution_count; index++) {
        const naula_resolution *declaring = &held->resolutions[index];
        const naula_org_declaration *org =
            held->declaring_ids[index] == NULL
                ? NULL
                : sync_gate_declaration(request->gate, held->declaring_ids[index], declaring->file.org);
        for (size_t account = 0; org != NULL && account < org->account_count; account++) {
            char *text = org->accounts[account].kind == NAULA_HOME_PROVIDER && org->accounts[account].account != NULL
                             ? cli_account_text(&org->accounts[account])
                             : NULL;
            int named = text != NULL && same_text(text, name);
            naula_memory_release(text);
            if (!named) {
                continue;
            }
            cli_ownership ownership = CLI_OWNERSHIP_NONE;
            naula_refusal ignored = cli_fresh_refusal();
            naula_status status =
                cli_extra_account_ownership(context, org, account, declaring, &ownership, &ignored);
            if (status != NAULA_OK) {
                return status;
            }
            if (ownership == CLI_OWNERSHIP_HELD) {
                *layout_only = 1;
                return NAULA_OK;
            }
        }
    }
    return NAULA_OK;
}

/** Counts a repo refused for `name` there; 0 when the account is none of them, or no more can be kept. */
static int count_layout_only(layout_only_accounts *accounts, const char *name) {
    size_t index = 0;
    while (index < accounts->count && !same_text(accounts->names[index], name)) {
        index++;
    }
    if (index == HELD_ACCOUNT_LIMIT) {
        return 0;
    }
    if (index == accounts->count) {
        snprintf(accounts->names[accounts->count++], sizeof accounts->names[0], "%s", name);
    }
    accounts->counts[index]++;
    return 1;
}

static void say_layout_only(const layout_only_accounts *accounts) {
    for (size_t index = 0; index < accounts->count; index++) {
        cli_print_plain_lines_format(stderr, "naula: account-layout-only: %s: its owner owns the org that lists it, "
                                     "which lays its repos out and lets no run write there, so %zu of them keep what "
                                     "their host shows\n"
                                     "  fix: run again with --accept-home %s to write there; a repo whose repo.json "
                                     "states no homes needs them stated too, or a repo there that names the org with "
                                     "memberOf\n",
                                     accounts->names[index], accounts->counts[index], accounts->names[index]);
    }
}

naula_status sync_push_half(cli_context *context, const sync_request *request, int *incomplete, naula_refusal *refusal) {
    *incomplete = 0;
    sync_held *held = sync_held_gather(context, request);
    if (held == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    context->org_change_pending = sync_gate_any_pending(request->gate);
    context->gate = request->gate;
    sync_named_org orgs[HELD_ORG_LIMIT + 1];
    size_t org_count = named_orgs(held, request, orgs);
    layout_only_accounts *layout_only = naula_memory_allocate(sizeof *layout_only);
    if (layout_only == NULL) {
        sync_held_release(held);
        context->gate = NULL;
        context->org_change_pending = 0;
        return NAULA_OUT_OF_MEMORY;
    }
    layout_only->count = 0;
    memset(layout_only->counts, 0, sizeof layout_only->counts);
    sync_model model;
    memset(&model, 0, sizeof model);
    naula_status status = sync_scan_checkouts(&model, request->root);
    cli_pace pace = cli_pace_start();
    for (size_t index = 0; status == NAULA_OK && index < model.checkout_count; index++) {
        const char *path = model.checkouts[index].path;
        cli_pace_say(&pace, "clones compared with their hosts", index, model.checkout_count);
        if (request->org_filter != NULL &&
            !sync_is_checkout_of_org(request->root, path, orgs, org_count, request->org_filter)) {
            continue;
        }
        naula_reconcile_report report;
        naula_refusal heard = cli_fresh_refusal();
        repo_absence absence = ABSENCE_UNPROVEN;
        naula_status reconciled = cli_reconcile(context, path, held->homes, held->count, held->named, held->named_count,
                                                &report, &heard);
        if (reconciled == NAULA_OUT_OF_MEMORY) {
            status = reconciled;
        } else if (reconciled != NAULA_OK && strcmp(heard.code, "changed-since-shown") == 0) {
            *refusal = heard;
            status = reconciled;
        } else if (reconciled != NAULA_OK && strcmp(heard.code, "org-change-pending") == 0) {
            cli_print_plain_lines_format(stdout, "note org-change-pending: %s: %s\n", path, heard.detail);
        } else if (reconciled != NAULA_OK && strcmp(heard.code, "no-home-found") == 0 &&
                   ((status = find_absence(context, held, request, path, &absence)) != NAULA_OK ||
                    note_absence(path, absence))) {
            continue;
        } else if (reconciled != NAULA_OK && strcmp(heard.code, "unadopted") != 0) {
            *incomplete = 1;
            int one_of_them = 0;
            if (report.unheld_account[0] != '\0') {
                status = is_layout_only(context, held, request, report.unheld_account, &one_of_them);
            }
            if (one_of_them && count_layout_only(layout_only, report.unheld_account)) {
                continue;
            }
            cli_print_plain_lines_format(stderr, "naula: %s: %s: %s\n", path, heard.code, heard.detail);
            if (heard.fix != NULL) {
                cli_print_plain_lines_format(stderr, "  fix: %s\n", heard.fix);
            }
        }
    }
    say_layout_only(layout_only);
    naula_memory_release(layout_only);
    sync_model_release(&model);
    sync_held_release(held);
    context->gate = NULL;
    context->org_change_pending = 0;
    return status;
}
