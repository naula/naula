#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "naula/org.h"
#include "repo_file_internal.h"
#include "repository_internal.h"
#include "sync_decide.h"

typedef struct creation {
    const cli_arguments *arguments;
    cli_context context;
    sync_request request;
    naula_resolution declaring;
    naula_repo_file file;
    char *scratch;
    char commit[65];
    naula_place first_home;
    size_t failed;
    const naula_org_declaration *suborg;
    const naula_reference *declaring_reference;
    sync_gate *gate;
    naula_org_declaration *tip_org;
} creation;

static const naula_org_declaration *suborg_named(const naula_org_declaration *org, const char *name) {
    for (size_t index = 0; org != NULL && index < org->suborg_count; index++) {
        if (org->suborgs[index].name != NULL && strcmp(org->suborgs[index].name, name) == 0) {
            return &org->suborgs[index];
        }
    }
    return NULL;
}

/**
 * The org of that name the root holds by reference, or a `suborgs` entry of one, named as the gate judged it, so an
 * org whose rename is not yet carried is found by its applied name: its declaring repo's homes, or the sub-org's
 * placements, are where the new repo lives.
 */
static naula_status find_org(creation *run, const char *name, naula_refusal *refusal) {
    const naula_root_file *root = &run->request.root_file;
    for (size_t index = 0; index <= root->added_count; index++) {
        const naula_reference *reference = index == 0 ? &root->top : &root->added[index - 1];
        naula_status status = cli_resolve(&run->context, reference, &run->declaring, refusal);
        const naula_org_declaration *judged =
            status == NAULA_OK ? sync_gate_declaration(run->gate, reference->id, run->declaring.file.org) : NULL;
        if (judged != NULL && judged->name != NULL && strcmp(judged->name, name) == 0) {
            run->declaring_reference = reference;
            return NAULA_OK;
        }
        if (judged != NULL && suborg_named(judged, name) != NULL && reference->id != NULL) {
            run->declaring_reference = reference;
            run->suborg = suborg_named(judged, name);
            return NAULA_OK;
        }
        if (status != NAULA_OK && status != NAULA_REFUSED) {
            cli_print_verdicts(&run->declaring);
            naula_resolution_release(&run->declaring);
            return status;
        }
        naula_resolution_release(&run->declaring);
    }
    naula_refuse(refusal, "org-not-held", "name an org this root holds by its own declaring repo, or hold it first",
                 "this root holds no org named %s by reference", name);
    return NAULA_REFUSED;
}

/**
 * Works from the org as the gate judged it (spec 7.6): refused `org-change-pending` while its change waits, since its
 * placements, accounts and visibility decide where the repo is made; else the declaration at the judged commit, so a
 * tip that moved since is never used unjudged.
 */
