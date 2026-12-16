#include <string.h>

#include "cli.h"
#include "layout_apply_internal.h"
#include "naula/layout_apply.h"
#include "naula/memory.h"
#include "naula/run.h"
#include "parallel.h"
#include "status_git.h"
#include "status_internal.h"

#define NO_OUTER SIZE_MAX

/** A folder to look into, `outer` the checkout around it. */
typedef struct walk_folder {
    char *path;
    size_t outer;
} walk_folder;

/** A checkout found, `outer` the one around it and `depth` how many are around it. */
typedef struct walk_checkout {
    char *path;
    char *unreadable;
    size_t outer;
    size_t depth;
    int holds_others;
    status_fold fold;
} walk_checkout;

/** What looking into one folder answered, each worker filling only its own. */
typedef struct walk_listing {
    char **names;
    size_t count;
    char *reason;
    int is_checkout;
    naula_status status;
} walk_listing;

typedef struct walk {
    const char *root;
    const char *below;
    char **quiet;
    size_t quiet_count;
    walk_folder *folders;
    size_t folder_count;
    size_t folder_capacity;
    walk_listing *listings;
    walk_checkout *checkouts;
    size_t checkout_count;
    size_t checkout_capacity;
} walk;

static void release_names(char **names, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(names[index]);
    }
    naula_memory_release(names);
}

static void release_folders(walk_folder *folders, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(folders[index].path);
    }
    naula_memory_release(folders);
}

static void release_walk(walk *walk) {
    release_folders(walk->folders, walk->folder_count);
    for (size_t index = 0; index < walk->checkout_count; index++) {
        naula_memory_release(walk->checkouts[index].path);
        naula_memory_release(walk->checkouts[index].unreadable);
    }
    naula_memory_release(walk->checkouts);
    naula_root_quiet_release(walk->quiet, walk->quiet_count);
}

static int make_room(void **items, size_t count, size_t *capacity, size_t size) {
    if (count < *capacity) {
        return 1;
    }
    size_t wanted = *capacity == 0 ? 64 : *capacity * 2;
    void *grown = naula_memory_reallocate(*items, wanted * size);
    if (grown == NULL) {
        return 0;
    }
    *items = grown;
    *capacity = wanted;
    return 1;
}

/** Takes `path` over, whatever it answers. */
static naula_status add_folder(walk *walk, char *path, size_t outer) {
    if (path == NULL ||
        !make_room((void **)&walk->folders, walk->folder_count, &walk->folder_capacity, sizeof *walk->folders)) {
        naula_memory_release(path);
        return NAULA_OUT_OF_MEMORY;
    }
    walk->folders[walk->folder_count].path = path;
    walk->folders[walk->folder_count++].outer = outer;
    return NAULA_OK;
}

/** Takes `reason` over, whatever it answers. */
static naula_status add_checkout(walk *walk, const char *path, char *reason, size_t outer) {
    if (!make_room((void **)&walk->checkouts, walk->checkout_count, &walk->checkout_capacity,
                   sizeof *walk->checkouts)) {
        naula_memory_release(reason);
        return NAULA_OUT_OF_MEMORY;
    }
    walk_checkout *added = &walk->checkouts[walk->checkout_count];
    memset(added, 0, sizeof *added);
    added->path = naula_memory_duplicate_text(path);
    added->unreadable = reason;
    added->outer = outer;
    if (added->path == NULL) {
        naula_memory_release(reason);
        return NAULA_OUT_OF_MEMORY;
    }
    walk->checkout_count++;
    if (outer != NO_OUTER) {
        walk->checkouts[outer].holds_others = 1;
        added->depth = walk->checkouts[outer].depth + 1;
    }
    return NAULA_OK;
}

/** Whether `path` is `folder` or lies beneath it. */
static int is_within(const char *folder, const char *path) {
    return apply_same_path(folder, path) || apply_below(folder, path) != NULL;
}

/** Whether the walk enters `path`: it leads to the folder asked for, or lies beneath it. */
static int is_entered(const walk *walk, const char *path) {
    return is_within(walk->below, path) || is_within(path, walk->below);
}

