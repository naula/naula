#include <stdio.h>
#include <string.h>

#include "naula/memory.h"
#include "naula/reconcile.h"
#include "check_internal.h"
#include "naula/org.h"
#include "sync_internal.h"

#define HELD_ORG_LIMIT 64
#define HELD_ACCOUNT_LIMIT 128

/** The accounts the orgs of the root hold, pointing into the resolutions of their declaring repos. */
struct sync_held {
    naula_resolution resolutions[HELD_ORG_LIMIT];
    size_t resolution_count;
    naula_home homes[HELD_ACCOUNT_LIMIT];
    size_t count;
};

static void print_line(void *context, const char *line) {
    (void)context;
    printf("%s\n", line);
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
 * A true file's homes from its org, found from the account serving it (never from the file's text), through the
 * sub-org its membership gives. While an org change is pending none is derived: a placement is gated (spec 7.6), so
 * naula writes no derived home until the change applies.
 */
static naula_status derive_for_reconcile(void *opaque, const char *id, const naula_repo_file *file,
                                         const naula_home *served, naula_home **homes, size_t *count,
                                         naula_refusal *refusal) {
    cli_context *context = opaque;
    if (context->org_change_pending) {
        naula_refuse(refusal, "org-change-pending", "apply the org change first: sign it, or run naula sync --accept-org",
                     "%s states no homes, and they are not derived while an org change of this root waits",
                     file->name == NULL ? id : file->name);
        return NAULA_REFUSED;
    }
    cli_org_chain orgs;
    naula_status status = cli_org_of_account(context, served, &orgs);
    if (status == NAULA_OK && orgs.chain.level_count == 0) {
        naula_refuse(refusal, "homes-underivable", "state the repo's homes, or hold the org of the account serving it",
                     "no org of this root holds the account %s that serves %s", served->account, id);
        status = NAULA_REFUSED;
    }
    naula_membership membership;
    memset(&membership, 0, sizeof membership);
    membership.size = sizeof membership;
    if (status == NAULA_OK) {
        naula_member_query query = {sizeof query, id, served, 1, 0};
        status = naula_org_member_of(&orgs.chain, &query, &membership, refusal);
    }
    const naula_org_declaration *levels[CHECK_NAMING_DEPTH + 1];
    naula_org_chain chain = {sizeof chain, NULL, 0};
    if (status == NAULA_OK) {
        status = naula_org_chain_of_member(&orgs.chain, &membership, levels, CHECK_NAMING_DEPTH + 1, &chain, refusal);
    }
    if (status == NAULA_OK) {
        status = naula_homes_derive(&chain, file->name, homes, count, refusal);
    }
    cli_org_chain_release(&orgs);
    return status;
}

naula_status cli_reconcile(cli_context *context, const char *repository, const naula_home *held, size_t held_count,
                           naula_reconcile_report *report, naula_refusal *refusal) {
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
    options.context = context;
    cli_history_forget_fetches(context->history);
    memset(report, 0, sizeof *report);
    report->size = sizeof *report;
    return naula_reconcile(context->session, repository, &options, report, refusal);
}

static int is_dropped(const sync_request *request, const char *name) {
    for (size_t index = 0; name != NULL && index < request->root_file.dropped_count; index++) {
        if (same_text(request->root_file.dropped[index], name)) {
            return 1;
        }
    }
    return 0;
}

/**
 * An org holds an account only where its declaring repo is homed (spisor rev 270), by every home admitted at its true
 * tip; an account it merely lists is left out, so a home there is written to only once a run accepts it. While its
 * org change is pending (spec 7.6) it holds only the accounts the applied state lists too.
 */
static int lists_account(const naula_org_declaration *org, const naula_home *home) {
    for (size_t index = 0; org != NULL && index < org->account_count; index++) {
        if (same_account(&org->accounts[index], home)) {
            return 1;
        }
    }
    return 0;
}

static void add_owned_accounts(sync_held *held, const naula_resolution *resolution, const naula_reference *reference,
                               const sync_request *request) {
    const naula_org_declaration *org = resolution->file.org;
    int pending = 0;
    const naula_org_declaration *applied = sync_gate_applied(request->gate, reference->id, &pending);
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
        if (pending && !lists_account(applied, &owned)) {
            continue;
        }
        for (size_t index = 0; index < org->account_count && held->count < HELD_ACCOUNT_LIMIT; index++) {
            if (same_account(&org->accounts[index], &owned)) {
                held->homes[held->count++] = owned;
                break;
            }
        }
    }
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
    held->resolution_count++;
    return resolution;
}