static naula_status take_the_judged_org(creation *run, naula_refusal *refusal) {
    const char *id = run->declaring_reference->id;
    if (sync_gate_pending(run->gate, id)) {
        naula_refuse(refusal, "org-change-pending", "sign the org change, or run naula sync --accept-org <org> first",
                     "the org %s waits on an org change, so naula new creates nothing in it",
                     run->declaring.file.org->name);
        return NAULA_REFUSED;
    }
    const char *suborg = run->suborg == NULL ? NULL : run->suborg->name;
    run->tip_org = run->declaring.file.org;
    run->declaring.file.org = (naula_org_declaration *)sync_gate_declaration(run->gate, id, run->tip_org);
    run->suborg = suborg == NULL ? NULL : suborg_named(run->declaring.file.org, suborg);
    if (suborg != NULL && run->suborg == NULL) {
        naula_refuse(refusal, "suborg-unknown", "name a sub-org the org's applied state declares",
                     "the org %s as judged declares no sub-org %s", run->declaring.file.org->name, suborg);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static naula_status copy_home(const naula_home *from, naula_home *to) {
    memset(to, 0, sizeof *to);
    to->size = sizeof *to;
    to->kind = from->kind;
    const char *const texts[] = {from->provider, from->host, from->account, from->domain, from->url};
    char **copies[] = {&to->provider, &to->host, &to->account, &to->domain, &to->url};
    for (size_t index = 0; index < 5; index++) {
        if (texts[index] != NULL && (*copies[index] = naula_memory_duplicate_text(texts[index])) == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

/** The declaring repo's homes: those its file states, else those its org's placements derive for it. */
static naula_status take_declaring_homes(creation *run, naula_refusal *refusal) {
    const naula_repo_file *declaring = &run->declaring.file;
    naula_repo_file *file = &run->file;
    if (run->suborg != NULL) {
        const naula_org_declaration *levels[] = {run->suborg, declaring->org};
        naula_org_chain chain = {sizeof chain, levels, 2};
        return naula_homes_derive(&chain, run->file.name, &file->homes, &file->home_count, refusal);
    }
    if (declaring->home_count == 0) {
        const naula_org_declaration *levels[] = {declaring->org};
        naula_org_chain chain = {sizeof chain, levels, 1};
        return naula_homes_derive(&chain, declaring->name, &file->homes, &file->home_count, refusal);
    }
    file->homes = naula_memory_allocate(declaring->home_count * sizeof *file->homes);
    naula_status status = file->homes == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < declaring->home_count; index++) {
        status = copy_home(&declaring->homes[index], &file->homes[index]);
        file->home_count++;
    }
    return status;
}

static naula_status make_file(creation *run, const char *name, naula_refusal *refusal) {
    const naula_org_declaration *org = run->suborg != NULL ? run->suborg : run->declaring.file.org;
    const char *project = run->arguments->project;
    int declared = project == NULL;
    for (size_t index = 0; !declared && index < org->project_count; index++) {
        declared = strcmp(org->project_names[index], project) == 0;
    }
    if (!declared) {
        naula_refuse(refusal, "project-unknown", "name a project the org declares, or leave --project out",
                     "the org %s declares no project %s", org->name, project);
        return NAULA_REFUSED;
    }
    if (!repo_file_is_repo_name(name) || !repo_file_is_import_name(name)) {
        naula_refuse(refusal, "name-invalid", "choose a name of letters, digits, dots, dashes and underscores",
                     "%s is not a name a repo may take", name);
        return NAULA_REFUSED;
    }
    naula_repo_file *file = &run->file;
    file->name = naula_memory_duplicate_text(name);
    naula_status status = file->name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        status = take_declaring_homes(run, refusal);
    }
    if (status == NAULA_OK && project != NULL) {
        file->metadata.topics = naula_memory_allocate(sizeof *file->metadata.topics);
        status = file->metadata.topics == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        if (status == NAULA_OK) {
            file->metadata.topics[0] = naula_memory_duplicate_text(project);
            file->metadata.topic_count = file->metadata.topics[0] != NULL;
            file->metadata.present = NAULA_METADATA_TOPICS;
            status = file->metadata.topics[0] == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
    }
    return status;
}

static const naula_provider *provider_of(creation *run, const naula_home *home, naula_refusal *refusal) {
    return naula_providers_find(run->context.providers, home->provider, refusal);
}

static const char *token_of(creation *run, const naula_home *home) {
    return cli_credentials_token(run->context.credentials, home->provider, home->host);
}

/**
 * A home is created only in an account where the declaring repo has a home its hosts confirm, or one the run accepted:
 * whoever can push the declaring repo's file could otherwise name any account for every new repo.
 */
static naula_status refuse_an_unaccepted_home(creation *run, naula_refusal *refusal) {
    naula_home confirmed[CLI_LIST_LIMIT];
    char *accounts[CLI_LIST_LIMIT];
    size_t count = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->declaring.home_count && count < CLI_LIST_LIMIT; index++) {
        const naula_place *place = &run->declaring.homes[index];
        if (place->kind != NAULA_HOME_PROVIDER) {
            continue;
        }
        naula_repository repository;
        naula_refusal ignored = cli_fresh_refusal();
        if (cli_history_lookup(run->context.history, place, &repository, &ignored) != NAULA_OK) {
            continue;
        }
        accounts[count] = repository.account;
        repository.account = NULL;
        naula_repository_release(&repository);
        memset(&confirmed[count], 0, sizeof confirmed[count]);
        confirmed[count].size = sizeof confirmed[count];
        confirmed[count].kind = NAULA_HOME_PROVIDER;
        confirmed[count].provider = place->provider;
        confirmed[count].host = place->host;
        confirmed[count].account = accounts[count];
        count++;
    }
    for (size_t index = 0; status == NAULA_OK && index < run->file.home_count; index++) {
        const naula_home *home = &run->file.homes[index];
        if (home->kind == NAULA_HOME_PROVIDER && !cli_home_is_allowed(&run->context, home, confirmed, count)) {
            naula_refuse(refusal, "home-unaccepted",
                         "if that account is meant to hold the repo, run again with --accept-home <the home named>",
                         "the org's declaring repo lists %s%s%s:%s, which none of its confirmed homes is under; "
                         "nothing was created",
                         home->provider, home->host == NULL ? "" : "@", home->host == NULL ? "" : home->host,
                         home->account);
            status = NAULA_REFUSED;
        }
    }
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(accounts[index]);
    }
    return status;
}

/** Every home is asked before any is created, so a taken name creates nothing anywhere. */
static naula_status refuse_a_taken_name(creation *run, naula_refusal *refusal) {
    for (size_t index = 0; index < run->file.home_count; index++) {
        const naula_home *home = &run->file.homes[index];
        if (home->kind != NAULA_HOME_PROVIDER) {
            continue;
        }
        const naula_provider *provider = provider_of(run, home, refusal);
        uint64_t number = 0;
        naula_status status = provider == NULL ? NAULA_REFUSED
                                               : provider->find(provider->context, home->host, home->account,
                                                                run->file.name, token_of(run, home), &number, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        if (number != 0) {
            naula_refuse(refusal, "name-taken", "choose another name", "%s account %s already holds %s (number %llu)",
                         home->provider, home->account, run->file.name, (unsigned long long)number);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static naula_status git_in_scratch(creation *run, const char *const *arguments, const char *input, char out[65],
                                   naula_refusal *refusal) {
    naula_run_result result;
    naula_status status = naula_git_run(run->scratch, arguments, input, input == NULL ? 0 : strlen(input), &result,
                                        refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        status = NAULA_REFUSED;
    } else {
        snprintf(out, 65, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
    }
    naula_run_result_release(&result);
    return status;
}

/**
 * The first commit, made with git's plumbing in a bare repo in the cache so no working tree is written: it holds the
 * repo.json alone, and its hash is the repo's id.
 */
/** Whether the new repo's homes are exactly those its org's placements give it, so its file need not state them. */
static int homes_are_derivable(const creation *run) {
    const naula_org_declaration *own[] = {run->declaring.file.org};
    const naula_org_declaration *inside[] = {run->suborg, run->declaring.file.org};
    naula_org_chain chain = {sizeof chain, run->suborg != NULL ? inside : own, run->suborg != NULL ? 2u : 1u};
    naula_home *derived = NULL;
    size_t count = 0;
    naula_refusal ignored = cli_fresh_refusal();
    int same = naula_homes_derive(&chain, run->file.name, &derived, &count, &ignored) == NAULA_OK &&
               naula_homes_equal(run->file.homes, run->file.home_count, derived, count);
    naula_homes_release(derived, count);
    return same;
}

static naula_status make_first_commit(creation *run, naula_refusal *refusal) {
    char *text = NULL;
    size_t length = 0;
    naula_repo_file written = run->file;
    if (homes_are_derivable(run)) {
        written.homes = NULL;
        written.home_count = 0;
    }
    naula_status status = naula_repo_file_write(&written, &text, &length);
    if (status != NAULA_OK) {
        return status;
    }
    run->scratch = cli_join(run->context.cache_directory, "new.git");
    status = run->scratch == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK && !cli_is_folder(run->scratch)) {
        const char *initialise[] = {"init", "--quiet", "--bare", run->scratch, NULL};
        naula_run_result result;
        status = cli_git(NULL, initialise, &result, refusal);
        if (status == NAULA_OK) {
            naula_run_result_release(&result);
        }
    }
    char blob[65] = "";
    char tree[65] = "";
    const char *hash[] = {"hash-object", "-w", "--stdin", NULL};
    const char *make_tree[] = {"mktree", NULL};
    char *message = cli_format("chore: create %s", run->file.name);
    if (status == NAULA_OK) {
        status = message == NULL ? NAULA_OUT_OF_MEMORY : git_in_scratch(run, hash, text, blob, refusal);
    }
    char *entry = status == NAULA_OK ? cli_format("100644 blob %s\trepo.json\n", blob) : NULL;
    if (status == NAULA_OK) {
        status = entry == NULL ? NAULA_OUT_OF_MEMORY : git_in_scratch(run, make_tree, entry, tree, refusal);
    }
    const char *commit[] = {"commit-tree", tree, "-m", message, NULL};
    if (status == NAULA_OK) {
        status = git_in_scratch(run, commit, NULL, run->commit, refusal);
    }
    naula_memory_release(entry);
    naula_memory_release(message);
    naula_memory_release(text);
    return status;
}

/**
 * The metadata a home is created with: private with `--private`, else the visibility the repo's own file states, else
 * its org's `visibility`, else none, which every provider creates as private. No option widens it.
 */
static naula_status creation_metadata(const creation *run, naula_metadata *metadata, cJSON **settings) {
    *metadata = run->file.metadata;
    *settings = NULL;
    int has_settings = (metadata->present & NAULA_METADATA_SETTINGS) && cJSON_IsObject(metadata->settings);
    int narrowed = run->arguments->private_repo;
    int visibility = narrowed ? NAULA_ORG_VISIBILITY_PRIVATE : naula_org_visibility(run->declaring.file.org);
    if ((!narrowed && has_settings && cJSON_GetObjectItemCaseSensitive(metadata->settings, "visibility") != NULL) ||
        visibility == NAULA_ORG_VISIBILITY_UNSTATED) {
        return NAULA_OK;
    }
    *settings = has_settings ? cJSON_Duplicate(metadata->settings, 1) : cJSON_CreateObject();
    const char *word = visibility == NAULA_ORG_VISIBILITY_PUBLIC ? "public" : "private";
    if (*settings == NULL || cJSON_AddStringToObject(*settings, "visibility", word) == NULL) {
        cJSON_Delete(*settings);
        *settings = NULL;
        return NAULA_OUT_OF_MEMORY;
    }
    metadata->settings = *settings;
    metadata->present |= NAULA_METADATA_SETTINGS;
    return NAULA_OK;
}

/** Whether the hosts make the repo private, which each does where nothing states a visibility. */
static int is_made_private(const naula_metadata *metadata) {
    const cJSON *visibility = (metadata->present & NAULA_METADATA_SETTINGS)
                                  ? cJSON_GetObjectItemCaseSensitive(metadata->settings, "visibility")
                                  : NULL;
    return !cJSON_IsString(visibility) || strcmp(visibility->valuestring, "public") != 0;
}

/** What the first home will say of the repo once it is there, so a script is told the same before and after. */
static naula_status foresee(const creation *run, const naula_home *home, naula_repository *repository) {
    naula_metadata metadata;
    cJSON *settings = NULL;
    naula_status status = creation_metadata(run, &metadata, &settings);
    if (status != NAULA_OK) {
        return status;
    }
    naula_repository_state_flag(repository, NAULA_FACT_IS_PRIVATE, is_made_private(&metadata));
    cJSON_Delete(settings);
    naula_repository_state_flag(repository, NAULA_FACT_IS_FORK, 0);
    repository->stated |= NAULA_FACT_SIZE_BYTES;
    repository->account = naula_memory_duplicate_text(home->account);
    status = repository->account == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        status = naula_repository_state_text(repository, NAULA_FACT_LANGUAGE, NULL);
    }
    if (status == NAULA_OK) {
        status = naula_repository_state_text(repository, NAULA_FACT_DESCRIPTION, run->file.metadata.description);
    }
    if (status == NAULA_OK) {
        status = naula_repository_state_topics(repository, run->file.metadata.topics, run->file.metadata.topic_count);
    }
    return status;
}

static const naula_home *first_provider_home(const creation *run) {
    for (size_t index = 0; index < run->file.home_count; index++) {
        if (run->file.homes[index].kind == NAULA_HOME_PROVIDER) {
            return &run->file.homes[index];
        }
    }
    return NULL;
}

/** Asks about every repo that is there already, for the run that lays the new one out beside them. */
static naula_status ask_about_the_others(creation *run, naula_refusal *refusal) {
    int reconcile = run->request.reconcile;
    run->request.reconcile = 0;
    run->request.plan_only = 1;
    run->request.plans_with_scripts = 1;
    naula_status status = sync_run(&run->context, &run->request, refusal);
    run->request.plans_with_scripts = 0;
    run->request.plan_only = 0;
    run->request.reconcile = reconcile;
    return status;
}

/** Asks where every repo goes before any host is written to, so a script that fails leaves no repo behind. */
static naula_status ask_the_scripts(creation *run, naula_refusal *refusal) {
    const naula_home *home = first_provider_home(run);
    if (home == NULL || !sync_has_scripts(&run->request)) {
        return NAULA_OK;
    }
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    place.kind = NAULA_HOME_PROVIDER;
    place.provider = home->provider;
    place.host = home->host;
    char id[80];
    snprintf(id, sizeof id, "git:%s", run->commit);
    naula_repository repository = naula_repository_fresh();
    naula_status status = foresee(run, home, &repository);
    if (status == NAULA_OK) {
        const naula_org_declaration *org = run->suborg != NULL ? run->suborg : run->declaring.file.org;
        sync_new_repo repo = {run->file.name, id, org, &place, &repository};
        status = sync_decide_new(&run->request, &repo, refusal);
    }
    if (status == NAULA_OK) {
        status = ask_about_the_others(run, refusal);
    }
    naula_repository_release(&repository);
    return status;
}

/** A resource repo the org lists is consumed rather than developed against, so it gets its default branch alone. */
static naula_status push_first_commit(creation *run, const char *url, naula_refusal *refusal) {
    if (!cli_clone_url_is_allowed(url)) {
        naula_refuse(refusal, "clone-url-refused", "ask the host for an https url",
                     "the created home answers no url naula hands to git");
        return NAULA_REFUSED;
    }
    char main_branch[100];
    char development[100];
    snprintf(main_branch, sizeof main_branch, "%s:refs/heads/main", run->commit);
    snprintf(development, sizeof development, "%s:refs/heads/development", run->commit);
    int resource = naula_org_is_resource(run->declaring.file.org, run->file.name);
    const char *push[] = {"push", "--quiet", "--end-of-options", url, main_branch, resource ? NULL : development, NULL};
    naula_run_result result;
    naula_status status = naula_git_push(run->scratch, url, push, NULL, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        cli_git_refusal(push, &result, refusal);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

static void report_failure(creation *run, const naula_home *home, const naula_refusal *refusal) {
    run->failed++;
    fprintf(stderr, "naula: warning %s account %s: %s: %s\n", home->provider, home->account, refusal->code,
            refusal->detail);
}

/** Creates each home, pushes the first commit to it and writes its metadata; a home that fails is the next sync's. */
static naula_status create_homes(creation *run, naula_refusal *refusal) {
    for (size_t index = 0; index < run->file.home_count; index++) {
        const naula_home *home = &run->file.homes[index];
        if (home->kind != NAULA_HOME_PROVIDER) {
            continue;
        }
        naula_refusal failure = cli_fresh_refusal();
        const naula_provider *provider = provider_of(run, home, &failure);
        uint64_t number = 0;
        naula_metadata created;
        cJSON *settings = NULL;
        naula_status status = creation_metadata(run, &created, &settings);
        if (status == NAULA_OK) {
            status = provider == NULL ? NAULA_REFUSED
                                      : provider->create(provider->context, home->host, home->account, run->file.name,
                                                         &created, token_of(run, home), &number, &failure);
        }
        cJSON_Delete(settings);
        naula_repository repository;
        memset(&repository, 0, sizeof repository);
        repository.size = sizeof repository;
        if (status == NAULA_OK) {
            printf("create %s/%s\n", home->account, run->file.name);
            status = provider->lookup(provider->context, home->host, number, token_of(run, home), &repository,
                                      &failure);
        }
        if (status == NAULA_OK) {
            status = push_first_commit(run, repository.clone_url, &failure);
        }
        uint32_t applied = 0;
        if (status == NAULA_OK && run->file.metadata.present != 0) {
            status = provider->write_metadata(provider->context, home->host, number, &run->file.metadata,
                                              token_of(run, home), &applied, &failure);
        }
        naula_repository_release(&repository);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (status != NAULA_OK) {
            report_failure(run, home, &failure);
            if (run->first_home.number == 0) {
                *refusal = failure;
                return status;
            }
        } else if (run->first_home.number == 0) {
            run->first_home.size = sizeof run->first_home;
            run->first_home.kind = NAULA_HOME_PROVIDER;
            run->first_home.provider = naula_memory_duplicate_text(home->provider);
            run->first_home.host = home->host == NULL ? NULL : naula_memory_duplicate_text(home->host);
            run->first_home.number = number;
            if (run->first_home.provider == NULL || (home->host != NULL && run->first_home.host == NULL)) {
                return NAULA_OUT_OF_MEMORY;
            }
        }
    }
    if (run->first_home.number == 0) {
        naula_refuse(refusal, "no-home-created", "list a provider home in the org's declaring repo",
                     "no home of the org is one naula can create a repo in");
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

/**
 * The repo exists and is cloned once its members commit fails, so the refusal names it, its number and the command
 * that lists it; the declaring repo's repo.json was put back as it was.
 */
static void say_members_unlisted(const creation *run, const char *id, naula_refusal *refusal) {
    char why[sizeof refusal->detail];
    snprintf(why, sizeof why, "%.60s: %.700s", refusal->code, refusal->detail);
    char *place = naula_place_text(&run->first_home);
    char fix[600];
    snprintf(fix, sizeof fix, "naula org commit %s %s %s", run->declaring.file.org->name, run->suborg->name, id);
    naula_refuse(refusal, "members-unlisted", "run the naula org commit command named above once its refusal is fixed",
                 "%s was created as %s, number %llu, and cloned, but listing it among %s's members failed (%s); "
                 "finish with: %s",
                 run->file.name, place == NULL ? "(home)" : place, (unsigned long long)run->first_home.number,
                 run->suborg->name, why, fix);
    naula_memory_release(place);
}

static naula_status clone_into_the_root(creation *run, naula_refusal *refusal) {
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = cli_format("git:%s", run->commit);
    reference.at = &run->first_home;
    reference.at_count = 1;
    if (reference.id == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    run->request.clone = &reference;
    naula_status status = sync_run(&run->context, &run->request, refusal);
    run->request.clone = NULL;
    naula_memory_release(reference.id);
    return status;
}

/** `naula new <org> <name> [--project p]`: spec section 10. The repo's first commit holds its repo.json alone. */
int cli_command_new(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("new", count, values,
                             CLI_ALLOW_ROOT | CLI_ALLOW_PROJECT | CLI_ALLOW_ACCEPT | CLI_ALLOW_PRIVATE, 2, 2,
                             &arguments)) {
        return CLI_USAGE;
    }
    creation run;
    memset(&run, 0, sizeof run);
    run.arguments = &arguments;
    run.declaring.size = sizeof run.declaring;
    run.file.size = sizeof run.file;
    repo_file_start(&run.file);
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = sync_open_root(&arguments, &run.context, &run.request, &refusal);
    if (status != NAULA_OK) {
        return cli_refused(status, &refusal);
    }
    status = sync_gate_open(&run.context, &run.request, stdout, &run.gate, &refusal);
    if (status == NAULA_OK) {
        status = find_org(&run, arguments.positional[0], &refusal);
    }
    if (status == NAULA_OK) {
        status = take_the_judged_org(&run, &refusal);
    }
    if (status == NAULA_OK && run.suborg != NULL) {
        status = cli_org_commit_ready(run.request.root, run.declaring_reference->id, run.suborg->name, &refusal);
    }
    if (status == NAULA_OK) {
        status = make_file(&run, arguments.positional[1], &refusal);
    }
    if (status == NAULA_OK) {
        status = refuse_an_unaccepted_home(&run, &refusal);
    }
    if (status == NAULA_OK) {
        status = refuse_a_taken_name(&run, &refusal);
    }
    if (status == NAULA_OK) {
        status = make_first_commit(&run, &refusal);
    }
    if (status == NAULA_OK) {
        status = ask_the_scripts(&run, &refusal);
    }
    if (status == NAULA_OK) {
        status = create_homes(&run, &refusal);
    }
    if (status == NAULA_OK) {
        status = clone_into_the_root(&run, &refusal);
    }
    if (status == NAULA_OK && run.suborg != NULL) {
        char *id = cli_format("git:%s", run.commit);
        status = id == NULL ? NAULA_OUT_OF_MEMORY
                            : cli_org_commit(run.request.root, run.declaring_reference->id,
                                             run.declaring.file.org->name, run.suborg->name, id, &refusal);
        if (status == NAULA_REFUSED) {
            say_members_unlisted(&run, id, &refusal);
        }
        naula_memory_release(id);
    }
    if (status == NAULA_OK && run.failed > 0) {
        naula_refuse(&refusal, "new-incomplete", "run naula sync once the hosts answer; it creates what is missing",
                     "%zu home%s could not be made ready", run.failed, run.failed == 1 ? "" : "s");
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = sync_refuse_unfinished(&run.request, &refusal);
    }
    naula_place_release(&run.first_home);
    naula_memory_release(run.scratch);
    naula_repo_file_release(&run.file);
    if (run.tip_org != NULL) {
        run.declaring.file.org = run.tip_org;
    }
    naula_resolution_release(&run.declaring);
    sync_gate_release(run.gate);
    sync_request_release(&run.request);
    cli_context_close(&run.context);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
