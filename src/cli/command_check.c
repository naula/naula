#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "address_pin.h"
#include "address_update.h"
#include "check_address.h"
#include "check_run.h"
#include "sync_internal.h"
#include "cli.h"
#include "naula/git.h"
#include "naula/home.h"
#include "naula/memory.h"
#include "nested.h"
#include "pin_confirm.h"
#include "repo_file_references.h"

#define ACCOUNT_LIMIT 64

void check_add(check_findings *findings, check_level level, const char *code, const char *fix, const char *format,
               ...) {
    if (findings->overflowed) {
        return;
    }
    va_list arguments;
    va_start(arguments, format);
    char text[1200];
    vsnprintf(text, sizeof text, format, arguments);
    va_end(arguments);
    if (findings->count == CHECK_FINDING_LIMIT - 1) {
        findings->overflowed = 1;
        level = CHECK_ERROR;
        code = "too-many-findings";
        fix = "fix the findings listed, then run the check again to see the rest";
        snprintf(text, sizeof text, "more than %d findings: the rest were not recorded, so the gate fails",
                 CHECK_FINDING_LIMIT - 1);
    }
    check_finding *finding = &findings->items[findings->count];
    memset(finding, 0, sizeof *finding);
    finding->level = level;
    snprintf(finding->code, sizeof finding->code, "%s", code);
    finding->fix = fix;
    finding->detail = naula_memory_duplicate_text(text);
    findings->out_of_memory = findings->out_of_memory || finding->detail == NULL;
    findings->count++;
}

void check_attach_line(check_findings *findings, char *line) {
    if (findings->count == 0 || line == NULL || findings->overflowed) {
        findings->out_of_memory = findings->out_of_memory || line == NULL;
        naula_memory_release(line);
        return;
    }
    check_finding *finding = &findings->items[findings->count - 1];
    naula_memory_release(finding->line);
    finding->line = line;
}

void check_findings_release(check_findings *findings) {
    for (size_t index = 0; index < findings->count; index++) {
        naula_memory_release(findings->items[index].detail);
        naula_memory_release(findings->items[index].line);
    }
    findings->count = 0;
}

void check_add_refusal(check_findings *findings, naula_status status, const naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        findings->out_of_memory = 1;
        return;
    }
    check_add(findings, CHECK_ERROR, refusal->code[0] == '\0' ? "refused" : refusal->code, refusal->fix, "%s",
              refusal->detail);
}

void check_out_of_memory(check_findings *findings, naula_status status) {
    findings->out_of_memory = findings->out_of_memory || status == NAULA_OUT_OF_MEMORY;
}

typedef enum repo_match { MATCH_UNHEARD = 0, MATCH_THIS_REPO = 1, MATCH_OTHER_REPO = 2 } repo_match;

int check_is_unheard(naula_status status) {
    return status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE;
}

/**
 * A shallow checkout's oldest commit has its parents cut off, so git reads it as the root and every id check would
 * judge the shallow boundary instead of the repo; actions/checkout makes one unless told `fetch-depth: 0`.
 */
static int is_shallow(check_run *run) {
    const char *arguments[] = {"rev-parse", "--is-shallow-repository", NULL};
    naula_run_result result;
    naula_refusal refusal = cli_fresh_refusal();
    if (cli_git(run->repository, arguments, &result, &refusal) != NAULA_OK) {
        return 0;
    }
    int shallow = strncmp(result.output, "true", 4) == 0;
    naula_run_result_release(&result);
    if (shallow) {
        check_add(&run->findings, CHECK_ERROR, "shallow-checkout",
                  "check the repo out with its whole history (actions/checkout: fetch-depth: 0)",
                  "the checkout is shallow, so its oldest commit would be read as the root and the id is unknown");
    }
    return shallow;
}

