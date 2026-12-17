#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "naula/git.h"
#include "naula/memory.h"

static const char *const UNREAD_FIX = "run the check again once the place answers";
static const char *const HOME_FIX =
    "pass --home as the place the change was pushed to, github:${{ github.repository_id }} in CI";

/** CI's `before` for a branch that did not exist yet: forty or sixty-four zeros, meaning there is no previous tip. */
static int names_no_commit(const char *commit) {
    size_t length = strlen(commit);
    return (length == 40 || length == 64) && strspn(commit, "0") == length;
}

int check_is_home_account(const check_run *run, const check_account *account) {
    check_account home = {run->home.provider, run->home.host, run->home_repository.account};
    return run->home_known && check_same_account(&home, account);
}

/** Parses `text` as a numbered provider place into `parsed`, owning its texts; 0 for text that names none. */
static int parse_place(check_run *run, const char *text, naula_place *parsed) {
    memset(parsed, 0, sizeof *parsed);
    parsed->size = sizeof *parsed;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = naula_place_parse(text, parsed, &refusal);
    if (status != NAULA_OK) {
        check_out_of_memory(&run->findings, status);
        return 0;
    }
    if (parsed->kind != NAULA_HOME_PROVIDER || parsed->number == 0) {
        naula_place_release(parsed);
        return 0;
    }
    return 1;
}

/** The place the change was pushed to: `--home`, else the first place the clone's `naula-at` keeps. */
void check_find_places(check_run *run) {
    char *kept = check_git_naula_at(run->repository);
    char first[256] = "";
    if (kept != NULL) {
        size_t length = strcspn(kept, "\r\n");
        snprintf(first, sizeof first, "%.*s", (int)(length < 255 ? length : 255), kept);
    }
    naula_memory_release(kept);
    const char *home = run->arguments->home != NULL ? run->arguments->home : first[0] != '\0' ? first : NULL;
    if (home == NULL) {
        check_add(&run->findings, CHECK_NOTE, "home-unknown", HOME_FIX,
                  "no --home names the place the change was pushed to and the clone keeps no naula-at, so the homes "
                  "its file states are read for naming only and nothing is judged as a step of a home's custody");
        return;
    }
    run->has_home = parse_place(run, home, &run->home);
    if (!run->has_home) {
        check_add(&run->findings, CHECK_ERROR, "home-mismatch", HOME_FIX,
                  "the place %s names no provider repository by its number", home);
    }
}

/**
 * Matches `--home` by `lookup(number)` to an account, and confirms the repository there serves the change's root: a
 * number answering no repository, or one whose working branch leads elsewhere, is `home-mismatch`.
 */
void check_look_up_home(check_run *run, cli_context *context) {
    naula_refusal refusal = cli_fresh_refusal();
    char *text = naula_place_text(&run->home);
    naula_status status = cli_history_lookup(context->history, &run->home, &run->home_repository, &refusal);
    naula_id id;
    memset(&id, 0, sizeof id);
    char *branch = NULL;
    if (status == NAULA_OK) {
        status = cli_history_id(context->history, run->home_repository.clone_url,
                                run->home_repository.default_branch, NULL, &id, &branch, &refusal);
    }
    if (check_is_unheard(status)) {
        check_add(&run->findings, CHECK_ERROR, "naming-unverifiable", UNREAD_FIX,
                  "the place the change was pushed to, %s, could not be heard, so the orgs whose naming applies are "
                  "unknown: %s",
                  text == NULL ? "(unnamed)" : text, refusal.detail);
    } else if (status != NAULA_OK) {
        check_out_of_memory(&run->findings, status);
        check_add(&run->findings, CHECK_ERROR, "home-mismatch", HOME_FIX, "the place %s serves no repository: %s: %s",
                  text == NULL ? "(unnamed)" : text, refusal.code, refusal.detail);
    } else if (id.kind != NAULA_ID_GIT || strcmp(id.commit, run->root) != 0) {
        check_add(&run->findings, CHECK_ERROR, "home-mismatch", HOME_FIX,
                  "the place %s serves another repository than git:%s, so the change was not pushed there",
                  text == NULL ? "(unnamed)" : text, run->root);
    } else {
        run->home_known = 1;
    }
    if (status == NAULA_OK) {
        naula_id_release(&id);
    }
    naula_memory_release(branch);
    naula_memory_release(text);
}

