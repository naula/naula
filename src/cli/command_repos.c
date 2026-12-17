#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "naula/home.h"
#include "naula/memory.h"
#include "naula/resolve.h"
#include "sync_internal.h"

#define VISIBLE_UNKNOWN (-1)

/**
 * One declared account: how it was listed, whether the org holds it, and why not where it was not listed. `own` says
 * the repo declaring the org lists it as the org's own, `own_index` among them, and not for a `suborgs` entry;
 * `undecided` says no answer told whether the org holds it, and `may_hide` that its listing may lack repos.
 */
typedef struct repos_account {
    const naula_home *declared;
    int anonymous;
    int listed;
    int held;
    int visibility_unknown;
    int own;
    size_t own_index;
    int undecided;
    int may_hide;
    char code[64];
    char detail[1024];
} repos_account;

/**
 * One repo one account listed, before repos are merged by id; `id` is NULL for one whose history was not read. A
 * `copy` is a listing of an id another account of the org serves as the admitted home, with the verdict that says so.
 * `confirms` says its true version names this org with `memberOf`, `names_another_org` that it speaks for another, and
 * `file_unread` that what it names is unknown.
 */
typedef struct repos_listing {
    size_t account;
    uint64_t number;
    char *place;
    char *id;
    char *name;
    char *host_name;
    int confirms;
    int names_another_org;
    int file_unread;
    char unread[64];
    int archived;
    int visible;
    int merged;
    int copy;
    char code[64];
    char detail[256];
} repos_listing;

typedef struct repos_run {
    cli_context *context;
    const naula_org_declaration *org;
    const char *declaring_id;
    const naula_resolution *declaring;
    repos_account *accounts;
    size_t account_count;
    repos_listing *listings;
    size_t listing_count;
} repos_run;

static int same_text(const char *left, const char *right) {
    return (left == NULL && right == NULL) || (left != NULL && right != NULL && strcmp(left, right) == 0);
}

static naula_home home_at(const char *provider, const char *host, const char *account) {
    naula_home home;
    memset(&home, 0, sizeof home);
    home.size = sizeof home;
    home.kind = NAULA_HOME_PROVIDER;
    home.provider = (char *)provider;
    home.host = (char *)host;
    home.account = (char *)account;
    return home;
}

static naula_status add_account(repos_run *run, const naula_home *declared) {
    if (declared->kind != NAULA_HOME_PROVIDER) {
        return NAULA_OK;
    }
    for (size_t index = 0; index < run->account_count; index++) {
        if (cli_same_account(run->accounts[index].declared, declared)) {
            return NAULA_OK;
        }
    }
    repos_account *grown = naula_memory_reallocate(run->accounts, (run->account_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    run->accounts = grown;
    memset(&grown[run->account_count], 0, sizeof *grown);
    grown[run->account_count++].declared = declared;
    return NAULA_OK;
}

/** Marks the accounts the org lists as its own, which only an org declared by its own repo has (spec 8.2.1 rule 6). */
static void mark_own_accounts(repos_run *run) {
    if (run->org != run->declaring->file.org) {
        return;
    }
    for (size_t listed = run->org->account_count; listed > 0; listed--) {
        const naula_home *each = &run->org->accounts[listed - 1];
        for (size_t index = 0; index < run->account_count; index++) {
            if (cli_same_account(run->accounts[index].declared, each)) {
                run->accounts[index].own = 1;
                run->accounts[index].own_index = listed - 1;
            }
        }
    }
}

static naula_status add_declared_accounts(repos_run *run, const naula_org_declaration *org) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < org->account_count; index++) {
        status = add_account(run, &org->accounts[index]);
    }
    for (size_t index = 0; status == NAULA_OK && index < org->suborg_count; index++) {
        status = add_declared_accounts(run, &org->suborgs[index]);
    }
    return status;
}

/** Whether the declaring repo is an admitted home in the account at its true tip (spec 8.2). */
static int declares_in(const repos_run *run, const naula_home *declared) {
    for (size_t index = 0; index < run->declaring->home_count; index++) {
        const naula_place *home = &run->declaring->homes[index];
        naula_home served = home_at(home->provider, home->host, run->declaring->repositories[index].account);
        if (home->kind == NAULA_HOME_PROVIDER && cli_same_account(declared, &served)) {
            return 1;
        }
    }
    return 0;
}

static void note_account(repos_account *account, const char *code, const naula_refusal *refusal) {
    snprintf(account->code, sizeof account->code, "%s", refusal->code[0] == '\0' ? code : refusal->code);
    snprintf(account->detail, sizeof account->detail, "%s", refusal->detail);
}