static naula_status read_repo_file(check_run *run) {
    char *path = cli_join(run->repository, "repo.json");
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_read_file(path, &bytes, &length, &refusal);
    naula_memory_release(path);
    if (status == NAULA_NOT_FOUND) {
        run->no_file = 1;
        return NAULA_OK;
    }
    if (status == NAULA_OK) {
        run->file.size = sizeof run->file;
        status = naula_repo_file_parse(bytes, length, &run->file, &refusal);
        run->has_file = status == NAULA_OK;
    }
    naula_memory_release(bytes);
    if (status != NAULA_OK) {
        check_add_refusal(&run->findings, status, &refusal);
    }
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static void check_url_forms(check_run *run) {
    for (size_t index = 0; index < run->file.home_count; index++) {
        if (run->file.homes[index].kind == NAULA_HOME_URL) {
            check_add(&run->findings, CHECK_WARNING, "url-home", "name the home by provider and account",
                      "homes[%zu] is the url %s, which a rename cannot follow", index, run->file.homes[index].url);
        } else if (run->file.homes[index].kind == NAULA_HOME_WEB) {
            check_add(&run->findings, CHECK_WARNING, "web-home", "keep a provider home beside the domain",
                      "homes[%zu] is the domain %s: whoever holds the domain speaks for the repo, and a lapsed domain "
                      "can be registered by someone else",
                      index, run->file.homes[index].domain);
        }
    }
    for (size_t index = 0; index < run->file.dependency_count; index++) {
        const naula_dependency *dependency = &run->file.dependencies[index];
        if (dependency->reference.url != NULL) {
            check_add(&run->findings, CHECK_WARNING, "url-dependency", "name the dependency by its id and at",
                      "dependencies[%zu] (%s) names the url %s, which a rename cannot follow", index,
                      cli_dependency_label(dependency), dependency->reference.url);
        }
    }
}

static int is_product_account(const check_run *run, const naula_home *home) {
    check_account account = {home->provider, home->host, home->account};
    return check_naming_names_products(&run->naming, &account);
}

/** Adds the accounts of the repo's homes and of the org it declares, those of an org of products or the others. */
static size_t collect_accounts(const check_run *run, int products, const char **accounts, size_t count) {
    const naula_repo_file *file = &run->file;
    size_t home_count = 0;
    const naula_home *homes = check_homes_of(run, &home_count);
    for (size_t index = 0; index < home_count && count < ACCOUNT_LIMIT; index++) {
        if (homes[index].kind == NAULA_HOME_PROVIDER && is_product_account(run, &homes[index]) == products) {
            accounts[count++] = homes[index].account;
        }
    }
    for (size_t index = 0; file->org != NULL && index < file->org->account_count && count < ACCOUNT_LIMIT; index++) {
        if (file->org->accounts[index].kind == NAULA_HOME_PROVIDER &&
            is_product_account(run, &file->org->accounts[index]) == products) {
            accounts[count++] = file->org->accounts[index].account;
        }
    }
    return count;
}

/** `"at": [...]` naming every admitted home that is named unasked, the line the gate asks to commit. */
static char *at_line(const naula_resolution *resolution) {
    char *line = naula_memory_duplicate_text("\"at\": [");
    int is_first = 1;
    for (size_t index = 0; line != NULL && index < resolution->home_count; index++) {
        if (!cli_is_named_unasked(resolution, index)) {
            continue;
        }
        char *place = repo_file_place_line(&resolution->homes[index]);
        char *longer = place == NULL ? NULL : cli_format("%s%s%s", line, is_first ? "" : ", ", place);
        is_first = 0;
        naula_memory_release(place);
        naula_memory_release(line);
        line = longer;
    }
    char *closed = line == NULL ? NULL : cli_format("%s]", line);
    naula_memory_release(line);
    return closed;
}

void check_at_narrow(check_findings *findings, const char *label, const char *name, const naula_reference *reference,
                     const naula_resolution *resolution) {
    size_t named = 0;
    size_t wanted = 0;
    for (size_t home = 0; home < resolution->home_count; home++) {
        int is_wanted = cli_is_named_unasked(resolution, home);
        wanted += is_wanted;
        named += is_wanted && cli_reference_names(reference, &resolution->homes[home]);
    }
    if (named < wanted) {
        check_add(findings, CHECK_WARNING, "at-narrow", "run naula update, or commit the line below in that entry",
                  "%s (%s) names %zu of its %zu admitted homes in at", label, name, named, wanted);
        check_attach_line(findings, at_line(resolution));
    }
}

static void weigh_resolution(check_run *run, size_t index, const naula_resolution *resolution) {
    const naula_dependency *dependency = &run->file.dependencies[index];
    if (resolution->state == NAULA_STALE) {
        check_add(&run->findings, CHECK_WARNING, "dependency-stale", "run the check again once its homes answer",
                  "dependencies[%zu] (%s) answered only from the cache", index, cli_dependency_label(dependency));
        return;
    }
    char label[48];
    snprintf(label, sizeof label, "dependencies[%zu]", index);
    check_at_narrow(&run->findings, label, cli_dependency_label(dependency), &dependency->reference, resolution);
}

static int decide_working_branch(void *run) {
    return check_on_working_branch(run);
}

static check_standard_scope standard_scope(check_run *run, cli_context *context) {
    const naula_place *place = run->has_home ? &run->home : NULL;
    check_standard_scope scope = {context, run->repository, run->own_id, place, decide_working_branch, run,
                                  &run->findings};
    return scope;
}

/** A copied entry says what the file of the dependency it lies in says already. It is a warning while repos carry them. */
static void check_copied(check_run *run, size_t index) {
    const naula_dependency *dependency = &run->file.dependencies[index];
    if (!nested_is_copied(dependency)) {
        return;
    }
    char *name = nested_name_of(dependency->path);
    run->findings.out_of_memory |= name == NULL;
    check_add(&run->findings, CHECK_WARNING, "dependency-copied",
              "take this entry out and name it in \"nested\" of the dependency it lies in",
              "dependencies[%zu] (%s) at %s copies an entry of the dependency it lies in, whose nested would be [ \"%s\" ]",
              index, cli_dependency_label(dependency), dependency->path, name == NULL ? "" : name);
    naula_memory_release(name);
}

static void check_nested(check_run *run, cli_context *context, nested_files *files, size_t index) {
    const naula_dependency *dependency = &run->file.dependencies[index];
    size_t count = 0;
    char *const *names = naula_dependency_nested(dependency, &count);
    for (size_t each = 0; each < count; each++) {
        const naula_dependency *found = NULL;
        char *place = NULL;
        naula_refusal refusal = cli_fresh_refusal();
        naula_status status = nested_find(context, files, dependency, NULL, names[each], &found, &place, &refusal);
        int is_unheard = status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE;
        if (status == NAULA_OUT_OF_MEMORY) {
            run->findings.out_of_memory = 1;
        } else if (status != NAULA_OK) {
            check_add(&run->findings, is_unheard ? CHECK_WARNING : CHECK_ERROR,
                      is_unheard ? "dependency-unverifiable" : refusal.code, refusal.fix, "dependencies[%zu].nested[%zu]: %s",
                      index, each, refusal.detail);
        }
        naula_memory_release(place);
    }
}

/** A dependency of addresses alone: they must serve its pin, and nothing says whether a newer commit is its owner's. */
static void check_address_only(check_run *run, cli_context *context, size_t index) {
    const naula_dependency *dependency = &run->file.dependencies[index];
    naula_refusal refusal = cli_fresh_refusal();
    char *url = NULL;
    naula_status status = address_pin_find(context, dependency, &url, &refusal);
    naula_memory_release(url);
    if (status == NAULA_OUT_OF_MEMORY) {
        run->findings.out_of_memory = 1;
    } else if (status == NAULA_OK) {
        check_add(&run->findings, CHECK_NOTE, "address-unconfirmed", NULL,
                  "dependencies[%zu] (%s) gives no number a provider confirms, so naula moves it only to a commit a person "
                  "accepts", index, cli_dependency_label(dependency));
    } else {
        int is_unserved = strcmp(refusal.code, "pin-unserved") == 0;
        check_add(&run->findings, is_unserved ? CHECK_WARNING : CHECK_ERROR, refusal.code, refusal.fix, "dependencies[%zu]: %s",
                  index, refusal.detail);
    }
}

/** An address may serve a commit of its own, so the home the number confirms must have the pin. */
static void check_pin(check_run *run, cli_context *context, size_t index, const naula_resolution *resolution) {
    const naula_dependency *dependency = &run->file.dependencies[index];
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = pin_confirm(context, dependency, resolution, &refusal);
    check_out_of_memory(&run->findings, status);
    if (status == NAULA_REFUSED || status == NAULA_UNREACHABLE) {
        check_add(&run->findings, status == NAULA_REFUSED ? CHECK_ERROR : CHECK_WARNING, refusal.code, refusal.fix,
                  "dependencies[%zu]: %s", index, refusal.detail);
    }
}

static void check_dependencies(check_run *run, cli_context *context, const check_standard_scope *scope) {
    int placing = check_naming_needs_dependencies(&run->naming);
    nested_files files = {NULL, 0};
    for (size_t index = 0; index < run->file.dependency_count; index++) {
        const naula_dependency *dependency = &run->file.dependencies[index];
        check_copied(run, index);
        check_nested(run, context, &files, index);
        int is_address_only =
            dependency->reference.id != NULL && !address_update_is_confirmable(context, &dependency->reference);
        if (is_address_only) {
            check_address_only(run, context, index);
        }
        if (dependency->reference.id == NULL || is_address_only) {
            if (!is_address_only) {
                check_url_dependency_standard(scope, dependency, index);
            }
            if (placing) {
                check_naming_dependency(context, &run->naming, dependency, index, NAULA_REFUSED, NULL, &run->findings);
            }
            continue;
        }
        naula_resolution resolution;
        naula_refusal refusal = cli_fresh_refusal();
        naula_status status = cli_resolve(context, &dependency->reference, &resolution, &refusal);
        char label[48];
        snprintf(label, sizeof label, "dependencies[%zu]", index);
        check_addresses(&run->findings, context, label, &dependency->reference, status == NAULA_OK ? &resolution : NULL);
        if (status == NAULA_OK) {
            weigh_resolution(run, index, &resolution);
            check_pin(run, context, index, &resolution);
            check_dependency_standard(scope, dependency, index, &resolution);
        } else if (status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE) {
            check_add(&run->findings, CHECK_WARNING, "dependency-unverifiable", "run the check again once its homes answer",
                      "dependencies[%zu] (%s) could not be heard: %s: %s", index, cli_dependency_label(dependency), refusal.code,
                      refusal.detail);
            check_pin(run, context, index, &resolution);
        } else if (status == NAULA_OUT_OF_MEMORY) {
            run->findings.out_of_memory = 1;
        } else {
            check_add(&run->findings, CHECK_ERROR, "dependency-unresolved", refusal.fix,
                      "dependencies[%zu] (%s): %s: %s", index, cli_dependency_label(dependency), refusal.code, refusal.detail);
        }
        if (placing) {
            check_naming_dependency(context, &run->naming, dependency, index, status, &resolution, &run->findings);
        }
        naula_resolution_release(&resolution);
    }
    nested_files_release(&files);
}

/**
 * For a host repo that has no repo.json naula reads yet, as the adoption change of an existing repo meets it: the id its
 * own history gives, with our stated id taken as the fork exception, compared with ours.
 */
static repo_match compare_unadopted(check_run *run, cli_context *context, const naula_place *place) {
    naula_repository repository;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_history_lookup(context->history, place, &repository, &refusal);
    if (status != NAULA_OK) {
        return check_is_unheard(status) ? MATCH_UNHEARD : MATCH_OTHER_REPO;
    }
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    char *branch = NULL;
    status = cli_history_id(context->history, repository.clone_url, repository.default_branch, NULL, &id, &branch,
                            &refusal);
    uint8_t *bytes = NULL;
    size_t length = 0;
    int adopted = 0;
    if (status == NAULA_OK) {
        naula_status read = cli_read_home_file(context, place, branch, &bytes, &length, &refusal);
        naula_repo_file file;
        memset(&file, 0, sizeof file);
        file.size = sizeof file;
        naula_refusal parsed = cli_fresh_refusal();
        adopted = read == NAULA_OK && naula_repo_file_parse_past(bytes, length, &file, &parsed) == NAULA_OK;
        naula_repo_file_release(&file);
        status = read == NAULA_OK || read == NAULA_NOT_FOUND || read == NAULA_REFUSED ? NAULA_OK : read;
    }
    naula_memory_release(bytes);
    if (status == NAULA_OK && !adopted && run->file.id != NULL) {
        naula_id_release(&id);
        naula_memory_release(branch);
        branch = NULL;
        status = cli_history_id(context->history, repository.clone_url, repository.default_branch, run->file.id, &id,
                                &branch, &refusal);
    }
    repo_match match = check_is_unheard(status) || status == NAULA_NOT_FOUND ? MATCH_UNHEARD : MATCH_OTHER_REPO;
    if (status == NAULA_OK && !adopted) {
        char text[80];
        snprintf(text, sizeof text, "git:%s", id.commit);
        match = id.kind == NAULA_ID_GIT && strcmp(text, run->own_id) == 0 ? MATCH_THIS_REPO : MATCH_OTHER_REPO;
    }
    if (status == NAULA_OK) {
        naula_id_release(&id);
    }
    naula_memory_release(branch);
    naula_repository_release(&repository);
    return match;
}

/** Whether the repo the host holds under the name is this one: its id must confirm that home. */
static repo_match is_this_repo(check_run *run, cli_context *context, const naula_home *home, uint64_t number) {
    if (run->own_id[0] == '\0') {
        return MATCH_UNHEARD;
    }
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    place.kind = NAULA_HOME_PROVIDER;
    place.provider = home->provider;
    place.host = home->host;
    place.number = number;
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = run->own_id;
    reference.at = &place;
    reference.at_count = 1;
    naula_resolution resolution;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_resolve(context, &reference, &resolution, &refusal);
    int ours = 0;
    for (size_t index = 0; status == NAULA_OK && index < resolution.home_count; index++) {
        ours = ours || resolution.homes[index].number == number;
    }
    naula_resolution_release(&resolution);
    if (ours) {
        return MATCH_THIS_REPO;
    }
    return check_is_unheard(status) ? MATCH_UNHEARD : compare_unadopted(run, context, &place);
}

/** The repository the change was pushed to holds it, whatever id its other branches give. */
static int is_pushed_place(const check_run *run, const naula_home *home, uint64_t number) {
    return run->home_known && run->home.number == number && strcmp(run->home.provider, home->provider) == 0 &&
           ((run->home.host == NULL && home->host == NULL) ||
            (run->home.host != NULL && home->host != NULL && strcmp(run->home.host, home->host) == 0));
}

static void check_name_free(check_run *run, cli_context *context) {
    size_t home_count = 0;
    const naula_home *homes = check_homes_of(run, &home_count);
    for (size_t index = 0; index < home_count; index++) {
        const naula_home *home = &homes[index];
        if (home->kind != NAULA_HOME_PROVIDER) {
            continue;
        }
        naula_refusal refusal = cli_fresh_refusal();
        const naula_provider *provider = naula_providers_find(context->providers, home->provider, &refusal);
        uint64_t number = 0;
        naula_status status = provider == NULL ? NAULA_REFUSED
                                               : provider->find(provider->context, home->host, home->account,
                                                                run->file.name,
                                                                cli_credentials_token(context->credentials,
                                                                                      home->provider, home->host),
                                                                &number, &refusal);
        repo_match match = status != NAULA_OK || number == 0 || is_pushed_place(run, home, number)
                               ? MATCH_THIS_REPO
                               : is_this_repo(run, context, home, number);
        if (status != NAULA_OK) {
            check_add(&run->findings, CHECK_WARNING, "name-unverifiable", "run the check again once the home answers",
                      "whether homes[%zu] already holds the name %s is unknown: %s: %s", index, run->file.name,
                      refusal.code, refusal.detail);
        } else if (match == MATCH_UNHEARD) {
            check_add(&run->findings, CHECK_WARNING, "name-unverifiable", "run the check again once the home answers",
                      "%s account %s holds a repository named %s (number %llu), and whether it is this repo is unknown",
                      home->provider, home->account, run->file.name, (unsigned long long)number);
        } else if (match == MATCH_OTHER_REPO) {
            check_add(&run->findings, CHECK_ERROR, "name-taken", "choose another name, or retire the repo holding it",
                      "%s account %s already holds a repository named %s (number %llu) that is not this repo",
                      home->provider, home->account, run->file.name, (unsigned long long)number);
        }
    }
}

static void check_unique_in(check_run *run, cli_context *context, const check_naming_level *level,
                            const check_account *account) {
    naula_refusal refusal = cli_fresh_refusal();
    const naula_provider *provider = naula_providers_find(context->providers, account->provider, &refusal);
    uint64_t number = 0;
    naula_status status =
        provider == NULL
            ? NAULA_REFUSED
            : provider->find(provider->context, account->host, account->account, run->file.name,
                             cli_credentials_token(context->credentials, account->provider, account->host), &number,
                             &refusal);
    repo_match match = MATCH_THIS_REPO;
    if (status == NAULA_OK && number != 0) {
        naula_home home = {sizeof home, NAULA_HOME_PROVIDER, (char *)account->provider, (char *)account->host,
                           (char *)account->account, NULL, NULL};
        match = is_this_repo(run, context, &home, number);
    }
    if (status != NAULA_OK || match == MATCH_UNHEARD) {
        check_add(&run->findings, CHECK_ERROR, "naming-unverifiable", "run the check again once the org's homes answer",
                  "the naming of %s: whether %s account %s holds another repository named %s is unknown",
                  level->org->name, account->provider, account->account, run->file.name);
    } else if (match == MATCH_OTHER_REPO) {
        check_add(&run->findings, CHECK_ERROR, "name-not-unique", "choose a name no other repo of the org holds",
                  "the naming of %s: %s account %s already holds a repository named %s (number %llu), and a name is "
                  "unique within the org",
                  level->org->name, account->provider, account->account, run->file.name,
                  (unsigned long long)number);
    }
}

/** A name the org's `unique` reaches, its own homes' accounts included: a mirror there is this repo. */
static void check_unique(check_run *run, cli_context *context) {
    for (size_t index = 0; index < run->naming.count; index++) {
        const check_naming_level *level = &run->naming.levels[index];
        const naula_naming *naming = naula_org_naming(level->org);
        if (naming == NULL || !naming->unique) {
            continue;
        }
        check_account accounts[ACCOUNT_LIMIT];
        int overflowed = 0;
        size_t count = check_naming_unique_accounts(level, accounts, ACCOUNT_LIMIT, &overflowed);
        if (overflowed) {
            check_add(&run->findings, CHECK_ERROR, "naming-unverifiable", "list fewer accounts in the org",
                      "the naming of %s: its org lists more than %d accounts, so whether the name is unique is unknown",
                      level->org->name, ACCOUNT_LIMIT);
        }
        for (size_t account = 0; account < count; account++) {
            check_unique_in(run, context, level, &accounts[account]);
        }
    }
}

static void report_membership(check_run *run, const naula_org_declaration *org, const naula_membership *membership) {
    if (membership->findings & NAULA_MEMBER_CONTESTED) {
        check_add(&run->findings, CHECK_ERROR, "member-contested", "keep the repo on one sub-org's members list",
                  "%s is named by the members of %s%s%s, or shares its id with another repo, so it counts as %s's",
                  run->own_id, membership->suborg == NULL ? "a sub-org" : membership->suborg->name,
                  membership->contested_with == NULL ? "" : " and ",
                  membership->contested_with == NULL ? "" : membership->contested_with->name, org->name);
    }
    if (membership->findings & NAULA_MEMBER_ELSEWHERE) {
        check_add(&run->findings, CHECK_NOTE, "member-elsewhere", NULL,
                  "a members list of %s names %s, which is homed in no account of the org's tree", org->name,
                  run->own_id);
    }
    if (membership->findings & NAULA_MEMBER_MISPLACED) {
        check_add(&run->findings, CHECK_NOTE, "member-misplaced", NULL,
                  "%s is %s's, and is served where %s does not place its repos; only a gated change moves it",
                  run->own_id, membership->suborg->name, membership->suborg->name);
    }
}

static int listed_by_a_suborg(const naula_org_declaration *org, const char *id) {
    for (size_t entry = 0; entry < org->suborg_count; entry++) {
        size_t count = 0;
        char *const *members = naula_org_members(&org->suborgs[entry], &count);
        for (size_t index = 0; index < count; index++) {
            if (strcmp(members[index], id) == 0) {
                return 1;
            }
        }
    }
    return 0;
}

/**
 * Whether another repo of the repo's home accounts has its id (one root, spec 5.2): a `members` entry naming such an id
 * is contested until one of them states its own. Asked only of a listed repo, since every listed repo's id is derived.
 */
static int id_is_shared(check_run *run, cli_context *context, const naula_home *homes, size_t home_count) {
    size_t others = 0;
    for (size_t home = 0; home < home_count; home++) {
        if (homes[home].kind != NAULA_HOME_PROVIDER) {
            continue;
        }
        naula_refusal ignored = cli_fresh_refusal();
        const naula_provider *provider = naula_providers_find(context->providers, homes[home].provider, &ignored);
        naula_repository *repositories = NULL;
        size_t count = 0;
        const char *token = cli_credentials_token(context->credentials, homes[home].provider, homes[home].host);
        if (provider == NULL || provider->list_repos(provider->context, homes[home].host, homes[home].account, token,
                                                     &repositories, &count, &ignored) != NAULA_OK) {
            continue;
        }
        for (size_t index = 0; index < count; index++) {
            if (run->has_home && repositories[index].number == run->home.number) {
                continue;
            }
            naula_place place;
            memset(&place, 0, sizeof place);
            place.size = sizeof place;
            place.kind = NAULA_HOME_PROVIDER;
            place.provider = homes[home].provider;
            place.host = homes[home].host;
            place.number = repositories[index].number;
            char *id = NULL;
            if (cli_derive_id(context, &place, &id, &ignored) == NAULA_OK && strcmp(id, run->own_id) == 0) {
                others++;
            }
            naula_memory_release(id);
        }
        naula_repository_list_release(repositories, count);
    }
    return run->has_home ? others > 0 : others > 1;
}

/** Puts the sub-org a repo of `level`'s org belongs to (spec 8.2.1 rule 2) in front of the chain, for its naming. */
static const naula_org_declaration *add_member_level(check_run *run, cli_context *context,
                                                     const check_naming_level *level) {
    size_t home_count = 0;
    const naula_home *homes = check_homes_of(run, &home_count);
    const naula_org_declaration *levels[] = {level->org};
    naula_org_chain chain = {sizeof chain, levels, 1};
    int shared = listed_by_a_suborg(level->org, run->own_id) && id_is_shared(run, context, homes, home_count);
    naula_member_query query = {sizeof query, run->own_id, homes, home_count, shared};
    naula_membership membership;
    memset(&membership, 0, sizeof membership);
    membership.size = sizeof membership;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = naula_org_member_of(&chain, &query, &membership, &refusal);
    if (status != NAULA_OK) {
        check_add_refusal(&run->findings, status, &refusal);
        return level->org;
    }
    report_membership(run, level->org, &membership);
    int contested = (membership.findings & NAULA_MEMBER_CONTESTED) != 0;
    if (membership.suborg == NULL || contested || run->naming.count >= CHECK_NAMING_LEVEL_LIMIT) {
        return level->org;
    }
    check_naming_level member = *level;
    member.org = membership.suborg;
    member.part = NULL;
    member.part_ambiguous = 0;
    member.served_part = NULL;
    memmove(&run->naming.levels[1], &run->naming.levels[0], run->naming.count * sizeof run->naming.levels[0]);
    run->naming.levels[0] = member;
    run->naming.count++;
    return membership.suborg;
}

static int shares_parent_account(const naula_org_declaration *org, const naula_org_declaration *part) {
    if (part == org) {
        return 1;
    }
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(part, &count);
    for (size_t index = 0; index < count; index++) {
        if (placements[index].in_parent) {
            return 1;
        }
    }
    return part->account_count == 0;
}

/** Looks the repo's name up in one account another part of the shared namespace owns. */
static void check_name_in_part(check_run *run, cli_context *context, const naula_org_declaration *org,
                               const naula_org_declaration *part, const naula_org_declaration *other,
                               const naula_home *account) {
    naula_refusal refusal = cli_fresh_refusal();
    const naula_provider *provider = naula_providers_find(context->providers, account->provider, &refusal);
    uint64_t number = 0;
    naula_status status = provider == NULL ? NAULA_REFUSED
                                           : provider->find(provider->context, account->host, account->account,
                                                            run->file.name,
                                                            cli_credentials_token(context->credentials,
                                                                                  account->provider, account->host),
                                                            &number, &refusal);
    if (status != NAULA_OK || number == 0 || is_this_repo(run, context, account, number) != MATCH_OTHER_REPO) {
        return;
    }
    naula_org_repo_name names[] = {{sizeof names[0], run->file.name, part}, {sizeof names[1], run->file.name, other}};
    refusal = cli_fresh_refusal();
    if (naula_org_names_check(org, names, 2, &refusal) != NAULA_OK) {
        check_add(&run->findings, CHECK_ERROR, refusal.code, refusal.fix, "%s (%s account %s, number %llu)",
                  refusal.detail, account->provider, account->account, (unsigned long long)number);
    }
}

/**
 * Spec 8.2.1 rule 3: where a sub-org lives inside its parent, one name is held by one repo across the parent and every
 * sub-org sharing its account, on every provider, whatever `naming.unique` says.
 */
static void check_names_in_parent(check_run *run, cli_context *context, const naula_org_declaration *org,
                                  const naula_org_declaration *part) {
    if (!shares_parent_account(org, part)) {
        return;
    }
    for (size_t entry = 0; entry <= org->suborg_count; entry++) {
        const naula_org_declaration *other = entry == org->suborg_count ? org : &org->suborgs[entry];
        if (other == part || !shares_parent_account(org, other)) {
            continue;
        }
        size_t count = 0;
        const naula_placement *placements = naula_org_placements(other, &count);
        for (size_t index = 0; index < other->account_count; index++) {
            int inside = index < count && placements[index].in_parent;
            if (!inside && other->accounts[index].kind == NAULA_HOME_PROVIDER) {
                check_name_in_part(run, context, org, part, other, &other->accounts[index]);
            }
        }
    }
}

static void check_members(check_run *run, cli_context *context) {
    if (run->naming.count == 0 || run->naming.levels[0].org == NULL || run->naming.levels[0].org->suborg_count == 0 ||
        run->file.name == NULL) {
        return;
    }
    const naula_org_declaration *org = run->naming.levels[0].org;
    const naula_org_declaration *part = add_member_level(run, context, &run->naming.levels[0]);
    check_names_in_parent(run, context, org, part);
}

/**
 * A declaring repo's change that moves the org's repos to other accounts is carried only by his signature or an
 * acceptance on his own machine, so check names what it would move (spec 7.4 gate 3), as CI's sync does.
 */
static void check_org_moves(check_run *run, cli_context *context) {
    if (!run->has_file || !run->has_base_file || run->file.org == NULL || run->base_file.org == NULL ||
        run->base_file.org->name == NULL) {
        return;
    }
    char *text = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = sync_org_move_describe(context, run->base_file.org->name, run->base_file.org, run->file.org,
                                                 NULL, &text, &refusal);
    if (status == NAULA_OK && text != NULL) {
        check_add(&run->findings, CHECK_NOTE, "org-move-pending", NULL, "%s", text);
    } else if (status == NAULA_REFUSED) {
        check_add(&run->findings, CHECK_NOTE, "org-move-pending", NULL,
                  "org %s waits to move, and what it moves could not be read: %s: %s", run->base_file.org->name,
                  refusal.code, refusal.detail);
    }
    check_out_of_memory(&run->findings, status);
    naula_memory_release(text);
}

static void check_homes(check_run *run, cli_context *context) {
    if (run->has_home) {
        check_look_up_home(run, context);
    }
    check_find_base(run, context);
    check_collect_proposals(run);
    check_read_orgs(run, context);
    if (run->no_file) {
        check_missing_file(run);
        return;
    }
    check_identity(run, context);
    check_org_moves(run, context);
    check_derived_homes(run);
    check_file_kept(run);
    if (run->naming.complete) {
        check_members(run, context);
        check_naming_name(&run->naming, &run->file, &run->findings);
    }
    check_standard_scope scope = standard_scope(run, context);
    check_dependencies(run, context, &scope);
    check_private_addresses(run, context);
    check_implementations(&scope, &run->file);
    check_required_standards(&scope, &run->naming, &run->file);
    check_name_free(run, context);
    check_unique(run, context);
}

static void check_offline(check_run *run) {
    check_add(&run->findings, CHECK_NOTE, "naming-unread", NULL,
              "offline: the org holding the repo's account was not read, so its naming was not checked");
    check_find_base(run, NULL);
    if (run->no_file) {
        check_missing_file(run);
        return;
    }
    check_identity(run, NULL);
    check_add(&run->findings, CHECK_NOTE, "offline", NULL,
              "offline: no dependency or standard was resolved and no home was asked whether it holds the name");
}

static void read_own_root(check_run *run) {
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = naula_git_first_parent_root(run->repository, "HEAD", run->root, &refusal);
    if (status != NAULA_OK) {
        check_add_refusal(&run->findings, status, &refusal);
        run->root[0] = '\0';
        return;
    }
    snprintf(run->root_id, sizeof run->root_id, "git:%s", run->root);
    const char *own = run->has_file && run->file.id != NULL ? run->file.id : run->root_id;
    snprintf(run->own_id, sizeof run->own_id, "%s", own);
}

typedef struct held_names {
    char **items;
    size_t count;
} held_names;

static void add_name(held_names *names, const char *name, int *out_of_memory) {
    char **grown = name == NULL ? NULL : naula_memory_reallocate(names->items, (names->count + 1) * sizeof *grown);
    char *copy = grown == NULL ? NULL : naula_memory_duplicate_text(name);
    if (grown != NULL) {
        names->items = grown;
    }
    if (copy == NULL) {
        *out_of_memory = name != NULL;
        return;
    }
    names->items[names->count++] = copy;
}

/** Adds every repo the account lists, archived ones included; an account that cannot be listed adds none. */
static int list_names(cli_context *context, const naula_home *account, held_names *names, int *out_of_memory) {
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
        add_name(names, listed[index].name, out_of_memory);
    }
    naula_repository_list_release(listed, count);
    return status == NAULA_OK;
}

