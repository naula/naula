#include "ci_changes.h"

#include <string.h>

#include "cli.h"
#include "naula/git.h"
#include "naula/memory.h"

#define WORK_FOLDER "naula-ci"
#define OBJECTS_FOLDER WORK_FOLDER "/objects"
#define LOCK_FILE "naula-ci.lock"

/** git in the checkout with the comparison's own index and objects, its exit code the caller's to read. */
static naula_status run_git(const ci_changes *changes, const char *const *arguments, naula_run_result *result,
                            naula_refusal *refusal) {
    const char *variables[] = {changes->index, changes->objects, changes->alternates, NULL};
    return naula_git_run_with_variables(changes->repository, arguments, variables, NULL, 0, NULL, result, refusal);
}

/** run_git for a git that must succeed; its output is taken over, without the line end, where `output` is not NULL. */
static naula_status ask_git(const ci_changes *changes, const char *const *arguments, char **output, size_t *length,
                            naula_refusal *refusal) {
    naula_run_result result;
    naula_status status = run_git(changes, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        status = NAULA_REFUSED;
    } else if (output != NULL) {
        *output = result.output;
        *length = result.output_length;
        result.output = NULL;
    }
    naula_run_result_release(&result);
    return status;
}

static naula_status refuse_disk(const ci_changes *changes, const char *name, unsigned long error,
                                naula_refusal *refusal) {
    char why[256];
    disk_error_text(error, why, sizeof why);
    naula_refuse(refusal, "ci-no-work-folder", "check the git folder can be written", "cannot prepare %s/%s: %s",
                 changes->git_folder, name, why);
    return NAULA_REFUSED;
}

/** Cuts the line `*text` starts with off, ends it, and answers it. */
static char *next_line(char **text) {
    char *line = *text;
    size_t length = strcspn(line, "\r\n");
    char *rest = line + length;
    rest += *rest == '\r';
    rest += *rest == '\n';
    line[length] = '\0';
    *text = rest;
    return line;
}

