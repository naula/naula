#include "ci_promote.h"

#include <stdio.h>
#include <string.h>

#include "ci_commit_git.h"
#include "ci_git.h"
#include "ci_mark.h"
#include "ci_remote.h"
#include "ci_tree.h"
#include "cli.h"
#include "naula/memory.h"

#define ATTEMPT_LIMIT 5
#define SHORT_ID 9
#define BRANCH_START "refs/heads/"

static const char *const CARRY_FIX = "git cherry-pick it onto development and push that; for a merge add -m 1";

typedef struct promotion {
    const ci_commit_git *git;
    const ci_file *file;
    const ci_job *job;
    const ci_remote *remote;
    char commit[65];
    char tip[65];
    char development[65];
} promotion;

/** Paths git printed, each ended by a NUL. */
typedef struct path_list {
    char *text;
    size_t length;
} path_list;

static const char *branch_name(const promotion *merge) {
    return merge->remote->branch + strlen(BRANCH_START);
}

static naula_status is_ancestor(const promotion *merge, const char *ancestor, const char *descendant, int *answer,
                                naula_refusal *refusal) {
    char *without = cli_format("^%s", descendant);
    const char *count[] = {"rev-list", "--count", "--max-count=1", ancestor, without, NULL};
    char missing[65] = "";
    naula_status status = without == NULL ? NAULA_OUT_OF_MEMORY : ci_commit_git_ask(merge->git, count, missing, refusal);
    naula_memory_release(without);
    *answer = strcmp(missing, "0") == 0;
    return status;
}

/** Keeps of the paths git prints those no job writes, which alone tell whether a branch holds work of its own. */
static naula_status read_paths(const promotion *merge, const char *const *arguments, path_list *paths,
                               naula_refusal *refusal) {
    naula_run_result listed = {0};
    *paths = (path_list){NULL, 0};
    naula_status status = ci_commit_git_run(merge->git, arguments, &listed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t at = 0; at < listed.output_length;) {
        const char *path = listed.output + at;
        size_t size = strlen(path) + 1;
        at += size;
        if (!ci_tree_is_named(merge->file->jobs, merge->file->job_count, path)) {
            memmove(listed.output + paths->length, path, size);
            paths->length += size;
        }
    }
    paths->text = listed.output;
    listed.output = NULL;
    naula_run_result_release(&listed);
    return NAULA_OK;
}

static naula_status differing_paths(const promotion *merge, const char *left, const char *right, path_list *paths,
                                    naula_refusal *refusal) {
    const char *compare[] = {"diff-tree", "-r", "-z", "--no-renames", "--name-only", left, right, NULL};
    return read_paths(merge, compare, paths, refusal);
}