/**
 * The repos an `owner/name` can be ours by: the repo's own name, and every repo the accounts of its homes and of its
 * org list. Offline, or where an account cannot be listed, only what was read counts, so the gate refuses no text on
 * a name it could not confirm.
 */
static void collect_names(check_run *run, cli_context *context, held_names *names) {
    int out_of_memory = 0;
    add_name(names, run->file.name, &out_of_memory);
    int unlisted = 0;
    size_t home_count = 0;
    const naula_home *homes = check_homes_of(run, &home_count);
    for (size_t index = 0; context != NULL && index < home_count; index++) {
        if (homes[index].kind == NAULA_HOME_PROVIDER) {
            unlisted += !list_names(context, &homes[index], names, &out_of_memory);
        }
    }
    for (size_t index = 0; context != NULL && run->file.org != NULL && index < run->file.org->account_count; index++) {
        if (run->file.org->accounts[index].kind == NAULA_HOME_PROVIDER && run->file.org->accounts[index].account != NULL) {
            unlisted += !list_names(context, &run->file.org->accounts[index], names, &out_of_memory);
        }
    }
    if (unlisted > 0) {
        check_add(&run->findings, CHECK_NOTE, "literal-names-unread", NULL,
                  "%d account%s could not be listed, so only the names read count as repos of ours", unlisted,
                  unlisted == 1 ? "" : "s");
    }
    run->findings.out_of_memory = run->findings.out_of_memory || out_of_memory;
}