static naula_status find_git_folder(ci_changes *changes, naula_refusal *refusal) {
    const char *arguments[] = {"rev-parse", "--absolute-git-dir", "--git-path", "objects", "--show-prefix", NULL};
    naula_run_result result;
    naula_status status = cli_git(changes->repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *rest = result.output;
    changes->git_folder = naula_memory_duplicate_text(next_line(&rest));
    changes->alternates = cli_format("GIT_ALTERNATE_OBJECT_DIRECTORIES=%s", next_line(&rest));
    if (next_line(&rest)[0] != '\0') {
        naula_refuse(refusal, "ci-not-at-the-top", "move ci.json to the top of the repo, which its paths start at",
                     "%s lies below the top of its checkout", changes->repository);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return changes->git_folder == NULL || changes->alternates == NULL ? NAULA_OUT_OF_MEMORY : status;
}

static naula_status take_lock(ci_changes *changes, naula_refusal *refusal) {
    unsigned long error = 0;
    int busy = 0;
    naula_status status = disk_lock_try(changes->git_folder, LOCK_FILE, &busy, &changes->lock, &error);
    if (status == NAULA_REFUSED && busy) {
        naula_refuse(refusal, "ci-busy", "wait until that run has ended",
                     "another naula ci run compares the files of %s", changes->repository);
        return status;
    }
    return status == NAULA_REFUSED ? refuse_disk(changes, LOCK_FILE, error, refusal) : status;
}

static naula_status remove_work_folder(const ci_changes *changes, unsigned long *error) {
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    char *folder = cli_join(changes->git_folder, WORK_FOLDER);
    if (folder == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status =
        cli_exists(folder) ? disk_tree_remove(changes->git_folder, WORK_FOLDER, &reason, error) : NAULA_OK;
    naula_memory_release(folder);
    return status;
}

/** The work folder of a run that was stopped is removed first; the lock says that run has ended. */
static naula_status make_work_folder(ci_changes *changes, naula_refusal *refusal) {
    unsigned long error = 0;
    naula_status status = remove_work_folder(changes, &error);
    if (status == NAULA_OK) {
        status = disk_folder_make(changes->git_folder, WORK_FOLDER, DISK_FOR_NAULA_FILE, &error);
    }
    if (status == NAULA_OK) {
        status = disk_folder_make(changes->git_folder, OBJECTS_FOLDER, DISK_FOR_NAULA_FILE, &error);
    }
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : refuse_disk(changes, WORK_FOLDER, error, refusal);
    }
    changes->index = cli_format("GIT_INDEX_FILE=%s/" WORK_FOLDER "/index", changes->git_folder);
    changes->objects = cli_format("GIT_OBJECT_DIRECTORY=%s/" OBJECTS_FOLDER, changes->git_folder);
    return changes->index == NULL || changes->objects == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** The last commit's files as the index, so a tracked file .gitignore names is compared too; `tree` is NULL without one. */
static naula_status read_last_commit(const ci_changes *changes, char **tree, naula_refusal *refusal) {
    const char *find[] = {"rev-parse", "--verify", "--quiet", "HEAD^{tree}", NULL};
    const char *read[] = {"read-tree", "HEAD", NULL};
    naula_run_result found;
    *tree = NULL;
    naula_status status = run_git(changes, find, &found, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (found.exit_code == 0) {
        *tree = found.output;
        found.output = NULL;
        status = ask_git(changes, read, NULL, NULL, refusal);
    }
    naula_run_result_release(&found);
    return status;
}

/** Writes the folder as a tree and answers its id with its line end. */
static naula_status write_folder(const ci_changes *changes, char **tree, naula_refusal *refusal) {
    const char *add[] = {"-c", "core.splitIndex=false", "add", "--all", NULL};
    const char *write[] = {"write-tree", NULL};
    size_t length = 0;
    naula_status status = ask_git(changes, add, NULL, NULL, refusal);
    return status == NAULA_OK ? ask_git(changes, write, tree, &length, refusal) : status;
}

naula_status ci_changes_start(const char *repository, ci_changes *changes, naula_refusal *refusal) {
    char *committed = NULL;
    memset(changes, 0, sizeof *changes);
    changes->repository = repository;
    naula_status status = find_git_folder(changes, refusal);
    if (status == NAULA_OK) {
        status = take_lock(changes, refusal);
    }
    if (status == NAULA_OK) {
        status = make_work_folder(changes, refusal);
    }
    if (status == NAULA_OK) {
        status = read_last_commit(changes, &committed, refusal);
    }
    if (status == NAULA_OK) {
        status = write_folder(changes, &changes->before, refusal);
    }
    changes->was_changed = status == NAULA_OK && (committed == NULL || strcmp(committed, changes->before) != 0);
    naula_memory_release(committed);
    return status;
}

naula_status ci_changes_paths(ci_changes *changes, char **paths, size_t *length, naula_refusal *refusal) {
    *paths = NULL;
    *length = 0;
    naula_status status = write_folder(changes, &changes->after, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    changes->before[strcspn(changes->before, "\r\n")] = '\0';
    changes->after[strcspn(changes->after, "\r\n")] = '\0';
    const char *compare[] = {"diff-tree", "-r", "-z", "--name-only", "--no-renames", changes->before, changes->after, NULL};
    return ask_git(changes, compare, paths, length, refusal);
}

naula_status ci_changes_ignored(const ci_changes *changes, const char *path, int *ignored, naula_refusal *refusal) {
    const char *list[] = {"--literal-pathspecs", "ls-files", "--", path, NULL};
    char *listed = NULL;
    size_t length = 0;
    naula_status status = ask_git(changes, list, &listed, &length, refusal);
    *ignored = length == 0;
    naula_memory_release(listed);
    return status;
}

void ci_changes_end(ci_changes *changes) {
    if (changes->index != NULL) {
        unsigned long error = 0;
        remove_work_folder(changes, &error);
    }
    disk_lock_release(changes->lock);
    naula_memory_release(changes->git_folder);
    naula_memory_release(changes->index);
    naula_memory_release(changes->objects);
    naula_memory_release(changes->alternates);
    naula_memory_release(changes->before);
    naula_memory_release(changes->after);
    memset(changes, 0, sizeof *changes);
}
