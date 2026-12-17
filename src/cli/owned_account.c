#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "resolve_internal.h"

int cli_names_another_org(const naula_repo_file *file, const char *id, const char *declaring_id) {
    const char *named = file->member_of == NULL ? NULL : file->member_of->id;
    return (file->org != NULL && strcmp(id, declaring_id) != 0) ||
           (file->member_of != NULL && (named == NULL || strcmp(named, declaring_id) != 0));
}

int cli_is_copy(const naula_verdict *verdict) {
    return strcmp(verdict->code, "copy-of") == 0 || strcmp(verdict->code, "disowned-by") == 0;
}

int cli_same_account(const naula_home *left, const naula_home *right) {
    return left->kind == NAULA_HOME_PROVIDER && right->kind == NAULA_HOME_PROVIDER && left->account != NULL &&
           right->account != NULL && strcmp(left->provider, right->provider) == 0 &&
           naula_resolver_same_host(left->provider, left->host, right->host) &&
           naula_resolver_equals_ignoring_case(left->account, right->account);
}

char *cli_account_text(const naula_home *account) {
    return account->host == NULL ? cli_format("%s:%s", account->provider, account->account)
                                 : cli_format("%s@%s:%s", account->provider, account->host, account->account);
}

static int is_inside_parent(const naula_org_declaration *org, size_t account) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    return account < count && placements[account].in_parent;
}

/** Whether a `suborgs` entry of `org`, however deep, lists `account` as its own, which waits for its acceptance. */
static int is_listed_by_an_entry(const naula_org_declaration *org, const naula_home *account) {
    for (size_t entry = 0; entry < org->suborg_count; entry++) {
        const naula_org_declaration *suborg = &org->suborgs[entry];
        for (size_t index = 0; index < suborg->account_count; index++) {
            if (!is_inside_parent(suborg, index) && cli_same_account(&suborg->accounts[index], account)) {
                return 1;
            }
        }
        if (is_listed_by_an_entry(suborg, account)) {
            return 1;
        }
    }
    return 0;
}

int cli_ownership_applies(const naula_org_declaration *org, size_t account) {
    return !is_inside_parent(org, account) && !is_listed_by_an_entry(org, &org->accounts[account]);
}

/** Lowers `least` to what `account` answers, keeping in `why` what lowered it; nothing is asked after a no. */
static naula_status lower(cli_context *context, const naula_home *account, cli_ownership *least, naula_refusal *why) {
    if (*least == CLI_OWNERSHIP_NONE) {
        return NAULA_OK;
    }
    cli_ownership ownership = CLI_OWNERSHIP_NONE;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_account_ownership(context, account, &ownership, &refusal);
    if (ownership < *least) {
        *why = refusal;
    }
    *least = ownership < *least ? ownership : *least;
    return status;
}

/** A home that did not answer may belong to anybody, or hold a newer version that says so. */
static void lower_for_silent_homes(const naula_resolution *declaring, cli_ownership *least, naula_refusal *why) {
    for (size_t index = 0; *least == CLI_OWNERSHIP_HELD && index < declaring->verdict_count; index++) {
        const naula_verdict *verdict = &declaring->verdicts[index];
        if (strcmp(verdict->code, "home-unheard") == 0 || strcmp(verdict->code, "unverifiable") == 0) {
            naula_refuse(why, verdict->code, "run again once every home of the org's declaring repo answers",
                         "a home of the repo declaring the org did not answer: %s", verdict->detail);
            *least = CLI_OWNERSHIP_UNHEARD;
        }
    }
}

naula_status cli_extra_account_ownership(cli_context *context, const naula_org_declaration *org, size_t account,
                                         const naula_resolution *declaring, cli_ownership *ownership,
                                         naula_refusal *why) {
    *ownership = CLI_OWNERSHIP_NONE;
    if (!cli_ownership_applies(org, account) || declaring->home_count == 0) {
        return NAULA_OK;
    }
    cli_listing_doubt doubt = CLI_LISTING_NOT_OWNED;
    naula_status status = cli_listing_doubt_of(context, &org->accounts[account], &doubt, why);
    *ownership = doubt == CLI_LISTING_WHOLE           ? CLI_OWNERSHIP_HELD
                 : doubt == CLI_LISTING_OWNER_UNHEARD ? CLI_OWNERSHIP_UNHEARD
                 : doubt == CLI_LISTING_NOT_OWNED     ? CLI_OWNERSHIP_NONE
                                                      : CLI_OWNERSHIP_UNTOLD;
    if (*ownership == CLI_OWNERSHIP_UNTOLD && doubt != CLI_LISTING_OWNER_UNTOLD) {
        naula_refuse(why, "listing-may-hide", cli_listing_doubt_fix(doubt), "%s", cli_listing_doubt_text(doubt));
    }
    for (size_t index = 0; status == NAULA_OK && index < declaring->file.home_count; index++) {
        status = lower(context, &declaring->file.homes[index], ownership, why);
    }
    for (size_t index = 0; status == NAULA_OK && index < declaring->home_count; index++) {
        const naula_place *place = &declaring->homes[index];
        naula_home served;
        memset(&served, 0, sizeof served);
        served.size = sizeof served;
        served.kind = place->kind;
        served.provider = place->provider;
        served.host = place->host;
        served.account = declaring->repositories[index].account;
        if (place->kind != NAULA_HOME_PROVIDER || served.account != NULL) {
            status = lower(context, &served, ownership, why);
        }
    }
    if (status == NAULA_OK) {
        lower_for_silent_homes(declaring, ownership, why);
    }
    return status;
}
