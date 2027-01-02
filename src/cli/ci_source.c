#include "ci_source.h"

#include <string.h>

#include "address_update.h"
#include "chain_clone.h"
#include "disk.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "resolve_internal.h"

#define FOLDER_DIGITS 32
#define ATTRIBUTES_FILE "info/attributes"
#define NO_ATTRIBUTES "* -text -eol -ident -filter -working-tree-encoding\n"

/** A checkout at `<cache>/ci/<name>`, locked by the file beside it. */
struct ci_checkout {
    const ci_shared *shared;
    char *below;
    char *folder;
    disk_lock *lock;
};

void ci_source_start(const cli_arguments *arguments, const char *repository, ci_source *source) {
    memset(source, 0, sizeof *source);
    source->arguments = arguments;
    source->repository = repository;
}

static naula_status open_context(ci_source *source, naula_refusal *refusal) {
    if (source->is_open) {
        return NAULA_OK;
    }
    naula_status status = cli_context_open(source->arguments, &source->context, refusal);
    source->is_open = status == NAULA_OK;
    return status;
}

/** Puts the entry of ci.json before what is wrong with it, as an id alone does not tell a person which one it is. */
static void name_entry(const ci_shared *shared, naula_refusal *refusal) {
    const naula_refusal said = *refusal;
    naula_refuse_on_one_line(refusal, said.code, said.fix, "shared.%s: %s", shared->name, said.detail);
}

static naula_dependency dependency_of(const ci_shared *shared) {
    naula_dependency dependency;
    memset(&dependency, 0, sizeof dependency);
    dependency.size = sizeof dependency;
    dependency.reference = shared->reference;
    dependency.commit = shared->commit;
    return dependency;
}

static naula_status refuse_unconfirmable(naula_refusal *refusal) {
    naula_refuse(refusal, "ci-source-unconfirmed", "give one address the number its host has for the repo",
                 "none of its addresses has a number of a host naula knows, so no home can say that the commit is its own");
    return NAULA_REFUSED;
}

static int is_silent(const naula_verdict *verdict) {
    return strcmp(verdict->code, "home-unheard") == 0 && verdict->home.kind == NAULA_HOME_PROVIDER;
}

static naula_status add_name(const naula_place *home, char **names) {
    char *place = naula_place_text(home);
    char *grown = place == NULL      ? NULL
                  : *names == NULL ? cli_format("%s", place)
                                   : cli_format("%s, %s", *names, place);
    naula_memory_release(place);
    naula_memory_release(*names);
    *names = grown;
    return grown == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** The homes of the repo that did not answer, by number, or NULL where every one did. */
static naula_status name_silent(const naula_resolution *resolution, char **names) {
    naula_status status = NAULA_OK;
    int has_unnumbered = 0;
    *names = NULL;
    for (size_t index = 0; status == NAULA_OK && index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        if (is_silent(verdict) && verdict->home.number == 0) {
            has_unnumbered = 1;
        } else if (is_silent(verdict)) {
            status = add_name(&verdict->home, names);
        }
    }
    if (status == NAULA_OK && *names == NULL && has_unnumbered) {
        *names = naula_memory_duplicate_text("a home whose number is not known");
        status = *names == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    return status;
}

/** Whether a number ci.json gives is at an account its repo.json does not state, which no waiting changes. */
static int has_moved_away(const naula_dependency *dependency, const naula_resolution *resolution) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        for (size_t place = 0; place < dependency->reference.at_count; place++) {
            if (strcmp(verdict->code, "number-changed") == 0 &&
                dependency->reference.at[place].kind == NAULA_HOME_PROVIDER &&
                dependency->reference.at[place].number == verdict->home.number) {
                return 1;
            }
        }
    }
    return 0;
}

static void refuse_unserved(const naula_dependency *dependency, const naula_resolution *resolution,
                            naula_refusal *refusal) {
    naula_refuse(refusal, "true-tip-unreadable",
                 has_moved_away(dependency, resolution) ? NAULA_MOVED_BY_HAND_FIX
                                                        : "run again once a home serving the true tip answers",
                 "counts as not asked: %s has no home serving its true tip naula can fetch from in this run",
                 cli_dependency_label(dependency));
}

