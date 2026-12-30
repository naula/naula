#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "address_pin.h"
#include "cli.h"
#include "disk.h"
#include "naula/memory.h"
#include "nested.h"

/**
 * One dependency to check out: where, from which url, at which commit, and whether it is already there. `label` names
 * it in a message: its id, else its url.
 */
typedef struct sibling {
    const naula_dependency *dependency;
    const char *repository;
    const char *label;
    char *relative;
    char *path;
    char *url;
    size_t depth;
    int kept;
} sibling;

/** An item made for a nested dependency points at its entry in a file `nested` holds. */
typedef struct siblings_run {
    char *repository;
    naula_repo_file file;
    sibling *items;
    size_t count;
    nested_files nested;
} siblings_run;

static size_t depth_of(const char *path) {
    size_t depth = 0;
    for (const char *at = path; *at != '\0'; at++) {
        depth += *at == '/';
    }
    return depth;
}

/** Paths compared ignoring ASCII case on every system, since a repo checked out on Windows or macOS folds them. */
static int compare_paths(const char *left, const char *right) {
    for (;; left++, right++) {
        int first = tolower((unsigned char)*left);
        int second = tolower((unsigned char)*right);
        if (first != second || first == '\0') {
            return first - second;
        }
    }
}

static int by_depth(const void *left, const void *right) {
    const sibling *first = left;
    const sibling *second = right;
    if (first->depth != second->depth) {
        return first->depth < second->depth ? -1 : 1;
    }
    return compare_paths(first->relative, second->relative);
}

static naula_status read_file(siblings_run *run, int *adopted, naula_refusal *refusal) {
    char *path = cli_join(run->repository, "repo.json");
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = cli_read_file(path, &bytes, &length, refusal);
    naula_memory_release(path);
    *adopted = status != NAULA_NOT_FOUND;
    if (status == NAULA_OK) {
        run->file.size = sizeof run->file;
        status = naula_repo_file_parse(bytes, length, &run->file, refusal);
    }
    naula_memory_release(bytes);
    return status == NAULA_NOT_FOUND ? NAULA_OK : status;
}

