#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "naula/git.h"
#include "naula/memory.h"
#include "naula/org.h"
#include "naula/org_change.h"
#include "resolve_internal.h"
#include "sync_internal.h"

#define GATE_ORG_LIMIT 64

/**
 * One org the root holds, as the gate judged its declaring repo for this root. The gate owns everything the run reads
 * of it: `tip_file` is a copy of the declaring repo's file at the judged commit `tip`, so the run never works from a
 * newer tip it did not judge; `applied_file` the file at the applied state of a pending org; and `held` the declaration
 * a pending org is worked from, the applied state's gated members beside the tip's ungated ones, or, where no applied
 * state can be read, the tip with every gated member emptied. `held` points only into those two copies. An org starts
 * pending and stays so unless the gate reaches an outcome for it.
 */
/** One sub-org account the root accepted for the org: the `suborgs` entry's name and the account. */
typedef struct sync_accepted {
    char *suborg;
    naula_home account;
} sync_accepted;

/**
 * `accepted` are the sub-org accounts the root accepted of this org, read beside its applied state and changed by
 * this run only in memory until sync_gate_record records them with the applied state; `declaring` is `id` parsed.
 */
typedef struct sync_gate_org {
    char id[80];
    naula_id declaring;
    int declaring_parsed;
    sync_accepted *accepted;
    size_t accepted_count;
    char *name;
    char tip[65];
    char applied[65];
    int outcome;
    int unjudged;
    naula_repo_file tip_file;
    int tip_read;
    naula_repo_file applied_file;
    int applied_read;
    naula_org_declaration held;
    naula_org_declaration *held_suborgs;
    int has_held;
    int by_account;
    int viewing_applied;
} sync_gate_org;

struct sync_gate {
    sync_gate_org orgs[GATE_ORG_LIMIT];
    size_t count;
    char *secrets;
    char *root_key;
    int root_key_provisional;
    FILE *say;
};