static naula_status refuse_not_held(const naula_dependency *dependency, const naula_place *asked, const char *silent,
                                    naula_refusal *refusal) {
    char *place = naula_place_text(asked);
    if (place == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_refuse(refusal, "commit-not-on-home",
                 silent == NULL ? "pin a commit that a branch of that home holds"
                                : "pin a commit that a branch of that home holds, or run again once every home answers",
                 "%s: no branch of %s, the first home that serves its true tip, holds %s%s%s",
                 cli_dependency_label(dependency), place, dependency->commit, silent == NULL ? "" : "; not heard: ",
                 silent == NULL ? "" : silent);
    naula_memory_release(place);
    return NAULA_REFUSED;
}

static void note_silent(const naula_dependency *dependency, const char *silent) {
    if (silent != NULL) {
        cli_print_plain_format(stderr, "note: %s of %s did not answer; another home has the commit", silent,
                               cli_dependency_label(dependency));
        fputc('\n', stderr);
    }
}

/**
 * Asks the first serving home alone: a second one may be an account someone took over, and a commit on a side branch of
 * it would be shown by nothing.
 */
static naula_status ask_first_home(cli_context *context, const naula_dependency *dependency,
                                   const naula_resolution *resolution, naula_refusal *refusal) {
    const size_t home = cli_serving_home(resolution);
    char *silent = NULL;
    if (resolution->state != NAULA_CURRENT || home == resolution->home_count ||
        !cli_clone_url_is_allowed(resolution->repositories[home].clone_url)) {
        refuse_unserved(dependency, resolution, refusal);
        return NAULA_UNREACHABLE;
    }
    naula_status status = name_silent(resolution, &silent);
    if (status == NAULA_OK) {
        status = cli_history_check_commit(context->history, resolution->repositories[home].clone_url, dependency->commit,
                                          dependency->reference.id, refusal);
        if (status == NAULA_OK) {
            note_silent(dependency, silent);
        } else if (status == NAULA_REFUSED && strcmp(refusal->code, "commit-not-on-home") == 0) {
            status = refuse_not_held(dependency, &resolution->homes[home], silent, refusal);
        }
    }
    naula_memory_release(silent);
    return status;
}

/** The file, below the cache, that says which home an earlier run confirmed to have this very commit of this very id. */
static char *confirmation_of(const naula_dependency *dependency) {
    char name[FOLDER_DIGITS + 1];
    char *what = cli_format("confirmed %s %s", dependency->reference.id, dependency->commit);
    if (what == NULL) {
        return NULL;
    }
    chain_clone_hash(what, FOLDER_DIGITS, name);
    naula_memory_release(what);
    return cli_format("ci/%s.confirmed", name);
}

/** One that cannot be written costs an offline run its answer, never this one. */
static void keep_confirmation(const cli_context *context, const naula_dependency *dependency, const char *url) {
    unsigned long error = 0;
    naula_refusal unsaid = cli_fresh_refusal();
    char *cache = cli_absolute_path(context->cache_directory);
    char *below = confirmation_of(dependency);
    if (cache != NULL && below != NULL && cli_make_folders_below(cache, "ci", &unsaid) == NAULA_OK) {
        disk_file_replace(cache, below, (const uint8_t *)url, strlen(url), DISK_FOR_NAULA_FILE, &error);
    }
    naula_memory_release(below);
    naula_memory_release(cache);
}

/** NULL where no run confirmed the commit, or what stands there is no url git may be handed. */
static naula_status read_confirmation(const cli_context *context, const naula_dependency *dependency, char **url) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal unsaid = cli_fresh_refusal();
    *url = NULL;
    char *below = confirmation_of(dependency);
    char *path = below == NULL ? NULL : cli_join(context->cache_directory, below);
    naula_memory_release(below);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = cli_read_file(path, &bytes, &length, &unsaid);
    naula_memory_release(path);
    if (status == NAULA_OK && bytes != NULL && length > 0 && memchr(bytes, '\0', length) == NULL) {
        *url = cli_format("%.*s", (int)length, (const char *)bytes);
        status = *url == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_memory_release(bytes);
    if (*url != NULL && !cli_clone_url_is_allowed(*url)) {
        naula_memory_release(*url);
        *url = NULL;
    }
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/** Offline no home says anything new, so only what one confirmed before counts, and the commit is judged once more. */
static naula_status recall_home(cli_context *context, const naula_dependency *dependency, char **url,
                                naula_refusal *refusal) {
    naula_status status = read_confirmation(context, dependency, url);
    if (status == NAULA_OK && *url == NULL) {
        naula_refuse(refusal, "offline", "run naula ci check once while online",
                     "offline, and no earlier run confirmed that a home has %s", dependency->commit);
        return NAULA_UNREACHABLE;
    }
    if (status == NAULA_OK) {
        status = cli_history_check_commit(context->history, *url, dependency->commit, dependency->reference.id, refusal);
    }
    return status;
}

/** The url of the confirmed home that has the commit; the pin is not trusted to say which homes the repo has. */
static naula_status find_home(cli_context *context, const naula_dependency *dependency, char **url,
                              naula_refusal *refusal) {
    naula_resolution resolution;
    if (!address_update_is_confirmable(context, &dependency->reference)) {
        return refuse_unconfirmable(refusal);
    }
    if (context->arguments->offline) {
        return recall_home(context, dependency, url, refusal);
    }
    naula_status status = cli_resolve(context, &dependency->reference, &resolution, refusal);
    if (status == NAULA_OK) {
        status = ask_first_home(context, dependency, &resolution, refusal);
    }
    if (status == NAULA_OK) {
        *url = naula_memory_duplicate_text(cli_serving_repository(&resolution)->clone_url);
        status = *url == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else if (status != NAULA_OUT_OF_MEMORY) {
        cli_print_public_verdicts(&resolution);
    }
    naula_resolution_release(&resolution);
    return status;
}

/** The bare repo that holds the workflow's commit, confirmed to be of the repo its id names. */
static naula_status locate(ci_source *source, const ci_shared *shared, const char **bare, naula_refusal *refusal) {
    char branches[CLI_HELD_BRANCHES_SIZE];
    char *url = NULL;
    const naula_dependency dependency = dependency_of(shared);
    naula_status status = open_context(source, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = find_home(&source->context, &dependency, &url, refusal);
    if (status == NAULA_OK) {
        status = cli_history_held(source->context.history, url, shared->commit, bare, branches, refusal);
    }
    if (status == NAULA_OK && !source->arguments->offline) {
        keep_confirmation(&source->context, &dependency, url);
    }
    if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
        name_entry(shared, refusal);
        cli_print_questions(&source->context);
    }
    naula_memory_release(url);
    return status;
}

static naula_status read_file(void *context, const ci_shared *shared, uint8_t **bytes, size_t *length,
                              naula_refusal *refusal) {
    const char *bare = NULL;
    naula_status status = locate(context, shared, &bare, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *object = cli_format("%s:%s", shared->commit, shared->path);
    if (object == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    status = naula_git_run(bare, arguments, NULL, 0, &result, refusal);
    naula_memory_release(object);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        naula_refuse_on_one_line(refusal, "ci-shared-missing", "name the path of a file that commit holds",
                                 "the repo of the shared workflow %s holds no %.300s at %.12s", shared->name, shared->path,
                                 shared->commit);
        status = NAULA_REFUSED;
    } else {
        *bytes = (uint8_t *)result.output;
        *length = result.output_length;
        result.output = NULL;
    }
    naula_run_result_release(&result);
    return status;
}

ci_shared_reader ci_source_reader(ci_source *source) {
    ci_shared_reader reader = {read_file, source};
    return reader;
}

static naula_status refuse_folder(const ci_checkout *checkout, unsigned long error, naula_refusal *refusal) {
    char why[256];
    disk_error_text(error, why, sizeof why);
    naula_refuse_on_one_line(refusal, "ci-no-source-folder", "check the cache folder can be written and nothing in it is still running",
                             "cannot prepare %s: %s", checkout->folder, why);
    return NAULA_REFUSED;
}

static naula_status lock_checkout(const char *cache, const ci_checkout *checkout, disk_lock **lock,
                                  naula_refusal *refusal) {
    unsigned long error = 0;
    int busy = 0;
    char *file = cli_format("%s.lock", checkout->below);
    naula_status status = file == NULL ? NAULA_OUT_OF_MEMORY : disk_lock_try(cache, file, &busy, lock, &error);
    naula_memory_release(file);
    if (status == NAULA_REFUSED && busy) {
        naula_refuse_on_one_line(refusal, "ci-busy", "wait until that run has ended",
                                 "another naula ci run in this repo uses the shared workflow %s", checkout->shared->name);
        return status;
    }
    return status == NAULA_REFUSED ? refuse_folder(checkout, error, refusal) : status;
}

static naula_status remove_checkout(const char *cache, const ci_checkout *checkout, unsigned long *error) {
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    return cli_exists(checkout->folder) ? disk_tree_remove(cache, checkout->below, &reason, error) : NAULA_OK;
}

/** What an ended run left is removed first; the lock says that run has ended. */
static naula_status make_folder(const char *cache, const ci_checkout *checkout, naula_refusal *refusal) {
    unsigned long error = 0;
    naula_status status = remove_checkout(cache, checkout, &error);
    if (status == NAULA_OK) {
        status = disk_folder_make(cache, checkout->below, DISK_FOR_NAULA_FILE, &error);
    }
    return status == NAULA_REFUSED ? refuse_folder(checkout, error, refusal) : status;
}

static naula_status run_git(const char *bare, const char *const *arguments, const char *index, naula_refusal *refusal) {
    const char *variables[] = {index, NULL};
    naula_run_result result;
    naula_status status = naula_git_run_with_variables(bare, arguments, variables, NULL, 0, NULL, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

static int has_attributes_off(const char *bare) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal unsaid = cli_fresh_refusal();
    char *path = cli_join(bare, ATTRIBUTES_FILE);
    int is_off = path != NULL && cli_read_file(path, &bytes, &length, &unsaid) == NAULA_OK && bytes != NULL &&
                 length == strlen(NO_ATTRIBUTES) && memcmp(bytes, NO_ATTRIBUTES, length) == 0;
    naula_memory_release(bytes);
    naula_memory_release(path);
    return is_off;
}

/**
 * Has git write every file as the commit holds it: this file goes before the .gitattributes of the repo, which would turn
 * line ends and start a filter this machine has. Two runs may write it at once, so what counts is what stands there after.
 */
static naula_status switch_attributes_off(const char *bare, naula_refusal *refusal) {
    unsigned long error = 0;
    if (has_attributes_off(bare)) {
        return NAULA_OK;
    }
    naula_status status = cli_make_folders_below(bare, "info", refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = disk_file_replace(bare, ATTRIBUTES_FILE, (const uint8_t *)NO_ATTRIBUTES, strlen(NO_ATTRIBUTES),
                               DISK_FOR_NAULA_FILE, &error);
    if (status == NAULA_REFUSED && !has_attributes_off(bare)) {
        char why[256];
        disk_error_text(error, why, sizeof why);
        naula_refuse_on_one_line(refusal, "ci-no-source-folder", "check the cache folder can be written",
                                 "cannot write %s/%s: %s", bare, ATTRIBUTES_FILE, why);
        return NAULA_REFUSED;
    }
    return status == NAULA_REFUSED ? NAULA_OK : status;
}

static naula_status fill_folder(const char *bare, const ci_checkout *checkout, naula_refusal *refusal) {
    char *index = cli_format("GIT_INDEX_FILE=%s.index", checkout->folder);
    char *tree = cli_format("--work-tree=%s", checkout->folder);
    const char *read[] = {"read-tree", checkout->shared->commit, NULL};
    const char *write[] = {"-c", "core.bare=false", "-c", "core.autocrlf=false", "-c", "core.longpaths=true", "--git-dir=.",
                           tree, "checkout-index", "--all", NULL};
    naula_status status =
        index == NULL || tree == NULL ? NAULA_OUT_OF_MEMORY : switch_attributes_off(bare, refusal);
    if (status == NAULA_OK) {
        status = run_git(bare, read, index, refusal);
    }
    if (status == NAULA_OK) {
        status = run_git(bare, write, index, refusal);
    }
    naula_memory_release(index);
    naula_memory_release(tree);
    return status;
}

/** One folder for each repo that runs jobs, so two of them share no build and wait for none. */
static naula_status name_checkout(const ci_source *source, const char *cache, ci_checkout *checkout) {
    char name[FOLDER_DIGITS + 1];
    char *what = cli_format("%s %s %s", source->repository, checkout->shared->reference.id, checkout->shared->commit);
    if (what == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    chain_clone_hash(what, FOLDER_DIGITS, name);
    naula_memory_release(what);
    checkout->below = cli_format("ci/%s", name);
    checkout->folder = checkout->below == NULL ? NULL : cli_join(cache, checkout->below);
    return checkout->folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status make_checkout(ci_source *source, ci_checkout *checkout, naula_refusal *refusal) {
    const char *bare = NULL;
    naula_status status = locate(source, checkout->shared, &bare, refusal);
    char *cache = status == NAULA_OK ? cli_absolute_path(source->context.cache_directory) : NULL;
    if (status == NAULA_OK) {
        status = cache == NULL ? NAULA_OUT_OF_MEMORY : name_checkout(source, cache, checkout);
    }
    if (status == NAULA_OK) {
        status = cli_make_folders_below(cache, "ci", refusal);
    }
    if (status == NAULA_OK) {
        status = lock_checkout(cache, checkout, &checkout->lock, refusal);
    }
    if (status == NAULA_OK) {
        status = make_folder(cache, checkout, refusal);
    }
    if (status == NAULA_OK) {
        status = fill_folder(bare, checkout, refusal);
    }
    naula_memory_release(cache);
    return status;
}

/** Two entries of ci.json may name one commit, as a job and the check it marks do; they share its folder and its lock. */
static int is_same_commit(const ci_shared *left, const ci_shared *right) {
    return strcmp(left->reference.id, right->reference.id) == 0 && strcmp(left->commit, right->commit) == 0;
}

naula_status ci_source_folder(ci_source *source, const ci_shared *shared, const char **folder, naula_refusal *refusal) {
    for (size_t index = 0; index < source->checkout_count; index++) {
        if (is_same_commit(source->checkouts[index].shared, shared)) {
            *folder = source->checkouts[index].folder;
            return NAULA_OK;
        }
    }
    ci_checkout *grown =
        naula_memory_reallocate(source->checkouts, (source->checkout_count + 1) * sizeof *source->checkouts);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    source->checkouts = grown;
    ci_checkout *checkout = &grown[source->checkout_count++];
    memset(checkout, 0, sizeof *checkout);
    checkout->shared = shared;
    naula_status status = make_checkout(source, checkout, refusal);
    *folder = checkout->folder;
    return status;
}

/** A folder something still holds open stays until the next run, which removes it before it starts. */
static void end_checkout(const char *cache, ci_checkout *checkout) {
    unsigned long error = 0;
    if (checkout->lock != NULL) {
        char *index = cli_format("%s.index", checkout->below);
        remove_checkout(cache, checkout, &error);
        if (index != NULL) {
            disk_file_remove(cache, index, DISK_FOR_NAULA_FILE, &error);
        }
        naula_memory_release(index);
    }
    disk_lock_release(checkout->lock);
    naula_memory_release(checkout->below);
    naula_memory_release(checkout->folder);
}

void ci_source_end(ci_source *source) {
    for (size_t index = 0; index < source->checkout_count; index++) {
        end_checkout(source->context.cache_directory, &source->checkouts[index]);
    }
    naula_memory_release(source->checkouts);
    if (source->is_open) {
        cli_context_close(&source->context);
    }
    memset(source, 0, sizeof *source);
}
