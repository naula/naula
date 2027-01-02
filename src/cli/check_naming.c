#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "check_internal.h"
#include "naula/memory.h"

static const char *const UNREAD_FIX = "run the check again once the org's homes answer";
static const char *const UNRESOLVED_FIX = "point the reference at the repo that declares the org, by its id and at";
static const char *const UNLISTED_FIX = "list the repo's account in that org's accounts, or name the org that holds it";
static const char *const RENAME_FIX = "rename the repo so it follows its org's naming";
static const char *const PLACE_FIX = "name the dependency by its id and at, so its org can be read";
static const char *const APPLICATION_FIX = "move what the shared repo needs into shared, or the repo into the "
                                           "application";

static int same_text_ignoring_case(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (tolower((unsigned char)*left) != tolower((unsigned char)*right)) {
            return 0;
        }
    }
    return *left == *right;
}

int check_same_account(const check_account *left, const check_account *right) {
    return left->provider != NULL && right->provider != NULL && strcmp(left->provider, right->provider) == 0 &&
           same_text_ignoring_case(left->host, right->host) && same_text_ignoring_case(left->account, right->account);
}

int check_accounts_hold(const check_accounts *accounts, const check_account *account) {
    for (size_t index = 0; index < accounts->count; index++) {
        if (check_same_account(&accounts->items[index], account)) {
            return 1;
        }
    }
    return 0;
}

void check_accounts_add(check_accounts *accounts, check_account account) {
    if (account.provider == NULL || account.account == NULL || check_accounts_hold(accounts, &account)) {
        return;
    }
    if (accounts->count == CHECK_ACCOUNT_LIMIT) {
        accounts->overflowed = 1;
        return;
    }
    accounts->items[accounts->count++] = account;
}

void check_accounts_of_resolution(const naula_resolution *resolution, check_accounts *accounts) {
    for (size_t index = 0; resolution->repositories != NULL && index < resolution->home_count; index++) {
        const naula_place *home = &resolution->homes[index];
        if (home->kind == NAULA_HOME_PROVIDER) {
            check_account account = {home->provider, home->host, resolution->repositories[index].account};
            check_accounts_add(accounts, account);
        }
    }
}

static check_account account_of_home(const naula_home *home) {
    check_account account = {NULL, NULL, NULL};
    if (home != NULL && home->kind == NAULA_HOME_PROVIDER) {
        account.provider = home->provider;
        account.host = home->host;
        account.account = home->account;
    }
    return account;
}

static int lists_account(const naula_home *accounts, size_t count, const check_account *account) {
    for (size_t index = 0; index < count; index++) {
        check_account listed = account_of_home(&accounts[index]);
        if (check_same_account(&listed, account)) {
            return 1;
        }
    }
    return 0;
}

static const naula_org_declaration *entry_listing(const naula_org_declaration *org, const check_account *account,
                                                  size_t *found) {
    const naula_org_declaration *entry = NULL;
    *found = 0;
    for (size_t index = 0; index < org->suborg_count; index++) {
        if (lists_account(org->suborgs[index].accounts, org->suborgs[index].account_count, account)) {
            entry = &org->suborgs[index];
            (*found)++;
        }
    }
    return entry;
}

static const naula_org_declaration *entry_named(const naula_org_declaration *org, const char *name) {
    for (size_t index = 0; index < org->suborg_count && name != NULL; index++) {
        if (org->suborgs[index].name != NULL && strcmp(org->suborgs[index].name, name) == 0) {
            return &org->suborgs[index];
        }
    }
    return NULL;
}

/** The one topic naming a project of `org`; `ambiguous` when two do. */
static const char *project_of(const naula_org_declaration *org, const naula_metadata *metadata, int *ambiguous) {
    const char *found = NULL;
    *ambiguous = 0;
    for (size_t topic = 0; metadata != NULL && topic < metadata->topic_count; topic++) {
        for (size_t project = 0; project < org->project_count; project++) {
            if (strcmp(metadata->topics[topic], org->project_names[project]) == 0) {
                *ambiguous = *ambiguous || found != NULL;
                found = org->project_names[project];
            }
        }
    }
    return *ambiguous ? NULL : found;
}

static void fail(check_naming_chain *chain, check_findings *findings, const char *code, const char *fix,
                 const char *format, const char *first, const char *second) {
    chain->complete = 0;
    check_add(findings, CHECK_ERROR, code, fix, format, first, second == NULL ? "" : second);
}

static int is_same_level(const check_naming_level *level, const naula_org_declaration *org, const char *declaring_id) {
    return strcmp(level->declaring_id, declaring_id == NULL ? "" : declaring_id) == 0 && level->org->name != NULL &&
           org->name != NULL && strcmp(level->org->name, org->name) == 0;
}

/** The level for `org` as `declaring_id` declares it, added unless a level reached through another account holds it. */
static int push_level(check_naming_chain *chain, check_findings *findings, const naula_org_declaration *org,
                      const naula_org_declaration *declaring, const check_accounts *accounts,
                      const char *declaring_id, size_t *index) {
    for (size_t at = 0; at < chain->count; at++) {
        if (is_same_level(&chain->levels[at], org, declaring_id)) {
            *index = at;
            return 1;
        }
    }
    if (chain->count == CHECK_NAMING_LEVEL_LIMIT) {
        fail(chain, findings, "naming-unverifiable", "hold the repo in fewer orgs",
             "the repo's accounts reach more than %s orgs%s", "thirty-two", NULL);
        return 0;
    }
    check_naming_level *level = &chain->levels[chain->count];
    memset(level, 0, sizeof *level);
    level->org = org;
    level->declaring = declaring;
    level->declaring_accounts = *accounts;
    snprintf(level->declaring_id, sizeof level->declaring_id, "%s", declaring_id == NULL ? "" : declaring_id);
    *index = chain->count++;
    return 1;
}