static void look_into(void *context, size_t index) {
    walk *walk = context;
    walk_listing *listing = &walk->listings[index];
    const char *path = walk->folders[index].path;
    char *git = cli_join(path, ".git");
    listing->is_checkout = git != NULL && cli_exists(git);
    naula_memory_release(git);
    listing->status = git == NULL ? NAULA_OUT_OF_MEMORY
                                  : cli_subfolders(path, &listing->names, &listing->count, &listing->reason);
}

static int is_never_entered(const char *name) {
    return strcmp(name, ".git") == 0 || strcmp(name, ".naula-journal") == 0;
}

static naula_status take_listing(walk *walk, const walk_folder *folder, walk_listing *listing) {
    size_t outer = folder->outer;
    naula_status status = listing->status;
    if (status == NAULA_OK && (listing->is_checkout || listing->reason != NULL)) {
        char *reason = listing->reason;
        listing->reason = NULL;
        status = add_checkout(walk, folder->path, reason, outer);
        outer = listing->is_checkout ? walk->checkout_count - 1 : outer;
    }
    for (size_t index = 0; status == NAULA_OK && index < listing->count; index++) {
        if (is_never_entered(listing->names[index])) {
            continue;
        }
        char *path = cli_join(folder->path, listing->names[index]);
        if (path != NULL && !is_entered(walk, path)) {
            naula_memory_release(path);
            continue;
        }
        status = add_folder(walk, path, outer);
    }
    return status;
}

/** Looks into every folder of one depth at once, then takes the answers in order, so the outcome never varies. */
static naula_status walk_one_level(walk *walk) {
    size_t count = walk->folder_count;
    walk_folder *folders = walk->folders;
    walk->listings = naula_memory_allocate(count * sizeof *walk->listings);
    if (walk->listings == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(walk->listings, 0, count * sizeof *walk->listings);
    cli_for_each(count, cli_worker_count(), look_into, walk);
    walk->folders = NULL;
    walk->folder_count = 0;
    walk->folder_capacity = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; index < count; index++) {
        walk_listing *listing = &walk->listings[index];
        if (status == NAULA_OK) {
            status = take_listing(walk, &folders[index], listing);
        }
        release_names(listing->names, listing->count);
        naula_memory_release(listing->reason);
    }
    naula_memory_release(walk->listings);
    walk->listings = NULL;
    release_folders(folders, count);
    return status;
}

static int is_below_a_quiet_folder(const walk *walk, const char *path) {
    for (size_t index = 0; index < walk->quiet_count; index++) {
        char *folder = cli_join(walk->root, walk->quiet[index]);
        int below = folder != NULL && is_within(folder, path);
        naula_memory_release(folder);
        if (below) {
            return 1;
        }
    }
    return 0;
}

/** Whether a folder above `path`, beneath the root, has the name naula keeps archived repos under. */
static int is_below_an_archive(const walk *walk, const char *path) {
    const char *segment = apply_below(walk->root, path);
    while (segment != NULL) {
        const char *end = strchr(segment, '/');
        if (end != NULL && end - segment == 7 && strncmp(segment, "archive", 7) == 0) {
            return 1;
        }
        segment = end == NULL ? NULL : end + 1;
    }
    return 0;
}

typedef struct fold_round {
    walk *walk;
    const size_t *outers;
    naula_status *statuses;
} fold_round;

/** The checkouts directly inside `outer` in the order they were found, from `*cursor` on; NO_OUTER when none is left. */
static size_t next_inside(const walk *walk, size_t outer, size_t *cursor) {
    while (*cursor < walk->checkout_count) {
        size_t index = (*cursor)++;
        if (walk->checkouts[index].outer == outer) {
            return index;
        }
    }
    return NO_OUTER;
}

static const char *path_inside(const walk *walk, size_t outer, size_t inner) {
    return apply_below(walk->checkouts[outer].path, walk->checkouts[inner].path);
}