naula_status check_ask_number(cli_context *context, const naula_home *home, const char *name, uint64_t *number,
                              naula_refusal *refusal) {
    const naula_provider *provider = naula_providers_find(context->providers, home->provider, refusal);
    *number = 0;
    return provider == NULL ? NAULA_REFUSED
                            : provider->find(provider->context, home->host, home->account, name,
                                             cli_credentials_token(context->credentials, home->provider, home->host),
                                             number, refusal);
}

uint64_t check_find_number(cli_context *context, const naula_home *home, const char *name) {
    naula_refusal ignored = cli_fresh_refusal();
    uint64_t number = 0;
    return name != NULL && check_ask_number(context, home, name, &number, &ignored) == NAULA_OK ? number : 0;
}

static void take_base(check_run *run, const char *commit) {
    snprintf(run->base, sizeof run->base, "%s", commit);
    run->has_base_file = check_git_file_at(run->repository, commit, &run->base_file);
}

/** Fetches `previous` from the place when the clone lacks it, as CI's checkout lacks a tip a force push replaced. */
static int hold_previous(check_run *run, cli_context *context, const char *previous) {
    if (check_git_has_commit(run->repository, previous)) {
        return 1;
    }
    if (context == NULL || !run->home_known || run->home_repository.clone_url == NULL) {
        return 0;
    }
    naula_refusal refusal = cli_fresh_refusal();
    return check_git_fetch_commit(run->repository, run->home_repository.clone_url, previous, &refusal) == NAULA_OK &&
           check_git_has_commit(run->repository, previous);
}

/** A held `--previous` the tip does not fast-forward from: their merge base is the base, and the tip stays binding. */
static void judge_replaced(check_run *run, const char *previous) {
    snprintf(run->replaced, sizeof run->replaced, "%s", previous);
    run->has_replaced_file = check_git_file_at(run->repository, previous, &run->replaced_file);
    char base[65];
    if (check_git_merge_base(run->repository, previous, "HEAD", base)) {
        take_base(run, base);
    }
    check_add(&run->findings, CHECK_WARNING, "history-replaced", NULL,
              "the change does not fast-forward from the previous tip %s, so it is judged against that tip and %s",
              previous, run->base[0] != '\0' ? "their merge base" : "no merge base, since they share none");
}

#define SERVED_BRANCH_LIMIT 256

/** A branch the place serves and its tip, as `git ls-remote` answered them. */
typedef struct served_branch {
    char name[256];
    char tip[65];
} served_branch;

const char *check_pushed_branch(const check_run *run) {
    const char *ref = run->arguments->ref;
    if (ref == NULL) {
        return NULL;
    }
    return strncmp(ref, "refs/heads/", 11) == 0 ? ref + 11 : ref;
}

/** Every branch the place serves but the pushed one, into `branches`; -1 when the place's branches cannot be read. */
static int read_other_branches(check_run *run, served_branch *branches) {
    char *served = check_git_served_branches(run->repository, run->home_repository.clone_url);
    if (served == NULL) {
        return -1;
    }
    const char *pushed = check_pushed_branch(run);
    int count = 0;
    for (const char *line = served; *line != '\0' && count < SERVED_BRANCH_LIMIT;) {
        size_t length = strcspn(line, "\r\n");
        const char *tab = memchr(line, '\t', length);
        size_t tip_length = tab == NULL ? 0 : (size_t)(tab - line);
        const char *ref = tab == NULL ? NULL : tab + 1;
        size_t ref_length = tab == NULL ? 0 : length - tip_length - 1;
        if ((tip_length == 40 || tip_length == 64) && ref_length > 11 && strncmp(ref, "refs/heads/", 11) == 0 &&
            ref_length - 11 < sizeof branches[count].name) {
            served_branch *branch = &branches[count];
            snprintf(branch->tip, sizeof branch->tip, "%.*s", (int)tip_length, line);
            snprintf(branch->name, sizeof branch->name, "%.*s", (int)(ref_length - 11), ref + 11);
            count += pushed == NULL || strcmp(branch->name, pushed) != 0;
        }
        line += length;
        line += strspn(line, "\r\n");
    }
    naula_memory_release(served);
    return count;
}

