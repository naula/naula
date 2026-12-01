#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "naula/git.h"
#include "naula/memory.h"

static const char *const UNREAD_FIX = "run the check again once the place answers";
static const char *const HOME_FIX =
    "pass --home as the place the change was pushed to, github:${{ github.repository_id }} in CI";
static const char *const WITNESS_FIX = "name another admitted home with --at, or keep a second home that serves the "
                                       "repo, so a place independent of the push can witness it";

/** CI's `before` for a branch that did not exist yet: forty or sixty-four zeros, meaning there is no previous tip. */
static int names_no_commit(const char *commit) {
    size_t length = strlen(commit);
    return (length == 40 || length == 64) && strspn(commit, "0") == length;
}

static int same_place(const naula_place *left, const naula_place *right) {
    return left->kind == NAULA_HOME_PROVIDER && right->kind == NAULA_HOME_PROVIDER && left->number == right->number &&
           left->provider != NULL && right->provider != NULL && strcmp(left->provider, right->provider) == 0 &&
           ((left->host == NULL && right->host == NULL) ||
            (left->host != NULL && right->host != NULL && strcmp(left->host, right->host) == 0));
}

int check_is_home(const check_run *run, const naula_place *place) {
    return run->has_home && same_place(place, &run->home);
}

int check_add_place(place_list *places, const naula_place *place) {
    for (size_t index = 0; index < places->count; index++) {
        if (same_place(&places->items[index], place)) {
            return 1;
        }
    }
    if (places->count == places->capacity) {
        size_t capacity = places->capacity == 0 ? 8 : places->capacity * 2;
        naula_place *grown = naula_memory_allocate(capacity * sizeof *grown);
        if (grown == NULL) {
            return 0;
        }
        if (places->count > 0) {
            memcpy(grown, places->items, places->count * sizeof *grown);
        }
        naula_memory_release(places->items);
        places->items = grown;
        places->capacity = capacity;
    }
    places->items[places->count++] = *place;
    return 1;
}

void check_place_list_release(place_list *places, int owned) {
    for (size_t index = 0; owned && index < places->count; index++) {
        naula_place_release(&places->items[index]);
    }
    naula_memory_release(places->items);
    memset(places, 0, sizeof *places);
}

void check_unwitnessed(check_run *run, const char *what) {
    if (run->unwitnessed_reported) {
        return;
    }
    run->unwitnessed_reported = 1;
    check_add(&run->findings, CHECK_ERROR, "unwitnessed-change", WITNESS_FIX,
              "the change %s, and no admitted home but the place it was pushed to answered, so nothing independent "
              "of the push can judge it",
              what);
}