static void check_text(check_run *run, cli_context *context) {
    check_url_forms(run);
    const char *accounts[ACCOUNT_LIMIT];
    size_t product_start = collect_accounts(run, 0, accounts, 0);
    size_t account_count = collect_accounts(run, 1, accounts, product_start);
    held_names names = {NULL, 0};
    collect_names(run, context, &names);
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = check_tracked_files(run->repository, accounts, account_count, product_start,
                                              (const char *const *)names.items, names.count, &run->findings, &refusal);
    if (status != NAULA_OK) {
        check_add_refusal(&run->findings, status, &refusal);
    }
    for (size_t index = 0; index < names.count; index++) {
        naula_memory_release(names.items[index]);
    }
    naula_memory_release(names.items);
}

/** The text rules with only the repo's own name known as ours, for a run that reads no host. */
static void check_text_offline(check_run *run) {
    if (run->has_file) {
        check_text(run, NULL);
    }
}

static void run_checks(check_run *run) {
    if (read_repo_file(run) != NAULA_OK || (!run->has_file && !run->no_file)) {
        return;
    }
    if (is_shallow(run)) {
        check_text_offline(run);
        return;
    }
    read_own_root(run);
    if (run->root[0] == '\0') {
        check_text_offline(run);
        return;
    }
    check_find_places(run);
    if (run->arguments->offline) {
        check_text_offline(run);
        check_offline(run);
        return;
    }
    cli_context context;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_context_open(run->arguments, &context, &refusal);
    if (status != NAULA_OK) {
        check_text_offline(run);
        check_add_refusal(&run->findings, status, &refusal);
        return;
    }
    check_homes(run, &context);
    if (run->has_file) {
        check_text(run, &context);
    }
    for (size_t index = 0; index < context.question_count; index++) {
        check_add(&run->findings, CHECK_WARNING, "needs-acceptance", NULL, "%s", context.questions[index]);
    }
    cli_context_close(&context);
}

