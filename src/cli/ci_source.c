#include "ci_source.h"

#include <string.h>

#include "address_pin.h"
#include "address_update.h"
#include "chain_clone.h"
#include "disk.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "pin_confirm.h"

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

/** What ci.json pins is run, so a home that does not answer refuses where one of repo.json is only warned of. */
static naula_status find_holder(cli_context *context, const naula_dependency *dependency, const naula_resolution *resolution,
                                const naula_repository **holder, naula_refusal *refusal) {
    naula_refusal why = cli_fresh_refusal();
    naula_status status = pin_find_holder(context, dependency, resolution, holder, &why);
    if (status == NAULA_UNREACHABLE) {
        naula_refuse(refusal, "true-tip-unreadable", "run again once a home serving the true tip answers",
                     "counts as not asked: %s", why.detail);
    } else if (status != NAULA_OK) {
        *refusal = why;
    }
    return status;
}

/** The url of a confirmed home that has the commit on a branch; no address of `at` is taken at its word. */
static naula_status find_home(cli_context *context, const naula_dependency *dependency, char **url,
                              naula_refusal *refusal) {
    naula_resolution resolution;
    const naula_repository *holder = NULL;
    if (!address_update_is_confirmable(context, &dependency->reference)) {
        return refuse_unconfirmable(refusal);
    }
    naula_status status = cli_resolve_trusting(context, &dependency->reference, dependency->commit, &resolution, refusal);
    if (status == NAULA_OK) {
        status = find_holder(context, dependency, &resolution, &holder, refusal);
    }
    if (status == NAULA_OK) {
        *url = naula_memory_duplicate_text(holder->clone_url);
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

naula_status ci_source_folder(ci_source *source, const ci_shared *shared, const char **folder, naula_refusal *refusal) {
    for (size_t index = 0; index < source->checkout_count; index++) {
        if (source->checkouts[index].shared == shared) {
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
