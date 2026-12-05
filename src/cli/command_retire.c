#include <stdio.h>
#include <string.h>

#include "naula/git.h"
#include "naula/memory.h"
#include "resolve_internal.h"
#include "sync_internal.h"

typedef struct retirement {
    cli_context context;
    char id_text[80];
    naula_place place;
    naula_resolution resolution;
    size_t retiring;
} retirement;

static int same_place(const naula_place *left, const naula_place *right) {
    char *left_text = naula_place_text(left);
    char *right_text = naula_place_text(right);
    int same = left_text != NULL && right_text != NULL && strcmp(left_text, right_text) == 0;
    naula_memory_release(left_text);
    naula_memory_release(right_text);
    return same;
}

static naula_status local_id(const char *repository, char id_text[80], naula_refusal *refusal) {
    naula_repo_file file;
    naula_status status = cli_read_repo_file(repository, &file, refusal);
    if (status == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "unadopted", "run naula retire in an adopted repo", "the repo has no repo.json");
        return NAULA_REFUSED;
    }
    char *branch = NULL;
    if (status == NAULA_OK) {
        status = cli_working_branch(repository, &branch, refusal);
    }
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    if (status == NAULA_OK) {
        status = naula_git_repository_id(repository, branch, file.id, &id, refusal);
    }
    if (status == NAULA_OK) {
        snprintf(id_text, 80, "git:%s", id.commit);
        naula_id_release(&id);
    }
    naula_memory_release(branch);
    naula_repo_file_release(&file);
    return status;
}

static const naula_verdict *verdict_of(const naula_resolution *resolution, const naula_place *place) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        if (same_place(&resolution->verdicts[index].home, place)) {
            return &resolution->verdicts[index];
        }
    }
    return NULL;
}

/**
 * The old home must be heard in this run, admitted at the true tip and serving it, beside another admitted home: one
 * that cannot be heard is never retired as though it were gone, and GitHub makes an archived repo read-only, so the
 * version naming its successors must be on it before it is archived.
 */
