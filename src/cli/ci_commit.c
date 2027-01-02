#include "ci_commit.h"

#include <stdio.h>
#include <string.h>

#include "ci_commit_git.h"
#include "ci_made.h"
#include "ci_mark.h"
#include "ci_remote.h"
#include "ci_tree.h"
#include "cli.h"
#include "naula/memory.h"

#define ATTEMPT_LIMIT 5
#define PLAIN_MODE "100644"
#define PROGRAM_MODE "100755"

/** The files the commit changes, `blob` NULL for one it removes. */
typedef struct change_list {
    tree_entry *items;
    size_t count;
} change_list;

static int is_made(const ci_made *made, const char *path) {
    for (size_t index = 0; index < made->count; index++) {
        if (strcmp(made->files[index].path, path) == 0) {
            return 1;
        }
    }
    return 0;
}

static int is_same_blob(const char *left, const char *right) {
    return left == right || (left != NULL && right != NULL && strcmp(left, right) == 0);
}

/** Adds the change that turns the file at the tip into the one made, NULL for none, unless they are the same. */
static naula_status add_change(const char *path, const ci_made_file *made, const tree_entry *tip, const tree_entry *base,
                               change_list *changes, naula_refusal *refusal) {
    const char *tip_blob = tip == NULL ? NULL : tip->blob;
    const char *blob = made == NULL ? NULL : made->blob;
    int is_unchanged = made != NULL && made->is_unchanged;
    if (is_unchanged && base == NULL) {
        return ci_made_refuse_contradiction(path, refusal);
    }
    if (tip != NULL && strcmp(tip->mode, PLAIN_MODE) != 0 && strcmp(tip->mode, PROGRAM_MODE) != 0) {
        naula_refuse_on_one_line(refusal, "ci-file-not-plain", "take it out of writes, or make it a plain file by hand",
                                 "%.600s is a link or a submodule in the default branch", path);
        return NAULA_REFUSED;
    }
    if (is_same_blob(blob, tip_blob)) {
        return NAULA_OK;
    }
    if (!is_same_blob(tip_blob, base == NULL ? NULL : base->blob)) {
        naula_refuse_on_one_line(refusal, "ci-changed-meanwhile", "run the job again, from the newest commit",
                                 "somebody changed %.600s in the default branch after the job started", path);
        return NAULA_REFUSED;
    }
    if (is_unchanged) {
        return NAULA_OK;
    }
    changes->items[changes->count++] = (tree_entry){tip == NULL ? PLAIN_MODE : tip->mode, blob, path};
    return NAULA_OK;
}

