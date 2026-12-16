#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "naula/memory.h"
#include "nested.h"

/** One dependency the file lists, with where it is checked out and what the run does with it. */
typedef struct update_item {
    char *place;
    int is_chosen;
    int is_dropped;
} update_item;

typedef struct update_run {
    const cli_arguments *arguments;
    cli_context context;
    naula_repo_file file;
    update_item *items;
    nested_files nested;
    int is_changed;
} update_run;

static const char *folder_of(const char *place) {
    const char *slash = strrchr(place, '/');
    return slash == NULL ? place : slash + 1;
}

/** The line's subject: the folder a dependency goes by, or its id where no place is known. */
static const char *title(const update_run *run, size_t index) {
    const char *place = run->items[index].place;
    return place == NULL ? cli_dependency_label(&run->file.dependencies[index]) : folder_of(place);
}

/**
 * Where a dependency without a `path` is checked out, from its file at the commit pinned now. One whose file gives no name
 * is left without a place, and is then named by its id alone.
 */
static naula_status find_place(update_run *run, size_t index) {
    const naula_dependency *dependency = &run->file.dependencies[index];
    naula_refusal ignored = cli_fresh_refusal();
    char *name = NULL;
    naula_status status = NAULA_OK;
    if (dependency->path != NULL) {
        run->items[index].place = naula_memory_duplicate_text(dependency->path);
        return run->items[index].place == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    status = nested_import_name(&run->context, &run->nested, dependency, &name, &ignored);
    if (status == NAULA_OK) {
        run->items[index].place = cli_format("siblings/%s", name);
        status = run->items[index].place == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_memory_release(name);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static int is_named(const update_run *run, size_t index, const char *name) {
    const char *place = run->items[index].place;
    const char *id = run->file.dependencies[index].reference.id;
    return (id != NULL && strcmp(id, name) == 0) ||
           (place != NULL && (strcmp(place, name) == 0 || strcmp(folder_of(place), name) == 0));
}

/** Marks what the arguments name, each exactly one dependency the file states itself; every one where they name none. */
static naula_status choose(update_run *run, naula_refusal *refusal) {
    const cli_arguments *arguments = run->arguments;
    for (size_t index = 0; arguments->positional_count == 0 && index < run->file.dependency_count; index++) {
        run->items[index].is_chosen = !nested_is_copied(&run->file.dependencies[index]);
    }
    for (size_t given = 0; given < arguments->positional_count; given++) {
        size_t found = 0;
        for (size_t index = 0; index < run->file.dependency_count; index++) {
            if (!nested_is_copied(&run->file.dependencies[index]) && is_named(run, index, arguments->positional[given])) {
                run->items[index].is_chosen = 1;
                found++;
            }
        }
        if (found != 1) {
            naula_refuse(refusal, found == 0 ? "dependency-unknown" : "dependency-ambiguous",
                         "name it by the folder it is checked out in, or by its id", "the repo lists %s dependency %s",
                         found == 0 ? "no" : "more than one", arguments->positional[given]);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static int names_home(const naula_reference *reference, const naula_place *home) {
    char *wanted = naula_place_text(home);
    int is_there = 0;
    for (size_t index = 0; wanted != NULL && !is_there && index < reference->at_count; index++) {
        char *each = naula_place_text(&reference->at[index]);
        is_there = each != NULL && strcmp(each, wanted) == 0;
        naula_memory_release(each);
    }
    naula_memory_release(wanted);
    return is_there;
}

/** Makes `at` every admitted home once it lacks one, so one that holds them all stays as it is written. */
static naula_status widen(naula_dependency *dependency, const naula_resolution *resolution, int *is_wider) {
    for (size_t home = 0; home < resolution->home_count; home++) {
        *is_wider |= !names_home(&dependency->reference, &resolution->homes[home]);
    }
    if (!*is_wider) {
        return NAULA_OK;
    }
    naula_reference whole;
    memset(&whole, 0, sizeof whole);
    whole.size = sizeof whole;
    whole.at = resolution->homes;
    whole.at_count = resolution->home_count;
    naula_reference copied;
    naula_status status = cli_reference_copy(&whole, &copied);
    if (status != NAULA_OK) {
        return status;
    }
    char *id = dependency->reference.id;
    dependency->reference.id = NULL;
    cli_reference_release(&dependency->reference);
    dependency->reference = copied;
    dependency->reference.id = id;
    return NAULA_OK;
}

/** The admitted home that serves the true tip and holds the pin too; the pin is then an ancestor of that tip. */
static naula_status count_ahead(update_run *run, const naula_dependency *dependency, const naula_resolution *resolution,
                                int *is_ahead, size_t *count, naula_refusal *refusal) {
    const naula_place *home = &resolution->homes[cli_serving_home(resolution)];
    return cli_history_count(run->context.history, home, dependency->commit, resolution->true_tip, is_ahead, count, refusal);
}

static void leave(const update_run *run, size_t index, const char *why) {
    printf("left %s: %s\n", title(run, index), why);
}

static naula_status move(update_run *run, size_t index, const naula_resolution *resolution, naula_refusal *refusal) {
    naula_dependency *dependency = &run->file.dependencies[index];
    int is_named_one = run->arguments->positional_count > 0;
    int is_ahead = 0;
    int is_wider = 0;
    size_t count = 0;
    naula_status status = count_ahead(run, dependency, resolution, &is_ahead, &count, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (!is_ahead) {
        leave(run, index, "its development branch does not hold the commit pinned now, so it would move back or aside");
        return NAULA_OK;
    }
    if (count > 0 && resolution->file.name == NULL && !is_named_one) {
        printf("left %s: %zu commit%s behind, and not on naula, so it moves only when it is named\n", title(run, index), count,
               count == 1 ? "" : "s");
        return NAULA_OK;
    }
    status = widen(dependency, resolution, &is_wider);
    run->is_changed |= is_wider || count > 0;
    if (status == NAULA_OK && count > 0) {
        char *commit = naula_memory_duplicate_text(resolution->true_tip);
        if (commit == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        printf("update %s %.12s to %.12s, %zu commit%s\n", title(run, index), dependency->commit, commit, count,
               count == 1 ? "" : "s");
        naula_memory_release(dependency->commit);
        dependency->commit = commit;
    } else if (status == NAULA_OK) {
        printf("%s %s\n", is_wider ? "widen" : "current", title(run, index));
    }
    return status;
}

static naula_status update_one(update_run *run, size_t index, naula_refusal *refusal) {
    const naula_dependency *dependency = &run->file.dependencies[index];
    const char *task = naula_dependency_pinned(dependency);
    if (dependency->reference.id == NULL) {
        leave(run, index, "it is named by url, so naula cannot tell which commit of it to trust");
        return NAULA_OK;
    }
    if (task != NULL) {
        printf("left %s: pinned by %s\n", title(run, index), task);
        return NAULA_OK;
    }
    naula_resolution resolution;
    naula_status status =
        cli_resolve_trusting(&run->context, &dependency->reference, dependency->commit, &resolution, refusal);
    if (status == NAULA_OK && (resolution.state != NAULA_CURRENT || cli_serving_repository(&resolution) == NULL)) {
        naula_refuse(refusal, "true-tip-unreadable", "run again once a home serving the true tip answers",
                     "%s has no home serving its true tip in this run", title(run, index));
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = move(run, index, &resolution, refusal);
    }
    if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
        cli_print_verdicts(&resolution);
    }
    naula_resolution_release(&resolution);
    return status;
}

/** The dependency whose checkout the copied entry at `place` lies in: the one with the longest place that is above it. */
static size_t holder_of(const update_run *run, size_t copy) {
    const char *place = run->file.dependencies[copy].path;
    size_t holder = run->file.dependency_count;
    size_t longest = 0;
    for (size_t index = 0; index < run->file.dependency_count; index++) {
        const char *outer = run->items[index].place;
        size_t length = outer == NULL ? 0 : strlen(outer);
        int is_above = index != copy && length > longest && !nested_is_copied(&run->file.dependencies[index]) &&
                       strncmp(place, outer, length) == 0 && strncmp(place + length, "/siblings/", 10) == 0;
        holder = is_above ? index : holder;
        longest = is_above ? length : longest;
    }
    return holder;
}

static int lists(const naula_dependency *dependency, const char *name) {
    size_t count = 0;
    char *const *names = naula_dependency_nested(dependency, &count);
    for (size_t index = 0; index < count; index++) {
        if (strcmp(names[index], name) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Adds `name`, which it takes over. */
static naula_status add_name(naula_dependency *dependency, char *name) {
    if (lists(dependency, name)) {
        naula_memory_release(name);
        return NAULA_OK;
    }
    char **grown = naula_memory_reallocate(dependency->nested, (dependency->nested_count + 1) * sizeof *grown);
    if (grown == NULL) {
        naula_memory_release(name);
        return NAULA_OUT_OF_MEMORY;
    }
    dependency->nested = grown;
    dependency->nested[dependency->nested_count++] = name;
    return NAULA_OK;
}

/**
 * Turns a copied entry into a name in the `nested` of the dependency it lies in, once that one's own file, at the commit
 * it is pinned to now, places the same repo at the same spot. Any other stays as it is written.
 */
static naula_status fold(update_run *run, size_t copy, naula_refusal *refusal) {
    const naula_dependency *entry = &run->file.dependencies[copy];
    size_t holder = holder_of(run, copy);
    if (holder == run->file.dependency_count || !run->items[holder].is_chosen) {
        return NAULA_OK;
    }
    const char *below = entry->path + strlen(run->items[holder].place) + 1;
    char *name = nested_name_of(entry->path + strlen(run->items[holder].place));
    const naula_dependency *found = NULL;
    char *place = NULL;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = name == NULL ? NAULA_OUT_OF_MEMORY
                                       : nested_find(&run->context, &run->nested, &run->file.dependencies[holder], NULL, name,
                                                     &found, &place, &why);
    int is_same = status == NAULA_OK && strcmp(place, below) == 0 && entry->reference.id != NULL &&
                  found->reference.id != NULL && strcmp(found->reference.id, entry->reference.id) == 0;
    naula_memory_release(place);
    if (status == NAULA_OUT_OF_MEMORY || status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE) {
        *refusal = why;
        naula_memory_release(name);
        return status;
    }
    if (!is_same) {
        printf("left %s: %s does not place it there itself\n", entry->path, title(run, holder));
        naula_memory_release(name);
        return NAULA_OK;
    }
    printf("nest %s in %s\n", name, title(run, holder));
    run->items[copy].is_dropped = 1;
    run->is_changed = 1;
    return add_name(&run->file.dependencies[holder], name);
}

/** Takes the folded entries out, releasing what each held. */
static void drop_folded(update_run *run) {
    size_t kept = 0;
    for (size_t index = 0; index < run->file.dependency_count; index++) {
        naula_dependency *entry = &run->file.dependencies[index];
        if (run->items[index].is_dropped) {
            cli_reference_release(&entry->reference);
            naula_memory_release(entry->commit);
            naula_memory_release(entry->path);
            naula_memory_release(entry->pinned);
            for (size_t each = 0; each < entry->nested_count; each++) {
                naula_memory_release(entry->nested[each]);
            }
            naula_memory_release(entry->nested);
            continue;
        }
        run->file.dependencies[kept++] = *entry;
    }
    run->file.dependency_count = kept;
}

static naula_status update_all(update_run *run, naula_refusal *refusal) {
    size_t count = run->file.dependency_count;
    run->items = naula_memory_allocate((count + 1) * sizeof *run->items);
    if (run->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(run->items, 0, (count + 1) * sizeof *run->items);
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        status = find_place(run, index);
    }
    if (status == NAULA_OK) {
        status = choose(run, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        status = run->items[index].is_chosen ? update_one(run, index, refusal) : NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        status = nested_is_copied(&run->file.dependencies[index]) ? fold(run, index, refusal) : NAULA_OK;
    }
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(run->items[index].place);
    }
    if (status == NAULA_OK) {
        drop_folded(run);
    }
    return status;
}

int cli_command_update(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("update", count, values, CLI_ALLOW_REPO | CLI_ALLOW_DRY_RUN | CLI_ALLOW_ACCEPT, 0,
                             CLI_LIST_LIMIT, &arguments)) {
        return CLI_USAGE;
    }
    char *repository = cli_repository(&arguments);
    naula_refusal refusal = cli_fresh_refusal();
    update_run run;
    memset(&run, 0, sizeof run);
    run.arguments = &arguments;
    run.file.size = sizeof run.file;
    naula_status status = repository == NULL ? NAULA_OUT_OF_MEMORY : cli_read_repo_file(repository, &run.file, &refusal);
    if (status == NAULA_NOT_FOUND || (status == NAULA_REFUSED && strcmp(refusal.code, "repo-file-format-one") == 0)) {
        naula_refuse(&refusal, "unadopted", "run naula adopt first", "the repo has no repo.json naula reads");
        status = NAULA_REFUSED;
    }
    int is_open = 0;
    if (status == NAULA_OK) {
        status = cli_context_open(&arguments, &run.context, &refusal);
        is_open = status == NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = update_all(&run, &refusal);
    }
    int changed = 0;
    if (status == NAULA_OK && run.is_changed && !arguments.dry_run) {
        status = cli_write_repo_file(repository, &run.file, &changed, &refusal);
    }
    if (status == NAULA_OK) {
        puts(arguments.dry_run ? "nothing written: a dry run" : changed ? "wrote repo.json" : "repo.json is as it was");
    }
    nested_files_release(&run.nested);
    if (is_open) {
        cli_print_questions(&run.context);
        cli_context_close(&run.context);
    }
    naula_memory_release(run.items);
    naula_repo_file_release(&run.file);
    naula_memory_release(repository);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