/** Whether the clone holds `branch`'s tip, fetching it from the place when it does not. */
static int holds_branch(check_run *run, const served_branch *branch) {
    if (check_git_has_commit(run->repository, branch->tip)) {
        return 1;
    }
    char fetched[65];
    naula_refusal refusal = cli_fresh_refusal();
    return check_git_fetch_branch(run->repository, run->home_repository.clone_url, branch->name, fetched,
                                  &refusal) == NAULA_OK &&
           check_git_has_commit(run->repository, branch->tip);
}

/** The base where the change's tip is a commit another branch of the place already serves: nothing new is pushed. */
static int base_already_served(check_run *run, const served_branch *branches, int count) {
    for (int index = 0; index < count; index++) {
        char base[65];
        if (holds_branch(run, &branches[index]) &&
            check_git_is_ancestor(run->repository, "HEAD", branches[index].tip) &&
            check_git_merge_base(run->repository, branches[index].tip, "HEAD", base)) {
            take_base(run, base);
            check_add(&run->findings, CHECK_NOTE, "base-reconstructed", NULL,
                      "no previous tip was held and the place already serves the change's tip on %s, so nothing new "
                      "is pushed",
                      branches[index].name);
            return 1;
        }
    }
    return 0;
}

static int names_branch(const char *name, const char *wanted) {
    return wanted != NULL && strcmp(name, wanted) == 0;
}

/** The base where the change meets another branch: the working branch first, `development` else the default. */
static int base_from_a_branch(check_run *run, const served_branch *branches, int count) {
    const char *order[] = {"development", run->home_repository.default_branch, NULL};
    for (size_t pass = 0; pass < 3; pass++) {
        for (int index = 0; index < count; index++) {
            const served_branch *branch = &branches[index];
            int wanted = pass == 2 ? !names_branch(branch->name, order[0]) && !names_branch(branch->name, order[1])
                                   : names_branch(branch->name, order[pass]);
            char base[65];
            if (wanted && holds_branch(run, branch) &&
                check_git_merge_base(run->repository, branch->tip, "HEAD", base)) {
                take_base(run, base);
                check_add(&run->findings, CHECK_NOTE, "base-reconstructed", NULL,
                          "no previous tip was held, so the base is %s, where the change meets %s on the place", base,
                          branch->name);
                return 1;
            }
        }
    }
    return 0;
}

/**
 * With no previous tip to hold (`--previous` all zeros or absent, or a named tip that cannot be held), the base comes
 * from the branches the place serves other than the pushed one (`--ref`): the change's own tip where one of them
 * already holds it, else where the change meets the working branch, else another branch. Only a place serving no
 * branch but the pushed one, as on the first push to a new repository, makes the change a first version.
 */