static repos_listing *new_listing(repos_run *run) {
    repos_listing *grown = naula_memory_reallocate(run->listings, (run->listing_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NULL;
    }
    run->listings = grown;
    repos_listing *listing = &grown[run->listing_count++];
    memset(listing, 0, sizeof *listing);
    return listing;
}

static void release_listing(repos_listing *listing) {
    naula_memory_release(listing->place);
    naula_memory_release(listing->id);
    naula_memory_release(listing->name);
    naula_memory_release(listing->host_name);
}

/** The repo.json the listed repo serves on `branch`: its stated name and id; nothing for an unadopted one. */
static naula_status read_listed_file(repos_run *run, const naula_place *place, const char *branch,
                                     repos_listing *listing, char **stated_id) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_read_home_file(run->context, place, branch, &bytes, &length, &refusal);
    if (status != NAULA_OK) {
        listing->file_unread = status != NAULA_NOT_FOUND;
        return status == NAULA_NOT_FOUND ? NAULA_OK : status;
    }
    naula_repo_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    status = naula_repo_file_parse(bytes, length, &file, &refusal);
    naula_memory_release(bytes);
    if (status == NAULA_OK) {
        listing->name = file.name == NULL ? NULL : naula_memory_duplicate_text(file.name);
        *stated_id = file.id == NULL ? NULL : naula_memory_duplicate_text(file.id);
        status = (file.name != NULL && listing->name == NULL) || (file.id != NULL && *stated_id == NULL)
                     ? NAULA_OUT_OF_MEMORY
                     : NAULA_OK;
    } else if (status != NAULA_OUT_OF_MEMORY) {
        listing->file_unread = strcmp(refusal.code, "repo-file-format-one") != 0;
        status = NAULA_OK;
    }
    naula_repo_file_release(&file);
    return status;
}