static const char *level_name(check_level level) {
    return level == CHECK_ERROR ? "error" : level == CHECK_WARNING ? "warning" : "note";
}

static size_t error_count(const check_findings *findings) {
    size_t errors = 0;
    for (size_t index = 0; index < findings->count; index++) {
        errors += findings->items[index].level == CHECK_ERROR;
    }
    return errors;
}

static void print_text(const check_findings *findings) {
    for (size_t index = 0; index < findings->count; index++) {
        const check_finding *finding = &findings->items[index];
        FILE *stream = finding->level == CHECK_ERROR ? stderr : stdout;
        fprintf(stream, "%s %s: %s\n", level_name(finding->level), finding->code, finding->detail);
        if (finding->line != NULL) {
            fprintf(stream, "  %s\n", finding->line);
        }
        if (finding->level == CHECK_ERROR && finding->fix != NULL) {
            fprintf(stream, "  fix: %s\n", finding->fix);
        }
    }
}

static int print_json(const check_findings *findings) {
    cJSON *root = cJSON_CreateObject();
    cJSON *list = cJSON_CreateArray();
    int made = root != NULL && list != NULL && cJSON_AddItemToObject(root, "findings", list);
    if (!made) {
        cJSON_Delete(list);
    }
    for (size_t index = 0; made && index < findings->count; index++) {
        const check_finding *finding = &findings->items[index];
        cJSON *item = cJSON_CreateObject();
        if (item == NULL || !cJSON_AddItemToArray(list, item)) {
            cJSON_Delete(item);
            made = 0;
            break;
        }
        made = cJSON_AddStringToObject(item, "level", level_name(finding->level)) != NULL &&
               cJSON_AddStringToObject(item, "code", finding->code) != NULL &&
               cJSON_AddStringToObject(item, "detail", finding->detail) != NULL &&
               (finding->fix == NULL || cJSON_AddStringToObject(item, "fix", finding->fix) != NULL) &&
               (finding->line == NULL || cJSON_AddStringToObject(item, "line", finding->line) != NULL);
    }
    made = made && cJSON_AddBoolToObject(root, "passed", error_count(findings) == 0) != NULL;
    char *printed = made ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (printed == NULL) {
        return 0;
    }
    printf("%s\n", printed);
    cJSON_free(printed);
    return 1;
}