/**
 * The declaration `reference` names, read at its true tip, with the accounts its declaring repo is an admitted home
 * in there. A home that could not be heard, or an answer only from the cache, leaves the org unread, which fails the
 * check rather than passing a name its policy never saw.
 */
static const naula_repo_file *read_declaring(cli_context *context, check_naming_chain *chain,
                                             const naula_reference *reference, const char *what,
                                             check_accounts *accounts, check_findings *findings) {
    memset(accounts, 0, sizeof *accounts);
    if (reference->id == NULL) {
        fail(chain, findings, "org-unresolved", UNRESOLVED_FIX, "%s names the org by the url %s, which cannot be "
             "confirmed", what, reference->url);
        return NULL;
    }
    if (chain->resolution_count == CHECK_NAMING_RESOLUTION_LIMIT) {
        fail(chain, findings, "naming-unverifiable", "hold the repo in fewer orgs",
             "%s names %s, past the number of org declarations one check reads", what, reference->id);
        return NULL;
    }
    naula_resolution *resolution = &chain->resolutions[chain->resolution_count++];
    memset(resolution, 0, sizeof *resolution);
    resolution->size = sizeof *resolution;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_resolve(context, reference, resolution, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        findings->out_of_memory = 1;
        chain->complete = 0;
        return NULL;
    }
    if (status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE ||
        (status == NAULA_OK && (resolution->state != NAULA_CURRENT || resolution->home_count == 0))) {
        fail(chain, findings, "naming-unverifiable", UNREAD_FIX, "%s names %s, whose declaring repo could not be read",
             what, reference->id);
        return NULL;
    }
    if (status != NAULA_OK) {
        chain->complete = 0;
        check_add(findings, CHECK_ERROR, "org-unresolved", UNRESOLVED_FIX, "%s names %s: %s: %s", what, reference->id,
                  refusal.code, refusal.detail);
        return NULL;
    }
    check_accounts_of_resolution(resolution, accounts);
    if (resolution->file.org == NULL) {
        fail(chain, findings, "member-of-unknown", UNRESOLVED_FIX, "%s names %s, which declares no org", what,
             reference->id);
        return NULL;
    }
    return &resolution->file;
}

/**
 * Where a repo's own account sits in the org `declaring` states, read through the repo's `memberOf`: an account the
 * declaring repo is an admitted home in is the org's, then a `suborgs` entry listing the account, then the org's other
 * accounts. An org that does not list the account holds nothing of this repo, so its naming is not the repo's to take.
 */
static const naula_org_declaration *member_org(check_naming_chain *chain, const naula_org_declaration *declaring,
                                               const check_accounts *declaring_accounts, const check_account *own,
                                               const char *id, check_findings *findings) {
    int in_org = lists_account(declaring->accounts, declaring->account_count, own);
    if (in_org && check_accounts_hold(declaring_accounts, own)) {
        return declaring;
    }
    size_t entries = 0;
    const naula_org_declaration *entry = entry_listing(declaring, own, &entries);
    if (entries > 1) {
        fail(chain, findings, "member-of-ambiguous", UNLISTED_FIX,
             "the org %s lists the repo's account in more than one sub-org%s", declaring->name, NULL);
        return NULL;
    }
    if (entry != NULL) {
        return entry;
    }
    if (in_org) {
        return declaring;
    }
    fail(chain, findings, "member-of-unlisted", UNLISTED_FIX,
         "memberOf names %s, whose org does not list the repo's account%s", id, NULL);
    return NULL;
}