static void reconstruct_base(check_run *run, cli_context *context) {
    if (context == NULL || !run->home_known || run->home_repository.clone_url == NULL) {
        check_add(&run->findings, CHECK_NOTE, "first-version", NULL,
                  "no previous tip was held and no place was read, so the change is judged as a first version");
        return;
    }
    served_branch *branches = naula_memory_allocate(SERVED_BRANCH_LIMIT * sizeof *branches);
    if (branches == NULL) {
        run->findings.out_of_memory = 1;
        return;
    }
    int count = read_other_branches(run, branches);
    if (count < 0) {
        check_add(&run->findings, CHECK_WARNING, "base-unread", NULL,
                  "no previous tip was held and the branches the place serves could not be read, so the change is "
                  "judged as a first version");
    } else if (count == 0) {
        check_add(&run->findings, CHECK_NOTE, "first-version", NULL,
                  "no previous tip was held and the place serves no branch but the pushed one, so the change is "
                  "judged as a first version");
    } else if (!base_already_served(run, branches, count) && !base_from_a_branch(run, branches, count)) {
        check_add(&run->findings, CHECK_NOTE, "first-version", NULL,
                  "no previous tip was held and the change shares no history with any other branch of the place, so "
                  "it is judged as a first version");
    }
    naula_memory_release(branches);
}

void check_find_base(check_run *run, cli_context *context) {
    const char *previous = run->arguments->previous;
    int held = 0;
    if (previous != NULL && !names_no_commit(previous)) {
        held = hold_previous(run, context, previous);
        if (held && check_git_is_ancestor(run->repository, previous, "HEAD")) {
            take_base(run, previous);
        } else if (held) {
            judge_replaced(run, previous);
        } else {
            check_add(&run->findings, CHECK_WARNING, "previous-unheld", NULL,
                      "the previous tip %s is neither in the clone nor served by the place, so the change is judged "
                      "without it",
                      previous);
        }
    }
    if (!held) {
        reconstruct_base(run, context);
    }
    if (run->base[0] != '\0') {
        run->new_range = cli_format("%s..HEAD", run->base);
        run->findings.out_of_memory = run->findings.out_of_memory || run->new_range == NULL;
    }
}

static int add_version(version_list *versions, naula_repo_file **slot) {
    if (versions->count == versions->capacity) {
        size_t capacity = versions->capacity == 0 ? 16 : versions->capacity * 2;
        naula_repo_file *grown = naula_memory_allocate(capacity * sizeof *grown);
        if (grown == NULL) {
            return 0;
        }
        if (versions->count > 0) {
            memcpy(grown, versions->files, versions->count * sizeof *grown);
        }
        naula_memory_release(versions->files);
        versions->files = grown;
        versions->capacity = capacity;
    }
    *slot = &versions->files[versions->count];
    return 1;
}

static int add_proposal(proposal_list *proposals, check_account account) {
    for (size_t index = 0; index < proposals->count; index++) {
        if (check_same_account(&proposals->items[index], &account)) {
            return 1;
        }
    }
    if (proposals->count == proposals->capacity) {
        size_t capacity = proposals->capacity == 0 ? 8 : proposals->capacity * 2;
        check_account *grown = naula_memory_allocate(capacity * sizeof *grown);
        if (grown == NULL) {
            return 0;
        }
        if (proposals->count > 0) {
            memcpy(grown, proposals->items, proposals->count * sizeof *grown);
        }
        naula_memory_release(proposals->items);
        proposals->items = grown;
        proposals->capacity = capacity;
    }
    proposals->items[proposals->count++] = account;
    return 1;
}

static int states_account(const naula_repo_file *file, const check_account *account) {
    for (size_t index = 0; index < file->home_count; index++) {
        const naula_home *home = &file->homes[index];
        check_account stated = {home->provider, home->host, home->account};
        if (home->kind == NAULA_HOME_PROVIDER && check_same_account(&stated, account)) {
            return 1;
        }
    }
    return 0;
}

/** Whether `account` is one the change starts from: the pushed place's, or a home the base or replaced tip states. */
static int is_base_account(const check_run *run, const check_account *account) {
    return check_is_home_account(run, account) || (run->has_base_file && states_account(&run->base_file, account)) ||
           (run->has_replaced_file && states_account(&run->replaced_file, account));
}

