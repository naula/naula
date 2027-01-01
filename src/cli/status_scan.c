#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "layout_apply_internal.h"
#include "naula/memory.h"
#include "parallel.h"
#include "status_internal.h"

typedef struct scan_run {
    const char *root;
    int all;
    link_record links;
    status_tree *trees;
    size_t tree_count;
    status_scan *scan;
    naula_status *statuses;
} scan_run;

/** The link whose target is `path` or the closest folder above it, the first by name of several; NULL where none is. */
static const naula_layout_link *closest_link(const scan_run *run, const char *path) {
    const naula_layout_link *closest = NULL;
    for (size_t index = 0; index < run->links.count; index++) {
        const naula_layout_link *link = &run->links.links[index];
        if (apply_below(link->target, path) == NULL && !apply_same_path(link->target, path)) {
            continue;
        }
        size_t length = strlen(link->target);
        size_t known = closest == NULL ? 0 : strlen(closest->target);
        if (closest == NULL || length > known || (length == known && strcmp(link->path, closest->path) < 0)) {
            closest = link;
        }
    }
    return closest;
}

/**
 * naula lays a checkout out in `repos/<12 hex>` and its org in `orgs/<12 hex>`, and links both, the names a person knows
 * them by. A link into an org's folder lies in such a folder itself, so each name found is looked up again.
 */
static char *shown_path(const scan_run *run, const char *path) {
    char *named = naula_memory_duplicate_text(path);
    for (size_t follow = 0; named != NULL && follow < run->links.count; follow++) {
        const naula_layout_link *link = closest_link(run, named);
        if (link == NULL) {
            break;
        }
        const char *inside = apply_below(link->target, named);
        char *next = inside == NULL ? naula_memory_duplicate_text(link->path) : cli_join(link->path, inside);
        naula_memory_release(named);
        named = next;
    }
    if (named == NULL) {
        return NULL;
    }
    const char *below = apply_below(run->root, named);
    char *shown = naula_memory_duplicate_text(apply_same_path(run->root, named) ? "." : below == NULL ? named : below);
    naula_memory_release(named);
    return shown;
}

