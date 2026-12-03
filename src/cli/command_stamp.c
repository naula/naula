#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "check_run.h"
#include "cli.h"
#include "naula/git.h"
#include "naula/home.h"
#include "naula/memory.h"
#include "naula/org.h"
#include "resolve_internal.h"

static const char *const UNRESOLVED_FIX =
    "run naula stamp again online once a home of the repo answers; a release is never stamped with a guessed url";

typedef struct stamp_places {
    naula_place items[CLI_LIST_LIMIT];
    size_t count;
} stamp_places;

typedef struct stamp_homes {
    naula_home items[CLI_LIST_LIMIT];
    size_t count;
} stamp_homes;

/** One run of `naula stamp`; `npm` and `maven` point into `file` or into the org declarations `orgs` holds. */
typedef struct stamp_run {
    const cli_arguments *arguments;
    char *repository;
    naula_repo_file file;
    char id[80];
    cli_context context;
    int context_open;
    stamp_places places;
    naula_resolution resolution;
    const char *repository_url;
    cli_org_chain orgs;
    const naula_org_declaration *levels[CHECK_NAMING_DEPTH + 1];
    const char *npm;
    const char *maven;
} stamp_run;

static int lists_place(const stamp_places *places, const naula_place *place) {
    for (size_t index = 0; index < places->count; index++) {
        const naula_place *known = &places->items[index];
        if (known->number == place->number && naula_resolver_equals_ignoring_case(known->provider, place->provider) &&
            naula_resolver_equals_ignoring_case(known->host, place->host)) {
            return 1;
        }
    }
    return 0;
}

static naula_status add_place(stamp_places *places, const char *provider, const char *host, uint64_t number) {
    if (places->count == CLI_LIST_LIMIT || number == 0) {
        return NAULA_OK;
    }
    naula_place *place = &places->items[places->count];
    memset(place, 0, sizeof *place);
    place->size = sizeof *place;
    place->kind = NAULA_HOME_PROVIDER;
    place->number = number;
    place->provider = naula_memory_duplicate_text(provider);
    place->host = host == NULL ? NULL : naula_memory_duplicate_text(host);
    if (place->provider == NULL || (host != NULL && place->host == NULL)) {
        naula_place_release(place);
        return NAULA_OUT_OF_MEMORY;
    }
    if (lists_place(places, place)) {
        naula_place_release(place);
    } else {
        places->count++;
    }
    return NAULA_OK;
}

static naula_status places_from_naula_at(stamp_run *run) {
    char *kept = check_git_naula_at(run->repository);
    naula_status status = NAULA_OK;
    for (char *line = kept == NULL ? "" : kept; status == NAULA_OK && *line != '\0';) {
        size_t length = strcspn(line, "\r\n");
        char saved = line[length];
        line[length] = '\0';
        naula_place place;
        memset(&place, 0, sizeof place);
        place.size = sizeof place;
        naula_refusal ignored = cli_fresh_refusal();
        status = naula_place_parse(line, &place, &ignored);
        if (status == NAULA_OK && place.kind == NAULA_HOME_PROVIDER) {
            status = add_place(&run->places, place.provider, place.host, place.number);
        }
        status = status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
        naula_place_release(&place);
        line[length] = saved;
        line += length;
        line += strspn(line, "\r\n");
    }
    naula_memory_release(kept);
    return status;
}

static naula_status places_from_stated_homes(stamp_run *run) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->file.home_count; index++) {
        const naula_home *home = &run->file.homes[index];
        if (home->kind == NAULA_HOME_PROVIDER) {
            status = add_place(&run->places, home->provider, home->host,
                               check_find_number(&run->context, home, run->file.name));
        }
    }
    return status;
}

/** A checkout whose file leaves its homes to its org, as CI's checkout does, still names its host by its remotes. */
static naula_status places_from_remotes(stamp_run *run, naula_refusal *refusal) {
    char *urls[CLI_REMOTE_LIMIT];
    size_t url_count = 0;
    naula_status status = cli_remote_urls(run->repository, urls, &url_count, refusal);
    for (size_t index = 0; index < url_count; index++) {
        naula_home home;
        memset(&home, 0, sizeof home);
        char *name = NULL;
        if (status == NAULA_OK && cli_home_for_url(urls[index], &home, &name)) {
            status = add_place(&run->places, home.provider, home.host, check_find_number(&run->context, &home, name));
        }
        naula_home_release(&home);
        naula_memory_release(name);
        naula_memory_release(urls[index]);
    }
    return status;
}

static naula_status find_places(stamp_run *run, naula_refusal *refusal) {
    naula_status status = places_from_naula_at(run);
    if (status == NAULA_OK && run->places.count == 0 && !run->arguments->offline) {
        status = places_from_stated_homes(run);
    }
    if (status == NAULA_OK && run->places.count == 0 && !run->arguments->offline) {
        status = places_from_remotes(run, refusal);
    }
    return status;
}