/** Folds the checkout directly inside `outer` at exactly `path`, if there is one. */
static void fold_inside(walk *walk, size_t outer, const char *path) {
    size_t cursor = outer + 1;
    for (size_t inner = next_inside(walk, outer, &cursor); inner != NO_OUTER; inner = next_inside(walk, outer, &cursor)) {
        const char *inside = path_inside(walk, outer, inner);
        if (inside != NULL && strcmp(inside, path) == 0) {
            if (walk->checkouts[inner].fold == STATUS_NOT_FOLDED) {
                walk->checkouts[inner].fold = STATUS_NESTED;
            }
            return;
        }
    }
}

/** Asks which of the NUL-ended paths in `question` the outer checkout ignores, and folds those. */
static naula_status ask_ignored(walk *walk, size_t outer, const char *question, size_t length, int *answered) {
    const char *arguments[] = {"check-ignore", "-z", "--stdin", NULL};
    naula_run_result result;
    char *reason = NULL;
    naula_status status = status_git_with_input(walk->checkouts[outer].path, arguments, question, length, 1, &result, &reason);
    *answered = status == NAULA_OK && reason == NULL;
    naula_memory_release(reason);
    if (!*answered) {
        return status;
    }
    for (size_t at = 0; at < result.output_length; at += strlen(result.output + at) + 1) {
        fold_inside(walk, outer, result.output + at);
    }
    naula_run_result_release(&result);
    return NAULA_OK;
}

/** A question one path spoils, as one beyond a link does, is asked again path by path. */
static naula_status ask_ignored_surely(walk *walk, size_t outer, const char *question, size_t length) {
    int answered = 0;
    naula_status status = ask_ignored(walk, outer, question, length, &answered);
    if (status != NAULA_OK || answered || strlen(question) + 1 == length) {
        return status;
    }
    for (size_t at = 0; status == NAULA_OK && at < length;) {
        size_t size = strlen(question + at) + 1;
        status = ask_ignored(walk, outer, question + at, size, &answered);
        at += size;
    }
    return status;
}

static naula_status fold_ignored(walk *walk, size_t outer) {
    char question[NAULA_RUN_INPUT_LIMIT];
    size_t length = 0;
    size_t cursor = outer + 1;
    naula_status status = NAULA_OK;
    for (size_t inner = next_inside(walk, outer, &cursor); status == NAULA_OK && inner != NO_OUTER;
         inner = next_inside(walk, outer, &cursor)) {
        const char *path = path_inside(walk, outer, inner);
        size_t size = path == NULL ? 0 : strlen(path) + 1;
        if (size == 0 || size > sizeof question) {
            continue;
        }
        if (length + size > sizeof question) {
            status = ask_ignored_surely(walk, outer, question, length);
            length = 0;
        }
        memcpy(question + length, path, size);
        length += size;
    }
    return status == NAULA_OK && length > 0 ? ask_ignored_surely(walk, outer, question, length) : status;
}

static naula_status fold_submodules(walk *walk, size_t outer) {
    const char *arguments[] = {"ls-files", "--stage", "-z", NULL};
    naula_run_result result;
    char *reason = NULL;
    naula_status status = status_git(walk->checkouts[outer].path, arguments, &result, &reason);
    if (status != NAULA_OK || reason != NULL) {
        naula_memory_release(reason);
        return status;
    }
    for (size_t at = 0; at < result.output_length; at += strlen(result.output + at) + 1) {
        const char *entry = result.output + at;
        const char *path = strncmp(entry, "160000 ", 7) == 0 ? strchr(entry, '\t') : NULL;
        if (path != NULL) {
            fold_inside(walk, outer, path + 1);
        }
    }
    naula_run_result_release(&result);
    return NAULA_OK;
}

static void fold_what_one_holds(void *context, size_t index) {
    fold_round *round = context;
    size_t outer = round->outers[index];
    naula_status status = fold_ignored(round->walk, outer);
    round->statuses[index] = status == NAULA_OK ? fold_submodules(round->walk, outer) : status;
}