static int is_checked_out(const char *path, const char *commit) {
    const char *arguments[] = {"rev-parse", "--verify", "--quiet", "HEAD", NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    if (!cli_is_folder(path) || cli_git(path, arguments, &result, &ignored) != NAULA_OK) {
        return 0;
    }
    result.output[strcspn(result.output, "\r\n")] = '\0';
    int is_same = strcmp(result.output, commit) == 0;
    naula_run_result_release(&result);
    return is_same;
}

/** A checkout at the pinned commit is kept; anything else at its path is refused. */
static naula_status judge_existing(sibling *item, naula_refusal *refusal) {
    if (!cli_exists(item->path)) {
        return NAULA_OK;
    }
    item->kept = is_checked_out(item->path, item->dependency->commit);
    if (!item->kept) {
        naula_refuse(refusal, "sibling-occupied", "move what is there away, or check the repo out afresh",
                     "%s already holds something other than %s at %s", item->relative, item->label,
                     item->dependency->commit);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static const char *const IMPORT_NAME_UNKNOWN_FIX =
    "write the dependency's path, siblings/<its import name>, in its entry, as naula adopt does for a pin made before "
    "the dependency adopted";

static naula_status refuse_unknown_name(const sibling *item, const char *why, naula_refusal *refusal) {
    naula_refuse(refusal, "import-name-unknown", IMPORT_NAME_UNKNOWN_FIX,
                 "%s states no path, and %s, so naula does not know where to check it out", item->label, why);
    return NAULA_REFUSED;
}

static int set_relative(sibling *item, const char *name);

/** `siblings/<importName>`, the import name the dependency's own repo.json gives at the pinned commit. */
static naula_status name_from_commit(cli_context *context, sibling *item, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status =
        cli_history_file_at(context->history, item->url, item->dependency->commit, &bytes, &length, refusal);
    if (status == NAULA_REFUSED && strcmp(refusal->code, "missing_file_or_ref") == 0) {
        return refuse_unknown_name(item, "its commit carries no repo.json", refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    naula_repo_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    naula_refusal parsed = cli_fresh_refusal();
    status = naula_repo_file_parse_past(bytes, length, &file, &parsed);
    naula_memory_release(bytes);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        return refuse_unknown_name(item, "its repo.json at its commit is not one naula reads", refusal);
    }
    int made = set_relative(item, naula_repo_file_import_name(&file));
    naula_repo_file_release(&file);
    return made ? NAULA_OK : NAULA_OUT_OF_MEMORY;
}

static int set_relative(sibling *item, const char *name) {
    item->relative = cli_format("siblings/%s", name);
    item->path = item->relative == NULL ? NULL : cli_join(item->repository, item->relative);
    item->depth = item->relative == NULL ? 0 : depth_of(item->relative);
    return item->path != NULL;
}

/** The import name `checkout`'s own repo.json gives at `commit`, read from the checkout; NULL where it gives none. */
static char *local_import_name(const char *checkout, const char *commit) {
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    char *object = is_checked_out(checkout, commit) ? cli_format("%s:repo.json", commit) : NULL;
    const char *show[] = {"show", object, NULL};
    if (object == NULL || cli_git(checkout, show, &result, &ignored) != NAULA_OK) {
        naula_memory_release(object);
        return NULL;
    }
    naula_memory_release(object);
    naula_repo_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    char *name = NULL;
    if (naula_repo_file_parse_past((const uint8_t *)result.output, strlen(result.output), &file, &ignored) == NAULA_OK) {
        name = naula_memory_duplicate_text(naula_repo_file_import_name(&file));
        naula_repo_file_release(&file);
    }
    naula_run_result_release(&result);
    return name;
}

/**
 * A dependency stating no `path` that is already checked out at its pinned commit, in the folder its own file there
 * names, is found on disk, so siblings reaches no home for it.
 */
static naula_status find_checked_out(sibling *item) {
    char *folder = cli_join(item->repository, "siblings");
    char **names = NULL;
    size_t count = 0;
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : cli_folder_names(folder, &names, &count);
    for (size_t index = 0; status == NAULA_OK && item->relative == NULL && index < count; index++) {
        char *checkout = cli_join(folder, names[index]);
        char *name = checkout == NULL ? NULL : local_import_name(checkout, item->dependency->commit);
        if (name != NULL && strcmp(name, names[index]) == 0 && !set_relative(item, name)) {
            status = NAULA_OUT_OF_MEMORY;
        }
        naula_memory_release(name);
        naula_memory_release(checkout);
    }
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(names[index]);
    }
    naula_memory_release(names);
    naula_memory_release(folder);
    return status;
}

static naula_status locate_by_url(cli_context *context, sibling *item, naula_refusal *refusal) {
    const naula_dependency *dependency = item->dependency;
    if (item->relative == NULL) {
        return refuse_unknown_name(item, "a dependency named by url has no home naula reads its file from", refusal);
    }
    if (!cli_clone_url_is_allowed(dependency->reference.url)) {
        naula_refuse(refusal, "clone-url-refused", "name the dependency by its id and at",
                     "%s is named by %s, which naula does not hand to git", item->label, dependency->reference.url);
        return NAULA_REFUSED;
    }
    naula_status status =
        cli_history_check_commit(context->history, dependency->reference.url, dependency->commit, NULL, refusal);
    if (status != NAULA_OK) {
        cli_refusal_name(refusal, dependency);
        return status;
    }
    fprintf(stdout, "warning url-dependency: %s is checked out by url, unconfirmed\n", item->label);
    item->url = naula_memory_duplicate_text(dependency->reference.url);
    return item->url == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status locate(cli_context *context, sibling *item, naula_refusal *refusal) {
    if (item->dependency->reference.url != NULL) {
        return locate_by_url(context, item, refusal);
    }
    naula_status status = address_pin_locate(context, item->dependency, &item->url, refusal);
    return status == NAULA_OK && item->relative == NULL ? name_from_commit(context, item, refusal) : status;
}

static naula_status start_item(siblings_run *run, const naula_dependency *dependency, sibling **started) {
    sibling *grown = naula_memory_reallocate(run->items, (run->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    run->items = grown;
    sibling *item = &grown[run->count++];
    memset(item, 0, sizeof *item);
    item->dependency = dependency;
    item->repository = run->repository;
    item->label = dependency->reference.id != NULL ? dependency->reference.id : dependency->reference.url;
    *started = item;
    return NAULA_OK;
}

static naula_status place_item(sibling *item, char *relative) {
    item->relative = relative;
    item->path = relative == NULL ? NULL : cli_join(item->repository, relative);
    item->depth = relative == NULL ? 0 : depth_of(relative);
    return item->path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Each dependency with its `path`; one without waits for its own file to name it, read when it is located. */
static naula_status prepare(siblings_run *run) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->file.dependency_count; index++) {
        sibling *item = NULL;
        status = start_item(run, &run->file.dependencies[index], &item);
        if (status == NAULA_OK && item->dependency->path != NULL) {
            status = place_item(item, naula_memory_duplicate_text(item->dependency->path));
        }
    }
    return status;
}

static naula_status order(siblings_run *run, naula_refusal *refusal) {
    qsort(run->items, run->count, sizeof *run->items, by_depth);
    for (size_t index = 1; index < run->count; index++) {
        if (compare_paths(run->items[index].relative, run->items[index - 1].relative) == 0) {
            naula_refuse(refusal, "sibling-path-repeated", "give each dependency a path of its own",
                         "two dependencies check out into %s", run->items[index].relative);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static naula_status locate_item(siblings_run *run, cli_context *context, sibling *item, naula_refusal *refusal) {
    naula_status status = item->relative == NULL ? find_checked_out(item) : NAULA_OK;
    int located = status == NAULA_OK && item->relative == NULL;
    if (located) {
        status = locate(context, item, refusal);
    }
    if (status == NAULA_OK) {
        status = cli_refuse_links_below(run->repository, item->relative, refusal);
    }
    if (status == NAULA_OK) {
        status = judge_existing(item, refusal);
    }
    if (status == NAULA_OK && !item->kept && !located) {
        status = locate(context, item, refusal);
    }
    return status;
}

/** Adds an item for each nested dependency of the one that goes to `relative`. */
static naula_status add_nested(siblings_run *run, cli_context *context, const naula_dependency *dependency,
                               const char *relative, naula_refusal *refusal) {
    size_t count = 0;
    char *const *names = naula_dependency_nested(dependency, &count);
    char *checkout = cli_join(run->repository, relative);
    naula_status status = checkout == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        const naula_dependency *found = NULL;
        char *place = NULL;
        sibling *item = NULL;
        status = nested_find(context, &run->nested, dependency, checkout, names[index], &found, &place, refusal);
        if (status == NAULA_OK) {
            status = start_item(run, found, &item);
        }
        if (status == NAULA_OK) {
            status = place_item(item, cli_join(relative, place));
        }
        naula_memory_release(place);
    }
    naula_memory_release(checkout);
    return status;
}

/** A dependency with no `path` is located first, since only its file at the pinned commit says where it goes. */
static naula_status locate_all(siblings_run *run, cli_context *context, naula_refusal *refusal) {
    size_t direct = run->count;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < direct; index++) {
        status = locate_item(run, context, &run->items[index], refusal);
        if (status == NAULA_OK) {
            char *relative = naula_memory_duplicate_text(run->items[index].relative);
            status = relative == NULL ? NAULA_OUT_OF_MEMORY
                                      : add_nested(run, context, run->items[index].dependency, relative, refusal);
            naula_memory_release(relative);
        }
    }
    for (size_t index = direct; status == NAULA_OK && index < run->count; index++) {
        status = locate_item(run, context, &run->items[index], refusal);
    }
    return status == NAULA_OK ? order(run, refusal) : status;
}

static naula_status run_git(const char *folder, const char *const *arguments, naula_refusal *refusal) {
    naula_run_result result;
    naula_status status = cli_git(folder, arguments, &result, refusal);
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    return status;
}

/** Fills the sibling's folder from `held`, whose own branches stand under `branches`, with `origin` at its url. */
static naula_status fill_checkout(const sibling *item, const char *held, const char *branches, naula_refusal *refusal) {
    const char *commit = item->dependency->commit;
    char refspec[CLI_HELD_BRANCHES_SIZE * 2];
    snprintf(refspec, sizeof refspec, "+%s*:refs/remotes/origin/*", branches);
    const char *format = strlen(commit) == 64 ? "--object-format=sha256" : "--";
    const char *const steps[][12] = {
        {"init", "--quiet", format, item->path, NULL},
        {"remote", "add", "origin", item->url, NULL},
        {"-c", "gc.auto=0", "-c", "maintenance.auto=false", "fetch", "--quiet", "--no-tags", "--end-of-options", held, refspec,
         NULL},
        {"checkout", "--quiet", "--detach", commit, NULL}};
    naula_status status = NAULA_OK;
    for (size_t step = 0; status == NAULA_OK && step < sizeof steps / sizeof steps[0]; step++) {
        status = run_git(step == 0 ? NULL : item->path, steps[step], refusal);
    }
    return status;
}

static naula_status refuse_other_commit(const sibling *item, naula_refusal *refusal) {
    naula_refuse(refusal, "checkout-differs", "run it again, and look at the address if it says so again",
                 "%s was checked out at another commit than %s, so it was taken away", item->relative,
                 item->dependency->commit);
    return NAULA_REFUSED;
}

static void take_away(const char *repository, const sibling *item) {
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    if (cli_exists(item->path) && disk_tree_remove(repository, item->relative, &reason, &error) != NAULA_OK) {
        cli_print_plain_format(stderr, "note: %s is left unfinished; remove it before you run this again", item->relative);
        fputc('\n', stderr);
    }
}

/** Refuses a folder that holds anything, as one a dependency's own files brought along; an empty one is a submodule's. */
static naula_status clear_place(const char *repository, const sibling *item, naula_refusal *refusal) {
    unsigned long error = 0;
    if (!cli_exists(item->path) ||
        disk_folder_remove(repository, item->relative, DISK_FOR_PLAN_STEP, &error) == NAULA_OK) {
        return NAULA_OK;
    }
    naula_refuse(refusal, "sibling-occupied", "move what is there away, or give the dependency another path",
                 "%s holds files of its own, so nothing was checked out there", item->relative);
    return NAULA_REFUSED;
}

#if defined(NAULA_TEST_HOOKS)
/** NAULA_TEST_SIBLING_MADE_FIRST=<folder> makes that folder, with a file, as another program does in between. */
static void make_first_for_test(void) {
    char *folder = cli_environment("NAULA_TEST_SIBLING_MADE_FIRST");
    char *file = folder == NULL ? NULL : cli_join(folder, "repo.json");
    naula_refusal ignored = cli_fresh_refusal();
    FILE *written = file != NULL && cli_make_folders(folder, &ignored) == NAULA_OK ? fopen(file, "wb") : NULL;
    if (written != NULL) {
        fputs("another program's\n", written);
        fclose(written);
    }
    naula_memory_release(file);
    naula_memory_release(folder);
}
#else
static void make_first_for_test(void) {
}
#endif

/** Makes the folder itself, never taking one another program made since, so that taking it away removes only its own. */
static naula_status make_place(const char *repository, const sibling *item, naula_refusal *refusal) {
    const char *slash = strrchr(item->relative, '/');
    char *parent = cli_format("%.*s", slash == NULL ? 0 : (int)(slash - item->relative), item->relative);
    unsigned long error = 0;
    naula_status status = parent == NULL ? NAULA_OUT_OF_MEMORY : cli_make_folders_below(repository, parent, refusal);
    naula_memory_release(parent);
    if (status != NAULA_OK) {
        return status;
    }
    make_first_for_test();
    status = disk_folder_make(repository, item->relative, DISK_FOR_PLAN_STEP, &error);
    if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    char why[256];
    disk_error_text(error, why, sizeof why);
    naula_refuse(refusal, "sibling-occupied", "run it again, or move what is there away",
                 "%s could not be made anew, so nothing was checked out there: %s", item->relative, why);
    return NAULA_REFUSED;
}

/** @implNote From what the run fetched and checked, never from the address again, which may answer another repo by now. */
static naula_status check_out(cli_context *context, const char *repository, const sibling *item, naula_refusal *refusal) {
    const char *held = NULL;
    char branches[CLI_HELD_BRANCHES_SIZE];
    naula_status status = cli_refuse_links_below(repository, item->relative, refusal);
    if (status == NAULA_OK) {
        status = clear_place(repository, item, refusal);
    }
    if (status == NAULA_OK) {
        status = cli_history_held(context->history, item->url, item->dependency->commit, &held, branches, refusal);
    }
    if (status == NAULA_OK) {
        status = make_place(repository, item, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    status = fill_checkout(item, held, branches, refusal);
    if (status == NAULA_OK && !is_checked_out(item->path, item->dependency->commit)) {
        status = refuse_other_commit(item, refusal);
    }
    if (status != NAULA_OK) {
        take_away(repository, item);
        return status;
    }
    printf("clone %s %s\n", item->relative, item->dependency->commit);
    return NAULA_OK;
}

static void release_run(siblings_run *run) {
    for (size_t index = 0; index < run->count; index++) {
        naula_memory_release(run->items[index].relative);
        naula_memory_release(run->items[index].path);
        naula_memory_release(run->items[index].url);
    }
    naula_memory_release(run->items);
    nested_files_release(&run->nested);
    naula_repo_file_release(&run->file);
    naula_memory_release(run->repository);
}

/** Every dependency is resolved and its commit checked before the first clone, so a refusal writes nothing. */
static naula_status run_siblings(siblings_run *run, const cli_arguments *arguments, naula_refusal *refusal) {
    int adopted = 0;
    naula_status status = read_file(run, &adopted, refusal);
    if (status != NAULA_OK || !adopted || run->file.dependency_count == 0) {
        if (status == NAULA_OK) {
            printf("note: %s\n", adopted ? "the repo has no dependencies" : "the repo has no repo.json, so nothing to check out");
        }
        return status;
    }
    status = prepare(run);
    if (status != NAULA_OK) {
        return status;
    }
    cli_context context;
    status = cli_context_open(arguments, &context, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    cli_history_fetch_whole(context.history);
    status = locate_all(run, &context, refusal);
    if (status != NAULA_OK) {
        cli_print_questions(&context);
    }
    for (size_t index = 0; status == NAULA_OK && index < run->count; index++) {
        if (run->items[index].kept) {
            printf("kept %s %s\n", run->items[index].relative, run->items[index].dependency->commit);
        } else {
            status = check_out(&context, run->repository, &run->items[index], refusal);
        }
    }
    cli_context_close(&context);
    return status;
}

int cli_command_siblings(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("siblings", count, values, CLI_ALLOW_REPO | CLI_ALLOW_OFFLINE | CLI_ALLOW_ACCEPT, 0, 0,
                             &arguments)) {
        return CLI_USAGE;
    }
    siblings_run run;
    memset(&run, 0, sizeof run);
    naula_refusal refusal = cli_fresh_refusal();
    run.repository = cli_absolute_path(arguments.repo == NULL ? "." : arguments.repo);
    naula_status status = run.repository == NULL ? NAULA_OUT_OF_MEMORY : run_siblings(&run, &arguments, &refusal);
    release_run(&run);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