static void propose_from(check_run *run, const naula_repo_file *file) {
    for (size_t index = 0; index < file->home_count; index++) {
        const naula_home *home = &file->homes[index];
        check_account account = {home->provider, home->host, home->account};
        if (home->kind == NAULA_HOME_PROVIDER && !is_base_account(run, &account) &&
            !add_proposal(&run->proposed, account)) {
            run->findings.out_of_memory = 1;
        }
    }
}

static int propose_from_version(void *context, const char *commit) {
    check_run *run = context;
    naula_repo_file *file = NULL;
    if (!add_version(&run->versions, &file)) {
        run->findings.out_of_memory = 1;
        return 0;
    }
    if (check_git_file_at(run->repository, commit, file)) {
        run->versions.count++;
        propose_from(run, file);
    }
    return 1;
}

/**
 * The homes the change proposes: every provider home its tip or any version it adds states that the base does not,
 * read through every new version, merges included, never capped.
 */
void check_collect_proposals(check_run *run) {
    if (run->has_file) {
        propose_from(run, &run->file);
    }
    if (run->new_range != NULL) {
        char *commits = check_git_versions(run->repository, run->new_range, 0);
        check_each_commit(commits, propose_from_version, run);
        naula_memory_release(commits);
    }
}

static const char *top_of(const check_naming_chain *chain, const check_account_orgs *orgs) {
    return orgs->length == 0 ? NULL : chain->levels[orgs->path[orgs->length - 1]].declaring_id;
}

static int receives(const check_run *run, const check_account_orgs *orgs) {
    for (size_t index = 0; index < orgs->length; index++) {
        size_t count = 0;
        char *const *incoming = naula_org_incoming(run->naming.levels[orgs->path[index]].org, &count);
        for (size_t entry = 0; entry < count; entry++) {
            if (strcmp(incoming[entry], run->own_id) == 0) {
                return 1;
            }
        }
    }
    return 0;
}

/** Whether a level of the repo's own orgs lists `account` in `incoming`, consenting to a home no org holds. */
static int consents_to_account(const check_run *run, const check_account *account) {
    for (size_t index = 0; index < run->home_orgs.length; index++) {
        size_t count = 0;
        const naula_home *accounts =
            naula_org_incoming_accounts(run->naming.levels[run->home_orgs.path[index]].org, &count);
        for (size_t entry = 0; entry < count; entry++) {
            check_account listed = {accounts[entry].provider, accounts[entry].host, accounts[entry].account};
            if (check_same_account(&listed, account)) {
                return 1;
            }
        }
    }
    return 0;
}

/**
 * A proposed home inside the org tree of `--home` needs nothing more; one in another org's tree needs that org's
 * `incoming` (`home-unheld`); one in an account no org holds needs the repo's own org to list the account in
 * `incoming` (`home-outside-orgs`), and naula writes there only with `--accept-home`. A place no org holds may
 * propose any home, since there is no org to protect.
 */
static void judge_proposal(check_run *run, const check_account *account, const check_account_orgs *orgs) {
    if (!run->home_orgs_read || run->home_orgs.length == 0 ||
        check_naming_lists_account(&run->naming, &run->home_orgs, account)) {
        return;
    }
    const char *top = top_of(&run->naming, orgs);
    if (top != NULL && strcmp(top, top_of(&run->naming, &run->home_orgs)) == 0) {
        return;
    }
    if (orgs->length == 0) {
        if (!consents_to_account(run, account)) {
            check_add(&run->findings, CHECK_ERROR, "home-outside-orgs",
                      "drop the home, or list the account in incoming of the repo's org; naula then writes there "
                      "only in a run whose --accept-home names it",
                      "the change proposes %s account %s as a home, which no org holds and the repo's org does not "
                      "list in incoming",
                      account->provider, account->account);
        }
        return;
    }
    if (!receives(run, orgs)) {
        check_add(&run->findings, CHECK_ERROR, "home-unheld",
                  "drop the home, or have the org holding that account list the repo's id in incoming",
                  "the change proposes %s account %s as a home, which lies outside the org tree of the place it was "
                  "pushed to and whose org does not list %s in incoming",
                  account->provider, account->account, run->own_id);
    }
}