static int holds_path(const path_list *paths, const char *path) {
    for (size_t at = 0; at < paths->length; at += strlen(paths->text + at) + 1) {
        if (strcmp(paths->text + at, path) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Whether the merge `parents` names, `<merge> <first> <second>`, holds what a commit the promoted one has holds. */
static naula_status is_promotion(const promotion *merge, const char *parents, char id[65], int *answer,
                                 naula_refusal *refusal) {
    char first[65];
    char second[65];
    char more[2];
    path_list paths = {NULL, 0};
    *answer = 0;
    if (sscanf(parents, "%64s %64s %64s %1s", id, first, second, more) != 3) {
        return NAULA_OK;
    }
    naula_status status = is_ancestor(merge, second, merge->commit, answer, refusal);
    if (status == NAULA_OK && *answer) {
        status = differing_paths(merge, id, second, &paths, refusal);
        *answer = paths.length == 0;
    }
    naula_memory_release(paths.text);
    return status;
}

/** The newest such merge of the default branch: what came before it was judged then. `last` is left empty for none. */
static naula_status find_last_promotion(const promotion *merge, char last[65], naula_refusal *refusal) {
    char *without = cli_format("^%s", merge->commit);
    const char *list[] = {"rev-list", "--first-parent", "--merges", "--parents", merge->tip, without, NULL};
    naula_run_result listed = {0};
    int is_found = 0;
    last[0] = '\0';
    naula_status status = without == NULL ? NAULA_OUT_OF_MEMORY : ci_commit_git_run(merge->git, list, &listed, refusal);
    naula_memory_release(without);
    if (status != NAULA_OK) {
        return status;
    }
    for (char *line = listed.output; status == NAULA_OK && !is_found && *line != '\0';) {
        size_t length = strcspn(line, "\n");
        char *next = line + length + (line[length] == '\n');
        line[length] = '\0';
        status = is_promotion(merge, line, last, &is_found, refusal);
        line = next;
    }
    if (!is_found) {
        last[0] = '\0';
    }
    naula_run_result_release(&listed);
    return status;
}

/**
 * Refuses the first commit `kind` lists that changed a file the promoted commit has otherwise: a commit is carried once that
 * one holds its patch or, for the files it changed, the same content.
 */
static naula_status refuse_uncarried(const promotion *merge, const char *last, const char *kind, const char *combined,
                                     const path_list *differing, naula_refusal *refusal) {
    char *range = cli_format("%s...%s", merge->commit, merge->tip);
    char *without = last[0] == '\0' ? NULL : cli_format("^%s", last);
    const char *list[] = {"rev-list", "--reverse", "--right-only", "--cherry-pick", kind, range, without, NULL};
    naula_run_result listed = {0};
    naula_status status = range == NULL || (without == NULL && last[0] != '\0')
                              ? NAULA_OUT_OF_MEMORY
                              : ci_commit_git_run(merge->git, list, &listed, refusal);
    naula_memory_release(range);
    naula_memory_release(without);
    if (status != NAULA_OK) {
        return status;
    }
    for (char *id = strtok(listed.output, "\r\n"); status == NAULA_OK && id != NULL; id = strtok(NULL, "\r\n")) {
        const char *changed[] = {"diff-tree", "-r", "-z", "--no-renames", "--no-commit-id", "--name-only", "--root", combined, id,
                                 NULL};
        path_list paths;
        status = read_paths(merge, changed, &paths, refusal);
        for (size_t at = 0; status == NAULA_OK && at < paths.length; at += strlen(paths.text + at) + 1) {
            if (holds_path(differing, paths.text + at)) {
                naula_refuse_on_one_line(refusal, "ci-default-branch-ahead", CARRY_FIX,
                                         "%.100s holds %s, which changes %.400s and is not on development", branch_name(merge), id,
                                         paths.text + at);
                status = NAULA_REFUSED;
            }
        }
        naula_memory_release(paths.text);
    }
    naula_run_result_release(&listed);
    return status;
}

/** @implNote A merge shows with `--cc` only what it holds otherwise than each parent, so work nobody committed but in it. */
static naula_status refuse_work_it_would_drop(const promotion *merge, naula_refusal *refusal) {
    char last[65];
    path_list differing;
    naula_status status = differing_paths(merge, merge->commit, merge->tip, &differing, refusal);
    if (status == NAULA_OK && differing.length > 0) {
        status = find_last_promotion(merge, last, refusal);
        if (status == NAULA_OK) {
            status = refuse_uncarried(merge, last, "--no-merges", "-m", &differing, refusal);
        }
        if (status == NAULA_OK) {
            status = refuse_uncarried(merge, last, "--merges", "--cc", &differing, refusal);
        }
    }
    naula_memory_release(differing.text);
    return status;
}

/** Gives the index, which holds the promoted commit, the default branch's own state of every file a job writes. */
static naula_status stage_made_files(const promotion *merge, naula_refusal *refusal) {
    tree_files ours = {NULL, NULL, 0};
    tree_files theirs = {NULL, NULL, 0};
    tree_entry *changes = NULL;
    size_t count = 0;
    naula_status status = ci_tree_read(merge->git, merge->tip, merge->file->jobs, merge->file->job_count, &ours, refusal);
    if (status == NAULA_OK) {
        status = ci_tree_read(merge->git, merge->commit, merge->file->jobs, merge->file->job_count, &theirs, refusal);
    }
    if (status == NAULA_OK) {
        changes = naula_memory_allocate((ours.count + theirs.count + 1) * sizeof *changes);
        status = changes == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && index < theirs.count; index++) {
        if (ci_tree_find(&ours, theirs.entries[index].path) == NULL) {
            changes[count++] = (tree_entry){NULL, NULL, theirs.entries[index].path};
        }
    }
    for (size_t index = 0; status == NAULA_OK && index < ours.count; index++) {
        changes[count++] = ours.entries[index];
    }
    if (status == NAULA_OK) {
        status = ci_tree_stage(merge->git, changes, count, refusal);
    }
    naula_memory_release(changes);
    ci_tree_release(&ours);
    ci_tree_release(&theirs);
    return status;
}

static naula_status make_merge(const promotion *merge, char made[65], naula_refusal *refusal) {
    char tree[65];
    char *message = cli_format("chore: merge %.*s into %s", SHORT_ID, merge->commit, branch_name(merge));
    const char *read[] = {"read-tree", merge->commit, NULL};
    const char *write[] = {"write-tree", NULL};
    const char *make[] = {"commit-tree", "-p", merge->tip, "-p", merge->commit, "-m", message, tree, NULL};
    naula_status status = message == NULL ? NAULA_OUT_OF_MEMORY : ci_commit_git_ask(merge->git, read, NULL, refusal);
    if (status == NAULA_OK) {
        status = stage_made_files(merge, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_commit_git_ask(merge->git, write, tree, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_commit_git_ask(merge->git, make, made, refusal);
    }
    naula_memory_release(message);
    return status;
}

/** @implNote Only the two branches were fetched, so a commit of another one is not there, which git calls a bad object. */
static naula_status require_on_development(const promotion *merge, naula_refusal *refusal) {
    char *commit = cli_format("%s^{commit}", merge->commit);
    const char *find[] = {"rev-parse", "--verify", "--quiet", commit, NULL};
    naula_refusal ignored = cli_fresh_refusal();
    int is_there = 0;
    naula_status status = commit == NULL ? NAULA_OUT_OF_MEMORY : ci_commit_git_ask(merge->git, find, NULL, &ignored);
    naula_memory_release(commit);
    status = status == NAULA_OK        ? is_ancestor(merge, merge->commit, merge->development, &is_there, refusal)
             : status == NAULA_REFUSED ? NAULA_OK
                                       : status;
    if (status == NAULA_OK && !is_there) {
        naula_refuse_on_one_line(refusal, "ci-not-on-development", "push it to development first, or run the job there",
                                 "%s is not on development, and only a commit there is promoted", merge->commit);
        return NAULA_REFUSED;
    }
    return status;
}

static naula_status require_common_history(const promotion *merge, naula_refusal *refusal) {
    const char *list[] = {"rev-list", "--max-parents=0", merge->tip, NULL};
    naula_run_result listed = {0};
    int is_shared = 0;
    naula_status status = ci_commit_git_run(merge->git, list, &listed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (char *id = strtok(listed.output, "\r\n"); status == NAULA_OK && !is_shared && id != NULL; id = strtok(NULL, "\r\n")) {
        status = is_ancestor(merge, id, merge->commit, &is_shared, refusal);
    }
    naula_run_result_release(&listed);
    if (status == NAULA_OK && !is_shared) {
        naula_refuse_on_one_line(refusal, "ci-no-common-history", "join the two histories by hand",
                                 "%.100s and development share no commit", branch_name(merge));
        return NAULA_REFUSED;
    }
    return status;
}

/** One merge onto the tip as it stands, with `made` left empty where the default branch has the commit already. */
static naula_status merge_once(const promotion *merge, char made[65], naula_refusal *refusal) {
    int is_there = 0;
    made[0] = '\0';
    naula_status status = require_on_development(merge, refusal);
    if (status == NAULA_OK) {
        status = is_ancestor(merge, merge->commit, merge->tip, &is_there, refusal);
    }
    if (status == NAULA_OK && is_there) {
        cli_print_plain_format(stdout, "%s has %s already", branch_name(merge), merge->commit);
        fputs("\n", stdout);
        return NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = require_common_history(merge, refusal);
    }
    if (status == NAULA_OK) {
        status = refuse_work_it_would_drop(merge, refusal);
    }
    if (status == NAULA_OK) {
        status = make_merge(merge, made, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_mark_and_push(merge->remote, &merge->job->marks, made, refusal);
    }
    if (status == NAULA_OK) {
        cli_print_plain_format(stdout, "promoted %s to %s as %s", merge->commit, branch_name(merge), made);
        fputs("\n", stdout);
    }
    return status;
}

/** Merges again as long as the push was refused because the default branch moved, which a new tip shows. */
static naula_status merge_onto_newest(promotion *merge, naula_refusal *refusal) {
    naula_status status = ci_remote_fetch_branches(merge->remote, merge->tip, merge->development, refusal);
    for (int attempt = 1; status == NAULA_OK; attempt++) {
        char made[65];
        char before[65];
        naula_refusal ignored = cli_fresh_refusal();
        status = merge_once(merge, made, refusal);
        memcpy(before, merge->tip, sizeof before);
        int is_push_refused = status == NAULA_REFUSED && made[0] != '\0';
        if (!is_push_refused || attempt == ATTEMPT_LIMIT ||
            ci_remote_fetch_branches(merge->remote, merge->tip, merge->development, &ignored) != NAULA_OK ||
            strcmp(before, merge->tip) == 0) {
            break;
        }
        status = NAULA_OK;
    }
    return status;
}

static naula_status read_commit(const char *repository, char commit[65], naula_refusal *refusal) {
    const char *find[] = {"rev-parse", "--verify", "HEAD^{commit}", NULL};
    naula_run_result found;
    naula_status status = ci_git_answer(repository, find, &found, refusal);
    if (status == NAULA_OK) {
        snprintf(commit, 65, "%.*s", (int)strcspn(found.output, "\r\n"), found.output);
        naula_run_result_release(&found);
    }
    return status;
}

static naula_status promote_with(ci_commit_git *git, const char *repository, const ci_file *file, const ci_job *job,
                                 const char *folder, naula_refusal *refusal) {
    ci_remote remote;
    promotion merge = {.git = git, .file = file, .job = job, .remote = &remote};
    memset(&remote, 0, sizeof remote);
    naula_status status = read_commit(repository, merge.commit, refusal);
    if (status == NAULA_OK) {
        status = ci_commit_git_open(folder, merge.commit, git, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_commit_git_set_people(git, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_remote_open(git, repository, &remote, refusal);
    }
    if (status == NAULA_OK && strcmp(remote.branch, BRANCH_START "development") == 0) {
        naula_refuse_on_one_line(refusal, "ci-nothing-to-promote-to", "make main the default branch there, or take the job out",
                                 "the default branch of the home is development itself");
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = merge_onto_newest(&merge, refusal);
    }
    ci_remote_close(&remote);
    return status;
}

naula_status ci_promote(const char *repository, const ci_file *file, const ci_job *job, const char *folder,
                        naula_refusal *refusal) {
    ci_commit_git git;
    memset(&git, 0, sizeof git);
    if (!job->promotes) {
        naula_refuse_on_one_line(refusal, "ci-job-does-not-promote", "name the job whose does is promote",
                                 "%s is another kind of job", job->name);
        return NAULA_REFUSED;
    }
    naula_status status = promote_with(&git, repository, file, job, folder, refusal);
    naula_status closed = ci_commit_git_close(&git, status == NAULA_OK ? refusal : NULL);
    cli_keep_on_one_line(refusal);
    return status == NAULA_OK ? closed : status;
}