/** `cause` is the resolver's own refusal, copied first since it is the refusal this one overwrites. */
static naula_status refuse_unresolved(stamp_run *run, const naula_refusal *cause, const char *why,
                                      naula_refusal *refusal) {
    naula_refusal copied = cause == NULL ? cli_fresh_refusal() : *cause;
    naula_refuse(refusal, "repository-unresolved", UNRESOLVED_FIX,
                 "no home of %s answered the url it is stamped with: %s%s%s", run->id, cause == NULL ? "" : copied.code,
                 cause == NULL ? "" : ": ", cause == NULL ? why : copied.detail);
    return NAULA_REFUSED;
}

/** The https clone url of the repo's primary home: the first admitted home serving the true tip of its own id. */
static naula_status resolve_url(stamp_run *run, naula_refusal *refusal) {
    naula_status status = find_places(run, refusal);
    if (status == NAULA_OK && run->places.count == 0) {
        return refuse_unresolved(run, NULL,
                                 run->arguments->offline ? "offline, and the clone keeps no naula-at"
                                                         : "the clone keeps no naula-at, and no stated home or remote "
                                                           "answered a repository",
                                 refusal);
    }
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = run->id;
    reference.at = run->places.items;
    reference.at_count = run->places.count;
    if (status == NAULA_OK) {
        status = cli_resolve(&run->context, &reference, &run->resolution, refusal);
    }
    if (status != NAULA_OK) {
        cli_print_verdicts(&run->resolution);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        return refuse_unresolved(run, refusal, NULL, refusal);
    }
    const naula_repository *serving = cli_serving_repository(&run->resolution);
    if (serving == NULL || !cli_clone_url_is_allowed(serving->clone_url)) {
        cli_print_verdicts(&run->resolution);
        return refuse_unresolved(run, NULL, "no admitted home serving the true tip answered an https url", refusal);
    }
    run->repository_url = serving->clone_url;
    return NAULA_OK;
}

static naula_status copy_home(const naula_place *place, const char *account, naula_home *home) {
    memset(home, 0, sizeof *home);
    home->size = sizeof *home;
    home->kind = NAULA_HOME_PROVIDER;
    home->provider = naula_memory_duplicate_text(place->provider);
    home->host = place->host == NULL ? NULL : naula_memory_duplicate_text(place->host);
    home->account = naula_memory_duplicate_text(account);
    if (home->provider == NULL || home->account == NULL || (place->host != NULL && home->host == NULL)) {
        naula_home_release(home);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static naula_status admitted_homes(const naula_resolution *resolution, stamp_homes *homes) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < resolution->home_count && homes->count < CLI_LIST_LIMIT;
         index++) {
        const char *account = resolution->repositories[index].account;
        if (resolution->homes[index].kind == NAULA_HOME_PROVIDER && account != NULL) {
            status = copy_home(&resolution->homes[index], account, &homes->items[homes->count]);
            homes->count += status == NAULA_OK;
        }
    }
    return status;
}

static void release_homes(stamp_homes *homes) {
    for (size_t index = 0; index < homes->count; index++) {
        naula_home_release(&homes->items[index]);
    }
    homes->count = 0;
}

/** A repo a `members` list puts in a sub-org takes the sub-org's registries first (spec 8.2.1 rule 2). */
static naula_status chain_of_member(stamp_run *run, naula_org_chain *chain, naula_refusal *refusal) {
    *chain = run->orgs.chain;
    if (chain->level_count == 0) {
        return NAULA_OK;
    }
    stamp_homes homes;
    homes.count = 0;
    naula_status status = admitted_homes(&run->resolution, &homes);
    const naula_org_declaration *own[] = {run->orgs.chain.levels[0]};
    naula_org_chain one = {sizeof one, own, 1};
    naula_member_query query = {sizeof query, run->id, homes.items, homes.count, 0};
    naula_membership membership;
    memset(&membership, 0, sizeof membership);
    membership.size = sizeof membership;
    if (status == NAULA_OK) {
        status = naula_org_member_of(&one, &query, &membership, refusal);
    }
    if (status == NAULA_OK && membership.suborg != NULL && (membership.findings & NAULA_MEMBER_CONTESTED) == 0) {
        status = naula_org_chain_of_member(&run->orgs.chain, &membership, run->levels,
                                           sizeof run->levels / sizeof run->levels[0], chain, refusal);
    }
    release_homes(&homes);
    return status;
}

static naula_status read_registries(stamp_run *run, naula_refusal *refusal) {
    size_t serving = cli_serving_home(&run->resolution);
    const char *owner = run->resolution.repositories[serving].account;
    naula_home account;
    naula_status status = copy_home(&run->resolution.homes[serving], owner == NULL ? "" : owner, &account);
    if (status == NAULA_OK) {
        status = cli_org_of_account(&run->context, &account, &run->orgs);
    }
    if (status == NAULA_OK && !run->orgs.read) {
        naula_refuse(refusal, "org-unread",
                     "run naula stamp again once the org of the account serving the repo answers",
                     "the org holding the account %s, which serves %s, could not be read or trusted, so the registries "
                     "it gives are unknown",
                     account.account, run->id);
        status = NAULA_REFUSED;
    }
    naula_org_chain chain;
    if (status == NAULA_OK) {
        status = chain_of_member(run, &chain, refusal);
    }
    if (status == NAULA_OK) {
        naula_registries_inherit(&run->file, &chain, &run->npm, &run->maven);
    }
    naula_home_release(&account);
    return status;
}