static naula_status take_found(scan_run *run, status_found_list *found) {
    run->trees = naula_memory_allocate((found->count + 1) * sizeof *run->trees);
    if (run->trees == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(run->trees, 0, (found->count + 1) * sizeof *run->trees);
    for (; run->tree_count < found->count; run->tree_count++) {
        status_found *item = &found->items[run->tree_count];
        status_tree *tree = &run->trees[run->tree_count];
        tree->shown = shown_path(run, item->path);
        if (tree->shown == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        tree->path = item->path;
        tree->unreadable = item->unreadable;
        tree->fold = item->fold;
        item->path = NULL;
        item->unreadable = NULL;
    }
    return NAULA_OK;
}

static void open_one(void *context, size_t index) {
    scan_run *run = context;
    status_tree *tree = &run->trees[index];
    run->statuses[index] = NAULA_OK;
    if (tree->unreadable != NULL) {
        return;
    }
    tree->is_only_counted = !run->all && tree->fold == STATUS_NESTED && status_is_surely_local(tree->path);
    if (!tree->is_only_counted) {
        run->statuses[index] = status_open_tree(tree);
    }
}

static int compare_trees(const void *left, const void *right) {
    const status_tree *first = left;
    const status_tree *second = right;
    const char *first_key = first->common_directory == NULL ? "" : first->common_directory;
    const char *second_key = second->common_directory == NULL ? "" : second->common_directory;
    int order = strcmp(first_key, second_key);
    if (order == 0) {
        order = second->is_main - first->is_main;
    }
    return order == 0 ? strcmp(first->shown, second->shown) : order;
}

static int share_a_repo(const status_tree *left, const status_tree *right) {
    return left->common_directory != NULL && right->common_directory != NULL &&
           apply_same_path(left->common_directory, right->common_directory);
}

/** Gives each repo its trees, the main one first; a tree that could not be opened is a repo of its own. */
static naula_status group_trees(scan_run *run) {
    qsort(run->trees, run->tree_count, sizeof *run->trees, compare_trees);
    status_scan *scan = run->scan;
    scan->repos = naula_memory_allocate((run->tree_count + 1) * sizeof *scan->repos);
    if (scan->repos == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(scan->repos, 0, (run->tree_count + 1) * sizeof *scan->repos);
    for (size_t first = 0; first < run->tree_count;) {
        size_t count = 1;
        while (first + count < run->tree_count && share_a_repo(&run->trees[first], &run->trees[first + count])) {
            count++;
        }
        status_repo *repo = &scan->repos[scan->count];
        repo->trees = naula_memory_allocate(count * sizeof *repo->trees);
        if (repo->trees == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        memcpy(repo->trees, &run->trees[first], count * sizeof *repo->trees);
        memset(&run->trees[first], 0, count * sizeof *run->trees);
        repo->tree_count = count;
        repo->fold = repo->trees[0].fold;
        for (size_t index = 0; index < count; index++) {
            repo->fold = repo->trees[index].fold == STATUS_NOT_FOLDED ? STATUS_NOT_FOLDED : repo->fold;
        }
        scan->count++;
        first += count;
    }
    return NAULA_OK;
}

static naula_status read_repo(const scan_run *run, status_repo *repo) {
    if (repo->trees[0].unreadable != NULL) {
        repo->read = 1;
        return status_read_repo(repo);
    }
    if (repo->trees[0].is_only_counted) {
        return NAULA_OK;
    }
    naula_status status = status_read_remotes(repo);
    repo->read = run->all || repo->fold != STATUS_NESTED || repo->far_remote_count > 0 || repo->unreadable != NULL;
    if (status != NAULA_OK || !repo->read || repo->unreadable != NULL) {
        return status;
    }
    status = status_add_worktrees(repo);
    for (size_t index = 0; status == NAULA_OK && index < repo->tree_count; index++) {
        status_tree *tree = &repo->trees[index];
        status = tree->unreadable == NULL && !tree->is_gone ? status_read_tree(tree) : NAULA_OK;
    }
    return status == NAULA_OK ? status_read_repo(repo) : status;
}

static void read_one(void *context, size_t index) {
    scan_run *run = context;
    run->statuses[index] = read_repo(run, &run->scan->repos[index]);
}

static naula_status run_all(scan_run *run, size_t count, void (*work)(void *context, size_t index)) {
    cli_for_each(count, cli_worker_count(), work, run);
    for (size_t index = 0; index < count; index++) {
        if (run->statuses[index] != NAULA_OK) {
            return run->statuses[index];
        }
    }
    return NAULA_OK;
}

static int compare_repos(const void *left, const void *right) {
    const status_repo *first = left;
    const status_repo *second = right;
    return strcmp(first->trees[0].shown, second->trees[0].shown);
}

naula_status status_scan_root(const char *root, const char *below, int all, status_scan *scan, naula_refusal *refusal) {
    memset(scan, 0, sizeof *scan);
    scan_run run;
    memset(&run, 0, sizeof run);
    run.root = root;
    run.all = all;
    run.scan = scan;
    naula_refusal unrecorded = cli_fresh_refusal();
    if (link_record_read(root, &run.links, &unrecorded) == NAULA_OUT_OF_MEMORY) {
        return NAULA_OUT_OF_MEMORY;
    }
    status_found_list found;
    naula_status status = status_find(root, below, &found, refusal);
    if (status == NAULA_OK) {
        run.statuses = naula_memory_allocate((found.count + 1) * sizeof *run.statuses);
        status = run.statuses == NULL ? NAULA_OUT_OF_MEMORY : take_found(&run, &found);
    }
    status = status == NAULA_OK ? run_all(&run, run.tree_count, open_one) : status;
    status = status == NAULA_OK ? group_trees(&run) : status;
    status = status == NAULA_OK ? run_all(&run, scan->count, read_one) : status;
    if (status == NAULA_OK && scan->count > 0) {
        qsort(scan->repos, scan->count, sizeof *scan->repos, compare_repos);
    }
    if (status != NAULA_OK) {
        status_scan_release(scan);
    }
    for (size_t index = 0; index < run.tree_count; index++) {
        status_tree_release(&run.trees[index]);
    }
    naula_memory_release(run.trees);
    naula_memory_release(run.statuses);
    link_record_release(&run.links);
    status_found_release(&found);
    return status;
}