/** The listed repo's id: its history's first-parent root, or the fork exception its repo.json states. */
static naula_status read_listed_id(repos_run *run, const naula_place *place, const naula_repository *listed,
                                   repos_listing *listing) {
    naula_id id;
    char *branch = NULL;
    char *stated = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_clone_url_is_allowed(listed->clone_url)
                              ? cli_history_id(run->context->history, listed->clone_url, listed->default_branch, NULL,
                                               &id, &branch, &refusal)
                              : NAULA_REFUSED;
    if (status == NAULA_OK) {
        status = read_listed_file(run, place, branch, listing, &stated);
    }
    if (status == NAULA_OK && stated != NULL) {
        naula_id_release(&id);
        naula_memory_release(branch);
        branch = NULL;
        status = cli_history_id(run->context->history, listed->clone_url, listed->default_branch, stated, &id, &branch,
                                &refusal);
    }
    if (status == NAULA_OK) {
        listing->id = stated != NULL ? naula_memory_duplicate_text(stated) : cli_format("git:%s", id.commit);
        naula_id_release(&id);
        status = listing->id == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else if (status != NAULA_OUT_OF_MEMORY) {
        listing->file_unread = status != NAULA_NOT_FOUND;
        snprintf(listing->unread, sizeof listing->unread, "%s",
                 status == NAULA_NOT_FOUND ? "repo-empty" : refusal.code[0] == '\0' ? "unreadable" : refusal.code);
        status = NAULA_OK;
    }
    naula_memory_release(stated);
    naula_memory_release(branch);
    return status;
}

static int is_listed(const naula_repository *list, size_t count, uint64_t number) {
    for (size_t index = 0; index < count; index++) {
        if (list[index].number == number) {
            return 1;
        }
    }
    return 0;
}

static naula_status add_listing(repos_run *run, size_t account, const naula_repository *listed,
                                const naula_repository *anonymous, size_t anonymous_count) {
    const naula_home *declared = run->accounts[account].declared;
    naula_place place = {sizeof place, NAULA_HOME_PROVIDER, declared->provider, declared->host, listed->number,
                         NULL, NULL};
    repos_listing *listing = new_listing(run);
    if (listing == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    listing->account = account;
    listing->number = listed->number;
    listing->archived = listed->archived;
    listing->visible = run->accounts[account].anonymous            ? 1
                       : run->accounts[account].visibility_unknown ? VISIBLE_UNKNOWN
                                                                   : is_listed(anonymous, anonymous_count, listed->number);
    listing->place = naula_place_text(&place);
    listing->host_name = listed->name == NULL ? NULL : naula_memory_duplicate_text(listed->name);
    if (listing->place == NULL || (listed->name != NULL && listing->host_name == NULL)) {
        return NAULA_OUT_OF_MEMORY;
    }
    return read_listed_id(run, &place, listed, listing);
}

/**
 * Lists the account with the user's own credential where git holds one, and once more without it, since a repo the
 * anonymous listing shows is the one anybody can see; with no credential the one listing is anonymous.
 */
static naula_status list_account(repos_run *run, size_t which) {
    repos_account *account = &run->accounts[which];
    const naula_home *declared = account->declared;
    naula_refusal refusal = cli_fresh_refusal();
    const naula_provider *provider = naula_providers_find(run->context->providers, declared->provider, &refusal);
    if (provider == NULL) {
        note_account(account, "provider-unknown", &refusal);
        return NAULA_OK;
    }
    const char *token = cli_credentials_token(run->context->credentials, declared->provider, declared->host);
    account->anonymous = token == NULL;
    naula_repository *listed = NULL;
    size_t count = 0;
    naula_status status =
        provider->list_repos(provider->context, declared->host, declared->account, token, &listed, &count, &refusal);
    if (status != NAULA_OK) {
        note_account(account, "account-unlisted", &refusal);
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    account->listed = 1;
    status = cli_listing_may_hide(run->context, declared, &account->may_hide);
    naula_repository *anonymous = NULL;
    size_t anonymous_count = 0;
    if (status == NAULA_OK && token != NULL) {
        naula_refusal anonymous_refusal = cli_fresh_refusal();
        status = provider->list_repos(provider->context, declared->host, declared->account, NULL, &anonymous,
                                      &anonymous_count, &anonymous_refusal);
        account->visibility_unknown = status != NAULA_OK;
        status = status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        status = add_listing(run, which, &listed[index], anonymous, anonymous_count);
    }
    naula_repository_list_release(anonymous, anonymous_count);
    naula_repository_list_release(listed, count);
    return status;
}

static naula_place place_of(const repos_run *run, const repos_listing *listing) {
    const naula_home *declared = run->accounts[listing->account].declared;
    naula_place place = {sizeof place, NAULA_HOME_PROVIDER, declared->provider, declared->host, listing->number,
                         NULL, NULL};
    return place;
}

static const naula_verdict *verdict_at(const naula_resolution *resolution, const naula_place *place) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_place *home = &resolution->verdicts[index].home;
        if (home->kind == NAULA_HOME_PROVIDER && same_text(home->provider, place->provider) &&
            same_text(home->host, place->host) && home->number == place->number) {
            return &resolution->verdicts[index];
        }
    }
    return NULL;
}

/**
 * Which org the listed repo speaks for, judged as the layout judges it: from its true version, and only where custody
 * admits this home, so a copy speaks for none; an archived or unadopted repo names none.
 */
static naula_status read_claim(repos_run *run, repos_listing *listing) {
    if (listing->archived || listing->id == NULL || listing->name == NULL) {
        return NAULA_OK;
    }
    naula_place place = place_of(run, listing);
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = listing->id;
    reference.at = &place;
    reference.at_count = 1;
    naula_resolution resolution;
    memset(&resolution, 0, sizeof resolution);
    resolution.size = sizeof resolution;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_resolve(run->context, &reference, &resolution, &refusal);
    const naula_verdict *verdict = verdict_at(&resolution, &place);
    if (status == NAULA_OK && resolution.state != NAULA_STALE && verdict != NULL) {
        const naula_reference *member_of = resolution.file.member_of;
        listing->confirms = verdict->admitted && member_of != NULL && same_text(member_of->id, run->declaring_id);
        listing->names_another_org =
            verdict->admitted && cli_names_another_org(&resolution.file, listing->id, run->declaring_id);
    } else {
        listing->file_unread = verdict == NULL || !cli_is_copy(verdict);
    }
    naula_resolution_release(&resolution);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static naula_status read_claims(repos_run *run, size_t which) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->listing_count; index++) {
        if (run->listings[index].account == which) {
            status = read_claim(run, &run->listings[index]);
        }
    }
    return status;
}

/** Whether a repo listed in the account confirms the org with memberOf. */
static int is_confirmed(const repos_run *run, size_t which) {
    for (size_t index = 0; index < run->listing_count; index++) {
        if (run->listings[index].account == which && run->listings[index].confirms) {
            return 1;
        }
    }
    return 0;
}

/**
 * Holds one of the org's own accounts whose owner also owns the account its declaring repo is served from, unless an
 * unarchived repo there speaks for another org. One that could not be read, or that the listing may hide, may speak for
 * one, so it leaves the account undecided, as an unheard owner does.
 */
