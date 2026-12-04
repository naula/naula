#include <string.h>

#include "check_internal.h"
#include "helper.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "resolve_internal.h"

#define HEADS "refs/heads/"

/** A tip the push names: its commit and the repo.json it holds, `has_file` 0 when it holds none naula reads. */
typedef struct pushed_tip {
    char commit[65];
    naula_repo_file file;
    int has_file;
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
        naula_refusal ignored = cli_fresh_refusal();
        tip->has_file = result.exit_code == 0 &&
                        naula_repo_file_parse((const uint8_t *)result.output, result.output_length, &tip->file,
                                              &ignored) == NAULA_OK;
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

/** Refuses a working branch whose repo.json `naula check` refuses against the tip it replaces, with check's code. */
static naula_status check_file_rules(const helper *session, const pushed_tip *tip, const char *previous,
                                     naula_refusal *refusal) {
    if (previous == NULL || !tip->has_file) {
        return NAULA_OK;
    }
    pushed_tip before;
    naula_status status = read_tip(session, previous, &before, refusal);
    check_findings *findings = status == NAULA_OK ? naula_memory_allocate(sizeof *findings) : NULL;
    if (status == NAULA_OK && findings == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK) {
        memset(findings, 0, sizeof *findings);
        if (before.has_file) {
            check_file_change(&before.file, &tip->file, findings);
        }
        status = findings->out_of_memory ? NAULA_OUT_OF_MEMORY : refuse_first_error(findings, refusal);
        check_findings_release(findings);
    }
    naula_memory_release(findings);
    naula_repo_file_release(&before.file);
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
