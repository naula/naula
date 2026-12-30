#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "address_update.h"
#include "chain.h"
#include "cli.h"
#include "command_addresses.h"
#include "dependency_pin.h"
#include "naula/memory.h"
#include "nested.h"
#include "passed_commit.h"
#include "pin_confirm.h"
#include "private_address.h"

/** One dependency the file lists, with where it is checked out and what the run does with it. */
typedef struct update_item {
    char *place;
    int is_chosen;
    int is_dropped;
    int is_unread;
    int is_kept;
} update_item;

typedef struct update_run {
    const cli_arguments *arguments;
    cli_context context;
    naula_repo_file file;
    update_item *items;
    nested_files nested;
    accepted_commits accepted;
    int is_changed;
    int is_incomplete;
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
    run->items[index].is_unread = status != NAULA_OK;
    naula_memory_release(name);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static int same_ignoring_case(const char *left, const char *right) {
    for (; *left != '\0' && tolower((unsigned char)*left) == tolower((unsigned char)*right); left++, right++) {
    }
    return *left == *right;
}

static int is_named(const update_run *run, size_t index, const char *name) {
    const char *place = run->items[index].place;
    const char *id = run->file.dependencies[index].reference.id;
    return (id != NULL && strcmp(id, name) == 0) ||
           (place != NULL && (same_ignoring_case(place, name) || same_ignoring_case(folder_of(place), name)));
}

static naula_status refuse_name(const update_run *run, const char *name, size_t found, naula_refusal *refusal) {
    size_t unread = 0;
    for (size_t index = 0; index < run->file.dependency_count; index++) {
        unread += run->items[index].is_unread;
    }
    naula_refuse(refusal, found == 0 ? "dependency-unknown" : "dependency-ambiguous",
                 unread > 0 ? "name it by its id, or run again once its home answers"
                            : "name it by the folder it is checked out in, or by its id",
                 "the repo lists %s dependency %s%s", found == 0 ? "no" : "more than one", name,
                 unread > 0 ? " naula could read; the file of at least one could not be read now" : "");
    return NAULA_REFUSED;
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
            return refuse_name(run, arguments->positional[given], found, refusal);
        }
    }
    return NAULA_OK;
}

static void leave(const update_run *run, size_t index, const char *why) {
    printf("left %s: %s\n", title(run, index), why);
}

/**
 * Counts from the pin at the first home that serves the true tip and can be read, `*home`; the pin is an ancestor of the
 * tip where `*is_ahead`. A home whose host is spent or silent by now speaks for no other.
 */
static naula_status count_ahead(update_run *run, const naula_dependency *dependency, const naula_resolution *resolution,
                                size_t *home, int *is_ahead, size_t *count, naula_refusal *refusal) {
    naula_status status = NAULA_UNREACHABLE;
    for (size_t index = cli_serving_home(resolution); index < resolution->home_count; index++) {
        if (resolution->repositories[index].clone_url == NULL || !cli_serves_true_tip(resolution, index)) {
            continue;
        }
        *home = index;
        status = cli_history_count(run->context.history, &resolution->homes[index], dependency->commit,
                                   resolution->true_tip, is_ahead, count, refusal);
        if (!pin_is_silence(status) && !pin_is_spent(status, refusal)) {
            return status;
        }
    }
    return status;
}