static naula_status judge_ownership(repos_run *run, size_t which) {
    repos_account *account = &run->accounts[which];
    int unread = account->may_hide;
    for (size_t index = 0; index < run->listing_count; index++) {
        const repos_listing *each = &run->listings[index];
        if (each->account == which && !each->archived && each->names_another_org) {
            return NAULA_OK;
        }
        unread |= each->account == which && !each->archived && each->file_unread;
    }
    cli_ownership ownership = CLI_OWNERSHIP_NONE;
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = cli_extra_account_ownership(run->context, run->org, account->own_index, run->declaring,
                                                      &ownership, &ignored);
    account->held = ownership == CLI_OWNERSHIP_HELD && !unread;
    account->undecided = ownership != CLI_OWNERSHIP_NONE && !account->held;
    return status;
}

/** An account other than the declaring repo's is held once a repo listed there, or its owner, confirms the org. */
static naula_status judge_held(repos_run *run) {
    for (size_t index = 0; index < run->account_count; index++) {
        repos_account *account = &run->accounts[index];
        account->held = declares_in(run, account->declared);
        naula_status status = account->held ? NAULA_OK : read_claims(run, index);
        account->held = account->held || is_confirmed(run, index);
        if (status == NAULA_OK && account->listed && !account->held && account->own) {
            status = judge_ownership(run, index);
        }
        if (status != NAULA_OK) {
            return status;
        }
        if (account->listed && !account->held) {
            snprintf(account->code, sizeof account->code, "account-not-owned");
            snprintf(account->detail, sizeof account->detail,
                     account->undecided
                         ? "the repo declaring %s is not under this account and no repo of it confirms the org with "
                           "memberOf, and who owns it or what every repo of it names could not be read, so its "
                           "repos are left out"
                         : "the repo declaring %s is not under this account, no repo of it confirms the org with "
                           "memberOf, and the credential in use is not shown to own both accounts, so its repos are "
                           "not the org's",
                     run->org->name == NULL ? "the org" : run->org->name);
        } else if (account->may_hide) {
            snprintf(account->code, sizeof account->code, "listing-may-hide");
            snprintf(account->detail, sizeof account->detail,
                     account->anonymous
                         ? "it was listed with no credential, which shows no private repo"
                         : "the credential in use does not say it sees every repo of the account, so one it may not "
                           "see is missing here without a word; on GitHub a classic token with the repo scope sees "
                           "them all");
        }
    }
    return NAULA_OK;
}

static int counts(const repos_run *run, const repos_listing *listing) {
    return run->accounts[listing->account].held;
}

static int is_complete(const repos_run *run) {
    for (size_t index = 0; index < run->account_count; index++) {
        if (!run->accounts[index].listed || run->accounts[index].visibility_unknown ||
            run->accounts[index].undecided || run->accounts[index].may_hide) {
            return 0;
        }
    }
    for (size_t index = 0; index < run->listing_count; index++) {
        if (counts(run, &run->listings[index]) && run->listings[index].id == NULL) {
            return 0;
        }
    }
    return 1;
}

#define REPO_HOME_LIMIT 16

/** Whether custody judges the listing: it states a repo file and its home is not archived. */
static int is_judged(const repos_listing *listing) {
    return listing->name != NULL && !listing->archived;
}

/** The listings of `listings[first]`'s id in held accounts; `contended` when sync would judge between them. */
static size_t members_of(const repos_run *run, size_t first, size_t *members, size_t capacity, int *contended) {
    size_t count = 0;
    *contended = 0;
    for (size_t index = first; index < run->listing_count && count < capacity; index++) {
        const repos_listing *each = &run->listings[index];
        if (counts(run, each) && same_text(each->id, run->listings[first].id)) {
            *contended |= each->account != run->listings[first].account || (each->archived && index != first) ||
                          (run->listings[first].archived && index != first);
            members[count++] = index;
        }
    }
    return count;
}

static void mark_copy(repos_listing *listing, const naula_verdict *verdict) {
    listing->copy = 1;
    snprintf(listing->code, sizeof listing->code, "copy-of");
    if (verdict != NULL && !verdict->admitted) {
        snprintf(listing->code, sizeof listing->code, "%s", verdict->code);
        snprintf(listing->detail, sizeof listing->detail, "%s", verdict->detail);
    } else if (!is_judged(listing)) {
        snprintf(listing->detail, sizeof listing->detail, "%s",
                 listing->archived ? "it serves the history of an adopted repo from an archived home, which custody "
                                     "never judges"
                                   : "it serves the history of an adopted repo without its repo file");
    } else {
        snprintf(listing->detail, sizeof listing->detail, "custody did not admit this home at the true tip of its id");
    }
}

/**
 * Judges one id that two listings of the org carry the way sync does: custody resolves it from the listings it can
 * judge, and a listing it did not admit, archived or in another account than every admitted one, is a copy and never a
 * home.
 */