typedef struct org_reading {
    const naula_reference *member_of;
    const naula_metadata *topics;
    const naula_metadata *served;
} org_reading;

/** Copies `finding` into `findings` at `level`, its texts duplicated. */
static void copy_finding(check_findings *findings, const check_finding *finding) {
    check_add(findings, finding->level, finding->code, finding->fix, "%s", finding->detail);
    if (finding->line != NULL) {
        check_attach_line(findings, naula_memory_duplicate_text(finding->line));
    }
}

/**
 * The org of a home the base states in another account than the pushed place's. What cannot be read or trusted
 * there is the warning `home-unheard` and never fails the check: the gate catches honest mistakes, and an ordinary
 * push must pass whatever another account's org answers (spec 12.3).
 */
static void read_other_account(check_run *run, cli_context *context, const check_account *account,
                               const org_reading *reading) {
    check_findings *scratch = naula_memory_allocate(sizeof *scratch);
    if (scratch == NULL) {
        run->findings.out_of_memory = 1;
        return;
    }
    memset(scratch, 0, sizeof *scratch);
    int complete = run->naming.complete;
    check_naming_add_account(context, &run->naming, account, reading->member_of, reading->topics, reading->served,
                             NULL, scratch);
    const check_finding *first_error = NULL;
    for (size_t index = 0; index < scratch->count; index++) {
        if (scratch->items[index].level != CHECK_ERROR) {
            copy_finding(&run->findings, &scratch->items[index]);
        } else if (first_error == NULL) {
            first_error = &scratch->items[index];
        }
    }
    if (first_error != NULL) {
        run->naming.complete = complete;
        check_add(&run->findings, CHECK_WARNING, "home-unheard", NULL,
                  "the org holding %s account %s, a home the base states, could not be read or trusted, so its naming "
                  "applies only as far as it was read: %s: %s",
                  account->provider, account->account, first_error->code, first_error->detail);
    }
    run->findings.out_of_memory = run->findings.out_of_memory || scratch->out_of_memory;
    check_findings_release(scratch);
    naula_memory_release(scratch);
}

static void add_base_accounts(const naula_repo_file *file, check_accounts *accounts) {
    for (size_t index = 0; index < file->home_count; index++) {
        const naula_home *home = &file->homes[index];
        if (home->kind == NAULA_HOME_PROVIDER) {
            check_account account = {home->provider, home->host, home->account};
            check_accounts_add(accounts, account);
        }
    }
}

/** Whether the place the change was pushed to is no home its base states: a copy, judged by its own org alone. */
static int is_a_copy(const check_run *run) {
    check_account home = {run->home.provider, run->home.host, run->home_repository.account};
    return run->home_known && run->has_base_file && !run->has_replaced_file && run->base_file.home_count > 0 &&
           !states_account(&run->base_file, &home);
}

static void judge_proposals(check_run *run, cli_context *context, const org_reading *reading) {
    for (size_t index = 0; index < run->proposed.count; index++) {
        check_account_orgs orgs;
        check_naming_add_account(context, &run->naming, &run->proposed.items[index], reading->member_of,
                                 reading->topics, reading->served, &orgs, &run->findings);
        judge_proposal(run, &run->proposed.items[index], &orgs);
    }
}

void check_judge_homes(check_run *run, cli_context *context) {
    org_reading reading = {run->has_file ? run->file.member_of : NULL, run->has_file ? &run->file.metadata : NULL,
                           run->has_base_file ? &run->base_file.metadata : NULL};
    check_naming_chain_start(&run->naming);
    if (run->proposed.count == 0) {
        return;
    }
    if (run->home_known) {
        check_account account = {run->home.provider, run->home.host, run->home_repository.account};
        check_naming_add_account(context, &run->naming, &account, reading.member_of, reading.topics, reading.served,
                                 &run->home_orgs, &run->findings);
        run->home_orgs_read = 1;
    }
    judge_proposals(run, context, &reading);
}