static naula_status confirm_the_old_home(retirement *run, naula_refusal *refusal) {
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = run->id_text;
    reference.at = &run->place;
    reference.at_count = 1;
    naula_status status = cli_resolve(&run->context, &reference, &run->resolution, refusal);
    const naula_verdict *verdict = verdict_of(&run->resolution, &run->place);
    int unheard = status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE ||
                  (verdict != NULL && strcmp(verdict->code, "home-unheard") == 0) ||
                  (status == NAULA_OK && run->resolution.state == NAULA_STALE);
    if (unheard) {
        cli_print_verdicts(&run->resolution);
        naula_refuse(refusal, "home-unheard", "run naula retire again once the home answers; nothing was archived",
                     "the home to retire could not be heard, so it is not retired");
        return NAULA_REFUSED;
    }
    if (status != NAULA_OK) {
        cli_print_verdicts(&run->resolution);
        return status;
    }
    run->retiring = run->resolution.home_count;
    for (size_t index = 0; index < run->resolution.home_count; index++) {
        if (same_place(&run->resolution.homes[index], &run->place)) {
            run->retiring = index;
        }
    }
    if (run->retiring == run->resolution.home_count) {
        naula_refuse(refusal, "not-a-home", "name a home the repo's homes hold",
                     "the place is not a home admitted at the true tip of %s", run->id_text);
        return NAULA_REFUSED;
    }
    if (!cli_serves_true_tip(&run->resolution, run->retiring)) {
        naula_refuse(refusal, "listing-not-pushed",
                     "push the working branch, whose repo.json lists the new home, to the old home first",
                     "the old home serves %s, not the true tip %s",
                     verdict == NULL ? "another commit" : verdict->code, run->resolution.true_tip);
        return NAULA_REFUSED;
    }
    if (run->resolution.home_count < 2) {
        naula_refuse(refusal, "listing-not-pushed",
                     "push the working branch, whose repo.json lists the new home, to the old home first",
                     "the true version the old home serves admits no other home to take its place");
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static int id_matches(const char *dependency_id, const char *id_text) {
    size_t length = strlen(id_text);
    return dependency_id != NULL && strncmp(dependency_id, id_text, length) == 0 &&
           (dependency_id[length] == '\0' || dependency_id[length] == '/');
}

static int reaches_another_home(const retirement *run, const naula_reference *reference) {
    for (size_t place = 0; place < reference->at_count; place++) {
        for (size_t index = 0; index < run->resolution.home_count; index++) {
            if (index != run->retiring && same_place(&reference->at[place], &run->resolution.homes[index])) {
                return 1;
            }
        }
    }
    return 0;
}

/** Every dependent checkout under the root must reach a home that stays, by its `at`, before the old one goes. */
static naula_status refuse_while_a_dependent_lacks(retirement *run, const char *root, naula_refusal *refusal) {
    sync_model model;
    memset(&model, 0, sizeof model);
    naula_status status = sync_scan_checkouts(&model, root);
    size_t lacking = 0;
    char first[1024] = "";
    for (size_t index = 0; status == NAULA_OK && index < model.checkout_count; index++) {
        naula_repo_file file;
        naula_refusal ignored = cli_fresh_refusal();
        if (cli_read_repo_file(model.checkouts[index].path, &file, &ignored) != NAULA_OK) {
            continue;
        }
        for (size_t entry = 0; entry < file.dependency_count; entry++) {
            const naula_dependency *dependency = &file.dependencies[entry];
            if (id_matches(dependency->reference.id, run->id_text) && !reaches_another_home(run, &dependency->reference)) {
                if (lacking++ == 0) {
                    snprintf(first, sizeof first, "%s, dependencies[%zu] (%s)", model.checkouts[index].path, entry,
                             cli_dependency_label(dependency));
                }
                fprintf(stderr, "naula: dependent %s dependencies[%zu] reaches %s only through the home to retire\n",
                        model.checkouts[index].path, entry, run->id_text);
            }
        }
        naula_repo_file_release(&file);
    }
    sync_model_release(&model);
    if (status == NAULA_OK && lacking > 0) {
        naula_refuse(refusal, "dependent-lacks-home", "add the new home to each dependent's at, commit and push first",
                     "%zu dependent%s reach%s the repo only through the home to retire, the first %s", lacking,
                     lacking == 1 ? "" : "s", lacking == 1 ? "es" : "", first);
        status = NAULA_REFUSED;
    }
    return status;
}

static naula_status archive(retirement *run, naula_refusal *refusal) {
    const naula_provider *provider = naula_providers_find(run->context.providers, run->place.provider, refusal);
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    naula_status status = provider->archive(provider->context, run->place.host, run->place.number,
                                            cli_credentials_token(run->context.credentials, run->place.provider,
                                                                  run->place.host),
                                            refusal);
    if (status == NAULA_OK) {
        char *text = naula_place_text(&run->place);
        printf("archive %s\n", text == NULL ? "(home)" : text);
        naula_memory_release(text);
    }
    return status;
}

static int is_retired_account(const naula_home *home, const naula_place *place, const char *account) {
    return home->kind == NAULA_HOME_PROVIDER && account != NULL && home->provider != NULL && home->account != NULL &&
           strcmp(home->provider, place->provider) == 0 && naula_resolver_same_host(place->provider, home->host, place->host) &&
           naula_resolver_equals_ignoring_case(home->account, account);
}

/**
 * Drops the retired home from the `homes` the checkout's repo.json states, so the list states the new home alone (spec
 * 7.3 step 1), and says to commit it; a file whose homes are derived states none to drop.
 */
static naula_status drop_from_homes(const retirement *run, const char *repository, naula_refusal *refusal) {
    const char *account = run->resolution.repositories[run->retiring].account;
    naula_repo_file file;
    naula_status status = cli_read_repo_file(repository, &file, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t kept = 0;
    for (size_t index = 0; index < file.home_count; index++) {
        if (is_retired_account(&file.homes[index], &run->place, account)) {
            naula_home_release(&file.homes[index]);
        } else {
            file.homes[kept++] = file.homes[index];
        }
    }
    int dropped = kept < file.home_count;
    file.home_count = kept;
    int changed = 0;
    if (dropped) {
        status = cli_write_repo_file(repository, &file, &changed, refusal);
    }
    if (status == NAULA_OK && changed) {
        printf("homes: dropped %s account %s from repo.json; commit it and push it through naula\n",
               run->place.provider, account);
    }
    naula_repo_file_release(&file);
    return status;
}

/** `naula retire <home>`: spec 7.3 step 3. Deleting the archived home is a person's act, never naula's. */
int cli_command_retire(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("retire", count, values, CLI_ALLOW_REPO | CLI_ALLOW_ROOT | CLI_ALLOW_ACCEPT, 1, 1,
                             &arguments)) {
        return CLI_USAGE;
    }
    retirement run;
    memset(&run, 0, sizeof run);
    run.resolution.size = sizeof run.resolution;
    run.place.size = sizeof run.place;
    naula_refusal refusal = cli_fresh_refusal();
    char *repository = cli_repository(&arguments);
    char *root = NULL;
    naula_status status = repository == NULL ? NAULA_OUT_OF_MEMORY : sync_find_root(&arguments, &root, &refusal);
    if (status == NAULA_OK) {
        status = naula_place_parse(arguments.positional[0], &run.place, &refusal);
    }
    if (status == NAULA_OK && run.place.kind != NAULA_HOME_PROVIDER) {
        naula_refuse(&refusal, "home-not-a-number", "name the home by its provider number, as github:<number>",
                     "%s names no provider number", arguments.positional[0]);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = local_id(repository, run.id_text, &refusal);
    }
    int opened = 0;
    if (status == NAULA_OK) {
        status = cli_context_open(&arguments, &run.context, &refusal);
        opened = status == NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = confirm_the_old_home(&run, &refusal);
    }
    if (status == NAULA_OK) {
        status = refuse_while_a_dependent_lacks(&run, root, &refusal);
    }
    if (status == NAULA_OK) {
        status = archive(&run, &refusal);
    }
    if (status == NAULA_OK) {
        status = drop_from_homes(&run, repository, &refusal);
    }
    naula_resolution_release(&run.resolution);
    naula_place_release(&run.place);
    if (opened) {
        cli_print_questions(&run.context);
        cli_context_close(&run.context);
    }
    naula_memory_release(root);
    naula_memory_release(repository);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