static naula_status compare(const ci_made *made, const tree_files *tip, const tree_files *base, change_list *changes,
                            naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    changes->items = naula_memory_allocate((made->count + tip->count + 1) * sizeof *changes->items);
    if (changes->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; status == NAULA_OK && index < made->count; index++) {
        const char *path = made->files[index].path;
        status = add_change(path, &made->files[index], ci_tree_find(tip, path), ci_tree_find(base, path), changes, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < tip->count; index++) {
        const char *path = tip->entries[index].path;
        if (!is_made(made, path)) {
            status = add_change(path, NULL, &tip->entries[index], ci_tree_find(base, path), changes, refusal);
        }
    }
    return status;
}

static naula_status make_commit(const ci_commit_git *git, const ci_job *job, const char *tip, const change_list *changes,
                                char commit[65], naula_refusal *refusal) {
    char tree[65];
    char message[128];
    snprintf(message, sizeof message, "chore(%.64s): update the files the job makes", job->name);
    const char *read[] = {"read-tree", tip, NULL};
    const char *write[] = {"write-tree", NULL};
    const char *make[] = {"commit-tree", "-p", tip, "-m", message, tree, NULL};
    naula_status status = ci_commit_git_ask(git, read, NULL, refusal);
    if (status == NAULA_OK) {
        status = ci_tree_stage(git, changes->items, changes->count, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_commit_git_ask(git, write, tree, refusal);
    }
    return status == NAULA_OK ? ci_commit_git_ask(git, make, commit, refusal) : status;
}

static void print_commit(const ci_remote *remote, const char *commit, const change_list *changes) {
    for (size_t index = 0; index < changes->count; index++) {
        const tree_entry *change = &changes->items[index];
        cli_print_plain_format(stdout, "%s %s", change->blob == NULL ? "removed" : "wrote", change->path);
        fputs("\n", stdout);
    }
    cli_print_plain_format(stdout, "committed %s to %s", commit, remote->branch + strlen("refs/heads/"));
    fputs("\n", stdout);
}

/** One commit on `tip`, with `commit` left empty where nothing differs. */
static naula_status commit_on(const ci_remote *remote, const ci_job *job, const ci_made *made,
                              const char *tip, change_list *changes, char commit[65],
                              naula_refusal *refusal) {
    tree_files now = {NULL, NULL, 0};
    tree_files before = {NULL, NULL, 0};
    commit[0] = '\0';
    naula_status status = ci_tree_read(remote->git, tip, job, 1, &now, refusal);
    if (status == NAULA_OK) {
        status = ci_tree_read(remote->git, made->base, job, 1, &before, refusal);
    }
    if (status == NAULA_OK) {
        status = compare(made, &now, &before, changes, refusal);
    }
    if (status == NAULA_OK && changes->count > 0) {
        status = make_commit(remote->git, job, tip, changes, commit, refusal);
    }
    if (status == NAULA_OK && changes->count == 0) {
        fputs("nothing differs from the default branch, so nothing is committed\n", stdout);
    } else if (status == NAULA_OK) {
        status = ci_mark_and_push(remote, &job->marks, commit, refusal);
        if (status == NAULA_OK) {
            print_commit(remote, commit, changes);
        }
    }
    ci_tree_release(&now);
    ci_tree_release(&before);
    return status;
}

/** Commits again as long as the push was refused because the default branch moved, which a new tip shows. */
static naula_status commit_on_newest(const ci_remote *remote, const ci_job *job, const ci_made *made,
                                     naula_refusal *refusal) {
    char tip[65];
    char moved[65];
    char commit[65];
    naula_status status = ci_remote_fetch_tip(remote, tip, refusal);
    for (int attempt = 1; status == NAULA_OK; attempt++) {
        change_list changes = {NULL, 0};
        naula_refusal ignored = cli_fresh_refusal();
        status = commit_on(remote, job, made, tip, &changes, commit, refusal);
        naula_memory_release(changes.items);
        int is_push_refused = status == NAULA_REFUSED && commit[0] != '\0';
        if (!is_push_refused || attempt == ATTEMPT_LIMIT || ci_remote_fetch_tip(remote, moved, &ignored) != NAULA_OK ||
            strcmp(moved, tip) == 0) {
            break;
        }
        memcpy(tip, moved, sizeof tip);
        status = NAULA_OK;
    }
    return status;
}

static naula_status commit_with(ci_commit_git *git, const char *repository, const ci_job *job, const char *folder,
                                ci_made *made, naula_refusal *refusal) {
    ci_remote remote;
    memset(&remote, 0, sizeof remote);
    naula_status status = ci_commit_git_open(folder, made->base, git, refusal);
    if (status == NAULA_OK) {
        status = ci_commit_git_set_people(git, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_made_store(git, folder, made, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_remote_open(git, repository, &remote, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_remote_fetch_commit(&remote, made->base, refusal);
    }
    if (status == NAULA_OK) {
        status = commit_on_newest(&remote, job, made, refusal);
    }
    ci_remote_close(&remote);
    return status;
}

naula_status ci_commit_job(const char *repository, const ci_job *job, const char *folder, naula_refusal *refusal) {
    ci_made made;
    ci_commit_git git;
    memset(&git, 0, sizeof git);
    if (job->writes.count == 0) {
        naula_refuse_on_one_line(refusal, "ci-job-writes-nothing", "name the files it makes in its writes",
                                 "%s has no writes, so there is nothing to commit", job->name);
        return NAULA_REFUSED;
    }
    naula_status status = ci_made_handed_over(job, folder, &made, refusal);
    if (status == NAULA_OK) {
        status = commit_with(&git, repository, job, folder, &made, refusal);
    }
    naula_status closed = ci_commit_git_close(&git, status == NAULA_OK ? refusal : NULL);
    ci_made_release(&made);
    cli_keep_on_one_line(refusal);
    return status == NAULA_OK ? closed : status;
}