static int holds_in_hold(const naula_org_declaration *parent, const char *id) {
    for (size_t index = 0; index < parent->hold_count && id[0] != '\0'; index++) {
        if (parent->hold[index].id != NULL && strcmp(parent->hold[index].id, id) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * Naming a parent proves nothing, since anyone can: the parent agrees by listing the org in `suborgs` with an account
 * its declaring repo lives in, by owning such an account itself, or as a top org by holding the org in `hold`.
 */
static int parent_agrees(const naula_org_declaration *parent, const check_accounts *parent_accounts,
                         const check_naming_level *below) {
    const naula_org_declaration *entry = entry_named(parent, below->declaring->name);
    for (size_t index = 0; index < below->declaring_accounts.count; index++) {
        const check_account *account = &below->declaring_accounts.items[index];
        if (entry != NULL && lists_account(entry->accounts, entry->account_count, account)) {
            return 1;
        }
        if (check_accounts_hold(parent_accounts, account) &&
            lists_account(parent->accounts, parent->account_count, account)) {
            return 1;
        }
    }
    return parent->parent == NULL && holds_in_hold(parent, below->declaring_id);
}

static int on_path(const check_naming_chain *chain, const check_account_orgs *orgs, const char *id) {
    for (size_t index = 0; index < orgs->length; index++) {
        const check_naming_level *level = &chain->levels[orgs->path[index]];
        if (level->org == level->declaring && strcmp(level->declaring_id, id) == 0) {
            return 1;
        }
    }
    return 0;
}

/** A level reached through another account that already holds `id`'s whole declaration, so it is not read twice. */
static const check_naming_level *declared_by(const check_naming_chain *chain, const char *id) {
    for (size_t index = 0; index < chain->count; index++) {
        const check_naming_level *level = &chain->levels[index];
        if (level->org == level->declaring && strcmp(level->declaring_id, id) == 0) {
            return level;
        }
    }
    return NULL;
}

static void climb(cli_context *context, check_naming_chain *chain, check_account_orgs *orgs,
                  check_findings *findings) {
    while (chain->complete && orgs->length > 0) {
        const check_naming_level *below = &chain->levels[orgs->path[orgs->length - 1]];
        const naula_reference *parent = below->declaring->parent;
        if (parent == NULL) {
            return;
        }
        if (parent->id != NULL && on_path(chain, orgs, parent->id)) {
            fail(chain, findings, "parent-cycle", "point one of these orgs' parent at an org above them",
                 "the org %s names %s as its parent, which is already below it", below->declaring->name, parent->id);
            return;
        }
        if (orgs->length == CHECK_NAMING_DEPTH) {
            fail(chain, findings, "parent-chain-too-deep", "nest the orgs fewer levels deep",
                 "the org %s sits more than eight orgs deep%s", below->declaring->name, NULL);
            return;
        }
        const check_naming_level *known = parent->id == NULL ? NULL : declared_by(chain, parent->id);
        check_accounts parent_accounts;
        const naula_org_declaration *parent_org = NULL;
        if (known != NULL) {
            parent_accounts = known->declaring_accounts;
            parent_org = known->org;
        } else {
            const naula_repo_file *file = read_declaring(context, chain, parent, "parent", &parent_accounts, findings);
            if (file == NULL) {
                return;
            }
            parent_org = file->org;
            below = &chain->levels[orgs->path[orgs->length - 1]];
        }
        if (!parent_agrees(parent_org, &parent_accounts, below)) {
            check_add(findings, CHECK_NOTE, "parent-not-listing", NULL,
                      "%s names the parent %s, which neither lists it nor holds its account, so its naming does not "
                      "apply",
                      below->declaring->name, parent_org->name);
            return;
        }
        const char *part = below->declaring->name;
        size_t index = 0;
        size_t before = chain->count;
        if (!push_level(chain, findings, parent_org, parent_org, &parent_accounts, parent->id, &index)) {
            return;
        }
        if (chain->count > before) {
            chain->levels[index].part = part;
        }
        orgs->path[orgs->length++] = index;
    }
}

#define CLAIM_LIMIT 64
#define DECLARING_LIMIT 8

/** What one account's repos say about it, read from each repo's own home: who declares an org there, who confirms. */
typedef struct account_claims {
    naula_place declaring[DECLARING_LIMIT];
    size_t declaring_count;
    naula_reference confirmations[CLAIM_LIMIT];
    size_t confirmation_count;
    int overflowed;
    char unreadable[128];
} account_claims;

static void release_claims(account_claims *claims) {
    for (size_t index = 0; index < claims->declaring_count; index++) {
        naula_place_release(&claims->declaring[index]);
    }
    for (size_t index = 0; index < claims->confirmation_count; index++) {
        cli_reference_release(&claims->confirmations[index]);
    }
    memset(claims, 0, sizeof *claims);
}

static int names_same_org(const naula_reference *left, const naula_reference *right) {
    return left->id != NULL && right->id != NULL && strcmp(left->id, right->id) == 0;
}

static naula_status add_confirmation(account_claims *claims, const naula_reference *reference) {
    for (size_t index = 0; index < claims->confirmation_count; index++) {
        if (names_same_org(&claims->confirmations[index], reference)) {
            return NAULA_OK;
        }
    }
    if (claims->confirmation_count == CLAIM_LIMIT) {
        claims->overflowed = 1;
        return NAULA_OK;
    }
    naula_status status = cli_reference_copy(reference, &claims->confirmations[claims->confirmation_count]);
    claims->confirmation_count += status == NAULA_OK;
    return status;
}

static naula_status add_declaring(account_claims *claims, const check_account *account, uint64_t number) {
    if (claims->declaring_count == DECLARING_LIMIT) {
        claims->overflowed = 1;
        return NAULA_OK;
    }
    naula_place *place = &claims->declaring[claims->declaring_count];
    memset(place, 0, sizeof *place);
    place->size = sizeof *place;
    place->kind = NAULA_HOME_PROVIDER;
    place->number = number;
    place->provider = naula_memory_duplicate_text(account->provider);
    place->host = account->host == NULL ? NULL : naula_memory_duplicate_text(account->host);
    claims->declaring_count++;
    return place->provider == NULL || (account->host != NULL && place->host == NULL) ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** The repo.json a listed repo serves on its working branch, `development` where that holds one, else its default. */
/** A file still on format 1 states no org, so it is read as declaring and confirming nothing, never as unreadable. */
static naula_status read_listed(cli_context *context, const naula_place *place, const char *default_branch,
                                naula_repo_file *file, int *found, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    *found = 0;
    naula_status status = cli_read_home_file(context, place, "development", &bytes, &length, refusal);
    if (status == NAULA_NOT_FOUND && default_branch != NULL) {
        status = cli_read_home_file(context, place, default_branch, &bytes, &length, refusal);
    }
    if (status == NAULA_NOT_FOUND) {
        return NAULA_OK;
    }
    if (status == NAULA_OK) {
        naula_refusal parsed = cli_fresh_refusal();
        status = naula_repo_file_parse_past(bytes, length, file, &parsed);
        *found = status == NAULA_OK;
        int format_one = status != NAULA_OK && strcmp(parsed.code, "repo-file-format-one") == 0;
        status = status == NAULA_OUT_OF_MEMORY ? status : *found || format_one ? NAULA_OK : NAULA_MALFORMED;
    }
    naula_memory_release(bytes);
    return status;
}

/**
 * A repo there that declares an org is only a candidate: it counts for the account once its own history admits this
 * place at its true tip, so a copy of another org's declaring repo claims nothing.
 */
static naula_status weigh_listed(cli_context *context, const check_account *account, const naula_repository *listed,
                                 account_claims *claims, naula_refusal *refusal) {
    naula_place place = {sizeof place, NAULA_HOME_PROVIDER, (char *)account->provider, (char *)account->host,
                         listed->number, NULL, NULL};
    naula_repo_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    int found = 0;
    naula_status status = read_listed(context, &place, listed->default_branch, &file, &found, refusal);
    if (status == NAULA_OK && found && file.org != NULL) {
        status = add_declaring(claims, account, listed->number);
    }
    if (status == NAULA_OK && found && file.member_of != NULL && file.member_of->id != NULL) {
        status = add_confirmation(claims, file.member_of);
    }
    naula_repo_file_release(&file);
    if (status == NAULA_MALFORMED || (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY)) {
        snprintf(claims->unreadable, sizeof claims->unreadable, "%s", listed->name == NULL ? "(unnamed)" : listed->name);
    }
    return status;
}

/**
 * Reads every unarchived repo of the account from its own home, since an org holds an account by the repo there that
 * declares it, or by a repo there that confirms it, and never by anything the checked repo's working tree says.
 */
static int scan_account(cli_context *context, const check_account *account, account_claims *claims,
                        check_naming_chain *chain, check_findings *findings) {
    naula_refusal refusal = cli_fresh_refusal();
    const naula_provider *provider = naula_providers_find(context->providers, account->provider, &refusal);
    naula_repository *listed = NULL;
    size_t count = 0;
    naula_status status =
        provider == NULL ? NAULA_REFUSED
                         : provider->list_repos(provider->context, account->host, account->account,
                                                cli_credentials_token(context->credentials, account->provider,
                                                                      account->host),
                                                &listed, &count, &refusal);
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        if (!listed[index].archived) {
            status = weigh_listed(context, account, &listed[index], claims, &refusal);
        }
    }
    naula_repository_list_release(listed, count);
    if (status == NAULA_OUT_OF_MEMORY) {
        findings->out_of_memory = 1;
        chain->complete = 0;
        return 0;
    }
    if (claims->unreadable[0] != '\0') {
        chain->complete = 0;
        check_add(findings, CHECK_ERROR, "naming-unverifiable", UNREAD_FIX,
                  "the repo.json of %s in %s account %s could not be read or does not parse, so the org holding the "
                  "account is unknown",
                  claims->unreadable, account->provider, account->account);
        return 0;
    }
    if (status != NAULA_OK || claims->overflowed) {
        fail(chain, findings, "naming-unverifiable", UNREAD_FIX,
             "the repos of %s account %s could not all be read, so the org holding it is unknown", account->provider,
             account->account);
        return 0;
    }
    return 1;
}

/** The one declaring candidate of the account that is an admitted home there at its true tip, read once. */
typedef struct account_declarer {
    const naula_repo_file *file;
    check_accounts accounts;
    char id[80];
} account_declarer;

/** Whether `place` itself, by its number, is a home admitted at the resolution's true tip. */
static int is_admitted_place(const naula_resolution *resolution, const naula_place *place) {
    for (size_t index = 0; index < resolution->home_count; index++) {
        const naula_place *home = &resolution->homes[index];
        if (home->kind == NAULA_HOME_PROVIDER && home->number == place->number && home->provider != NULL &&
            strcmp(home->provider, place->provider) == 0 &&
            ((home->host == NULL && place->host == NULL) ||
             (home->host != NULL && place->host != NULL && strcmp(home->host, place->host) == 0))) {
            return 1;
        }
    }
    return 0;
}

/**
 * The repo that declares an org in the account: a candidate counts only where its own number is a home admitted at
 * its true tip, and places of one declaring repo, a mirror beside it, are one declarer; two ids are held twice.
 */
static int find_declarer(cli_context *context, check_naming_chain *chain, const account_claims *claims,
                         const check_account *account, account_declarer *declarer, check_findings *findings) {
    size_t admitted = 0;
    for (size_t index = 0; index < claims->declaring_count && chain->complete; index++) {
        char *id = NULL;
        naula_refusal refusal = cli_fresh_refusal();
        naula_status status = cli_derive_id(context, &claims->declaring[index], &id, &refusal);
        if (status != NAULA_OK) {
            findings->out_of_memory = findings->out_of_memory || status == NAULA_OUT_OF_MEMORY;
            fail(chain, findings, "naming-unverifiable", UNREAD_FIX,
                 "the id of a repo declaring an org in %s account %s could not be read", account->provider,
                 account->account);
            return 0;
        }
        naula_reference reference = {sizeof reference, id, NULL, (naula_place *)&claims->declaring[index], 1};
        check_accounts accounts;
        const naula_repo_file *file =
            read_declaring(context, chain, &reference, "the account's declaring repo", &accounts, findings);
        int counts = file != NULL &&
                     is_admitted_place(&chain->resolutions[chain->resolution_count - 1], &claims->declaring[index]) &&
                     (admitted == 0 || strcmp(declarer->id, id) != 0);
        if (counts && admitted++ == 0) {
            declarer->file = file;
            declarer->accounts = accounts;
            snprintf(declarer->id, sizeof declarer->id, "%s", id);
        }
        naula_memory_release(id);
    }
    if (admitted > 1) {
        fail(chain, findings, "account-held-twice", "keep one repo declaring an org in each account",
             "more than one repo in %s account %s declares an org, so which org holds it is unknown",
             account->provider, account->account);
        return 0;
    }
    return chain->complete && admitted == 1;
}

/** The org the account's own declaring repo states, with every `memberOf` in the account held to it. */
static int declared_level(check_naming_chain *chain, const account_claims *claims, const account_declarer *declarer,
                          const check_account *account, const naula_reference *stated, size_t *index,
                          check_findings *findings) {
    for (size_t confirmation = 0; confirmation < claims->confirmation_count; confirmation++) {
        const char *confirmed = claims->confirmations[confirmation].id;
        if (confirmed == NULL || strcmp(confirmed, declarer->id) != 0) {
            fail(chain, findings, "member-of-contested", UNLISTED_FIX,
                 "a repo declares an org in %s account %s, whose repos' memberOf confirm another org, so which org "
                 "holds the account is unknown",
                 account->provider, account->account);
            return 0;
        }
    }
    const naula_org_declaration *org = declarer->file->org;
    if (!push_level(chain, findings, org, org, &declarer->accounts, declarer->id, index)) {
        return 0;
    }
    if (stated != NULL && (stated->id == NULL || strcmp(stated->id, declarer->id) != 0)) {
        check_add(findings, CHECK_ERROR, "member-of-contested", UNLISTED_FIX,
                  "memberOf names %s, but %s account %s is the declaring account of the org %s",
                  stated->id == NULL ? stated->url : stated->id, account->provider, account->account, org->name);
    }
    return 1;
}

/** An account no repo declares an org in belongs to the one org its repos' memberOf confirm, read from that org. */
static int confirmed_level(cli_context *context, check_naming_chain *chain, const account_claims *claims,
                           const check_account *account, check_account_orgs *orgs, check_findings *findings) {
    if (claims->confirmation_count > 1) {
        fail(chain, findings, "member-of-contested", UNLISTED_FIX,
             "repos in %s account %s confirm more than one org, so which org holds it is unknown", account->provider,
             account->account);
        return 0;
    }
    const naula_reference *member_of = &claims->confirmations[0];
    check_accounts declaring_accounts;
    const naula_repo_file *declaring =
        read_declaring(context, chain, member_of, "memberOf", &declaring_accounts, findings);
    const naula_org_declaration *org =
        declaring == NULL ? NULL
                          : member_org(chain, declaring->org, &declaring_accounts, account, member_of->id, findings);
    if (org == NULL) {
        return 0;
    }
    size_t own = 0;
    if (!push_level(chain, findings, org, declaring->org, &declaring_accounts, member_of->id, &own)) {
        return 0;
    }
    orgs->path[orgs->length++] = own;
    if (org != declaring->org) {
        size_t above = 0;
        size_t before = chain->count;
        if (!push_level(chain, findings, declaring->org, declaring->org, &declaring_accounts, member_of->id, &above)) {
            return 0;
        }
        if (chain->count > before) {
            chain->levels[above].part = org->name;
        }
        orgs->path[orgs->length++] = above;
    }
    return 1;
}

void check_naming_chain_start(check_naming_chain *chain) {
    memset(chain, 0, sizeof *chain);
    chain->complete = 1;
}

static void place_own(check_naming_level *own, const naula_metadata *topics, const naula_metadata *served_topics) {
    if (own->part == NULL && !own->part_ambiguous) {
        own->part = project_of(own->org, topics, &own->part_ambiguous);
    }
    int served_ambiguous = 0;
    if (own->served_part == NULL && served_topics != NULL) {
        own->served_part = project_of(own->org, served_topics, &served_ambiguous);
    }
}

naula_status check_naming_add_account(cli_context *context, check_naming_chain *chain, const check_account *account,
                                      const naula_reference *stated_member_of, const naula_metadata *topics,
                                      const naula_metadata *served_topics, check_account_orgs *found,
                                      check_findings *findings) {
    check_account_orgs local;
    check_account_orgs *orgs = found == NULL ? &local : found;
    memset(orgs, 0, sizeof *orgs);
    account_claims *claims = naula_memory_allocate(sizeof *claims);
    account_declarer *declarer = naula_memory_allocate(sizeof *declarer);
    if (claims == NULL || declarer == NULL) {
        naula_memory_release(claims);
        naula_memory_release(declarer);
        findings->out_of_memory = 1;
        chain->complete = 0;
        return NAULA_OUT_OF_MEMORY;
    }
    memset(claims, 0, sizeof *claims);
    memset(declarer, 0, sizeof *declarer);
    if (scan_account(context, account, claims, chain, findings)) {
        size_t own = 0;
        if (find_declarer(context, chain, claims, account, declarer, findings)) {
            if (declared_level(chain, claims, declarer, account, stated_member_of, &own, findings)) {
                orgs->path[orgs->length++] = own;
            }
        } else if (!chain->complete) {
            orgs->length = 0;
        } else if (stated_member_of != NULL && stated_member_of->id != NULL &&
                   add_confirmation(claims, stated_member_of) != NAULA_OK) {
            findings->out_of_memory = 1;
        } else if (claims->confirmation_count == 0) {
            check_add(findings, CHECK_NOTE, "org-unheld", NULL,
                      "no org holds %s account %s, so only the name's shape is checked there", account->provider,
                      account->account);
        }
        if (orgs->length == 0 && chain->complete && claims->confirmation_count > 0 &&
            !findings->out_of_memory) {
            confirmed_level(context, chain, claims, account, orgs, findings);
        }
    }
    release_claims(claims);
    naula_memory_release(claims);
    naula_memory_release(declarer);
    if (orgs->length > 0) {
        place_own(&chain->levels[orgs->path[0]], topics, served_topics);
    }
    climb(context, chain, orgs, findings);
    return findings->out_of_memory ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

void check_naming_chain_release(check_naming_chain *chain) {
    for (size_t index = 0; index < chain->resolution_count; index++) {
        naula_resolution_release(&chain->resolutions[index]);
    }
    memset(chain, 0, sizeof *chain);
}

int check_naming_lists_account(const check_naming_chain *chain, const check_account_orgs *orgs,
                               const check_account *account) {
    for (size_t index = 0; index < orgs->length; index++) {
        const check_naming_level *level = &chain->levels[orgs->path[index]];
        size_t entries = 0;
        if (check_accounts_hold(&level->declaring_accounts, account) ||
            lists_account(level->org->accounts, level->org->account_count, account) ||
            entry_listing(level->org, account, &entries) != NULL) {
            return 1;
        }
    }
    return 0;
}

int check_naming_names_products(const check_naming_chain *chain, const check_account *account) {
    for (size_t index = 0; index < chain->count; index++) {
        const naula_org_declaration *org = chain->levels[index].org;
        if (naula_org_repo_names_are_products(org) && lists_account(org->accounts, org->account_count, account)) {
            return 1;
        }
    }
    return 0;
}

/** The `index`th word of `name`, words being what lies between `-`, `.` and `_`; 0 past the last. */
static int word_at(const char *name, size_t index, char *word, size_t capacity) {
    const char *start = name;
    for (size_t skipped = 0; skipped < index; skipped++) {
        start += strcspn(start, "-._");
        if (*start == '\0') {
            return 0;
        }
        start++;
    }
    size_t length = strcspn(start, "-._");
    if (length >= capacity) {
        length = capacity - 1;
    }
    for (size_t at = 0; at < length; at++) {
        word[at] = (char)tolower((unsigned char)start[at]);
    }
    word[length] = '\0';
    return 1;
}

static int is_listed(char *const *items, size_t count, const char *word) {
    for (size_t index = 0; index < count; index++) {
        if (strcmp(items[index], word) == 0) {
            return 1;
        }
    }
    return 0;
}

static int ends_with_one(char *const *items, size_t count, const char *word) {
    size_t length = strlen(word);
    for (size_t index = 0; index < count; index++) {
        size_t ending = strlen(items[index]);
        if (ending <= length && strcmp(word + length - ending, items[index]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int starts_with_ignoring_case(const char *name, const char *prefix) {
    for (; *prefix != '\0'; name++, prefix++) {
        if (*name == '\0' || tolower((unsigned char)*name) != *prefix) {
            return 0;
        }
    }
    return 1;
}

static int is_lowercase_words(const char *name) {
    int previous_was_separator = 1;
    for (const char *at = name; *at != '\0'; at++) {
        int separator = *at == '-';
        if ((separator && previous_was_separator) || (!separator && !((*at >= 'a' && *at <= 'z') ||
                                                                      (*at >= '0' && *at <= '9')))) {
            return 0;
        }
        previous_was_separator = separator;
    }
    return !previous_was_separator;
}

static void check_words(const check_naming_level *level, const naula_naming *naming, const char *name,
                        check_findings *findings) {
    char word[128];
    for (size_t index = 0; word_at(name, index, word, sizeof word); index++) {
        if (is_listed(naming->abbreviations, naming->abbreviation_count, word) ||
            ends_with_one(naming->abbreviation_endings, naming->abbreviation_ending_count, word)) {
            check_add(findings, CHECK_ERROR, "name-abbreviation", RENAME_FIX,
                      "the naming of %s: %s uses the abbreviation \"%s\"", level->org->name, name, word);
        }
        if (is_listed(naming->retired, naming->retired_count, word)) {
            check_add(findings, CHECK_ERROR, "name-retired", RENAME_FIX, "the naming of %s: %s uses the retired name "
                      "\"%s\"", level->org->name, name, word);
        }
    }
    for (size_t index = 0; index < naming->retired_prefix_count; index++) {
        if (starts_with_ignoring_case(name, naming->retired_prefixes[index])) {
            check_add(findings, CHECK_ERROR, "name-retired", RENAME_FIX,
                      "the naming of %s: %s starts with the retired \"%s\"", level->org->name, name,
                      naming->retired_prefixes[index]);
        }
    }
}

static void check_roles(const check_naming_level *level, const naula_naming *naming, const naula_repo_file *file,
                        check_findings *findings) {
    char last[128] = "";
    char word[128];
    for (size_t index = 0; word_at(file->name, index, word, sizeof word); index++) {
        snprintf(last, sizeof last, "%s", word);
    }
    for (size_t role = 0; role < naming->role_count; role++) {
        if (!is_listed(file->metadata.topics, file->metadata.topic_count, naming->role_topics[role])) {
            continue;
        }
        if (strcmp(last, naming->role_words[role]) != 0) {
            check_add(findings, CHECK_ERROR, "name-role", RENAME_FIX,
                      "the naming of %s: %s carries the topic %s, so its name must end in -%s", level->org->name,
                      file->name, naming->role_topics[role], naming->role_words[role]);
        }
    }
}

static int part_is_in(const check_naming_level *level, char *const *parts, size_t count) {
    return level->part != NULL && is_listed(parts, count, level->part);
}

static void check_shared_names(const check_naming_level *level, const naula_naming *naming, const char *name,
                               check_findings *findings) {
    char lowered[128];
    snprintf(lowered, sizeof lowered, "%s", name);
    for (char *at = lowered; *at != '\0'; at++) {
        *at = (char)tolower((unsigned char)*at);
    }
    if (!is_listed(naming->shared_names, naming->shared_name_count, lowered) || level->part == NULL ||
        part_is_in(level, naming->shared, naming->shared_count)) {
        return;
    }
    check_add(findings, CHECK_ERROR, "name-shared-only", RENAME_FIX,
              "the naming of %s: the name %s belongs to shared, and this repo is in %s, so name it %s-%s",
              level->org->name, name, level->part, level->part, lowered);
}

static int uses_parts(const naula_naming *naming) {
    return naming->shared_name_count > 0 || naming->shared_count > 0 || naming->application_count > 0;
}

void check_naming_name(const check_naming_chain *chain, const naula_repo_file *file, check_findings *findings) {
    for (size_t index = 0; index < chain->count; index++) {
        const check_naming_level *level = &chain->levels[index];
        const naula_naming *naming = naula_org_naming(level->org);
        if (naming == NULL) {
            continue;
        }
        if (naming->lowercase_words && !is_lowercase_words(file->name)) {
            check_add(findings, CHECK_ERROR, "name-not-lowercase-words", RENAME_FIX,
                      "the naming of %s: %s is not lowercase words of letters and digits joined by single hyphens",
                      level->org->name, file->name);
        }
        check_words(level, naming, file->name, findings);
        check_roles(level, naming, file, findings);
        if (level->part_ambiguous && uses_parts(naming)) {
            check_add(findings, CHECK_ERROR, "project-ambiguous", "keep one topic naming a project of the org",
                      "the naming of %s: two topics of %s name its projects, so its project is unknown",
                      level->org->name, file->name);
        }
        check_shared_names(level, naming, file->name, findings);
    }
}

static size_t add_unique_account(check_account *accounts, size_t count, size_t capacity, check_account account,
                                 int *overflowed) {
    if (account.provider == NULL || account.account == NULL) {
        return count;
    }
    for (size_t index = 0; index < count; index++) {
        if (check_same_account(&accounts[index], &account)) {
            return count;
        }
    }
    if (count == capacity) {
        *overflowed = 1;
        return count;
    }
    accounts[count] = account;
    return count + 1;
}

size_t check_naming_unique_accounts(const check_naming_level *level, check_account *accounts, size_t capacity,
                                    int *overflowed) {
    size_t count = 0;
    *overflowed = level->declaring_accounts.overflowed;
    if (level->org == level->declaring) {
        for (size_t index = 0; index < level->declaring_accounts.count; index++) {
            count = add_unique_account(accounts, count, capacity, level->declaring_accounts.items[index], overflowed);
        }
    }
    for (size_t index = 0; index < level->org->account_count; index++) {
        count = add_unique_account(accounts, count, capacity, account_of_home(&level->org->accounts[index]),
                                   overflowed);
    }
    for (size_t entry = 0; entry < level->org->suborg_count; entry++) {
        const naula_org_declaration *suborg = &level->org->suborgs[entry];
        for (size_t index = 0; index < suborg->account_count; index++) {
            count = add_unique_account(accounts, count, capacity, account_of_home(&suborg->accounts[index]),
                                       overflowed);
        }
    }
    return count;
}

/** Shared by the change's project or the one its base version names, so moving out of shared is checked once more. */
static int makes_shared(const check_naming_level *level) {
    const naula_naming *naming = naula_org_naming(level->org);
    return naming != NULL && naming->application_count > 0 &&
           (part_is_in(level, naming->shared, naming->shared_count) ||
            (level->served_part != NULL && is_listed(naming->shared, naming->shared_count, level->served_part)));
}

int check_naming_needs_dependencies(const check_naming_chain *chain) {
    for (size_t index = 0; index < chain->count; index++) {
        if (makes_shared(&chain->levels[index])) {
            return 1;
        }
    }
    return 0;
}

static int lists_level_account(const check_naming_level *level, const check_account *account) {
    if (check_accounts_hold(&level->declaring_accounts, account) ||
        lists_account(level->org->accounts, level->org->account_count, account)) {
        return 1;
    }
    size_t entries = 0;
    return entry_listing(level->org, account, &entries) != NULL;
}

/**
 * Whether a dependency's account can belong to an org this chain reaches: one of its levels' accounts, their
 * `suborgs` entries', or an org a top level holds in `hold`, whose declaring repo is read to know its accounts. A
 * dependency anywhere else is in no part of these orgs, so its account is never read. `placed` is 0 when a held org
 * could not be read.
 */
static int is_reachable(cli_context *context, const check_naming_chain *chain, const check_account *account,
                        int *placed) {
    for (size_t index = 0; index < chain->count; index++) {
        if (lists_level_account(&chain->levels[index], account)) {
            return 1;
        }
    }
    for (size_t index = 0; index < chain->count; index++) {
        const naula_org_declaration *org = chain->levels[index].org;
        for (size_t held = 0; org->parent == NULL && held < org->hold_count; held++) {
            if (org->hold[held].id == NULL) {
                continue;
            }
            naula_resolution resolution;
            memset(&resolution, 0, sizeof resolution);
            resolution.size = sizeof resolution;
            naula_refusal refusal = cli_fresh_refusal();
            naula_status status = cli_resolve(context, &org->hold[held], &resolution, &refusal);
            int found = 0;
            if (status == NAULA_OK && resolution.state == NAULA_CURRENT && resolution.home_count > 0) {
                check_accounts accounts;
                memset(&accounts, 0, sizeof accounts);
                check_accounts_of_resolution(&resolution, &accounts);
                found = check_accounts_hold(&accounts, account);
            } else {
                *placed = 0;
            }
            naula_resolution_release(&resolution);
            if (found || !*placed) {
                return found;
            }
        }
    }
    return 0;
}

static void copy_part(char *part, size_t capacity, const char *text) {
    snprintf(part, capacity, "%s", text == NULL ? "" : text);
}

static void part_from_own_chain(cli_context *context, const check_naming_level *level,
                                const naula_resolution *resolution, const check_account *account, char *part,
                                size_t capacity, int *placed) {
    check_findings *ignored = naula_memory_allocate(sizeof *ignored);
    check_naming_chain *chain = naula_memory_allocate(sizeof *chain);
    *placed = 0;
    if (ignored != NULL && chain != NULL) {
        memset(ignored, 0, sizeof *ignored);
        check_naming_chain_start(chain);
        check_naming_add_account(context, chain, account, NULL, &resolution->file.metadata, NULL, NULL, ignored);
        *placed = chain->complete && !ignored->out_of_memory;
        for (size_t index = 0; *placed && index < chain->count && part[0] == '\0'; index++) {
            if (is_same_level(&chain->levels[index], level->org, level->declaring_id)) {
                copy_part(part, capacity, chain->levels[index].part);
            }
        }
        check_findings_release(ignored);
        check_naming_chain_release(chain);
    }
    naula_memory_release(ignored);
    naula_memory_release(chain);
}

/**
 * What the dependency is to `level` by one account its admitted homes sit in, as its host answered: the org's own
 * account places it by its project, an account a `suborgs` entry lists places it in that sub-org. A dependency in
 * neither is placed by the chain its own account climbs, as the checked repo's is. `part` is empty for none, and
 * `placed` 0 when that chain could not be read.
 */
static void dependency_part(cli_context *context, const check_naming_chain *chain, const check_naming_level *level,
                            const naula_resolution *resolution, const check_account *account, char *part,
                            size_t capacity, int *placed) {
    *placed = 1;
    part[0] = '\0';
    int ambiguous = 0;
    int in_org = lists_account(level->org->accounts, level->org->account_count, account);
    size_t entries = 0;
    const naula_org_declaration *entry = entry_listing(level->org, account, &entries);
    if (in_org && (entry == NULL ||
                   (level->org == level->declaring && check_accounts_hold(&level->declaring_accounts, account)))) {
        copy_part(part, capacity, project_of(level->org, &resolution->file.metadata, &ambiguous));
        *placed = !ambiguous;
    } else if (entry != NULL) {
        copy_part(part, capacity, entry->name);
        *placed = entries == 1;
    } else if (is_reachable(context, chain, account, placed)) {
        part_from_own_chain(context, level, resolution, account, part, capacity, placed);
    }
}

void check_naming_dependency(cli_context *context, const check_naming_chain *chain, const naula_dependency *dependency,
                             size_t index, naula_status status, const naula_resolution *resolution,
                             check_findings *findings) {
    for (size_t at = 0; at < chain->count; at++) {
        const check_naming_level *level = &chain->levels[at];
        if (!makes_shared(level)) {
            continue;
        }
        const naula_naming *naming = naula_org_naming(level->org);
        if (dependency->reference.id == NULL || status != NAULA_OK || resolution->state != NAULA_CURRENT ||
            resolution->home_count == 0) {
            check_add(findings, CHECK_ERROR, "naming-unverifiable", PLACE_FIX,
                      "the naming of %s: this shared repo's dependencies[%zu] (%s) could not be placed, so whether it "
                      "is an application repo is unknown",
                      level->org->name, index, cli_dependency_label(dependency));
            continue;
        }
        check_accounts accounts;
        memset(&accounts, 0, sizeof accounts);
        check_accounts_of_resolution(resolution, &accounts);
        int placed = !accounts.overflowed;
        char part[128] = "";
        for (size_t account = 0; placed && account < accounts.count; account++) {
            char found[128];
            dependency_part(context, chain, level, resolution, &accounts.items[account], found, sizeof found,
                            &placed);
            if (placed && found[0] != '\0' &&
                (part[0] == '\0' || is_listed(naming->applications, naming->application_count, found))) {
                copy_part(part, sizeof part, found);
            }
        }
        if (!placed) {
            check_add(findings, CHECK_ERROR, "naming-unverifiable", UNREAD_FIX,
                      "the naming of %s: the org of dependencies[%zu] (%s) could not be read", level->org->name, index,
                      cli_dependency_label(dependency));
        } else if (part[0] != '\0' && is_listed(naming->applications, naming->application_count, part)) {
            check_add(findings, CHECK_ERROR, "shared-depends-on-application", APPLICATION_FIX,
                      "the naming of %s: this repo is in %s, which is shared, and dependencies[%zu] (%s) is in the "
                      "application %s",
                      level->org->name, level->part == NULL ? level->served_part : level->part, index,
                      cli_dependency_label(dependency), part);
        }
    }
}