/** Parses `text` as a numbered provider place into `places`, owning its texts; 0 for text that names none. */
static int add_parsed_place(check_run *run, const char *text, naula_place *parsed) {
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

static void add_known(check_run *run, const char *text) {
    naula_place parsed;
    if (!add_parsed_place(run, text, &parsed)) {
        return;
    }
    size_t before = run->known.count;
    if (!check_add_place(&run->known, &parsed)) {
        run->findings.out_of_memory = 1;
    }
    if (run->known.count == before) {
        naula_place_release(&parsed);
    }
}

static void read_home(check_run *run, const char *text) {
    run->has_home = add_parsed_place(run, text, &run->home);
    if (!run->has_home) {
        check_add(&run->findings, CHECK_ERROR, "home-mismatch", HOME_FIX,
                  "the place %s names no provider repository by its number", text);
    }
}

/**
 * The place the change was pushed to: `--home`, else the first place the clone's `naula-at` keeps; and the places
 * known beside it: every `naula-at` place and every `--at`.
 */
void check_find_places(check_run *run) {
    char *kept = check_git_naula_at(run->repository);
    char first[256] = "";
    for (const char *line = kept; line != NULL && *line != '\0';) {
        size_t length = strcspn(line, "\r\n");
        char text[256];
        snprintf(text, sizeof text, "%.*s", (int)(length < 255 ? length : 255), line);
        if (first[0] == '\0') {
            snprintf(first, sizeof first, "%s", text);
        }
        add_known(run, text);
        line += length;
        line += strspn(line, "\r\n");
    }
    naula_memory_release(kept);
    for (size_t index = 0; index < run->arguments->at_count; index++) {
        add_known(run, run->arguments->at[index]);
    }
    const char *home = run->arguments->home != NULL ? run->arguments->home : first[0] != '\0' ? first : NULL;
    if (home == NULL) {
        check_add(&run->findings, CHECK_NOTE, "home-unknown", HOME_FIX,
                  "no --home names the place the change was pushed to and the clone keeps no naula-at, so the homes "
                  "its file states are read for naming only and nothing is judged as a step of a home's custody");
        return;
    }
    read_home(run, home);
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

uint64_t check_find_number(cli_context *context, const naula_home *home, const char *name) {
    naula_refusal refusal = cli_fresh_refusal();
    const naula_provider *provider = naula_providers_find(context->providers, home->provider, &refusal);
    uint64_t number = 0;
    if (provider == NULL || name == NULL ||
        provider->find(provider->context, home->host, home->account, name,
                       cli_credentials_token(context->credentials, home->provider, home->host), &number,
                       &refusal) != NAULA_OK) {
        return 0;
    }
    return number;
}

static naula_status resolve_from(check_run *run, cli_context *context, const place_list *witnesses, const char *id,
                                 naula_refusal *refusal) {
    naula_reference reference = {sizeof reference, (char *)id, NULL, witnesses->items, witnesses->count};
    return cli_resolve(context, &reference, &run->truth, refusal);
}

static void report_unheard(check_run *run) {
    for (size_t index = 0; index < run->truth.verdict_count; index++) {
        const naula_verdict *verdict = &run->truth.verdicts[index];
        if (check_is_home(run, &verdict->home)) {
            continue;
        }
        if (strcmp(verdict->code, "home-unheard") == 0) {
            char *text = naula_place_text(&verdict->home);
            check_add(&run->findings, CHECK_WARNING, "home-unheard", NULL,
                      "the admitted home %s could not be heard, and custody went on without it: %s",
                      text == NULL ? "(unnamed)" : text, verdict->detail);
            naula_memory_release(text);
        } else if (verdict->admitted) {
            run->witnessed = 1;
        }
    }
}

/** Fetches the witnessed true tip into the clone, so the change's new commits are those it does not reach. */
static void hold_true_tip(check_run *run) {
    const naula_repository *serving = cli_serving_repository(&run->truth);
    const char *branches[] = {"development", serving == NULL ? NULL : serving->default_branch};
    for (size_t index = 0; serving != NULL && index < 2 && !run->tip_held; index++) {
        char tip[65];
        naula_refusal refusal = cli_fresh_refusal();
        if (branches[index] != NULL &&
            check_git_fetch_branch(run->repository, serving->clone_url, branches[index], tip, &refusal) == NAULA_OK) {
            run->tip_held = check_git_has_commit(run->repository, run->truth.true_tip);
        }
    }
    if (!run->tip_held) {
        run->witnessed = 0;
        check_add(&run->findings, CHECK_NOTE, "true-tip-unheld", NULL,
                  "the true tip %s could not be fetched from a witness, so it is not taken as a base",
                  run->truth.true_tip);
    }
}

/**
 * The independent base (spec 12.3, rev of the review): custody from every known place except `--home`, whose own
 * history is silenced, so nothing the push brought decides what it is judged against.
 */
void check_find_truth(check_run *run, cli_context *context) {
    place_list witnesses;
    memset(&witnesses, 0, sizeof witnesses);
    for (size_t index = 0; index < run->known.count; index++) {
        if (!check_is_home(run, &run->known.items[index]) && !check_add_place(&witnesses, &run->known.items[index])) {
            run->findings.out_of_memory = 1;
        }
    }
    if (witnesses.count > 0) {
        cli_history_silence(context->history, run->has_home ? &run->home : NULL);
        naula_refusal refusal = cli_fresh_refusal();
        naula_status status = resolve_from(run, context, &witnesses, run->own_id, &refusal);
        if (status != NAULA_OK && !check_is_unheard(status) && status != NAULA_OUT_OF_MEMORY &&
            strcmp(run->own_id, run->root_id) != 0) {
            naula_resolution_release(&run->truth);
            refusal = cli_fresh_refusal();
            status = resolve_from(run, context, &witnesses, run->root_id, &refusal);
        }
        cli_history_silence(context->history, NULL);
        check_out_of_memory(&run->findings, status);
        if (check_is_unheard(status)) {
            check_add(&run->findings, CHECK_WARNING, "home-unheard", NULL,
                      "no known place but the pushed one could be heard: %s", refusal.detail);
        } else if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
            check_add_refusal(&run->findings, status, &refusal);
        }
        run->has_truth = status == NAULA_OK && run->truth.state == NAULA_CURRENT;
    }
    check_place_list_release(&witnesses, 0);
    if (!run->has_truth) {
        return;
    }
    for (size_t index = 0; index < run->truth.home_count; index++) {
        run->home_admitted = run->home_admitted || check_is_home(run, &run->truth.homes[index]);
    }
    report_unheard(run);
    if (run->witnessed) {
        hold_true_tip(run);
    }
    if (run->home_known && !run->home_admitted) {
        check_add(&run->findings, CHECK_NOTE, "not-a-home", NULL,
                  "the place the change was pushed to is not admitted at the true tip its other homes serve, so it is "
                  "a copy and is judged by its own account's org");
    }
}

/** The commits the change adds: those the held true tip does not reach, else those after a held `--previous`. */
static void find_new_range(check_run *run) {
    const char *previous = run->arguments->previous;
    if (run->tip_held) {
        run->new_range = cli_format("%s..HEAD", run->truth.true_tip);
    } else if (previous != NULL && !names_no_commit(previous) && check_git_has_commit(run->repository, previous) &&
               check_git_is_ancestor(run->repository, previous, "HEAD")) {
        run->new_range = cli_format("%s..HEAD", previous);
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

/**
 * Whether `account` is one the independent base already has: admitted at the true tip, or stated by its file, which
 * is how an admitted home that could not be heard is still known by its account; with no base, the pushed place's.
 */
static int is_admitted_account(const check_run *run, const check_account *account) {
    if (run->witnessed) {
        check_accounts admitted;
        memset(&admitted, 0, sizeof admitted);
        check_accounts_of_resolution(&run->truth, &admitted);
        for (size_t index = 0; index < run->truth.file.home_count; index++) {
            const naula_home *home = &run->truth.file.homes[index];
            if (home->kind == NAULA_HOME_PROVIDER) {
                check_account stated = {home->provider, home->host, home->account};
                if (check_same_account(&stated, account)) {
                    return 1;
                }
            }
        }
        return check_accounts_hold(&admitted, account);
    }
    check_account home = {run->home.provider, run->home.host, run->home_repository.account};
    return run->home_known && check_same_account(&home, account);
}

static void propose_from(check_run *run, const naula_repo_file *file) {
    for (size_t index = 0; index < file->home_count; index++) {
        const naula_home *home = &file->homes[index];
        check_account account = {home->provider, home->host, home->account};
        if (home->kind == NAULA_HOME_PROVIDER && !is_admitted_account(run, &account) &&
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
 * The homes the change proposes: every provider home its tip or any version it adds states that the independent base
 * does not admit, read through every new version, merges included, never capped.
 */
void check_collect_proposals(check_run *run) {
    find_new_range(run);
    if (run->has_file) {
        propose_from(run, &run->file);
    }
    if (run->new_range != NULL) {
        char *commits = check_git_versions(run->repository, run->new_range, 0);
        check_each_commit(commits, propose_from_version, run);
        naula_memory_release(commits);
    }
    if (run->home_known && !run->witnessed && run->proposed.count > 0) {
        check_unwitnessed(run, "proposes a home");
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

/**
 * The orgs whose naming applies (spec 8.2, 12.3 step 3): those holding the account of `--home`, of every home
 * admitted at the independent true tip, and of every home the change proposes. The change's text can add an org,
 * never remove one.
 */
void check_read_orgs(check_run *run, cli_context *context) {
    const naula_metadata *topics = run->has_file ? &run->file.metadata : NULL;
    const naula_metadata *served = run->has_truth ? &run->truth.file.metadata : NULL;
    const naula_reference *member_of = run->has_file ? run->file.member_of : NULL;
    check_naming_chain_start(&run->naming);
    size_t read = 0;
    if (run->home_known) {
        check_account account = {run->home.provider, run->home.host, run->home_repository.account};
        check_naming_add_account(context, &run->naming, &account, member_of, topics, served, &run->home_orgs,
                                 &run->findings);
        run->home_orgs_read = 1;
        read++;
    }
    check_accounts admitted;
    memset(&admitted, 0, sizeof admitted);
    if (run->has_truth) {
        check_accounts_of_resolution(&run->truth, &admitted);
    }
    for (size_t index = 0; index < admitted.count; index++) {
        check_naming_add_account(context, &run->naming, &admitted.items[index], member_of, topics, served, NULL,
                                 &run->findings);
        read++;
    }
    for (size_t index = 0; index < run->proposed.count; index++) {
        check_account_orgs orgs;
        check_naming_add_account(context, &run->naming, &run->proposed.items[index], member_of, topics, served,
                                 &orgs, &run->findings);
        judge_proposal(run, &run->proposed.items[index], &orgs);
        read++;
    }
    if (read == 0) {
        check_add(&run->findings, CHECK_NOTE, "org-unheld", NULL,
                  "no account of the repo is known, so no org's naming was read and only the name's shape is checked");
    }
}

/** Whether `--previous` names a tip the change does not extend: a force push, or one the clone no longer holds. */
static int replaces_previous(const check_run *run) {
    const char *previous = run->arguments->previous;
    return previous != NULL && !names_no_commit(previous) &&
           (!check_git_has_commit(run->repository, previous) ||
            !check_git_is_ancestor(run->repository, previous, "HEAD"));
}

/**
 * A deletion of repo.json under any id: refused where the change's history or the independent true tip carries one.
 * Without an independent base, a change that replaces the previous tip could have dropped one nothing can see.
 */
void check_missing_file(check_run *run) {
    const char *why = NULL;
    if (run->has_truth && run->truth.file.name != NULL) {
        why = "the true tip its other homes serve carries one";
    } else if (check_git_ever_adopted(run->repository, "HEAD")) {
        why = "a commit the change reaches carries one";
    }
    if (why != NULL) {
        check_add(&run->findings, CHECK_ERROR, "repo-file-deleted", "keep the repo's repo.json",
                  "the change has no repo.json, and %s, so deleting it would shed every rule", why);
        return;
    }
    if (run->home_known && !run->witnessed && replaces_previous(run)) {
        check_unwitnessed(run, "replaces the previous tip and carries no repo.json");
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

void check_run_release_places(check_run *run) {
    for (size_t index = 0; index < run->versions.count; index++) {
        naula_repo_file_release(&run->versions.files[index]);
    }
    naula_memory_release(run->versions.files);
    naula_memory_release(run->proposed.items);
    naula_memory_release(run->new_range);
    check_place_list_release(&run->known, 1);
}