/**
 * The orgs whose naming applies (spec 8.2, 12.3 step 3): those holding the account of `--home`, of every home the
 * base or the replaced tip states (none for a copy), and of every home the change proposes. The change's text can add
 * an org, never remove one. With no place known every account is read as strictly as the place's would be.
 */
void check_read_orgs(check_run *run, cli_context *context) {
    org_reading reading = {run->has_file ? run->file.member_of : NULL, run->has_file ? &run->file.metadata : NULL,
                           run->has_base_file ? &run->base_file.metadata : NULL};
    check_naming_chain_start(&run->naming);
    size_t read = 0;
    if (run->home_known) {
        check_account account = {run->home.provider, run->home.host, run->home_repository.account};
        check_naming_add_account(context, &run->naming, &account, reading.member_of, reading.topics, reading.served,
                                 &run->home_orgs, &run->findings);
        run->home_orgs_read = 1;
        read++;
    }
    check_accounts stated;
    memset(&stated, 0, sizeof stated);
    if (run->has_base_file) {
        add_base_accounts(&run->base_file, &stated);
    }
    if (run->has_replaced_file) {
        add_base_accounts(&run->replaced_file, &stated);
    }
    int copy = is_a_copy(run);
    for (size_t index = 0; !copy && index < stated.count; index++) {
        if (check_is_home_account(run, &stated.items[index])) {
            continue;
        }
        if (run->home_known) {
            read_other_account(run, context, &stated.items[index], &reading);
        } else {
            check_naming_add_account(context, &run->naming, &stated.items[index], reading.member_of, reading.topics,
                                     reading.served, NULL, &run->findings);
        }
        read++;
    }
    judge_proposals(run, context, &reading);
    read += run->proposed.count;
    if (read == 0) {
        check_add(&run->findings, CHECK_NOTE, "org-unheld", NULL,
                  "no account of the repo is known, so no org's naming was read and only the name's shape is checked");
    }
    if (copy) {
        check_add(&run->findings, CHECK_NOTE, "not-a-home", NULL,
                  "the place the change was pushed to is not a home its base states, so it is a copy and is judged "
                  "by its own account's org alone");
    }
}

/** A deletion of repo.json under any id: refused where the base, the replaced tip or any ancestor carries one. */
const char *check_deletion_reason(const char *repository, int base_has_file, const char *replaced, const char *tip) {
    if (base_has_file) {
        return "its base carries one";
    }
    if (replaced != NULL && replaced[0] != '\0' && check_git_ever_adopted(repository, replaced)) {
        return "the previous tip it replaces carries one";
    }
    return check_git_ever_adopted(repository, tip) ? "a commit the change reaches carries one" : NULL;
}

void check_file_deleted(check_findings *findings, const char *why) {
    check_add(findings, CHECK_ERROR, "repo-file-deleted", "keep the repo's repo.json",
              "the change has no repo.json, and %s, so deleting it would shed every rule", why);
}

void check_missing_file(check_run *run) {
    const char *why = check_deletion_reason(run->repository, run->has_base_file, run->replaced, "HEAD");
    if (why != NULL) {
        check_file_deleted(&run->findings, why);
        return;
    }
    for (size_t index = 0; index < run->naming.count; index++) {
        if (naula_org_adoption_required(run->naming.levels[index].org)) {
            check_add(&run->findings, CHECK_ERROR, "repo-file-required", "write the repo's repo.json with naula adopt",
                      "the org %s requires every repo it holds to carry a repo.json, and this one has none",
                      run->naming.levels[index].org->name);
            return;
        }
    }
    check_add(&run->findings, CHECK_NOTE, "unadopted", "run naula adopt in the repo when it is ready",
              "the repo has no repo.json, so it is placed from its host alone");
}