static void release_run(check_run *run) {
    check_findings_release(&run->findings);
    check_naming_chain_release(&run->naming);
    if (run->has_home) {
        naula_place_release(&run->home);
    }
    if (run->home_repository.size != 0) {
        naula_repository_release(&run->home_repository);
    }
    check_run_release_base(run);
    naula_homes_release(run->derived, run->derived_count);
    naula_repo_file_release(&run->file);
    naula_memory_release(run->repository);
}

static int finish(check_run *run) {
    if (run->findings.out_of_memory) {
        naula_refusal refusal = cli_fresh_refusal();
        return cli_refused(NAULA_OUT_OF_MEMORY, &refusal);
    }
    int printed = 1;
    if (run->arguments->json) {
        printed = print_json(&run->findings);
    } else {
        print_text(&run->findings);
    }
    return !printed || error_count(&run->findings) > 0 ? CLI_REFUSED : CLI_DONE;
}

/** Runs the gate as `arguments` ask, with nothing printed; NULL when memory ran out before it began. */
static check_run *judge(const cli_arguments *arguments) {
    check_run *run = naula_memory_allocate(sizeof *run);
    if (run == NULL) {
        return NULL;
    }
    memset(run, 0, sizeof *run);
    run->arguments = arguments;
    run->file.size = sizeof run->file;
    run->repository = cli_absolute_path(arguments->repo == NULL ? "." : arguments->repo);
    if (run->repository == NULL) {
        naula_memory_release(run);
        return NULL;
    }
    run_checks(run);
    return run;
}