static void gather_held(cli_context *context, const sync_request *request, sync_held *held) {
    naula_resolution *top = hold(context, held, &request->root_file.top);
    if (top != NULL) {
        add_owned_accounts(held, top, &request->root_file.top, request);
    }
    const naula_org_declaration *declaration = top == NULL ? NULL : top->file.org;
    for (size_t index = 0; declaration != NULL && index < declaration->hold_count; index++) {
        naula_resolution *org = hold(context, held, &declaration->hold[index]);
        if (org != NULL && !(org->file.org != NULL && is_dropped(request, org->file.org->name))) {
            add_owned_accounts(held, org, &declaration->hold[index], request);
        }
    }
    for (size_t index = 0; index < request->root_file.added_count; index++) {
        naula_resolution *org = hold(context, held, &request->root_file.added[index]);
        if (org != NULL) {
            add_owned_accounts(held, org, &request->root_file.added[index], request);
        }
    }
}

sync_held *sync_held_gather(cli_context *context, const sync_request *request) {
    sync_held *held = naula_memory_allocate(sizeof *held);
    if (held != NULL) {
        memset(held, 0, sizeof *held);
        gather_held(context, request, held);
    }
    return held;
}

const naula_home *sync_held_homes(const sync_held *held, size_t *count) {
    *count = held->count;
    return held->homes;
}

void sync_held_release(sync_held *held) {
    for (size_t index = 0; held != NULL && index < held->resolution_count; index++) {
        naula_resolution_release(&held->resolutions[index]);
    }
    naula_memory_release(held);
}

static int is_separator(char character) {
    return character == '/' || character == '\\';
}

/**
 * Whether the checkout at `<org folder>/repos/<hex>` lies in the folder of the org named `filter`: the root's own
 * `repos` is the top org's.
 */
static int is_checkout_of_org(const char *root, const char *path, const char *top_name, const char *filter) {
    size_t length = strlen(path);
    for (int segment = 0; segment < 2 && length > 0; segment++) {
        while (length > 0 && !is_separator(path[length - 1])) {
            length--;
        }
        while (length > 0 && is_separator(path[length - 1])) {
            length--;
        }
    }
    size_t root_length = strlen(root);
    while (root_length > 0 && is_separator(root[root_length - 1])) {
        root_length--;
    }
    if (length == root_length && strncmp(path, root, length) == 0) {
        return top_name != NULL && same_text(top_name, filter);
    }
    size_t start = length;
    while (start > 0 && !is_separator(path[start - 1])) {
        start--;
    }
    return length - start == strlen(filter) && strncmp(path + start, filter, length - start) == 0;
}

naula_status sync_push_half(cli_context *context, const sync_request *request, int *incomplete) {
    *incomplete = 0;
    sync_held *held = sync_held_gather(context, request);
    if (held == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    context->org_change_pending = sync_gate_any_pending(request->gate);
    const char *top_name = held->resolution_count > 0 && held->resolutions[0].file.org != NULL
                               ? held->resolutions[0].file.org->name
                               : NULL;
    sync_model model;
    memset(&model, 0, sizeof model);
    naula_status status = sync_scan_checkouts(&model, request->root);
    for (size_t index = 0; status == NAULA_OK && index < model.checkout_count; index++) {
        const char *path = model.checkouts[index].path;
        if (request->org_filter != NULL && !is_checkout_of_org(request->root, path, top_name, request->org_filter)) {
            continue;
        }
        naula_reconcile_report report;
        naula_refusal refusal = cli_fresh_refusal();
        naula_status reconciled = cli_reconcile(context, path, held->homes, held->count, &report, &refusal);
        if (reconciled == NAULA_OUT_OF_MEMORY) {
            status = reconciled;
        } else if (reconciled != NAULA_OK && strcmp(refusal.code, "org-change-pending") == 0) {
            printf("note org-change-pending: %s: %s\n", path, refusal.detail);
        } else if (reconciled != NAULA_OK && strcmp(refusal.code, "unadopted") != 0) {
            *incomplete = 1;
            fprintf(stderr, "naula: %s: %s: %s\n", path, refusal.code, refusal.detail);
            if (refusal.fix != NULL) {
                fprintf(stderr, "  fix: %s\n", refusal.fix);
            }
        }
    }
    sync_model_release(&model);
    sync_held_release(held);
    return status;
}