static const char *or_empty(const char *text) {
    return text == NULL ? "" : text;
}

static void print_text(const stamp_run *run) {
    const char *import_name = naula_repo_file_import_name(&run->file);
    printf("id=%s\nname=%s\nimportName=%s\nnpm_scope=%s\npackage_name=%s\nrepository_url=%s\nmaven_group=%s\n"
           "artifact_id=%s\n",
           run->id, run->file.name, import_name, or_empty(run->npm), import_name, run->repository_url,
           or_empty(run->maven), import_name);
}

static int print_json(const stamp_run *run) {
    const char *import_name = naula_repo_file_import_name(&run->file);
    const char *const members[][2] = {
        {"id", run->id},
        {"name", run->file.name},
        {"importName", import_name},
        {"npm_scope", or_empty(run->npm)},
        {"package_name", import_name},
        {"repository_url", run->repository_url},
        {"maven_group", or_empty(run->maven)},
        {"artifact_id", import_name},
    };
    cJSON *root = cJSON_CreateObject();
    int made = root != NULL;
    for (size_t index = 0; made && index < sizeof members / sizeof members[0]; index++) {
        made = cJSON_AddStringToObject(root, members[index][0], members[index][1]) != NULL;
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

static naula_status read_file(stamp_run *run, naula_refusal *refusal) {
    naula_status status = cli_read_repo_file(run->repository, &run->file, refusal);
    if (status == NAULA_NOT_FOUND || (status == NAULA_REFUSED && strcmp(refusal->code, "repo-file-format-one") == 0)) {
        naula_refuse(refusal, "unadopted", "run naula adopt first", "the repo has no repo.json of format 2");
        return NAULA_REFUSED;
    }
    return status;
}

/** The repo's id as `naula check` derives it: the id its file states, else the first-parent root of HEAD. */
static naula_status read_own_id(stamp_run *run, naula_refusal *refusal) {
    if (run->file.id != NULL) {
        snprintf(run->id, sizeof run->id, "%s", run->file.id);
        return NAULA_OK;
    }
    char root[65];
    naula_status status = naula_git_first_parent_root(run->repository, "HEAD", root, refusal);
    if (status == NAULA_OK) {
        snprintf(run->id, sizeof run->id, "git:%s", root);
    }
    return status;
}

static naula_status stamp(stamp_run *run, naula_refusal *refusal) {
    naula_status status = run->repository == NULL ? NAULA_OUT_OF_MEMORY : read_file(run, refusal);
    if (status == NAULA_OK) {
        status = read_own_id(run, refusal);
    }
    if (status == NAULA_OK) {
        status = cli_context_open(run->arguments, &run->context, refusal);
        run->context_open = status == NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = resolve_url(run, refusal);
    }
    if (status == NAULA_OK) {
        status = read_registries(run, refusal);
    }
    return status;
}

static void release_run(stamp_run *run) {
    for (size_t index = 0; index < run->places.count; index++) {
        naula_place_release(&run->places.items[index]);
    }
    cli_org_chain_release(&run->orgs);
    naula_resolution_release(&run->resolution);
    if (run->context_open) {
        cli_print_questions(&run->context);
        cli_context_close(&run->context);
    }
    naula_repo_file_release(&run->file);
    naula_memory_release(run->repository);
}

/** `naula stamp [<checkout>]`: the coordinates a release is published under; writes nothing but the cache. */
int cli_command_stamp(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("stamp", count, values, CLI_ALLOW_JSON | CLI_ALLOW_OFFLINE, 0, 1, &arguments)) {
        return CLI_USAGE;
    }
    stamp_run *run = naula_memory_allocate(sizeof *run);
    if (run == NULL) {
        naula_refusal refusal = cli_fresh_refusal();
        return cli_refused(NAULA_OUT_OF_MEMORY, &refusal);
    }
    memset(run, 0, sizeof *run);
    run->arguments = &arguments;
    run->file.size = sizeof run->file;
    run->resolution.size = sizeof run->resolution;
    run->repository = cli_absolute_path(arguments.positional_count == 1 ? arguments.positional[0] : ".");
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = stamp(run, &refusal);
    int exit_code = CLI_DONE;
    if (status == NAULA_OK) {
        if (arguments.json) {
            exit_code = print_json(run) ? CLI_DONE : cli_refused(NAULA_OUT_OF_MEMORY, &refusal);
        } else {
            print_text(run);
        }
    } else {
        exit_code = cli_refused(status, &refusal);
    }
    release_run(run);
    naula_memory_release(run);
    return exit_code;
}