static naula_status judge_id(repos_run *run, const size_t *members, size_t count) {
    naula_place places[REPO_HOME_LIMIT];
    size_t judged = 0;
    for (size_t index = 0; index < count; index++) {
        if (is_judged(&run->listings[members[index]])) {
            places[judged++] = place_of(run, &run->listings[members[index]]);
        }
    }
    if (judged == 0) {
        return NAULA_OK;
    }
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = run->listings[members[0]].id;
    reference.at = places;
    reference.at_count = judged;
    naula_resolution resolution;
    memset(&resolution, 0, sizeof resolution);
    resolution.size = sizeof resolution;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_resolve(run->context, &reference, &resolution, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    int admitted[REPO_HOME_LIMIT] = {0};
    for (size_t index = 0; index < count; index++) {
        const repos_listing *listing = &run->listings[members[index]];
        naula_place place = place_of(run, listing);
        const naula_verdict *verdict = is_judged(listing) ? verdict_at(&resolution, &place) : NULL;
        admitted[index] = verdict != NULL && verdict->admitted;
    }
    for (size_t index = 0; index < count; index++) {
        repos_listing *listing = &run->listings[members[index]];
        int beside_a_home = 0;
        int any_home = 0;
        for (size_t other = 0; other < count; other++) {
            any_home |= admitted[other];
            beside_a_home |= admitted[other] && run->listings[members[other]].account == listing->account;
        }
        if (any_home && !admitted[index] && (listing->archived || !beside_a_home)) {
            naula_place place = place_of(run, listing);
            mark_copy(listing, is_judged(listing) ? verdict_at(&resolution, &place) : NULL);
        }
    }
    naula_resolution_release(&resolution);
    return NAULA_OK;
}

static naula_status judge_copies(repos_run *run) {
    naula_status status = NAULA_OK;
    for (size_t first = 0; status == NAULA_OK && first < run->listing_count; first++) {
        const repos_listing *listing = &run->listings[first];
        size_t members[REPO_HOME_LIMIT];
        int contended = 0;
        int earlier = 0;
        for (size_t index = 0; index < first && !earlier; index++) {
            earlier = counts(run, &run->listings[index]) && same_text(run->listings[index].id, listing->id);
        }
        if (listing->id == NULL || !counts(run, listing) || earlier) {
            continue;
        }
        size_t count = members_of(run, first, members, REPO_HOME_LIMIT, &contended);
        if (contended) {
            status = judge_id(run, members, count);
        }
    }
    return status;
}

static const char *visible_text(int visible) {
    return visible == VISIBLE_UNKNOWN ? "unknown" : visible ? "yes" : "no";
}

static const char *account_state(const repos_account *account) {
    return !account->listed ? "unlisted" : !account->held ? "not held" : account->anonymous ? "listed anonymously"
                                                                                           : "listed with credentials";
}

/** The listings of one repo: `first` and every later one of its id, each marked merged. */
static size_t gather_repo(repos_run *run, size_t first, const repos_listing **members, size_t capacity) {
    size_t count = 0;
    for (size_t index = first; index < run->listing_count && count < capacity; index++) {
        repos_listing *each = &run->listings[index];
        int belongs = index == first || (run->listings[first].id != NULL && same_text(each->id, run->listings[first].id));
        if (!each->merged && !each->copy && counts(run, each) && belongs) {
            each->merged = 1;
            members[count++] = each;
        }
    }
    return count;
}

static const char *repo_name(const repos_listing *const *members, size_t count) {
    for (size_t index = 0; index < count; index++) {
        if (members[index]->name != NULL) {
            return members[index]->name;
        }
    }
    return members[0]->host_name;
}

static int repo_archived(const repos_listing *const *members, size_t count) {
    for (size_t index = 0; index < count; index++) {
        if (!members[index]->archived) {
            return 0;
        }
    }
    return 1;
}

static int repo_visible(const repos_listing *const *members, size_t count) {
    int visible = 0;
    for (size_t index = 0; index < count; index++) {
        if (members[index]->visible == 1) {
            return 1;
        }
        visible = members[index]->visible == VISIBLE_UNKNOWN ? VISIBLE_UNKNOWN : visible;
    }
    return visible;
}

static void print_text(repos_run *run) {
    printf("org %s\n", run->org->name == NULL ? "" : run->org->name);
    for (size_t index = 0; index < run->account_count; index++) {
        const repos_account *account = &run->accounts[index];
        char *text = cli_account_text(account->declared);
        printf("account %s %s%s%s%s%s\n", text == NULL ? "(account)" : text, account_state(account),
               account->code[0] == '\0' ? "" : ": ", account->code, account->detail[0] == '\0' ? "" : ": ",
               account->detail);
        naula_memory_release(text);
    }
    for (size_t index = 0; index < run->listing_count; index++) {
        const repos_listing *members[REPO_HOME_LIMIT];
        size_t count = gather_repo(run, index, members, REPO_HOME_LIMIT);
        if (count == 0) {
            continue;
        }
        const char *name = repo_name(members, count);
        printf("repo %s %s archived %s visible %s homes", members[0]->id == NULL ? "(unread)" : members[0]->id,
               name == NULL ? "" : name, repo_archived(members, count) ? "yes" : "no",
               visible_text(repo_visible(members, count)));
        for (size_t home = 0; home < count; home++) {
            printf(" %s", members[home]->place);
        }
        printf("%s%s\n", members[0]->id == NULL ? " unread " : "", members[0]->id == NULL ? members[0]->unread : "");
        for (size_t copy = 0; members[0]->id != NULL && copy < run->listing_count; copy++) {
            const repos_listing *each = &run->listings[copy];
            if (each->copy && counts(run, each) && same_text(each->id, members[0]->id)) {
                printf("copy %s of %s: %s: %s\n", each->place, each->id, each->code, each->detail);
            }
        }
    }
}

static cJSON *visible_json(int visible) {
    return visible == VISIBLE_UNKNOWN ? cJSON_CreateNull() : cJSON_CreateBool(visible);
}

static cJSON *account_json(const repos_account *account) {
    const naula_home *declared = account->declared;
    cJSON *item = cJSON_CreateObject();
    int made = item != NULL && cJSON_AddStringToObject(item, "provider", declared->provider) != NULL &&
               (declared->host == NULL ? cJSON_AddNullToObject(item, "host") : cJSON_AddStringToObject(item, "host", declared->host)) != NULL &&
               cJSON_AddStringToObject(item, "account", declared->account) != NULL &&
               cJSON_AddBoolToObject(item, "listed", account->listed) != NULL &&
               cJSON_AddBoolToObject(item, "anonymous", account->anonymous) != NULL &&
               cJSON_AddBoolToObject(item, "held", account->held) != NULL &&
               cJSON_AddBoolToObject(item, "visibilityKnown", account->listed && !account->visibility_unknown) != NULL;
    if (made && account->code[0] != '\0') {
        made = cJSON_AddStringToObject(item, "code", account->code) != NULL &&
               cJSON_AddStringToObject(item, "detail", account->detail) != NULL;
    }
    if (!made) {
        cJSON_Delete(item);
        return NULL;
    }
    return item;
}

static cJSON *home_json(const repos_run *run, const repos_listing *listing) {
    cJSON *item = cJSON_CreateObject();
    cJSON *visible = visible_json(listing->visible);
    int made = item != NULL && visible != NULL && cJSON_AddStringToObject(item, "home", listing->place) != NULL &&
               cJSON_AddStringToObject(item, "account", run->accounts[listing->account].declared->account) != NULL &&
               (listing->host_name == NULL || cJSON_AddStringToObject(item, "name", listing->host_name) != NULL) &&
               cJSON_AddBoolToObject(item, "archived", listing->archived) != NULL &&
               cJSON_AddItemToObject(item, "visible", visible);
    if (!made) {
        cJSON_Delete(visible);
        cJSON_Delete(item);
        return NULL;
    }
    return item;
}

/** Adds `copies` to `item` when another account of the org serves `first`'s id as a copy, each with its verdict. */
static int add_copies_json(const repos_run *run, const repos_listing *first, cJSON *item) {
    cJSON *copies = NULL;
    for (size_t index = 0; first->id != NULL && index < run->listing_count; index++) {
        const repos_listing *each = &run->listings[index];
        if (!each->copy || !counts(run, each) || !same_text(each->id, first->id)) {
            continue;
        }
        if (copies == NULL && (copies = cJSON_AddArrayToObject(item, "copies")) == NULL) {
            return 0;
        }
        cJSON *copy = home_json(run, each);
        if (copy == NULL || !cJSON_AddItemToArray(copies, copy)) {
            cJSON_Delete(copy);
            return 0;
        }
        if (cJSON_AddStringToObject(copy, "code", each->code) == NULL ||
            cJSON_AddStringToObject(copy, "detail", each->detail) == NULL) {
            return 0;
        }
    }
    return 1;
}

static cJSON *repo_json(const repos_run *run, const repos_listing *const *members, size_t count) {
    cJSON *item = cJSON_CreateObject();
    cJSON *homes = cJSON_CreateArray();
    cJSON *visible = visible_json(repo_visible(members, count));
    const char *name = repo_name(members, count);
    int made = item != NULL && homes != NULL && visible != NULL &&
               (members[0]->id == NULL ? cJSON_AddNullToObject(item, "id") : cJSON_AddStringToObject(item, "id", members[0]->id)) != NULL &&
               (name == NULL || cJSON_AddStringToObject(item, "name", name) != NULL) &&
               cJSON_AddBoolToObject(item, "archived", repo_archived(members, count)) != NULL &&
               cJSON_AddItemToObject(item, "visible", visible);
    if (!made) {
        cJSON_Delete(visible);
    }
    made = made && (members[0]->id != NULL || cJSON_AddStringToObject(item, "unread", members[0]->unread) != NULL);
    for (size_t index = 0; made && index < count; index++) {
        cJSON *home = home_json(run, members[index]);
        made = home != NULL && cJSON_AddItemToArray(homes, home);
    }
    if (made && cJSON_AddItemToObject(item, "homes", homes)) {
        if (add_copies_json(run, members[0], item)) {
            return item;
        }
        homes = NULL;
    }
    cJSON_Delete(homes);
    cJSON_Delete(item);
    return NULL;
}

static int print_json(repos_run *run) {
    cJSON *root = cJSON_CreateObject();
    cJSON *accounts = cJSON_CreateArray();
    cJSON *repos = cJSON_CreateArray();
    int made = root != NULL && accounts != NULL && repos != NULL &&
               cJSON_AddStringToObject(root, "org", run->org->name == NULL ? "" : run->org->name) != NULL &&
               cJSON_AddStringToObject(root, "declaringId", run->declaring_id) != NULL &&
               cJSON_AddBoolToObject(root, "complete", is_complete(run)) != NULL;
    for (size_t index = 0; made && index < run->account_count; index++) {
        cJSON *account = account_json(&run->accounts[index]);
        made = account != NULL && cJSON_AddItemToArray(accounts, account);
    }
    for (size_t index = 0; made && index < run->listing_count; index++) {
        const repos_listing *members[REPO_HOME_LIMIT];
        size_t count = gather_repo(run, index, members, REPO_HOME_LIMIT);
        cJSON *repo = count == 0 ? NULL : repo_json(run, members, count);
        made = count == 0 || (repo != NULL && cJSON_AddItemToArray(repos, repo));
    }
    made = made && cJSON_AddItemToObject(root, "accounts", accounts);
    if (!made) {
        cJSON_Delete(accounts);
    }
    made = made && cJSON_AddItemToObject(root, "repos", repos);
    if (!made) {
        cJSON_Delete(repos);
    }
    char *printed = made ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (printed == NULL) {
        return 0;
    }
    printf("%s\n", printed);
    cJSON_free(printed);
    return 1;
}

static const naula_org_declaration *find_named(const naula_org_declaration *org, const char *name) {
    if (org->name != NULL && strcmp(org->name, name) == 0) {
        return org;
    }
    for (size_t index = 0; index < org->suborg_count; index++) {
        const naula_org_declaration *found = find_named(&org->suborgs[index], name);
        if (found != NULL) {
            return found;
        }
    }
    return NULL;
}

/**
 * The org a root holds by `name`: its top, an org the top holds in `hold`, an org held with `naula hold`, or a
 * `suborgs` entry of any of them, whose declaring repo is then the repo declaring the entry.
 */
static naula_status resolve_held(cli_context *context, const naula_root_file *root_file, const char *name,
                                 naula_reference *reference, naula_resolution *resolution,
                                 const naula_org_declaration **org, naula_refusal *refusal) {
    naula_status status = cli_resolve(context, &root_file->top, resolution, refusal);
    const naula_org_declaration *top = status == NAULA_OK ? resolution->file.org : NULL;
    *org = top == NULL ? NULL : find_named(top, name);
    if (*org != NULL || status != NAULA_OK) {
        return status == NAULA_OK ? cli_reference_copy(&root_file->top, reference) : status;
    }
    size_t candidate_count = (top == NULL ? 0 : top->hold_count) + root_file->added_count;
    naula_reference *candidates = naula_memory_allocate((candidate_count + 1) * sizeof *candidates);
    if (candidates == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t count = 0;
    for (size_t index = 0; top != NULL && status == NAULA_OK && index < top->hold_count; index++) {
        status = cli_reference_copy(&top->hold[index], &candidates[count]);
        count += status == NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && index < root_file->added_count; index++) {
        status = cli_reference_copy(&root_file->added[index], &candidates[count]);
        count += status == NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && *org == NULL && index < count; index++) {
        naula_resolution_release(resolution);
        memset(resolution, 0, sizeof *resolution);
        resolution->size = sizeof *resolution;
        status = cli_resolve(context, &candidates[index], resolution, refusal);
        *org = status == NAULA_OK && resolution->file.org != NULL ? find_named(resolution->file.org, name) : NULL;
        if (*org != NULL) {
            status = cli_reference_copy(&candidates[index], reference);
        }
    }
    for (size_t index = 0; index < count; index++) {
        cli_reference_release(&candidates[index]);
    }
    naula_memory_release(candidates);
    if (status == NAULA_OK && *org == NULL) {
        naula_refuse(refusal, "org-not-held", "name the org's declaring repo as <provider>:<number>, or hold the org in this root",
                     "this root holds no org named %s", name);
        status = NAULA_REFUSED;
    }
    return status;
}

static int names_a_repo(const char *text) {
    return strchr(text, ':') != NULL;
}

/** Opens the context and finds the org: by its declaring repo's home or id, else by name in the root it runs in. */
static naula_status open_org(const cli_arguments *arguments, cli_context *context, naula_reference *reference,
                             naula_resolution *resolution, const naula_org_declaration **org,
                             naula_refusal *refusal) {
    const char *text = arguments->positional[0];
    if (names_a_repo(text)) {
        naula_status status = cli_context_open(arguments, context, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        status = cli_reference_from_arguments(context, text, arguments->at, arguments->at_count, reference, refusal);
        if (status == NAULA_OK) {
            status = cli_resolve(context, reference, resolution, refusal);
        }
        *org = status == NAULA_OK ? resolution->file.org : NULL;
        if (status == NAULA_OK && *org == NULL) {
            status = cli_refuse_without_org(resolution, text, "name the repo that declares the org in its repo.json",
                                            refusal);
        }
        return status;
    }
    char *root = NULL;
    naula_root_file root_file;
    memset(&root_file, 0, sizeof root_file);
    root_file.size = sizeof root_file;
    naula_status status = sync_find_root(arguments, &root, refusal);
    if (status == NAULA_OK) {
        status = naula_root_file_read(root, &root_file, refusal);
    }
    if (status == NAULA_OK) {
        status = cli_context_open(arguments, context, refusal);
        if (status == NAULA_OK) {
            status = resolve_held(context, &root_file, text, reference, resolution, org, refusal);
        }
    }
    naula_root_file_release(&root_file);
    naula_memory_release(root);
    return status;
}

static void release_run(repos_run *run) {
    for (size_t index = 0; index < run->listing_count; index++) {
        release_listing(&run->listings[index]);
    }
    naula_memory_release(run->listings);
    naula_memory_release(run->accounts);
}

static naula_status gather(repos_run *run) {
    naula_status status = add_declared_accounts(run, run->org);
    mark_own_accounts(run);
    for (size_t index = 0; status == NAULA_OK && index < run->account_count; index++) {
        status = list_account(run, index);
    }
    if (status == NAULA_OK) {
        status = judge_held(run);
    }
    if (status == NAULA_OK) {
        status = judge_copies(run);
    }
    return status;
}

int cli_command_repos(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("repos", count, values, CLI_ALLOW_AT | CLI_ALLOW_ROOT | CLI_ALLOW_JSON, 1, 1,
                             &arguments)) {
        return CLI_USAGE;
    }
    cli_context context;
    memset(&context, 0, sizeof context);
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    naula_resolution resolution;
    memset(&resolution, 0, sizeof resolution);
    resolution.size = sizeof resolution;
    const naula_org_declaration *org = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = open_org(&arguments, &context, &reference, &resolution, &org, &refusal);
    repos_run run;
    memset(&run, 0, sizeof run);
    run.context = &context;
    run.org = org;
    run.declaring_id = reference.id;
    run.declaring = &resolution;
    if (status == NAULA_OK) {
        status = gather(&run);
    }
    int exit_code = CLI_DONE;
    if (status == NAULA_OK) {
        int printed = arguments.json ? print_json(&run) : (print_text(&run), 1);
        exit_code = !printed ? CLI_REFUSED : is_complete(&run) ? CLI_DONE : CLI_REFUSED;
        if (printed && exit_code != CLI_DONE) {
            fputs("naula: repos-incomplete: an account or a repo of the org could not be read, or a listing may hide "
                  "one; the list above lacks it\n",
                  stderr);
        }
    } else {
        cli_print_verdicts(&resolution);
        exit_code = cli_refused(status, &refusal);
    }
    release_run(&run);
    naula_resolution_release(&resolution);
    cli_reference_release(&reference);
    if (context.cache_directory != NULL) {
        cli_context_close(&context);
    }
    return exit_code;
}