naula_status check_first_error(const cli_arguments *arguments, int *is_refused, naula_refusal *error) {
    check_run *run = judge(arguments);
    *is_refused = 0;
    naula_status status = run == NULL || run->findings.out_of_memory ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && !*is_refused && index < run->findings.count; index++) {
        const check_finding *finding = &run->findings.items[index];
        *is_refused = finding->level == CHECK_ERROR;
        if (*is_refused) {
            naula_refuse(error, finding->code, finding->fix, "%s", finding->detail);
        }
    }
    if (run != NULL) {
        release_run(run);
        naula_memory_release(run);
    }
    return status;
}

int cli_command_check(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("check", count, values,
                             CLI_ALLOW_REPO | CLI_ALLOW_PREVIOUS | CLI_ALLOW_HOME | CLI_ALLOW_REF | CLI_ALLOW_JSON |
                                 CLI_ALLOW_OFFLINE | CLI_ALLOW_ACCEPT,
                             0, 0, &arguments)) {
        return CLI_USAGE;
    }
    check_run *run = judge(&arguments);
    if (run == NULL) {
        naula_refusal refusal = cli_fresh_refusal();
        return cli_refused(NAULA_OUT_OF_MEMORY, &refusal);
    }
    int exit_code = finish(run);
    release_run(run);
    naula_memory_release(run);
    return exit_code;
}
