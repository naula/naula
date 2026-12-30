#include "ci_commit.h"

#include <stdio.h>
#include <string.h>

#include "ci_git.h"
#include "ci_made.h"
#include "ci_remote.h"
#include "cli.h"
#include "disk.h"
#include "naula/memory.h"

#define ATTEMPT_LIMIT 5
#define BATCH_LIMIT 20
#define PLAIN_MODE "100644"
#define PROGRAM_MODE "100755"

/** What git holds at one path: `mode`, `blob` and `path` lie in the text of the tree they were read from. */
typedef struct tree_entry {
    const char *mode;
    const char *blob;
    const char *path;
} tree_entry;

typedef struct tree_files {
    char *text;
    tree_entry *entries;
    size_t count;
} tree_files;

/** The files the commit changes, `blob` NULL for one it removes. */
typedef struct change_list {
    tree_entry *items;
    size_t count;
} change_list;

static void release_tree(tree_files *tree) {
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

static naula_status keep_named(tree_files *tree, size_t length, const ci_job *job) {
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
        if (split_line(line, &entry) && ci_made_is_named(job, entry.path)) {
            tree->entries[tree->count++] = entry;
        }
    }
    return NAULA_OK;
}

/** The files of `commit` the job's `writes` name. */
static naula_status read_tree(const ci_git *git, const char *commit, const ci_job *job, tree_files *tree,
                              naula_refusal *refusal) {
    const char *list[] = {"ls-tree", "-r", "-z", "--full-tree", commit, NULL};
    naula_run_result listed;
    memset(tree, 0, sizeof *tree);
    naula_status status = ci_git_run(git, list, &listed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    tree->text = listed.output;
    listed.output = NULL;
    status = keep_named(tree, listed.output_length, job);
    naula_run_result_release(&listed);
    return status;
}

static const tree_entry *find_entry(const tree_files *tree, const char *path) {
    for (size_t index = 0; index < tree->count; index++) {
        if (strcmp(tree->entries[index].path, path) == 0) {
            return &tree->entries[index];
        }
    }
    return NULL;
}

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

/** What a job made and where: the checkout it is compared with, and the folder its files lie in. */
typedef struct made_work {
    const char *repository;
    const char *folder;
    const ci_job *job;
    const ci_made *made;
} made_work;

static naula_status read_plain(const char *path, uint8_t **bytes, size_t *length) {
    unsigned long error = 0;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_file_read(path, bytes, length, &error);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/**
 * Whether the job left the file as a checkout lays it down, which the repo's attributes let differ from what git holds
 * (`ident`, `eol`): committing those bytes would change the file anew after every run.
 */
static naula_status is_as_checked_out(const made_work *work, const char *path, int *is_same) {
    uint8_t *made = NULL;
    uint8_t *laid = NULL;
    size_t made_length = 0;
    size_t laid_length = 0;
    char *made_path = ci_made_place(work->folder, path);
    char *laid_path = cli_join(work->repository, path);
    naula_status status = read_plain(made_path, &made, &made_length);
    if (status == NAULA_OK) {
        status = read_plain(laid_path, &laid, &laid_length);
    }
    *is_same = made != NULL && laid != NULL && made_length == laid_length && memcmp(made, laid, made_length) == 0;
    naula_memory_release(made);
    naula_memory_release(laid);
    naula_memory_release(made_path);
    naula_memory_release(laid_path);
    return status;
}

/** Adds the change that turns the file at the tip into the one made, NULL for none, unless they are the same. */
static naula_status add_change(const made_work *work, const char *path, const char *blob, const tree_entry *tip,
                               const tree_entry *base, change_list *changes, naula_refusal *refusal) {
    const char *tip_blob = tip == NULL ? NULL : tip->blob;
    int is_same = is_same_blob(blob, tip_blob);
    if (tip != NULL && strcmp(tip->mode, PLAIN_MODE) != 0 && strcmp(tip->mode, PROGRAM_MODE) != 0) {
        naula_refuse(refusal, "ci-file-not-plain", "take it out of writes, or make it a plain file by hand",
                     "%.600s is a link or a submodule in the default branch", path);
        return NAULA_REFUSED;
    }
    if (is_same) {
        return NAULA_OK;
    }
    if (!is_same_blob(tip_blob, base == NULL ? NULL : base->blob)) {
        naula_refuse(refusal, "ci-changed-meanwhile", "run the job again, from the newest commit",
                     "somebody changed %.600s in the default branch after the job started", path);
        return NAULA_REFUSED;
    }
    naula_status status = blob == NULL || tip == NULL ? NAULA_OK : is_as_checked_out(work, path, &is_same);
    if (status != NAULA_OK || is_same) {
        return status;
    }
    changes->items[changes->count++] = (tree_entry){tip == NULL ? PLAIN_MODE : tip->mode, blob, path};
    return NAULA_OK;
}

static naula_status compare(const made_work *work, const tree_files *tip, const tree_files *base, change_list *changes,
                            naula_refusal *refusal) {
    const ci_made *made = work->made;
    naula_status status = NAULA_OK;
    changes->items = naula_memory_allocate((made->count + tip->count + 1) * sizeof *changes->items);
    if (changes->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; status == NAULA_OK && index < made->count; index++) {
        const char *path = made->files[index].path;
        status = add_change(work, path, made->files[index].blob, find_entry(tip, path), find_entry(base, path), changes,
                            refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < tip->count; index++) {
        const char *path = tip->entries[index].path;
        if (!is_made(made, path)) {
            status = add_change(work, path, NULL, &tip->entries[index], find_entry(base, path), changes, refusal);
        }
    }
    return status;
}

/**
 * Puts files into the index, or takes them out.
 *
 * @implNote git takes a file out only where it knows a work tree, and touches nothing in the one named here.
 */
static naula_status stage_batch(const ci_git *git, const tree_entry *changes, size_t count, naula_refusal *refusal) {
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
    naula_status status = made < count ? NAULA_OUT_OF_MEMORY : ci_git_ask(git, arguments, NULL, refusal);
    for (size_t index = 0; index < made; index++) {
        naula_memory_release(entries[index]);
    }
    return status;
}

static naula_status make_commit(const ci_git *git, const ci_job *job, const char *tip, const change_list *changes,
                                char commit[65], naula_refusal *refusal) {
    char tree[65];
    char message[CI_JOB_NAME_LIMIT + 64];
    snprintf(message, sizeof message, "chore(%.*s): update the files the job makes", CI_JOB_NAME_LIMIT, job->name);
    const char *read[] = {"read-tree", tip, NULL};
    const char *write[] = {"write-tree", NULL};
    const char *make[] = {"commit-tree", "-p", tip, "-m", message, tree, NULL};
    naula_status status = ci_git_ask(git, read, NULL, refusal);
    for (size_t first = 0; status == NAULA_OK && first < changes->count; first += BATCH_LIMIT) {
        size_t rest = changes->count - first;
        status = stage_batch(git, changes->items + first, rest < BATCH_LIMIT ? rest : BATCH_LIMIT, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_git_ask(git, write, tree, refusal);
    }
    return status == NAULA_OK ? ci_git_ask(git, make, commit, refusal) : status;
}

/** Hands git the `name <mail>` of the variable `source` as the two it reads for `role`. */
static naula_status set_person(ci_git *git, const char *source, const char *role, naula_refusal *refusal) {
    char *person = cli_environment(source);
    size_t name_length = person == NULL ? 0 : strcspn(person, "<>\r\n");
    const char *mail = person == NULL ? "" : person + name_length;
    size_t mail_length = *mail == '<' ? strcspn(mail + 1, "<>\r\n") : 0;
    naula_status status = NAULA_OK;
    if (name_length < 2 || person[name_length - 1] != ' ' || mail_length == 0 || strcmp(mail + 1 + mail_length, ">") != 0) {
        naula_refuse(refusal, "ci-person-invalid", "set it to name <mail>", "%s is not a name and a mail address", source);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = ci_git_set(git, cli_format("GIT_%s_NAME=%.*s", role, (int)name_length - 1, person));
    }
    if (status == NAULA_OK) {
        status = ci_git_set(git, cli_format("GIT_%s_EMAIL=%.*s", role, (int)mail_length, mail + 1));
    }
    naula_memory_release(person);
    return status;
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
static naula_status commit_on(const ci_remote *remote, const made_work *work,
                              const char *tip, change_list *changes, char commit[65],
                              naula_refusal *refusal) {
    tree_files now = {NULL, NULL, 0};
    tree_files before = {NULL, NULL, 0};
    commit[0] = '\0';
    naula_status status = read_tree(remote->git, tip, work->job, &now, refusal);
    if (status == NAULA_OK) {
        status = read_tree(remote->git, work->made->base, work->job, &before, refusal);
    }
    if (status == NAULA_OK) {
        status = compare(work, &now, &before, changes, refusal);
    }
    if (status == NAULA_OK && changes->count > 0) {
        status = make_commit(remote->git, work->job, tip, changes, commit, refusal);
    }
    if (status == NAULA_OK && changes->count == 0) {
        fputs("nothing differs from the default branch, so nothing is committed\n", stdout);
    } else if (status == NAULA_OK) {
        status = ci_remote_push(remote, commit, refusal);
        if (status == NAULA_OK) {
            print_commit(remote, commit, changes);
        }
    }
    release_tree(&now);
    release_tree(&before);
    return status;
}

/** Commits again as long as the push was refused because the default branch moved, which a new tip shows. */
static naula_status commit_on_newest(const ci_remote *remote, const made_work *work,
                                     naula_refusal *refusal) {
    char tip[65];
    char moved[65];
    char commit[65];
    naula_status status = ci_remote_fetch_tip(remote, tip, refusal);
    for (int attempt = 1; status == NAULA_OK; attempt++) {
        change_list changes = {NULL, 0};
        naula_refusal ignored = cli_fresh_refusal();
        status = commit_on(remote, work, tip, &changes, commit, refusal);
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

static naula_status commit_with(ci_git *git, const char *repository, const ci_job *job, const char *folder,
                                ci_made *made, naula_refusal *refusal) {
    const made_work work = {repository, folder, job, made};
    ci_remote remote;
    memset(&remote, 0, sizeof remote);
    naula_status status = ci_git_open(folder, made->base, git, refusal);
    if (status == NAULA_OK) {
        status = set_person(git, "NAULA_CI_AUTHOR", "AUTHOR", refusal);
    }
    if (status == NAULA_OK) {
        status = set_person(git, "NAULA_CI_COMMITTER", "COMMITTER", refusal);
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
        status = commit_on_newest(&remote, &work, refusal);
    }
    ci_remote_close(&remote);
    return status;
}

/** A host reads a line of a job's log that starts in its own way as a command, and paths and git's words stand in ours. */
static void keep_on_one_line(naula_refusal *refusal) {
    for (char *at = refusal->detail; *at != '\0'; at++) {
        *at = *at == '\n' || *at == '\r' ? ' ' : *at;
    }
}

naula_status ci_commit_job(const char *repository, const ci_job *job, const char *folder, naula_refusal *refusal) {
    ci_made made;
    ci_git git;
    memset(&git, 0, sizeof git);
    if (job->writes.count == 0) {
        naula_refuse(refusal, "ci-job-writes-nothing", "name the files it makes in its writes",
                     "%s has no writes, so there is nothing to commit", job->name);
        return NAULA_REFUSED;
    }
    naula_status status = ci_made_handed_over(job, folder, &made, refusal);
    if (status == NAULA_OK) {
        status = commit_with(&git, repository, job, folder, &made, refusal);
    }
    naula_status closed = ci_git_close(&git, status == NAULA_OK ? refusal : NULL);
    ci_made_release(&made);
    keep_on_one_line(refusal);
    return status == NAULA_OK ? closed : status;
}
