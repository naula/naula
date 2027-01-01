#include "ci_tree.h"

#include <string.h>

#include "ci_made.h"
#include "cli.h"
#include "naula/memory.h"

#define BATCH_LIMIT 20

int ci_tree_is_named(const ci_job *jobs, size_t count, const char *path) {
    for (size_t index = 0; index < count; index++) {
        if (ci_made_is_named(&jobs[index], path)) {
            return 1;
        }
    }
    return 0;
}

void ci_tree_release(tree_files *tree) {
    naula_memory_release(tree->text);
    naula_memory_release(tree->entries);
    memset(tree, 0, sizeof *tree);
}

/** Splits `mode type blob TAB path`, a line of git's list, where it stands. */
static int split_line(char *line, tree_entry *entry) {
    char *type = strchr(line, ' ');
    char *blob = type == NULL ? NULL : strchr(type + 1, ' ');
    char *path = blob == NULL ? NULL : strchr(blob + 1, '\t');
    if (path == NULL) {
        return 0;
    }
    *type = *blob = *path = '\0';
    *entry = (tree_entry){line, blob + 1, path + 1};
    return 1;
}

static naula_status keep_named(tree_files *tree, size_t length, const ci_job *jobs,
                               size_t count) {
    size_t lines = 0;
    for (size_t at = 0; at < length; at += strlen(tree->text + at) + 1) {
        lines++;
    }
    tree->entries = naula_memory_allocate((lines + 1) * sizeof *tree->entries);
    if (tree->entries == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t at = 0; at < length;) {
        char *line = tree->text + at;
        tree_entry entry;
        at += strlen(line) + 1;
        if (split_line(line, &entry) && ci_tree_is_named(jobs, count, entry.path)) {
            tree->entries[tree->count++] = entry;
        }
    }
    return NAULA_OK;
}

naula_status ci_tree_read(const ci_commit_git *git, const char *commit, const ci_job *jobs, size_t count, tree_files *tree,
                          naula_refusal *refusal) {
    const char *list[] = {"ls-tree", "-r", "-z", "--full-tree", commit, NULL};
    naula_run_result listed;
    memset(tree, 0, sizeof *tree);
    naula_status status = ci_commit_git_run(git, list, &listed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    tree->text = listed.output;
    listed.output = NULL;
    status = keep_named(tree, listed.output_length, jobs, count);
    naula_run_result_release(&listed);
    return status;
}

const tree_entry *ci_tree_find(const tree_files *tree, const char *path) {
    for (size_t index = 0; index < tree->count; index++) {
        if (strcmp(tree->entries[index].path, path) == 0) {
            return &tree->entries[index];
        }
    }
    return NULL;
}

/**
 * @implNote git takes a file out only where it knows a work tree, and touches nothing in the one named here.
 */
static naula_status stage_batch(const ci_commit_git *git, const tree_entry *changes, size_t count, naula_refusal *refusal) {
    const char *arguments[2 * BATCH_LIMIT + 5] = {"--git-dir=.", "--work-tree=.", "update-index", "--add"};
    char *entries[BATCH_LIMIT];
    size_t used = 4;
    size_t made = 0;
    for (; made < count; made++) {
        const tree_entry *change = &changes[made];
        entries[made] = change->blob == NULL ? naula_memory_duplicate_text(change->path)
                                             : cli_format("%s,%s,%s", change->mode, change->blob, change->path);
        if (entries[made] == NULL) {
            break;
        }
        arguments[used++] = change->blob == NULL ? "--force-remove" : "--cacheinfo";
        arguments[used++] = entries[made];
    }
    naula_status status = made < count ? NAULA_OUT_OF_MEMORY : ci_commit_git_ask(git, arguments, NULL, refusal);
    for (size_t index = 0; index < made; index++) {
        naula_memory_release(entries[index]);
    }
    return status;
}

naula_status ci_tree_stage(const ci_commit_git *git, const tree_entry *changes, size_t count, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t first = 0; status == NAULA_OK && first < count; first += BATCH_LIMIT) {
        size_t rest = count - first;
        status = stage_batch(git, changes + first, rest < BATCH_LIMIT ? rest : BATCH_LIMIT, refusal);
    }
    return status;
}