naula_status sync_find_checkout(const char *root, const char *id_text, char **path) {
    *path = NULL;
    sync_model model;
    memset(&model, 0, sizeof model);
    naula_status status = sync_scan_checkouts(&model, root);
    for (size_t index = 0; status == NAULA_OK && *path == NULL && index < model.checkout_count; index++) {
        const naula_id *id = &model.checkouts[index].id;
        if (id->kind == NAULA_ID_GIT && strncmp(id_text, "git:", 4) == 0 && strcmp(id_text + 4, id->commit) == 0) {
            *path = naula_memory_duplicate_text(model.checkouts[index].path);
            status = *path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
    }
    sync_model_release(&model);
    return status == NAULA_OK && *path == NULL ? NAULA_NOT_FOUND : status;
}

/**
 * `--accept-org` names an org by its declaring repo's id or by the name its applied state gives it, never the tip's;
 * an org with no applied state has only the tip's name to be accepted by.
 */
static int is_accepted(const cli_context *context, const sync_gate_org *org, const char *applied_name) {
    for (size_t index = 0; index < context->arguments->accept_org_count; index++) {
        const char *named = context->arguments->accept_org[index];
        if (strcmp(named, org->id) == 0 || (applied_name != NULL && strcmp(named, applied_name) == 0)) {
            return 1;
        }
    }
    return 0;
}

/** What the gate's host callbacks read: the session's providers and credentials, and the declaring repo's homes. */
typedef struct host_question {
    cli_context *context;
    const naula_resolution *resolution;
} host_question;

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

/** Whether his credential owns the account (spec 7.6 step 2); a host that cannot say answers no. */
static int account_is_owned(void *opaque, const naula_home *account) {
    host_question *question = opaque;
    cli_ownership ownership = CLI_OWNERSHIP_NONE;
    naula_refusal ignored = cli_fresh_refusal();
    return cli_account_ownership(question->context, account, &ownership, &ignored) == NAULA_OK &&
           ownership == CLI_OWNERSHIP_HELD;
}

/**
 * Whether the hosts already hold the tip's placements: the declaring repo is served at the tip's account on every
 * provider the tip places the org on, and no source account of a move from the applied placements still holds a repo
 * that move would carry, so every repo of the org is served where the tip says.
 */
static int hosts_hold_the_tip(void *opaque, const naula_org_declaration *applied, const naula_org_declaration *tip) {
    host_question *question = opaque;
    const naula_resolution *resolution = question->resolution;
    for (size_t index = 0; index < tip->account_count; index++) {
        const naula_home *placement = &tip->accounts[index];
        int served = 0;
        for (size_t home = 0; placement->kind == NAULA_HOME_PROVIDER && home < resolution->home_count; home++) {
            const naula_place *place = &resolution->homes[home];
            served = served || (place->kind == NAULA_HOME_PROVIDER && same_word(place->provider, placement->provider) &&
                                same_word(place->host, placement->host) &&
                                same_word(resolution->repositories[home].account, placement->account));
        }
        if (placement->kind == NAULA_HOME_PROVIDER && !served) {
            return 0;
        }
    }
    return sync_org_hosts_hold(question->context, applied, tip);
}

static int git_succeeds(const char *repository, const char *const *arguments) {
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    if (cli_git(repository, arguments, &result, &ignored) != NAULA_OK) {
        return 0;
    }
    naula_run_result_release(&result);
    return 1;
}

/**
 * The gate's own bare repo of the declaring repo, `<cache>/org-gate/<hex>`, its working branch fetched from the home
 * serving the true tip: never a checkout the person works in. `branch` answers the branch fetched, `development` where
 * the home has one, else its default; the true tip must be on it, since a signature's trailer names that branch.
 */
static int fetch_into_gate(cli_context *context, const char *id, const naula_resolution *resolution, char **path,
                           char **branch) {
    *path = NULL;
    *branch = NULL;
#if defined(NAULA_TEST_HOOKS)
    char *unreachable = cli_environment("NAULA_TEST_GATE_UNREACHABLE");
    naula_memory_release(unreachable);
    if (unreachable != NULL) {
        return 0;
    }
#endif
    const naula_repository *serving = cli_serving_repository(resolution);
    if (serving == NULL || serving->clone_url == NULL || !cli_clone_url_is_allowed(serving->clone_url)) {
        return 0;
    }
    char below[100];
    snprintf(below, sizeof below, "org-gate/%s", id + 4);
    naula_refusal ignored = cli_fresh_refusal();
    *path = cli_join(context->cache_directory, below);
    if (*path == NULL || cli_make_folders(*path, &ignored) != NAULA_OK) {
        return 0;
    }
    char *head = cli_join(*path, "HEAD");
    int made = head != NULL && cli_exists(head);
    naula_memory_release(head);
    const char *init[] = {"init", "--quiet", "--bare", NULL};
    if (!made && !git_succeeds(*path, init)) {
        return 0;
    }
    const char *candidates[] = {"development", serving->default_branch};
#if defined(NAULA_TEST_HOOKS)
    char forced_branch[200] = "";
    char *forced = cli_environment("NAULA_TEST_GATE_BRANCH");
    if (forced != NULL) {
        snprintf(forced_branch, sizeof forced_branch, "%s", forced);
        candidates[0] = forced_branch;
        candidates[1] = NULL;
        made = 0;
    }
    naula_memory_release(forced);
#endif
    for (size_t index = 0; made && index < 2 && *branch == NULL; index++) {
        char reference[300];
        snprintf(reference, sizeof reference, "refs/heads/%s", candidates[index] == NULL ? "" : candidates[index]);
        const char *held[] = {"merge-base", "--is-ancestor", resolution->true_tip, reference, NULL};
        if (candidates[index] != NULL && git_succeeds(*path, held)) {
            *branch = naula_memory_duplicate_text(candidates[index]);
        }
    }
    for (size_t index = 0; index < 2 && *branch == NULL; index++) {
        if (candidates[index] == NULL) {
            continue;
        }
        char refspec[300];
        snprintf(refspec, sizeof refspec, "+refs/heads/%s:refs/heads/%s", candidates[index], candidates[index]);
        const char *fetch[] = {"fetch", "--quiet", "--no-tags", "--end-of-options", serving->clone_url, refspec, NULL};
        if (git_succeeds(*path, fetch)) {
            *branch = naula_memory_duplicate_text(candidates[index]);
        }
    }
    if (*branch == NULL) {
        return 0;
    }
    char reference[300];
    snprintf(reference, sizeof reference, "refs/heads/%s", *branch);
    const char *on_branch[] = {"merge-base", "--is-ancestor", resolution->true_tip, reference, NULL};
    return git_succeeds(*path, on_branch);
}

/** Parses `bytes` into `file`, answering whether it holds an org; nothing is left to release when it does not. */
static int parse_org_file(const char *bytes, size_t length, naula_repo_file *file) {
    memset(file, 0, sizeof *file);
    file->size = sizeof *file;
    naula_refusal ignored = cli_fresh_refusal();
    int parsed = naula_repo_file_parse_past((const uint8_t *)bytes, length, file, &ignored) == NAULA_OK;
    if (parsed && file->org == NULL) {
        naula_repo_file_release(file);
        parsed = 0;
    }
    return parsed;
}

/** The declaring repo's file at `commit` in the gate's repo, which a pending org is held to. */
static int read_file_at(const char *repository, const char *commit, naula_repo_file *file) {
    char object[100];
    snprintf(object, sizeof object, "%s:repo.json", commit);
    const char *show[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    if (commit[0] == '\0' || cli_git(repository, show, &result, &ignored) != NAULA_OK) {
        return 0;
    }
    int read = parse_org_file(result.output, result.output_length, file);
    naula_run_result_release(&result);
    return read;
}

/** A copy of the file the resolution read at the true tip, owned by the gate for the whole run. */
static naula_status copy_tip_file(const naula_resolution *resolution, sync_gate_org *org) {
    char *text = NULL;
    size_t length = 0;
    naula_status status = naula_repo_file_write(&resolution->file, &text, &length);
    if (status == NAULA_OK) {
        org->tip_read = parse_org_file(text, length, &org->tip_file);
    }
    naula_memory_release(text);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static void print_outcome(FILE *say, const sync_gate_org *org, const naula_org_change *change, int carries,
                          const char *suborg_accounts) {
    const char *why = change->outcome == NAULA_ORG_CHANGE_SIGNED     ? "signed"
                      : change->outcome == NAULA_ORG_CHANGE_ACCEPTED ? "accepted"
                                                                     : "hosts already match";
    if (change->outcome == NAULA_ORG_CHANGE_PENDING) {
        cli_print_plain_lines_format(say, "note org-change-pending: org %s: %s%s%s\n",
                                     org->name == NULL ? org->id : org->name,
                                     change->pending == NULL ? "" : change->pending,
                                     suborg_accounts[0] == '\0' ? "" : "; accepting it holds these sub-org accounts: ",
                                     suborg_accounts);
    } else if (carries && (change->outcome == NAULA_ORG_CHANGE_SIGNED || change->outcome == NAULA_ORG_CHANGE_ACCEPTED ||
                           change->outcome == NAULA_ORG_CHANGE_HOSTS_MATCH)) {
        cli_print_plain_lines_format(say, "org %s: applying %s (%s)\n",
                                     org->name == NULL ? org->id : org->name, change->tip, why);
    } else if (change->outcome == NAULA_ORG_CHANGE_SIGNED || change->outcome == NAULA_ORG_CHANGE_ACCEPTED ||
               change->outcome == NAULA_ORG_CHANGE_HOSTS_MATCH) {
        cli_print_plain_lines_format(say, "note org-change-uncarried: org %s: %s (%s) applies once naula sync carries "
                                     "it; this works from the applied state\n",
                                     org->name == NULL ? org->id : org->name, change->tip, why);
    }
}

static const naula_org_declaration *entry_named(const naula_org_declaration *org, const char *name) {
    for (size_t index = 0; org != NULL && name != NULL && index < org->suborg_count; index++) {
        if (org->suborgs[index].name != NULL && strcmp(org->suborgs[index].name, name) == 0) {
            return &org->suborgs[index];
        }
    }
    return NULL;
}

/** Puts the members spec 7.6 leaves ungated, read at the tip, into `held`, whose gated members stay as they are. */
static void take_ungated(naula_org_declaration *held, const naula_org_declaration *tip) {
    held->project_names = tip == NULL ? NULL : tip->project_names;
    held->project_descriptions = tip == NULL ? NULL : tip->project_descriptions;
    held->project_count = tip == NULL ? 0 : tip->project_count;
    held->naming = tip == NULL ? NULL : tip->naming;
    held->incoming = tip == NULL ? NULL : tip->incoming;
    held->incoming_count = tip == NULL ? 0 : tip->incoming_count;
    held->incoming_accounts = tip == NULL ? NULL : tip->incoming_accounts;
    held->incoming_account_count = tip == NULL ? 0 : tip->incoming_account_count;
    held->registry_npm = tip == NULL ? NULL : tip->registry_npm;
    held->registry_maven = tip == NULL ? NULL : tip->registry_maven;
    held->members = tip == NULL ? NULL : tip->members;
    held->member_count = tip == NULL ? 0 : tip->member_count;
}

/** Empties every gated member, for an org whose applied state cannot be read: it holds nothing until it can. */
static void hold_nothing(naula_org_declaration *held) {
    held->account_count = 0;
    held->placement_count = 0;
    held->hold_count = 0;
    held->rules = NULL;
    held->rules_repo = NULL;
    held->visibility = NAULA_ORG_VISIBILITY_UNSTATED;
}

/**
 * The declaration a pending org is worked from (spec 7.6): `accounts`, placements, `hold`, `rules`, `visibility` and
 * the sub-orgs' gated members from the applied state; `members`, `naming`, `projects`, `registries` and `incoming` from
 * the tip. Only the arrays made here are released; the rest belongs to the gate's two copies.
 */
static naula_status make_held(sync_gate_org *org) {
    const naula_org_declaration *tip = org->tip_file.org;
    const naula_org_declaration *base = org->applied_read ? org->applied_file.org : tip;
    org->held = *base;
    take_ungated(&org->held, tip);
    if (!org->applied_read) {
        hold_nothing(&org->held);
    }
    if (base->suborg_count > 0) {
        org->held_suborgs = naula_memory_allocate(base->suborg_count * sizeof *org->held_suborgs);
        if (org->held_suborgs == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        for (size_t index = 0; index < base->suborg_count; index++) {
            org->held_suborgs[index] = base->suborgs[index];
            take_ungated(&org->held_suborgs[index], entry_named(tip, base->suborgs[index].name));
            if (!org->applied_read) {
                hold_nothing(&org->held_suborgs[index]);
            }
        }
    }
    org->held.suborgs = org->held_suborgs;
    org->has_held = 1;
    return NAULA_OK;
}

static sync_gate_org *judged(const sync_gate *gate, const char *id) {
    for (size_t index = 0; gate != NULL && id != NULL && index < gate->count; index++) {
        if (strcmp(gate->orgs[index].id, id) == 0) {
            return (sync_gate_org *)&gate->orgs[index];
        }
    }
    return NULL;
}

/** The root's key in the secrets place, made once the root exists (`naula init` makes it during the run). */
static naula_status root_key(sync_gate *gate, const sync_request *request, naula_refusal *refusal) {
    if (gate->root_key != NULL && !gate->root_key_provisional) {
        return NAULA_OK;
    }
    naula_memory_release(gate->root_key);
    gate->root_key = NULL;
    gate->root_key_provisional = !cli_is_folder(request->root);
    return cli_root_key(request->root, &gate->root_key, refusal);
}

/** Whether this run takes the org at its tip on first use: every org of a new root, or the one org `hold` adds. */
static int trusts_first_use(const sync_request *request, const char *id, const char *applied) {
    if (request->trust_first_use == SYNC_TRUST_NEW_ROOT) {
        return 1;
    }
    return request->trust_first_use == SYNC_TRUST_UNKNOWN_ORGS && request->trusted_org != NULL &&
           strcmp(request->trusted_org, id) == 0 && applied[0] == '\0';
}

/** Reads `named`, `<provider>[@<host>]:<account>` as --accept-account takes it, into `home`, owning its texts. */
static naula_status account_of(const char *named, naula_home *home) {
    memset(home, 0, sizeof *home);
    home->size = sizeof *home;
    home->kind = NAULA_HOME_PROVIDER;
    const char *colon = strrchr(named, ':');
    const char *at = colon == NULL ? NULL : memchr(named, '@', (size_t)(colon - named));
    if (colon == NULL) {
        return NAULA_REFUSED;
    }
    home->provider = cli_format("%.*s", (int)((at != NULL ? at : colon) - named), named);
    home->host = at == NULL ? NULL : cli_format("%.*s", (int)(colon - at - 1), at + 1);
    home->account = cli_format("%s", colon + 1);
    if (home->provider == NULL || home->account == NULL || (at != NULL && home->host == NULL)) {
        naula_home_release(home);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

/** Whether `named`, `<provider>[@<host>]:<account>` as --accept-account takes it, names `account`. */
static int names_account(const char *named, const naula_home *account) {
    naula_home home;
    if (account_of(named, &home) != NAULA_OK) {
        return 0;
    }
    int same = naula_home_same_account(&home, account);
    naula_home_release(&home);
    return same;
}

static int in_parent_at(const naula_org_declaration *org, size_t index) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    return index < count && placements[index].in_parent;
}

/** Whether `before` holds `after`'s entry `index` as it is: the same account, inside its parent or not alike. */
static int keeps_account(const naula_org_declaration *before, const naula_org_declaration *after, size_t index) {
    for (size_t earlier = 0; before != NULL && earlier < before->account_count; earlier++) {
        if (naula_home_same_account(&before->accounts[earlier], &after->accounts[index]) &&
            in_parent_at(before, earlier) == in_parent_at(after, index)) {
            return 1;
        }
    }
    return 0;
}

static const naula_org_declaration *suborg_of(const naula_org_declaration *org, const char *name) {
    for (size_t index = 0; org != NULL && name != NULL && index < org->suborg_count; index++) {
        if (org->suborgs[index].name != NULL && strcmp(org->suborgs[index].name, name) == 0) {
            return &org->suborgs[index];
        }
    }
    return NULL;
}

/**
 * Whether the sub-org entry `suborg` of `after` names its own-placement account `index` anew against `before`: an
 * account the applied state's entry of that name did not place there, so accepting the change accepts it.
 */
static int adds_suborg_account(const naula_org_declaration *before, const naula_org_declaration *suborg,
                               size_t index) {
    return suborg->accounts[index].kind == NAULA_HOME_PROVIDER && !in_parent_at(suborg, index) &&
           !keeps_account(suborg_of(before, suborg->name), suborg, index);
}

/**
 * Every sub-org account `after` adds against `before`, `<sub-org> <provider>[@<host>]:<account>` each, all of them and
 * never cut short, so the wait names everything accepting would record; NULL when memory ran out.
 */
static char *list_suborg_accounts_added(const naula_org_declaration *before, const naula_org_declaration *after) {
    char *list = naula_memory_duplicate_text("");
    for (size_t entry = 0; list != NULL && after != NULL && entry < after->suborg_count; entry++) {
        const naula_org_declaration *suborg = &after->suborgs[entry];
        for (size_t index = 0; list != NULL && index < suborg->account_count; index++) {
            const naula_home *home = &suborg->accounts[index];
            if (!adds_suborg_account(before, suborg, index)) {
                continue;
            }
            char *grown = cli_format("%s%s%s %s%s%s:%s", list, list[0] == '\0' ? "" : ", ",
                                     suborg->name == NULL ? "?" : suborg->name, home->provider,
                                     home->host == NULL ? "" : "@", home->host == NULL ? "" : home->host,
                                     home->account == NULL ? "" : home->account);
            naula_memory_release(list);
            list = grown;
        }
    }
    return list;
}

/**
 * Every account the change from `before` to `after` renames, fills, adds or moves a placement into, counted in
 * `required`; those no --accept-account names are listed in `unnamed`, one `<provider>[@<host>]:<account>` each.
 */
static void accounts_to_name(const cli_arguments *arguments, const naula_org_declaration *before,
                             const naula_org_declaration *after, char *unnamed, size_t capacity, size_t *required) {
    for (size_t index = 0; index < after->account_count; index++) {
        const naula_home *account = &after->accounts[index];
        if (account->kind != NAULA_HOME_PROVIDER || keeps_account(before, after, index)) {
            continue;
        }
        (*required)++;
        int named = 0;
        for (size_t each = 0; !named && each < arguments->accept_account_count; each++) {
            named = names_account(arguments->accept_account[each], account);
        }
        size_t used = strlen(unnamed);
        if (!named && used + 1 < capacity) {
            snprintf(unnamed + used, capacity - used, "%s%s%s%s:%s", used == 0 ? "" : ", ", account->provider,
                     account->host == NULL ? "" : "@", account->host == NULL ? "" : account->host,
                     account->account == NULL ? "" : account->account);
        }
    }
    for (size_t index = 0; index < after->suborg_count; index++) {
        accounts_to_name(arguments, suborg_of(before, after->suborgs[index].name), &after->suborgs[index], unnamed,
                         capacity, required);
    }
}

/**
 * The outcome of a change --accept-account named accounts for while --accept-org did not accept its org: it applies
 * only while it changes the org's name or accounts alone, and it waits naming the accounts still to name otherwise.
 */
static naula_status judge_by_account(sync_gate_org *org, naula_org_change *change, const char *unnamed,
                                     size_t required) {
    char why[1400];
    if (change->outcome == NAULA_ORG_CHANGE_ACCEPTED) {
        org->by_account = 1;
        if ((change->gated & ~(NAULA_ORG_GATED_NAME | NAULA_ORG_GATED_ACCOUNTS)) == 0) {
            return NAULA_OK;
        }
        snprintf(why, sizeof why, "--accept-account accepts a change of the org's name or accounts alone; run naula "
                                  "sync --accept-org <org> for the rest");
    } else if (change->outcome != NAULA_ORG_CHANGE_PENDING) {
        return NAULA_OK;
    } else if (required == 0) {
        snprintf(why, sizeof why, "org-change-pending: the change moves no placement into an account, so "
                                  "--accept-account cannot accept it; run naula sync --accept-org <org>");
    } else {
        snprintf(why, sizeof why, "org-change-pending: --accept-account accepts a change only naming every account it "
                                  "renames, fills, adds or moves into; still to name: %s", unnamed);
    }
    change->outcome = NAULA_ORG_CHANGE_PENDING;
    naula_memory_release(change->pending);
    change->pending = naula_memory_duplicate_text(why);
    return change->pending == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static int applies(int outcome) {
    return outcome == NAULA_ORG_CHANGE_SIGNED || outcome == NAULA_ORG_CHANGE_ACCEPTED ||
           outcome == NAULA_ORG_CHANGE_HOSTS_MATCH;
}

static naula_status judge_fetched(cli_context *context, const sync_request *request, sync_gate *gate,
                                  sync_gate_org *org, const char *repository, const char *branch,
                                  const naula_resolution *resolution, const char *applied, naula_refusal *refusal) {
    naula_repo_file applied_file;
    int applied_read = read_file_at(repository, applied, &applied_file);
    const char *applied_name = applied_read ? applied_file.org->name : applied[0] == 0 ? org->name : NULL;
    naula_org_change change;
    memset(&change, 0, sizeof change);
    change.size = sizeof change;
    change.root = gate->root_key;
    change.tip_revision = resolution->true_tip;
    host_question question = {context, resolution};
    change.hosts_match = hosts_hold_the_tip;
    change.account_owned = account_is_owned;
    change.context = &question;
    int org_accepted = is_accepted(context, org, applied_name);
    int by_account = !org_accepted && context->arguments->accept_account_count > 0;
    char unnamed[1024] = "";
    size_t required = 0;
    if (by_account && applied_read) {
        accounts_to_name(context->arguments, applied_file.org, org->tip_file.org, unnamed, sizeof unnamed, &required);
    }
    int accounts_accepted = by_account && applied_read && required > 0 && unnamed[0] == '\0';
    naula_status status = naula_org_change_applicable(repository, org->id, branch, gate->secrets,
                                                      org_accepted || accounts_accepted, &change, refusal);
    if (status == NAULA_OK && by_account) {
        status = judge_by_account(org, &change, unnamed, required);
    }
    if (status == NAULA_OK) {
        org->outcome = change.outcome;
        snprintf(org->tip, sizeof org->tip, "%s", change.tip);
        snprintf(org->applied, sizeof org->applied, "%s", change.applied);
        char *suborg_accounts = list_suborg_accounts_added(applied_read ? applied_file.org : NULL, org->tip_file.org);
        if (suborg_accounts == NULL) {
            org->outcome = NAULA_ORG_CHANGE_PENDING;
            status = NAULA_OUT_OF_MEMORY;
        } else {
            print_outcome(gate->say, org, &change, request->carries_org_changes,
                          change.outcome == NAULA_ORG_CHANGE_PENDING ? suborg_accounts : "");
        }
        naula_memory_release(suborg_accounts);
        if (status == NAULA_OK && (change.outcome == NAULA_ORG_CHANGE_PENDING || applies(change.outcome))) {
            org->applied_read = read_file_at(repository, org->applied, &org->applied_file);
        }
    }
    if (applied_read) {
        naula_repo_file_release(&applied_file);
    }
    naula_org_change_release(&change);
    return status;
}

static int accepted_index(const sync_gate_org *org, const char *suborg, const naula_home *account, size_t *found) {
    for (size_t index = 0; index < org->accepted_count; index++) {
        if (strcmp(org->accepted[index].suborg, suborg) == 0 &&
            naula_home_same_account(&org->accepted[index].account, account)) {
            *found = index;
            return 1;
        }
    }
    return 0;
}

static naula_status add_accepted(sync_gate_org *org, const char *suborg, const char *account_text) {
    sync_accepted *grown = naula_memory_reallocate(org->accepted, (org->accepted_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    org->accepted = grown;
    sync_accepted *entry = &grown[org->accepted_count];
    entry->suborg = naula_memory_duplicate_text(suborg);
    naula_status status = entry->suborg == NULL ? NAULA_OUT_OF_MEMORY : account_of(account_text, &entry->account);
    if (status != NAULA_OK) {
        naula_memory_release(entry->suborg);
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    org->accepted_count++;
    return NAULA_OK;
}

/** Reads the sub-org accounts the root accepted of `org` from beside its applied state. */
static naula_status load_accepted(const sync_gate *gate, sync_gate_org *org, naula_refusal *refusal) {
    char *lines = NULL;
    naula_status status = naula_org_accepted_read(gate->secrets, gate->root_key, org->id, &lines, refusal);
    for (char *line = lines; status == NAULA_OK && line != NULL && *line != '\0';) {
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        char *tab = strchr(line, '\t');
        if (tab != NULL) {
            *tab = '\0';
            status = add_accepted(org, line, tab + 1);
        }
        line = end == NULL ? NULL : end + 1;
    }
    naula_memory_release(lines);
    return status;
}

/** The home of a repo custody admits none of, whose host answers an account its file does not state; NULL for none. */
static const naula_verdict *moved_by_hand(const naula_resolution *resolution) {
    for (size_t index = 0; resolution->home_count == 0 && index < resolution->verdict_count; index++) {
        if (resolution->verdicts[index].expects[0] != '\0') {
            return &resolution->verdicts[index];
        }
    }
    return NULL;
}

/**
 * Judges the org the declaring repo `id` declares, from its resolution, pinning the commit judged. A repo the gate
 * cannot fetch, or whose judgement fails, refuses the run: an org is never taken as current without a judgement,
 * except by trust on first use.
 */
static naula_status judge_resolution(cli_context *context, const sync_request *request, sync_gate *gate,
                                     const char *id, const naula_resolution *resolution, naula_refusal *refusal) {
    if (judged(gate, id) != NULL || resolution->file.org == NULL) {
        return NAULA_OK;
    }
    if (gate->count == GATE_ORG_LIMIT) {
        naula_refuse(refusal, "org-gate-full", "hold fewer orgs in one root",
                     "the root holds more than %d orgs, so the org change gate cannot judge them all", GATE_ORG_LIMIT);
        return NAULA_REFUSED;
    }
    sync_gate_org *org = &gate->orgs[gate->count++];
    memset(org, 0, sizeof *org);
    org->outcome = NAULA_ORG_CHANGE_PENDING;
    snprintf(org->id, sizeof org->id, "%s", id);
    org->name = resolution->file.org->name == NULL ? NULL : naula_memory_duplicate_text(resolution->file.org->name);
    naula_status status = copy_tip_file(resolution, org);
    if (status == NAULA_OK && !org->tip_read) {
        naula_refuse(refusal, "org-gate-unread", "run naula sync again once the declaring repo answers",
                     "the declaring repo %s answered no org naula could keep", id);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = root_key(gate, request, refusal);
    }
    char applied[65] = "";
    if (status == NAULA_OK && request->trust_first_use != SYNC_TRUST_NEW_ROOT) {
        status = naula_org_applied_read(gate->secrets, gate->root_key, id, applied, refusal);
    }
    if (status == NAULA_OK) {
        org->declaring.size = sizeof org->declaring;
        org->declaring_parsed = naula_id_parse(id, strlen(id), &org->declaring, NULL) == NAULA_OK;
    }
    if (status == NAULA_OK && applied[0] != '\0') {
        status = load_accepted(gate, org, refusal);
    }
    char *repository = NULL;
    char *branch = NULL;
    if (status == NAULA_OK && applied[0] == '\0' && !trusts_first_use(request, id, applied) &&
        !is_accepted(context, org, org->name)) {
        naula_refuse(refusal, "applied-state-missing",
                     "run naula hold <org home> for an org this root should hold, or naula sync --accept-org <org> "
                     "once you trust its declaring repo's tip",
                     "this root has no applied state of org %s (%s), so nothing of the root is laid out or written "
                     "this run",
                     org->name == NULL ? "?" : org->name, id);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && trusts_first_use(request, id, applied)) {
        org->outcome = NAULA_ORG_CHANGE_CURRENT;
        org->unjudged = 1;
        snprintf(org->tip, sizeof org->tip, "%s", resolution->true_tip);
    } else if (status == NAULA_OK && fetch_into_gate(context, id, resolution, &repository, &branch)) {
        status = judge_fetched(context, request, gate, org, repository, branch, resolution, applied, refusal);
    } else if (status == NAULA_OK && moved_by_hand(resolution) != NULL) {
        naula_refuse(refusal, "number-changed", NAULA_MOVED_BY_HAND_FIX,
                     "the repo declaring org %s (%s) was moved by hand: %s; nothing says which accounts the org holds "
                     "while that stands, so nothing of the root is laid out or written this run",
                     org->name == NULL ? "?" : org->name, id, moved_by_hand(resolution)->detail);
        status = NAULA_REFUSED;
    } else if (status == NAULA_OK) {
        naula_refuse(refusal, "org-gate-unread", "run naula sync again once the declaring repo's homes answer",
                     "the declaring repo %s of org %s could not be fetched with its true tip on its working branch for "
                     "the org change gate, so nothing of the root is laid out or written this run",
                     id, org->name == NULL ? "?" : org->name);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && org->outcome == NAULA_ORG_CHANGE_PENDING && !org->applied_read) {
        char object[80];
        snprintf(object, sizeof object, "%s^{commit}", org->applied);
        const char *exists[] = {"cat-file", "-e", object, NULL};
        int rewritten = repository != NULL && org->applied[0] != '\0' && !git_succeeds(repository, exists);
        naula_refuse(refusal, "applied-state-missing",
                     "run naula sync --accept-org <org> once you trust its declaring repo's tip",
                     rewritten ? "the applied state %s of org %s (%s) is no longer in its declaring repo's history, "
                                 "which was rewritten, so nothing of the root is laid out or written this run"
                               : "the applied state %s of org %s (%s) cannot be read from its declaring repo's "
                                 "history, so nothing of the root is laid out or written this run",
                     org->applied, org->name == NULL ? "?" : org->name, id);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && org->outcome == NAULA_ORG_CHANGE_PENDING) {
        status = make_held(org);
    }
    if (status == NAULA_OK && applies(org->outcome) && !request->carries_org_changes) {
        org->viewing_applied = 1;
        status = make_held(org);
    }
    naula_memory_release(branch);
    naula_memory_release(repository);
    return status;
}

naula_status sync_gate_judge(cli_context *context, const sync_request *request, sync_gate *gate, const char *id,
                             const naula_resolution *resolution, naula_refusal *refusal) {
    return gate == NULL || id == NULL ? NAULA_OK
                                      : judge_resolution(context, request, gate, id, resolution, refusal);
}

static naula_status judge(cli_context *context, const sync_request *request, sync_gate *gate,
                          const naula_reference *reference, naula_refusal *refusal) {
    if (reference->id == NULL || judged(gate, reference->id) != NULL) {
        return NAULA_OK;
    }
    naula_resolution resolution;
    naula_status status = cli_resolve(context, reference, &resolution, refusal);
    if (status == NAULA_OK) {
        status = judge_resolution(context, request, gate, reference->id, &resolution, refusal);
    }
    naula_resolution_release(&resolution);
    const naula_org_declaration *declaration =
        status == NAULA_OK ? sync_gate_declaration(gate, reference->id, NULL) : NULL;
    for (size_t index = 0; status == NAULA_OK && declaration != NULL && index < declaration->hold_count; index++) {
        status = judge(context, request, gate, &declaration->hold[index], refusal);
    }
    return status;
}

naula_status sync_gate_open(cli_context *context, const sync_request *request, FILE *say, sync_gate **opened,
                            naula_refusal *refusal) {
    sync_gate *gate = naula_memory_allocate(sizeof *gate);
    *opened = gate;
    if (gate == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(gate, 0, sizeof *gate);
    gate->say = say;
    naula_status status = cli_open_secrets_place(&gate->secrets, refusal);
    const naula_root_file *root = &request->root_file;
    for (size_t index = 0; status == NAULA_OK && index <= root->added_count; index++) {
        status = judge(context, request, gate, index == 0 ? &root->top : &root->added[index - 1], refusal);
    }
    return status;
}

const naula_org_declaration *sync_gate_declaration(const sync_gate *gate, const char *declaring_id,
                                                   const naula_org_declaration *tip) {
    const sync_gate_org *org = judged(gate, declaring_id);
    if (org == NULL) {
        return tip;
    }
    int held = org->outcome == NAULA_ORG_CHANGE_PENDING || org->viewing_applied;
    return held && org->has_held ? &org->held : org->tip_file.org;
}

const naula_org_declaration *sync_gate_applied(const sync_gate *gate, const char *declaring_id, int *pending) {
    const sync_gate_org *org = judged(gate, declaring_id);
    *pending = org != NULL && org->outcome == NAULA_ORG_CHANGE_PENDING;
    return *pending && org->has_held ? &org->held : NULL;
}

size_t sync_gate_org_count(const sync_gate *gate) {
    return gate == NULL ? 0 : gate->count;
}

int sync_gate_moving(const sync_gate *gate, size_t index, const char **declaring_id,
                     const naula_org_declaration **applied, const naula_org_declaration **tip, int *signed_change) {
    const sync_gate_org *org = &gate->orgs[index];
    int applies = org->outcome == NAULA_ORG_CHANGE_SIGNED || org->outcome == NAULA_ORG_CHANGE_ACCEPTED;
    if (!applies || !org->applied_read || !org->tip_read || org->applied_file.org == NULL ||
        org->tip_file.org == NULL) {
        return 0;
    }
    *declaring_id = org->id;
    *applied = org->applied_file.org;
    *tip = org->tip_file.org;
    *signed_change = !org->by_account;
    return 1;
}

int sync_gate_org_at(const sync_gate *gate, size_t index, const char **declaring_id,
                     const naula_org_declaration **applied, const naula_org_declaration **tip) {
    const sync_gate_org *org = &gate->orgs[index];
    if (org->unjudged || !org->tip_read || org->tip_file.org == NULL) {
        return 0;
    }
    int asks = org->outcome == NAULA_ORG_CHANGE_PENDING || org->outcome == NAULA_ORG_CHANGE_SIGNED ||
               org->outcome == NAULA_ORG_CHANGE_ACCEPTED;
    *declaring_id = org->id;
    *applied = asks && org->applied_read ? org->applied_file.org : NULL;
    *tip = org->tip_file.org;
    return 1;
}

naula_status sync_gate_hold_back(sync_gate *gate, const char *declaring_id) {
    sync_gate_org *org = judged(gate, declaring_id);
    if (org == NULL || org->outcome == NAULA_ORG_CHANGE_PENDING) {
        return NAULA_OK;
    }
    org->outcome = NAULA_ORG_CHANGE_PENDING;
    return org->applied_read && !org->has_held ? make_held(org) : NAULA_OK;
}

naula_status sync_gate_view_applied(sync_gate *gate, const char *declaring_id, int viewing) {
    sync_gate_org *org = judged(gate, declaring_id);
    if (org == NULL) {
        return NAULA_OK;
    }
    org->viewing_applied = viewing;
    return viewing && org->applied_read && !org->has_held ? make_held(org) : NAULA_OK;
}

int sync_gate_pending(const sync_gate *gate, const char *declaring_id) {
    const sync_gate_org *org = judged(gate, declaring_id);
    return org != NULL && org->outcome == NAULA_ORG_CHANGE_PENDING;
}

static int same_org_name(const char *left, const char *right) {
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (tolower((unsigned char)*left) != tolower((unsigned char)*right)) {
            return 0;
        }
    }
    return *left == *right;
}

const char *sync_gate_renamed(const sync_gate *gate, const char *name) {
    for (size_t index = 0; gate != NULL && name != NULL && index < gate->count; index++) {
        const sync_gate_org *org = &gate->orgs[index];
        if (!applies(org->outcome) || !org->applied_read || !org->tip_read || org->applied_file.org == NULL ||
            org->tip_file.org == NULL || org->applied_file.org->name == NULL || org->tip_file.org->name == NULL) {
            continue;
        }
        if (same_org_name(org->applied_file.org->name, name) && !same_org_name(org->tip_file.org->name, name)) {
            return org->tip_file.org->name;
        }
    }
    return NULL;
}

/** Whether `org`'s sub-org entry `suborg` places its repos in `account` by its own placement. */
static int places_suborg_account(const naula_org_declaration *org, const char *suborg, const naula_home *account) {
    const naula_org_declaration *entry = suborg_of(org, suborg);
    for (size_t index = 0; entry != NULL && index < entry->account_count; index++) {
        if (!in_parent_at(entry, index) && naula_home_same_account(&entry->accounts[index], account)) {
            return 1;
        }
    }
    return 0;
}

/** Drops every accepted account `declaration` no longer places for its sub-org, as the applied state moves to it. */
static void prune_accepted(sync_gate_org *org, const naula_org_declaration *declaration) {
    size_t kept = 0;
    for (size_t index = 0; index < org->accepted_count; index++) {
        sync_accepted *entry = &org->accepted[index];
        if (places_suborg_account(declaration, entry->suborg, &entry->account)) {
            org->accepted[kept++] = *entry;
        } else {
            naula_memory_release(entry->suborg);
            naula_home_release(&entry->account);
        }
    }
    org->accepted_count = kept;
}

naula_status sync_gate_accept_suborg_accounts(sync_gate *gate, const cli_context *context) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; gate != NULL && status == NAULA_OK && index < gate->count; index++) {
        sync_gate_org *org = &gate->orgs[index];
        if (org->outcome == NAULA_ORG_CHANGE_PENDING || org->outcome == NAULA_ORG_CHANGE_CURRENT || !org->tip_read ||
            org->tip_file.org == NULL) {
            continue;
        }
        const naula_org_declaration *tip = org->tip_file.org;
        prune_accepted(org, tip);
        int signed_or_whole = org->outcome == NAULA_ORG_CHANGE_SIGNED ||
                              (org->outcome == NAULA_ORG_CHANGE_ACCEPTED && !org->by_account);
        if (!signed_or_whole && org->outcome != NAULA_ORG_CHANGE_ACCEPTED) {
            continue;
        }
        const naula_org_declaration *before = org->applied_read ? org->applied_file.org : NULL;
        for (size_t entry = 0; status == NAULA_OK && entry < tip->suborg_count; entry++) {
            const naula_org_declaration *suborg = &tip->suborgs[entry];
            for (size_t account = 0; status == NAULA_OK && account < suborg->account_count; account++) {
                const naula_home *home = &suborg->accounts[account];
                int named = signed_or_whole;
                for (size_t each = 0; !named && each < context->arguments->accept_account_count; each++) {
                    named = names_account(context->arguments->accept_account[each], home);
                }
                size_t found = 0;
                if (!named || suborg->name == NULL || !adds_suborg_account(before, suborg, account) ||
                    accepted_index(org, suborg->name, home, &found)) {
                    continue;
                }
                char *text = cli_format("%s%s%s:%s", home->provider, home->host == NULL ? "" : "@",
                                        home->host == NULL ? "" : home->host, home->account);
                status = text == NULL ? NAULA_OUT_OF_MEMORY : add_accepted(org, suborg->name, text);
                if (status == NAULA_OK) {
                    cli_print_plain_lines_format(gate->say, "accepted %s for sub-org %s of org %s\n",
                                                 text, suborg->name, org->name == NULL ? org->id : org->name);
                }
                naula_memory_release(text);
            }
        }
    }
    return status;
}

int sync_gate_accepts(const sync_gate *gate, const char *declaring_id, const char *suborg, const naula_home *account) {
    const sync_gate_org *org = declaring_id == NULL || suborg == NULL ? NULL : judged(gate, declaring_id);
    size_t found = 0;
    return org != NULL && accepted_index(org, suborg, account, &found);
}

naula_status sync_gate_accepted_list(const sync_gate *gate, naula_layout_accepted **list, size_t *count) {
    *list = NULL;
    *count = 0;
    size_t total = 0;
    for (size_t index = 0; gate != NULL && index < gate->count; index++) {
        total += gate->orgs[index].declaring_parsed ? gate->orgs[index].accepted_count : 0;
    }
    if (total == 0) {
        return NAULA_OK;
    }
    *list = naula_memory_allocate(total * sizeof **list);
    if (*list == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < gate->count; index++) {
        const sync_gate_org *org = &gate->orgs[index];
        for (size_t entry = 0; org->declaring_parsed && entry < org->accepted_count; entry++) {
            naula_layout_accepted *made = &(*list)[(*count)++];
            made->size = sizeof *made;
            made->declaring = &org->declaring;
            made->suborg = org->accepted[entry].suborg;
            made->account = &org->accepted[entry].account;
        }
    }
    return NAULA_OK;
}

/** The accepted accounts as naula_org_accepted_record takes them; NULL when memory ran out. */
static char *accepted_lines(const sync_gate_org *org) {
    char *lines = naula_memory_duplicate_text("");
    for (size_t index = 0; lines != NULL && index < org->accepted_count; index++) {
        const sync_accepted *entry = &org->accepted[index];
        char *grown = cli_format("%s%s\t%s%s%s:%s\n", lines, entry->suborg, entry->account.provider,
                                 entry->account.host == NULL ? "" : "@",
                                 entry->account.host == NULL ? "" : entry->account.host, entry->account.account);
        naula_memory_release(lines);
        lines = grown;
    }
    return lines;
}

int sync_gate_any_pending(const sync_gate *gate) {
    for (size_t index = 0; gate != NULL && index < gate->count; index++) {
        if (gate->orgs[index].outcome == NAULA_ORG_CHANGE_PENDING) {
            return 1;
        }
    }
    return 0;
}

naula_status sync_gate_record(sync_gate *gate, const sync_request *request, int moves_ran, naula_refusal *refusal) {
    naula_status status = gate == NULL || gate->count == 0 ? NAULA_OK : root_key(gate, request, refusal);
    for (size_t index = 0; gate != NULL && status == NAULA_OK && index < gate->count; index++) {
        const sync_gate_org *org = &gate->orgs[index];
        int applies =
            moves_ran && org->outcome != NAULA_ORG_CHANGE_PENDING && org->outcome != NAULA_ORG_CHANGE_CURRENT;
        if ((org->unjudged || applies) && org->tip[0] != 0) {
            status = naula_org_applied_record(gate->secrets, gate->root_key, org->id, org->tip, refusal);
            char *lines = status == NAULA_OK ? accepted_lines(org) : NULL;
            if (status == NAULA_OK && lines == NULL) {
                status = NAULA_OUT_OF_MEMORY;
            }
            if (status == NAULA_OK) {
                status = naula_org_accepted_record(gate->secrets, gate->root_key, org->id, lines, refusal);
            }
            naula_memory_release(lines);
        }
        if (status == NAULA_OK && org->unjudged && org->tip[0] != 0) {
            cli_print_plain_lines_format(gate->say, "trust on first use: org %s applied at %s (%s)\n",
                                         org->name == NULL ? "?" : org->name, org->tip, org->id);
        }
    }
    return status;
}

void sync_gate_release(sync_gate *gate) {
    for (size_t index = 0; gate != NULL && index < gate->count; index++) {
        sync_gate_org *org = &gate->orgs[index];
        naula_memory_release(org->name);
        naula_memory_release(org->held_suborgs);
        if (org->applied_read) {
            naula_repo_file_release(&org->applied_file);
        }
        if (org->tip_read) {
            naula_repo_file_release(&org->tip_file);
        }
        for (size_t entry = 0; entry < org->accepted_count; entry++) {
            naula_memory_release(org->accepted[entry].suborg);
            naula_home_release(&org->accepted[entry].account);
        }
        naula_memory_release(org->accepted);
        if (org->declaring_parsed) {
            naula_id_release(&org->declaring);
        }
    }
    if (gate != NULL) {
        naula_memory_release(gate->secrets);
        naula_memory_release(gate->root_key);
    }
    naula_memory_release(gate);
}