/** Writes down the folder of a dependency without a `path` whose import name is `name`, or NULL for none, by now. */
static naula_status keep_folder(update_run *run, size_t index, const char *name) {
    naula_dependency *dependency = &run->file.dependencies[index];
    const char *place = run->items[index].place;
    if (dependency->path != NULL || place == NULL || (name != NULL && strcmp(folder_of(place), name) == 0)) {
        return NAULA_OK;
    }
    printf("keep %s at %s: its import name is %s now\n", folder_of(place), place, name == NULL ? "not stated" : name);
    dependency->path = naula_memory_duplicate_text(place);
    return dependency->path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** What the line of a moved dependency says of its CI, "" where the newest commit passed. NULL when memory ran out. */
static char *note_on(const passed_commit *taken) {
    const char *failed = taken->failed_at == NULL ? "" : "; failed at ";
    const char *where = taken->failed_at == NULL ? "" : taken->failed_at;
    if (taken->is_unheard_of || (taken->not_passed == 0 && taken->newest == COMMIT_WITHOUT_CI)) {
        return naula_memory_duplicate_text(taken->is_unheard_of ? "; its host says nothing of CI"
                                                                : "; no CI says whether it works");
    }
    if (taken->not_passed == 0) {
        return cli_format("%s%s", failed, where);
    }
    char *reason = passed_commit_reason(taken);
    char *note = reason == NULL ? NULL
                                : cli_format(", %zu newer not passed (%s)%s%s", taken->not_passed, reason, failed, where);
    naula_memory_release(reason);
    return note;
}

static naula_status move_pin(update_run *run, size_t index, const passed_commit *taken, char *after, const char *note) {
    naula_dependency *dependency = &run->file.dependencies[index];
    naula_refusal why;
    char *before = dependency->commit;
    char *name = NULL;
    int is_passed = !taken->is_unheard_of && (taken->newest != COMMIT_WITHOUT_CI || taken->not_passed > 0);
    dependency->commit = after;
    naula_status status =
        pin_weigh(&run->context, &run->nested, dependency, before, &name, &run->is_incomplete, &why);
    if (status != NAULA_OK || why.code[0] != '\0') {
        dependency->commit = before;
        if (status == NAULA_OK) {
            printf("left %s: %.12s %s%s, but %s\n", title(run, index), after,
                   is_passed ? "passed CI" : "is its newest commit", note, why.detail);
        }
        naula_memory_release(after);
        naula_memory_release(name);
        return status;
    }
    printf("update %s %.12s to %.12s, %zu commit%s%s\n", title(run, index), before, after, taken->count,
           taken->count == 1 ? "" : "s", note);
    naula_memory_release(before);
    run->is_changed = 1;
    status = keep_folder(run, index, name);
    naula_memory_release(name);
    return status;
}

static naula_status repin(update_run *run, size_t index, const passed_commit *taken) {
    char *after = naula_memory_duplicate_text(taken->id);
    char *note = note_on(taken);
    naula_status status = NAULA_OUT_OF_MEMORY;
    if (after != NULL && note != NULL) {
        status = move_pin(run, index, taken, after, note);
    } else {
        naula_memory_release(after);
    }
    naula_memory_release(note);
    return status;
}

static naula_status leave_unpassed(const update_run *run, size_t index, const passed_commit *found) {
    char *reason = passed_commit_reason(found);
    if (reason == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (found->not_passed == 1) {
        printf("left %s: its newer commit did not pass CI (%s)\n", title(run, index), reason);
    } else {
        printf("left %s: none of the %zu %s commits on its branch's own line passed CI%s (%s)\n", title(run, index),
               found->not_passed, found->is_cut ? "newest" : "newer",
               found->is_cut ? ", and naula looks at no more" : "", reason);
    }
    naula_memory_release(reason);
    return NAULA_OK;
}

/** Moves the pin to the newest commit that passed its CI, and leaves it where none did or where that cannot be read. */
static naula_status take_passed(update_run *run, size_t index, const naula_resolution *resolution, size_t home) {
    passed_commit found;
    naula_refusal why = cli_fresh_refusal();
    naula_status status =
        passed_commit_find(&run->context, resolution, home, run->file.dependencies[index].commit, &found, &why);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        leave(run, index, why.detail);
        run->is_incomplete = 1;
        return NAULA_OK;
    }
    status = found.id[0] == '\0' ? leave_unpassed(run, index, &found) : repin(run, index, &found);
    passed_commit_release(&found);
    return status;
}

static naula_status move(update_run *run, size_t index, const naula_resolution *resolution, naula_refusal *refusal) {
    naula_dependency *dependency = &run->file.dependencies[index];
    int is_ahead = 0;
    int is_wider = 0;
    size_t count = 0;
    size_t home = 0;
    naula_status status = count_ahead(run, dependency, resolution, &home, &is_ahead, &count, refusal);
    if (status == NAULA_OK) {
        status = address_update_follow(dependency, resolution, title(run, index), &run->is_changed);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (!is_ahead) {
        leave(run, index, "its development branch does not hold the commit pinned now, so it would move back or aside; write "
                          "the commit by hand if its history was rewritten");
        return NAULA_OK;
    }
    if (count > 0 && resolution->file.name == NULL && run->arguments->positional_count == 0) {
        printf("left %s: %zu commit%s behind, and not on naula, so it moves only when it is named\n", title(run, index), count,
               count == 1 ? "" : "s");
        return NAULA_OK;
    }
    status = pin_widen(dependency, resolution, &is_wider);
    run->is_changed |= is_wider;
    if (status == NAULA_OK && is_wider) {
        printf("widen %s: its at names every home now\n", title(run, index));
    } else if (status == NAULA_OK && count == 0) {
        printf("current %s\n", title(run, index));
    }
    return status == NAULA_OK && count > 0 ? take_passed(run, index, resolution, home) : status;
}

/** A dependency no provider confirms: only a commit a person accepted is taken, and no host is asked for its CI. */
static naula_status update_by_address(update_run *run, size_t index) {
    address_advance found;
    naula_status status =
        address_update_find(&run->context, &run->file.dependencies[index], title(run, index), &run->accepted, &found);
    run->is_incomplete |= found.is_left;
    if (status != NAULA_OK || found.commit[0] == '\0') {
        return status;
    }
    passed_commit taken;
    memset(&taken, 0, sizeof taken);
    snprintf(taken.id, sizeof taken.id, "%s", found.commit);
    taken.count = found.count;
    taken.is_unheard_of = 1;
    return repin(run, index, &taken);
}

/** An entry whose pin its confirmed home does not have stays as it is written, and holds up no other. */
static void leave_denied(update_run *run, size_t index, naula_refusal *refusal) {
    cli_print_plain_format(stdout, "left %s: %s: %s", title(run, index), refusal->code, refusal->detail);
    putchar('\n');
    *refusal = cli_fresh_refusal();
    run->items[index].is_unread = 1;
    run->is_incomplete = 1;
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
    if (!address_update_is_confirmable(&run->context, &dependency->reference)) {
        return update_by_address(run, index);
    }
    naula_resolution resolution;
    int is_denied = 0;
    naula_status status = pin_resolve(&run->context, dependency, &resolution, refusal);
    if (status == NAULA_OK && (resolution.state != NAULA_CURRENT || cli_serving_repository(&resolution) == NULL)) {
        int is_stale = resolution.state == NAULA_STALE;
        naula_refuse(refusal, "true-tip-unreadable", NULL, "%s",
                     is_stale ? "no home serving its true tip answered" : "its homes do not agree on one newest commit, as shown");
        if (!is_stale) {
            cli_print_dependency_verdicts(&resolution);
        }
        status = NAULA_UNREACHABLE;
    }
    if (status == NAULA_OK) {
        status = pin_confirm(&run->context, dependency, &resolution, refusal);
        is_denied = status == NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = move(run, index, &resolution, refusal);
    }
    if (is_denied) {
        leave_denied(run, index, refusal);
        status = NAULA_OK;
    } else if (pin_is_silence(status) || pin_is_spent(status, refusal)) {
        leave(run, index, refusal->detail);
        run->items[index].is_unread = 1;
        run->is_incomplete = 1;
        status = NAULA_OK;
    } else if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
        cli_print_dependency_verdicts(&resolution);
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

static void leave_copy(update_run *run, size_t copy, const char *why) {
    run->items[copy].is_kept = 1;
    printf("left %s: %s\n", run->file.dependencies[copy].path, why);
}

/** Whether the copy lies in another that stays, whose own dependencies it must go on matching. */
static int lies_in_a_kept_copy(const update_run *run, size_t copy) {
    const char *path = run->file.dependencies[copy].path;
    for (size_t index = 0; index < run->file.dependency_count; index++) {
        const char *outer = run->items[index].is_kept ? run->file.dependencies[index].path : NULL;
        size_t length = outer == NULL ? 0 : strlen(outer);
        if (length > 0 && strncmp(path, outer, length) == 0 && path[length] == '/') {
            return 1;
        }
    }
    return 0;
}

static int has_unknown_place(const update_run *run) {
    for (size_t index = 0; index < run->file.dependency_count; index++) {
        if (run->items[index].place == NULL) {
            return 1;
        }
    }
    return 0;
}

/** Whether the commit `found` is pinned at holds the one `entry` is, so that taking it for the copy never goes back. */
static naula_status holds_copy(update_run *run, const naula_dependency *found, const naula_dependency *entry, int *holds,
                               naula_refusal *why) {
    *holds = strcmp(found->commit, entry->commit) == 0;
    if (*holds) {
        return NAULA_OK;
    }
    naula_resolution resolution;
    size_t count = 0;
    naula_status status = pin_resolve(&run->context, found, &resolution, why);
    if (status == NAULA_OK && (resolution.state != NAULA_CURRENT || cli_serving_repository(&resolution) == NULL)) {
        naula_refuse(why, "true-tip-unreadable", NULL, "no home serving its true tip answered");
        status = NAULA_UNREACHABLE;
    }
    if (status == NAULA_OK) {
        status = cli_history_count(run->context.history, &resolution.homes[cli_serving_home(&resolution)], entry->commit,
                                   found->commit, holds, &count, why);
    }
    naula_resolution_release(&resolution);
    return status;
}

/** Why the copied entry must stay an entry, or NULL: `found` is what the dependency it lies in places at `place`. */
static const char *reason_to_keep(const naula_dependency *entry, const char *below, const naula_dependency *found,
                                  const char *place) {
    if (strcmp(place, below) != 0 || entry->reference.id == NULL || found->reference.id == NULL ||
        strcmp(found->reference.id, entry->reference.id) != 0) {
        return "the dependency it lies in does not place it there itself";
    }
    return NULL;
}

/**
 * Turns a copied entry into a name in the `nested` of the dependency it lies in, once that one's own file, at the commit
 * it is pinned to now, places the same repo at the same spot, at that commit or a later one. Any other stays as it is
 * written, as does one that says more than where it goes.
 */
static naula_status fold(update_run *run, size_t copy) {
    const naula_dependency *entry = &run->file.dependencies[copy];
    size_t holder = holder_of(run, copy);
    if (holder == run->file.dependency_count) {
        leave_copy(run, copy, has_unknown_place(run) ? "the folder of at least one dependency could not be read, so none is known "
                                                       "to lie around it"
                                                     : "no dependency listed here lies around it");
        return NAULA_OK;
    }
    if (!run->items[holder].is_chosen || run->items[holder].is_unread) {
        return NAULA_OK;
    }
    if (naula_dependency_pinned(entry) != NULL) {
        run->items[copy].is_kept = 1;
        printf("left %s: pinned by %s\n", entry->path, naula_dependency_pinned(entry));
        return NAULA_OK;
    }
    if (entry->nested_count > 0 || lies_in_a_kept_copy(run, copy)) {
        leave_copy(run, copy, entry->nested_count > 0 ? "it names nested of its own" : "the copy it lies in stays");
        return NAULA_OK;
    }
    const char *below = entry->path + strlen(run->items[holder].place) + 1;
    char *name = nested_name_of(entry->path + strlen(run->items[holder].place));
    const naula_dependency *found = NULL;
    char *place = NULL;
    int holds = 0;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = name == NULL ? NAULA_OUT_OF_MEMORY
                                       : nested_find(&run->context, &run->nested, &run->file.dependencies[holder], NULL, name,
                                                     &found, &place, &why);
    const char *reason = status == NAULA_OK ? reason_to_keep(entry, below, found, place) : NULL;
    if (status == NAULA_OK && reason == NULL) {
        status = holds_copy(run, found, entry, &holds, &why);
        reason = status == NAULA_OK && !holds ? "what its dependency pins does not hold the commit pinned here" : NULL;
    }
    naula_memory_release(place);
    if (status != NAULA_OK || reason != NULL) {
        naula_memory_release(name);
        run->is_incomplete |= status != NAULA_OK && pin_needs_a_look(status, &why);
        if (status != NAULA_OUT_OF_MEMORY) {
            leave_copy(run, copy, status != NAULA_OK ? why.detail : reason);
        }
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    if (strcmp(found->commit, entry->commit) == 0) {
        printf("nest %s in %s\n", name, title(run, holder));
    } else {
        printf("nest %s in %s, %.12s becomes %.12s\n", name, title(run, holder), entry->commit, found->commit);
    }
    run->items[copy].is_dropped = 1;
    run->is_changed = 1;
    return add_name(&run->file.dependencies[holder], name);
}

static size_t depth_of(const char *path) {
    size_t depth = 0;
    for (; *path != '\0'; path++) {
        depth += *path == '/';
    }
    return depth;
}

/** Folds the copies, outer ones first whatever their order in the file, since one that stays keeps those inside it. */
static naula_status fold_all(update_run *run) {
    size_t deepest = 0;
    for (size_t index = 0; index < run->file.dependency_count; index++) {
        const naula_dependency *entry = &run->file.dependencies[index];
        size_t depth = nested_is_copied(entry) ? depth_of(entry->path) : 0;
        deepest = depth > deepest ? depth : deepest;
    }
    for (size_t depth = 1; depth <= deepest; depth++) {
        for (size_t index = 0; index < run->file.dependency_count; index++) {
            const naula_dependency *entry = &run->file.dependencies[index];
            naula_status status = nested_is_copied(entry) && depth_of(entry->path) == depth ? fold(run, index) : NAULA_OK;
            if (status != NAULA_OK) {
                return status;
            }
        }
    }
    return NAULA_OK;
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
    if (status == NAULA_OK) {
        status = fold_all(run);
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
    if (chain_is_asked(count, values)) {
        return chain_command(count, values);
    }
    cli_arguments arguments;
    if (!cli_parse_arguments("update", count, values, CLI_ALLOW_REPO | CLI_ALLOW_DRY_RUN | CLI_ALLOW_ACCEPT |
                             CLI_ALLOW_ACCEPT_COMMIT | CLI_ALLOW_ADDRESSES, 0,
                             CLI_LIST_LIMIT, &arguments)) {
        return CLI_USAGE;
    }
    if (arguments.addresses) {
        return command_addresses(&arguments);
    }
    char *repository = cli_repository(&arguments);
    naula_refusal refusal = cli_fresh_refusal();
    update_run run;
    memset(&run, 0, sizeof run);
    run.arguments = &arguments;
    run.accepted.arguments = &arguments;
    run.file.size = sizeof run.file;
    cli_repo_bytes read = {NULL, 0};
    int is_written = 0;
    naula_status status = repository == NULL ? NAULA_OUT_OF_MEMORY : cli_read_repo_bytes(repository, &read, &refusal);
    if (status == NAULA_OK) {
        status = cli_read_repo_file(repository, &run.file, &refusal);
    }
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
        status = private_address_refuse(&run.context, repository, &run.file, &refusal);
    }
    if (status == NAULA_OK) {
        status = update_all(&run, &refusal);
    }
    if (status == NAULA_OK) {
        status = address_update_check_used(&run.accepted, &refusal);
    }
    if (status == NAULA_OK && run.is_changed && !arguments.dry_run) {
        status = cli_write_repo_file_over(repository, &run.file, &read, &is_written, &refusal);
    }
    puts(status != NAULA_OK     ? "nothing written"
         : arguments.dry_run    ? "nothing written: a dry run"
         : run.is_changed       ? "wrote repo.json, in format 4"
                                : "repo.json is as it was");
    naula_memory_release(read.bytes);
    nested_files_release(&run.nested);
    if (is_open) {
        cli_print_questions(&run.context);
        cli_context_close(&run.context);
    }
    naula_memory_release(run.items);
    naula_repo_file_release(&run.file);
    naula_memory_release(repository);
    if (status != NAULA_OK) {
        return cli_refused(status, &refusal);
    }
    if (run.is_incomplete) {
        fputs("naula: update-incomplete: something above was left because a home is silent or gone, because its host did "
              "not say whether a commit passed CI, because no branch of its home holds the pin, or because naula does not "
              "vouch for what it serves; the rest is done\n",
              stderr);
    }
    return run.is_incomplete ? CLI_REFUSED : CLI_DONE;
}