void check_run_release_base(check_run *run) {
    for (size_t index = 0; index < run->versions.count; index++) {
        naula_repo_file_release(&run->versions.files[index]);
    }
    naula_memory_release(run->versions.files);
    naula_memory_release(run->proposed.items);
    naula_memory_release(run->new_range);
    if (run->has_base_file) {
        naula_repo_file_release(&run->base_file);
    }
    if (run->has_replaced_file) {
        naula_repo_file_release(&run->replaced_file);
    }
}

/** A place whose branches cannot be listed is taken to serve `development`, which fails no push, and is warned. */
static int place_serves_development(check_run *run) {
    char *served = check_git_served_branches(run->repository, run->home_repository.clone_url);
    if (served == NULL) {
        check_add(&run->findings, CHECK_WARNING, "standard-unverifiable", UNREAD_FIX,
                  "the branches of the place could not be listed, so whether %s is the working branch could not be "
                  "decided: standard-behind is only a note there",
                  run->home_repository.default_branch);
        return 1;
    }
    int serves = strstr(served, "\trefs/heads/development\n") != NULL ||
                 strstr(served, "\trefs/heads/development\r") != NULL;
    naula_memory_release(served);
    return serves;
}

/** Whether git answers `arguments` in the clone with exit 0 and, when `expected` is given, prints it. */
static int clone_answers(const check_run *run, const char *const *arguments, const char *expected) {
    naula_run_result result;
    naula_refusal refusal = cli_fresh_refusal();
    if (naula_git_run(run->repository, arguments, NULL, 0, &result, &refusal) != NAULA_OK) {
        return 0;
    }
    int answered = result.exit_code == 0 &&
                   (expected == NULL || strncmp(result.output, expected, strlen(expected)) == 0);
    naula_run_result_release(&result);
    return answered;
}

static int clone_has_development(const check_run *run) {
    const char *local[] = {"rev-parse", "--verify", "--quiet", "refs/heads/development", NULL};
    const char *remote[] = {"rev-parse", "--verify", "--quiet", "refs/remotes/origin/development", NULL};
    return clone_answers(run, local, NULL) || clone_answers(run, remote, NULL);
}

static int is_clone_default_branch(const check_run *run, const char *branch) {
    const char *head[] = {"symbolic-ref", "--quiet", "refs/remotes/origin/HEAD", NULL};
    char *expected = cli_format("refs/remotes/origin/%s\n", branch);
    int answered = expected != NULL && clone_answers(run, head, expected);
    naula_memory_release(expected);
    return answered;
}

/** Takes the push as one to another branch, which fails no push, and warns that the working branch is undecided. */
static int undecided(check_run *run, const char *why) {
    check_add(&run->findings, CHECK_WARNING, "standard-unverifiable", HOME_FIX,
              "%s, so whether the push is to the working branch could not be decided: standard-behind is only a note",
              why);
    return 0;
}

static int is_working_branch(check_run *run) {
    const char *pushed = check_pushed_branch(run);
    if (pushed == NULL) {
        return undecided(run, "no --ref names the branch the change was pushed to");
    }
    if (strcmp(pushed, "development") == 0) {
        return 1;
    }
    if (run->home_known && run->home_repository.clone_url != NULL) {
        return names_branch(pushed, run->home_repository.default_branch) && !place_serves_development(run);
    }
    if (clone_has_development(run)) {
        return 0;
    }
    const char *head[] = {"symbolic-ref", "--quiet", "refs/remotes/origin/HEAD", NULL};
    if (!clone_answers(run, head, NULL)) {
        return undecided(run, "no --home was read and the clone's origin names no default branch");
    }
    return is_clone_default_branch(run, pushed);
}

int check_on_working_branch(check_run *run) {
    if (!run->working_branch_read) {
        run->on_working_branch = is_working_branch(run);
        run->working_branch_read = 1;
    }
    return run->on_working_branch;
}
