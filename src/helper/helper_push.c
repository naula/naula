#include <string.h>

#include "check_internal.h"
#include "check_run.h"
#include "helper.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "resolve_internal.h"
#include "sync_internal.h"

#define HEADS "refs/heads/"

/**
 * A tip the push names: its commit and the repo.json it holds. `present` says it holds one at all, `has_file` that it
 * parsed, and `unreadable` why one that is present did not.
 */
typedef struct pushed_tip {
    char commit[65];
    naula_repo_file file;
    int has_file;
    int present;
    naula_refusal unreadable;
} pushed_tip;

/** The working branch is `development` where the serving home has one or is given one, else its default branch. */
static int is_working_branch(const helper *session, const char *destination) {
    if (strcmp(destination, HEADS "development") == 0) {
        return 1;
    }
    const naula_repository *serving = cli_serving_repository(&session->resolution);
    const char *branch = serving == NULL ? NULL : serving->default_branch;
    return helper_remote_object(session, HEADS "development") == NULL && branch != NULL &&
           strncmp(destination, HEADS, strlen(HEADS)) == 0 && strcmp(destination + strlen(HEADS), branch) == 0;
}

static naula_status read_tip(const helper *session, const char *revision, pushed_tip *tip, naula_refusal *refusal) {
    memset(tip, 0, sizeof *tip);
    tip->file.size = sizeof tip->file;
    char *commit = cli_format("%s^{commit}", revision);
    char *object = cli_format("%s:repo.json", revision);
    const char *verify[] = {"rev-parse", "--verify", "--quiet", commit, NULL};
    const char *show[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    memset(&result, 0, sizeof result);
    naula_status status =
        commit == NULL || object == NULL ? NAULA_OUT_OF_MEMORY : helper_git(session, verify, &result, refusal);
    if (status == NAULA_OK) {
        snprintf(tip->commit, sizeof tip->commit, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
        naula_run_result_release(&result);
        status = naula_git_run(session->git_dir, show, NULL, 0, &result, refusal);
    }
    if (status == NAULA_OK) {
        tip->unreadable = cli_fresh_refusal();
        tip->present = result.exit_code == 0;
        tip->has_file = tip->present &&
                        naula_repo_file_parse_past((const uint8_t *)result.output, result.output_length, &tip->file,
                                              &tip->unreadable) == NAULA_OK;
        naula_run_result_release(&result);
    }
    naula_memory_release(commit);
    naula_memory_release(object);
    return status;
}

/** The previous tip's commit, fetched from the serving home when the repository does not hold it yet. */
static naula_status hold_previous(const helper *session, const char *previous, const char *destination,
                                  naula_refusal *refusal) {
    char *commit = cli_format("%s^{commit}", previous);
    const char *present[] = {"cat-file", "-e", commit, NULL};
    const char *fetch[] = {"fetch", "--quiet", "--no-tags", "--end-of-options", session->url, destination, NULL};
    naula_run_result result;
    memset(&result, 0, sizeof result);
    naula_status status = commit == NULL ? NAULA_OUT_OF_MEMORY
                                         : naula_git_run(session->git_dir, present, NULL, 0, &result, refusal);
    int held = status == NAULA_OK && result.exit_code == 0;
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    if (status == NAULA_OK && !held) {
        status = helper_git(session, fetch, &result, refusal);
        if (status == NAULA_OK) {
            naula_run_result_release(&result);
        }
    }
    naula_memory_release(commit);
    return status;
}

/** A new branch is weighed against the id the remote names, an existing one against the id at its previous tip. */
static naula_status check_id(const helper *session, const pushed_tip *tip, const char *previous,
                             const char *destination, naula_refusal *refusal) {
    const char *stated = tip->has_file ? tip->file.id : NULL;
    if (previous != NULL) {
        pushed_tip before;
        memset(&before, 0, sizeof before);
        naula_status status = hold_previous(session, previous, destination, refusal);
        if (status == NAULA_OK) {
            status = read_tip(session, previous, &before, refusal);
        }
        if (status == NAULA_OK) {
            status = naula_git_check_id_kept(session->git_dir, before.commit, before.has_file ? before.file.id : NULL,
                                             tip->commit, stated, refusal);
            naula_repo_file_release(&before.file);
        }
        return status;
    }
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    naula_status status = naula_git_repository_id(session->git_dir, tip->commit, stated, &id, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int same = strcmp(id.commit, session->id_hex) == 0;
    naula_id_release(&id);
    if (!same) {
        naula_refuse(refusal, "id-changed", "push a branch that starts at the repo's root, or state the fork exception",
                     "%s would start the repo at another root than git:%s", destination, session->id_hex);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static int is_our_number(const helper *session, const naula_home *home, uint64_t number) {
    for (size_t index = 0; index < session->resolution.home_count; index++) {
        const naula_place *place = &session->resolution.homes[index];
        if (place->kind == NAULA_HOME_PROVIDER && strcmp(place->provider, home->provider) == 0 &&
            naula_resolver_equals_ignoring_case(place->host, home->host) && place->number == number) {
            return 1;
        }
    }
    return 0;
}

static naula_status check_name_at(helper *session, const naula_home *home, const char *name, naula_refusal *refusal) {
    naula_refusal heard = cli_fresh_refusal();
    const naula_provider *provider = naula_providers_find(session->context.providers, home->provider, &heard);
    if (provider == NULL) {
        return NAULA_OK;
    }
    uint64_t number = 0;
    const char *token = cli_credentials_token(session->context.credentials, home->provider, home->host);
    naula_status status = provider->find(provider->context, home->host, home->account, name, token, &number, &heard);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        naula_refuse(refusal, "name-unverifiable", "push again once the host answers",
                     "whether %s is free under %s:%s could not be heard: %s: %s; nothing was sent", name,
                     home->provider, home->account, heard.code, heard.detail);
        return NAULA_REFUSED;
    }
    if (number != 0 && !is_our_number(session, home, number)) {
        naula_refuse(refusal, "name-taken", "choose a name no home of the repo holds, or free it there first",
                     "%s:%s already holds another repo named %s; nothing was sent", home->provider, home->account,
                     name);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

/** A rename is refused before anything is sent while any home's account holds another repo by the new name. */
static naula_status check_name(helper *session, const pushed_tip *tip, const char *previous, naula_refusal *refusal) {
    if (!tip->has_file || tip->file.name == NULL) {
        return NAULA_OK;
    }
    pushed_tip before;
    memset(&before, 0, sizeof before);
    naula_status status = previous == NULL ? NAULA_OK : read_tip(session, previous, &before, refusal);
    int renamed = status == NAULA_OK &&
                  (!before.has_file || before.file.name == NULL || strcmp(before.file.name, tip->file.name) != 0);
    naula_repo_file_release(&before.file);
    for (size_t index = 0; status == NAULA_OK && renamed && index < tip->file.home_count; index++) {
        const naula_home *home = &tip->file.homes[index];
        if (home->kind == NAULA_HOME_PROVIDER) {
            status = check_name_at(session, home, tip->file.name, refusal);
        }
    }
    return status;
}

static naula_status refuse_first_error(const check_findings *findings, naula_refusal *refusal) {
    for (size_t index = 0; index < findings->count; index++) {
        const check_finding *finding = &findings->items[index];
        if (finding->level == CHECK_ERROR) {
            naula_refuse(refusal, finding->code, finding->fix, "%s; nothing was sent%s%s", finding->detail,
                         finding->line == NULL ? "" : ": ", finding->line == NULL ? "" : finding->line);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static int same_account(const naula_home *held, const naula_place *place, const char *account) {
    return held->kind == NAULA_HOME_PROVIDER && strcmp(held->provider, place->provider) == 0 &&
           naula_resolver_same_host(place->provider, held->host, place->host) &&
           naula_resolver_equals_ignoring_case(held->account, account);
}

/** Whether the root above the checkout holds the account of the home serving the true tip, as naula sync holds it. */
static int root_holds_serving_account(helper *session, const naula_place *place, const char *account) {
    char *root = NULL;
    if (session->work_tree == NULL || sync_find_root_above(session->work_tree, &root) != NAULA_OK || root == NULL) {
        return 0;
    }
    sync_request request;
    naula_refusal ignored = cli_fresh_refusal();
    int holds = 0;
    if (helper_open_request(root, &request, &ignored) == NAULA_OK) {
        sync_held *held = sync_held_gather(&session->context, &request);
        size_t count = 0;
        const naula_home *homes = held == NULL ? NULL : sync_held_homes(held, &count);
        for (size_t index = 0; index < count && !holds; index++) {
            holds = same_account(&homes[index], place, account);
        }
        sync_held_release(held);
        sync_request_release(&request);
    }
    naula_memory_release(root);
    return holds;
}

/** The repo's id: the one its file states, else its root's. */
static void own_id_of(const helper *session, const pushed_tip *tip, char id[80]) {
    snprintf(id, 80, "%s%s", tip->file.id != NULL ? tip->file.id : "git:", tip->file.id != NULL ? "" : session->id_hex);
}

static int is_renamed(const pushed_tip *tip, const pushed_tip *before) {
    return !before->has_file || before->file.name == NULL || tip->file.name == NULL ||
           strcmp(before->file.name, tip->file.name) != 0;
}

/**
 * The orgs holding the serving account, read from the hosts as check reads them, where the root above the checkout
 * holds that account; NULL where it does not or an org could not be read or trusted, which leaves their rules to
 * check. What reading them found is in `read`.
 */
static check_naming_chain *serving_orgs(helper *session, const pushed_tip *tip, const pushed_tip *before,
                                        check_findings *read) {
    size_t serving = cli_serving_home(&session->resolution);
    if (!tip->has_file || serving >= session->resolution.home_count) {
        return NULL;
    }
    const naula_place *place = &session->resolution.homes[serving];
    const char *account = session->resolution.repositories[serving].account;
    if (place->kind != NAULA_HOME_PROVIDER || account == NULL || !root_holds_serving_account(session, place, account)) {
        return NULL;
    }
    check_naming_chain *chain = naula_memory_allocate(sizeof *chain);
    if (chain == NULL) {
        read->out_of_memory = 1;
        return NULL;
    }
    check_naming_chain_start(chain);
    check_account wanted = {place->provider, place->host, account};
    naula_status status = check_naming_add_account(&session->context, chain, &wanted, tip->file.member_of,
                                                   &tip->file.metadata, before->has_file ? &before->file.metadata : NULL,
                                                   NULL, read);
    if (status == NAULA_OK && chain->complete) {
        return chain;
    }
    check_naming_chain_release(chain);
    naula_memory_release(chain);
    return NULL;
}

static const naula_place *serving_place(const helper *session) {
    size_t serving = cli_serving_home(&session->resolution);
    return serving < session->resolution.home_count ? &session->resolution.homes[serving] : NULL;
}

/** The helper gates only a push to the working branch, so it judges every rule as one. */
static int always_working(void *decider) {
    (void)decider;
    return 1;
}

/**
 * The rules the orgs holding the serving account state, as check applies them: their naming to a renamed file, and
 * the standards they require to every file.
 */
static void check_org_rules(helper *session, const pushed_tip *tip, const pushed_tip *before,
                            check_findings *findings) {
    check_findings *read = naula_memory_allocate(sizeof *read);
    if (read == NULL) {
        findings->out_of_memory = 1;
        return;
    }
    memset(read, 0, sizeof *read);
    check_naming_chain *chain = serving_orgs(session, tip, before, read);
    if (chain != NULL && is_renamed(tip, before)) {
        for (size_t index = 0; index < read->count; index++) {
            const check_finding *finding = &read->items[index];
            check_add(findings, finding->level, finding->code, finding->fix, "%s", finding->detail);
        }
        check_naming_name(chain, &tip->file, findings);
    }
    if (chain != NULL) {
        char own_id[80];
        own_id_of(session, tip, own_id);
        check_standard_scope scope = {&session->context, session->git_dir, own_id, serving_place(session),
                                      always_working, NULL, findings};
        check_required_standards(&scope, chain, &tip->file);
        check_naming_chain_release(chain);
        naula_memory_release(chain);
    }
    findings->out_of_memory = findings->out_of_memory || read->out_of_memory;
    check_findings_release(read);
    naula_memory_release(read);
}

/**
 * Refuses a working branch whose repo.json breaks a rule `naula check` applies to a change of the file, with check's
 * own code: a deletion, a file that does not parse, the import name, its own standards, and, where the root holds the
 * org, its naming and the standards it requires.
 */
static naula_status check_file_rules(helper *session, const pushed_tip *tip, const char *previous,
                                     naula_refusal *refusal) {
    pushed_tip before;
    memset(&before, 0, sizeof before);
    before.file.size = sizeof before.file;
    naula_status status = previous == NULL ? NAULA_OK : read_tip(session, previous, &before, refusal);
    check_findings *findings = status == NAULA_OK ? naula_memory_allocate(sizeof *findings) : NULL;
    if (status == NAULA_OK && findings == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK) {
        memset(findings, 0, sizeof *findings);
        const char *why = NULL;
        if (tip->present && !tip->has_file) {
            check_add_refusal(findings, NAULA_REFUSED, &tip->unreadable);
        } else if (!tip->present) {
            why = check_deletion_reason(session->git_dir, before.has_file, previous, tip->commit);
        }
        if (why != NULL) {
            check_file_deleted(findings, why);
        }
        if (tip->has_file && before.has_file) {
            char own_id[80];
            own_id_of(session, tip, own_id);
            check_file_change(&before.file, &tip->file, own_id, findings);
        }
        check_org_rules(session, tip, &before, findings);
        status = findings->out_of_memory ? NAULA_OUT_OF_MEMORY : refuse_first_error(findings, refusal);
        check_findings_release(findings);
    }
    naula_memory_release(findings);
    naula_repo_file_release(&before.file);
    return status;
}

/**
 * Refuses a working branch whose `implements` entries or dependency pins `naula check` refuses against their standards
 * (`standard-unsupported`, and `standard-behind` without `pinned`), judged as check judges a push to the working
 * branch.
 */
static naula_status check_version_rules(helper *session, const pushed_tip *tip, naula_refusal *refusal) {
    if (!tip->has_file) {
        return NAULA_OK;
    }
    check_findings *findings = naula_memory_allocate(sizeof *findings);
    if (findings == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(findings, 0, sizeof *findings);
    char own_id[80];
    own_id_of(session, tip, own_id);
    check_standard_scope scope = {&session->context, session->git_dir, own_id, serving_place(session),
                                  always_working, NULL, findings};
    check_implementations(&scope, &tip->file);
    check_dependency_standards(&scope, &tip->file);
    naula_status status = findings->out_of_memory ? NAULA_OUT_OF_MEMORY : refuse_first_error(findings, refusal);
    check_findings_release(findings);
    naula_memory_release(findings);
    return status;
}

/** The commit the change is judged against: `previous` when the tip fast-forwards from it, else their merge base. */
static void take_homes_base(check_run *run, const char *previous, const char *tip) {
    if (previous == NULL || !check_git_has_commit(run->repository, previous)) {
        return;
    }
    if (check_git_is_ancestor(run->repository, previous, tip)) {
        snprintf(run->base, sizeof run->base, "%s", previous);
    } else {
        snprintf(run->replaced, sizeof run->replaced, "%s", previous);
        run->has_replaced_file = check_git_file_at(run->repository, previous, &run->replaced_file);
        check_git_merge_base(run->repository, previous, tip, run->base);
    }
    if (run->base[0] != '\0') {
        run->has_base_file = check_git_file_at(run->repository, run->base, &run->base_file);
        run->new_range = cli_format("%s..%s", run->base, tip);
        run->findings.out_of_memory = run->findings.out_of_memory || run->new_range == NULL;
    }
}

/**
 * Refuses a working branch proposing a home `naula check` refuses (`home-unheld`, `home-outside-orgs`), judged as check
 * judges it from the home serving the true tip, against the tip the push replaces or, on a new branch, the serving
 * home's default branch. An org of the serving or a proposed account that could not be read or trusted refuses it
 * too, with check's code, so a host that does not answer never lets a proposed home through.
 */
static naula_status check_homes_rules(helper *session, const pushed_tip *tip, const char *previous,
                                      naula_refusal *refusal) {
    size_t serving = cli_serving_home(&session->resolution);
    if (!tip->has_file || serving >= session->resolution.home_count ||
        session->resolution.homes[serving].kind != NAULA_HOME_PROVIDER) {
        return NAULA_OK;
    }
    const naula_repository *repository = &session->resolution.repositories[serving];
    char *branch = repository->default_branch == NULL ? NULL : cli_format(HEADS "%s", repository->default_branch);
    const char *against = previous != NULL ? previous : branch == NULL ? NULL : helper_remote_object(session, branch);
    check_run *run = naula_memory_allocate(sizeof *run);
    if (run == NULL) {
        naula_memory_release(branch);
        return NAULA_OUT_OF_MEMORY;
    }
    memset(run, 0, sizeof *run);
    run->repository = session->git_dir;
    run->file = tip->file;
    run->has_file = 1;
    run->home = session->resolution.homes[serving];
    run->has_home = 1;
    run->home_repository = *repository;
    run->home_known = 1;
    own_id_of(session, tip, run->own_id);
    run->base_file.size = sizeof run->base_file;
    run->replaced_file.size = sizeof run->replaced_file;
    take_homes_base(run, against, tip->commit);
    check_collect_proposals(run);
    check_judge_homes(run, &session->context);
    naula_status status = run->findings.out_of_memory ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->findings.count; index++) {
        const check_finding *finding = &run->findings.items[index];
        if (finding->level == CHECK_ERROR) {
            naula_refuse(refusal, finding->code, finding->fix, "%s; nothing was sent", finding->detail);
            status = NAULA_REFUSED;
        }
    }
    check_run_release_base(run);
    check_naming_chain_release(&run->naming);
    check_findings_release(&run->findings);
    naula_memory_release(run);
    naula_memory_release(branch);
    return status;
}

static naula_status check_working_branch(helper *session, const helper_push_spec *spec, naula_refusal *refusal) {
    pushed_tip tip;
    naula_status status = read_tip(session, spec->source, &tip, refusal);
    const char *previous = helper_remote_object(session, spec->destination);
    if (status == NAULA_OK) {
        status = check_id(session, &tip, previous, spec->destination, refusal);
    }
    if (status == NAULA_OK) {
        status = check_file_rules(session, &tip, previous, refusal);
    }
    if (status == NAULA_OK) {
        status = check_version_rules(session, &tip, refusal);
    }
    if (status == NAULA_OK) {
        status = check_homes_rules(session, &tip, previous, refusal);
    }
    if (status == NAULA_OK) {
        status = check_name(session, &tip, previous, refusal);
    }
    if (status == NAULA_OK) {
        status = helper_refuse_kept_move(session, tip.has_file ? &tip.file : NULL, refusal);
    }
    naula_repo_file_release(&tip.file);
    return status;
}

static void refuse_every_spec(helper_push_spec *specs, size_t count, const naula_refusal *refusal) {
    helper_print_refusal("naula", refusal);
    for (size_t index = 0; index < count; index++) {
        snprintf(specs[index].answer, sizeof specs[index].answer, "error %s %s: %.900s", specs[index].destination,
                 refusal->code, refusal->detail);
    }
}

void helper_push(helper *session, helper_push_spec *specs, size_t count) {
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = session->git_dir == NULL ? NAULA_REFUSED : helper_resolve(session, &refusal);
    if (session->git_dir == NULL) {
        naula_refuse(&refusal, "no-repository", "run git inside the repository the remote belongs to",
                     "git named no repository for the helper to push from");
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        const helper_push_spec *spec = &specs[index];
        if (!helper_ref_name_is_valid(spec->destination)) {
            status = helper_refuse_ref_name(spec->destination, &refusal);
        } else if (spec->source[0] != '\0' && !helper_ref_name_is_valid(spec->source) &&
                   !helper_object_is_valid(spec->source)) {
            status = helper_refuse_ref_name(spec->source, &refusal);
        }
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        if (specs[index].source[0] != '\0' && !specs[index].force) {
            status = helper_refuse_newer_homes(session, &specs[index], &refusal);
        }
    }
    int working = 0;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        if (specs[index].source[0] != '\0' && is_working_branch(session, specs[index].destination)) {
            working = 1;
            status = check_working_branch(session, &specs[index], &refusal);
        }
    }
    if (status != NAULA_OK) {
        refuse_every_spec(specs, count, &refusal);
        return;
    }
    helper_send(session, specs, count);
    for (size_t index = 0; working && index < count; index++) {
        if (is_working_branch(session, specs[index].destination) && strncmp(specs[index].answer, "ok ", 3) == 0) {
            session->pushed_working_branch = 1;
        }
    }
}