/** Folds what the unfolded checkouts of one depth ignore or hold as submodules, then everything inside a nested one. */
static naula_status fold_one_depth(walk *walk, size_t depth, size_t *outers, naula_status *statuses) {
    size_t count = 0;
    for (size_t index = 0; index < walk->checkout_count; index++) {
        walk_checkout *checkout = &walk->checkouts[index];
        if (checkout->depth != depth) {
            continue;
        }
        int outer_is_nested = checkout->outer != NO_OUTER && walk->checkouts[checkout->outer].fold == STATUS_NESTED;
        if (outer_is_nested && checkout->fold == STATUS_NOT_FOLDED) {
            checkout->fold = STATUS_NESTED;
        }
        if (checkout->holds_others && checkout->fold == STATUS_NOT_FOLDED) {
            outers[count++] = index;
        }
    }
    fold_round round = {walk, outers, statuses};
    cli_for_each(count, cli_worker_count(), fold_what_one_holds, &round);
    for (size_t index = 0; index < count; index++) {
        if (statuses[index] != NAULA_OK) {
            return statuses[index];
        }
    }
    return NAULA_OK;
}

static naula_status fold_all(walk *walk) {
    size_t deepest = 0;
    for (size_t index = 0; index < walk->checkout_count; index++) {
        walk_checkout *checkout = &walk->checkouts[index];
        checkout->fold = is_below_a_quiet_folder(walk, checkout->path) ? STATUS_QUIET
                         : is_below_an_archive(walk, checkout->path)   ? STATUS_ARCHIVED
                                                                       : STATUS_NOT_FOLDED;
        deepest = checkout->depth > deepest ? checkout->depth : deepest;
    }
    size_t *outers = naula_memory_allocate((walk->checkout_count + 1) * sizeof *outers);
    naula_status *statuses = naula_memory_allocate((walk->checkout_count + 1) * sizeof *statuses);
    naula_status status = outers == NULL || statuses == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t depth = 0; status == NAULA_OK && depth <= deepest; depth++) {
        status = fold_one_depth(walk, depth, outers, statuses);
    }
    naula_memory_release(outers);
    naula_memory_release(statuses);
    return status;
}

void status_found_release(status_found_list *found) {
    for (size_t index = 0; index < found->count; index++) {
        naula_memory_release(found->items[index].path);
        naula_memory_release(found->items[index].unreadable);
    }
    naula_memory_release(found->items);
    memset(found, 0, sizeof *found);
}

/** Hands over what lies at or below the folder asked for; the checkouts above it only said what is ignored. */
static naula_status hand_over(walk *walk, status_found_list *found) {
    found->items = naula_memory_allocate((walk->checkout_count + 1) * sizeof *found->items);
    if (found->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < walk->checkout_count; index++) {
        walk_checkout *checkout = &walk->checkouts[index];
        if (!is_within(walk->below, checkout->path)) {
            continue;
        }
        status_found *item = &found->items[found->count++];
        item->path = checkout->path;
        item->unreadable = checkout->unreadable;
        item->fold = checkout->fold;
        checkout->path = NULL;
        checkout->unreadable = NULL;
    }
    return NAULA_OK;
}

naula_status status_find(const char *root, const char *below, status_found_list *found, naula_refusal *refusal) {
    memset(found, 0, sizeof *found);
    walk walk;
    memset(&walk, 0, sizeof walk);
    walk.root = root;
    walk.below = below;
    naula_status status = naula_root_quiet_read(root, &walk.quiet, &walk.quiet_count, refusal);
    if (status == NAULA_OK) {
        status = add_folder(&walk, naula_memory_duplicate_text(root), NO_OUTER);
    }
    while (status == NAULA_OK && walk.folder_count > 0) {
        status = walk_one_level(&walk);
    }
    if (status == NAULA_OK) {
        status = fold_all(&walk);
    }
    if (status == NAULA_OK) {
        status = hand_over(&walk, found);
    }
    release_walk(&walk);
    return status;
}
