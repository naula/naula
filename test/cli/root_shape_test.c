#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "disk.h"
#include "naula/json.h"
#include "naula/memory.h"

/**
 * A root as a person has it before naula ever ran there: clones made by hand where their links will go, linked worktrees
 * beside, inside and far from their clones, work nobody committed or pushed, two clones of one repo, archived clones,
 * and folders that are no repos. What every one of them holds is written down, naula lays the root out, and each is held
 * against what was written down, wherever it stands by then.
 */

#define TREE_LIMIT 56
#define RECORD_SIZE (24 * 1024)

/**
 * A clone, known again by the `marker` in its configuration, or a worktree, by its branch in the clone's own list. One
 * that `may_go` is archived, clean and wholly on its host.
 */
typedef struct tree {
    char path[1300];
    char name[64];
    int owner;
    int may_go;
    char record[RECORD_SIZE];
} tree;

static tree trees[TREE_LIMIT];
static size_t tree_count;
static char root[1024];

static void at_root(char *out, const char *relative) {
    snprintf(out, 1300, "%s/%s", root, relative);
}

static void write_below(const char *folder, const char *name, const char *text) {
    char path[1500];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    write_text(path, text);
}

static void append_output(char *record, const char *label, const char *directory, const char *const *arguments) {
    naula_run_result result;
    size_t used = strlen(record);
    if (!run_in(directory, arguments, NULL, &result)) {
        return;
    }
    if (result.exit_code != 0) {
        fprintf(stderr, "git %s in %s exited %d: %s\n", arguments[1], directory, result.exit_code, result.error);
        check_failures++;
    }
    int written = snprintf(record + used, RECORD_SIZE - used, "== %s\n%s", label, result.output);
    CHECK(written > 0 && (size_t)written < RECORD_SIZE - used);
    naula_run_result_release(&result);
}

#define HASHED_AT_ONCE 20

/** Every file of the tree git does not track, ignored ones included, then the hash of each in that order. */
static void append_untracked(char *record, const char *directory) {
    const char *list[] = {"git", "ls-files", "--others", NULL};
    const char *hash[HASHED_AT_ONCE + 5] = {"git", "hash-object", "--no-filters", "--"};
    size_t count = 0;
    naula_run_result names;
    append_output(record, "untracked", directory, list);
    if (!run_in(directory, list, NULL, &names)) {
        return;
    }
    for (char *name = strtok(names.output, "\r\n"); name != NULL; name = strtok(NULL, "\r\n")) {
        if (name[strlen(name) - 1] != '/') {
            CHECK(count < HASHED_AT_ONCE);
            hash[4 + count++] = name;
        }
    }
    if (count > 0) {
        append_output(record, "their content", directory, hash);
    }
    naula_run_result_release(&names);
}

/**
 * Everything the tree holds that only it may hold: where it stands and its work, and for a clone, whose worktrees share
 * them, every ref, stash and commit too.
 */
static void describe(const tree *each, const char *directory, char *record) {
    const char *head[] = {"git", "rev-parse", "HEAD", NULL};
    const char *status[] = {"git", "status", "--porcelain", "--branch", "--untracked-files=normal", NULL};
    const char *changes[] = {"git", "diff", "HEAD", "--binary", NULL};
    const char *staged[] = {"git", "diff", "--cached", "--binary", NULL};
    const char *refs[] = {"git", "for-each-ref", "--format=%(refname) %(objectname)", NULL};
    const char *stashes[] = {"git", "stash", "list", "--format=%H", NULL};
    const char *whole[] = {"git", "fsck", "--connectivity-only", "--no-progress", "--no-dangling", NULL};
    record[0] = '\0';
    append_output(record, "head", directory, head);
    append_output(record, "status", directory, status);
    append_output(record, "changes", directory, changes);
    append_output(record, "staged", directory, staged);
    append_untracked(record, directory);
    if (each->owner < 0) {
        append_output(record, "refs", directory, refs);
        append_output(record, "stashes", directory, stashes);
        append_output(record, "fsck", directory, whole);
    }
}

static tree *add_tree(const char *path, const char *name, int owner) {
    CHECK(tree_count < TREE_LIMIT);
    tree *made = &trees[tree_count++];
    memset(made, 0, sizeof *made);
    snprintf(made->path, sizeof made->path, "%s", path);
    snprintf(made->name, sizeof made->name, "%s", name);
    made->owner = owner;
    return made;
}

/** A clone of the served repo at `path`, its number in `trees` answered. */
static int clone_to(const char *served_folder, const char *path, const char *name) {
    char url[1100];
    forge_url(served_folder, url);
    git(NULL, "clone", "--quiet", url, path, NULL);
    git(path, "config", "shape.marker", name, NULL);
    add_tree(path, name, -1);
    return (int)tree_count - 1;
}

static int clone_below(const char *served_folder, const char *relative, const char *name) {
    char path[1300];
    at_root(path, relative);
    return clone_to(served_folder, path, name);
}

/** A worktree of the clone `owner` on a branch of its own, with a commit nobody pushed and a file nobody committed. */
static tree *add_worktree(int owner, const char *path, const char *branch) {
    git(trees[owner].path, "worktree", "add", "--quiet", "-b", branch, path, NULL);
    write_below(path, "committed.txt", branch);
    git(path, "add", "committed.txt", NULL);
    git(path, "commit", "--quiet", "-m", branch, NULL);
    write_below(path, "not-committed.txt", branch);
    return add_tree(path, branch, owner);
}

static void add_worktrees(int owner, const char *folder, const char *prefix, unsigned count) {
    for (unsigned index = 1; index <= count; index++) {
        char path[1300];
        char branch[64];
        snprintf(branch, sizeof branch, "%s-%u", prefix, index);
        snprintf(path, sizeof path, "%s/%s", folder, branch);
        add_worktree(owner, path, branch);
    }
}

static void serve_repo(unsigned number, const char *account, const char *name, const char *extra) {
    char folder[64];
    char file[TEXT_SIZE];
    snprintf(folder, sizeof folder, "%s-%s", account, name);
    app_file(file, name, account, extra);
    const char *files[] = {"repo.json", file, ".gitignore", "siblings/\n*.log\n", NULL};
    make_repo(folder, files);
    serve(number, account, name, folder, NULL);
}

static void leave_work_everywhere(int clone) {
    const char *path = trees[clone].path;
    write_below(path, "stashed.txt", "stashed");
    git(path, "stash", "push", "--quiet", "--include-untracked", NULL);
    git(path, "checkout", "--quiet", "-b", "only-here", NULL);
    write_below(path, "local.txt", "a commit nobody pushed");
    git(path, "add", "local.txt", NULL);
    git(path, "commit", "--quiet", "-m", "only here", NULL);
    write_below(path, "staged.txt", "staged");
    git(path, "add", "staged.txt", NULL);
    write_below(path, "local.txt", "changed since");
    write_below(path, "notes.md", "never added");
    write_below(path, "trace.log", "ignored");
}

static int clone_name_at(const char *path, char *name, size_t capacity) {
    const char *arguments[] = {"git", "config", "--local", "--get", "shape.marker", NULL};
    char git_folder[1400];
    naula_run_result result;
    name[0] = '\0';
    snprintf(git_folder, sizeof git_folder, "%s/.git/HEAD", path);
    if (!exists(git_folder) || !run_in(path, arguments, NULL, &result)) {
        return 0;
    }
    snprintf(name, capacity, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
    naula_run_result_release(&result);
    return name[0] != '\0';
}

/** Looks for the marked clone below `folder`, in other clones too, entering no link. */
static int find_clone(const char *folder, const char *wanted, char *found, unsigned depth) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    int is_found = 0;
    if (depth > 6 || disk_names(folder, &names, &count, &error) != NAULA_OK) {
        return 0;
    }
    for (size_t index = 0; !is_found && index < count; index++) {
        char path[1300];
        char git_entry[1400];
        char name[64];
        disk_kind kind = DISK_MISSING;
        snprintf(path, sizeof path, "%s/%s", folder, names[index]);
        snprintf(git_entry, sizeof git_entry, "%s/.git", path);
        if (disk_kind_of(path, &kind, &error) != NAULA_OK || kind != DISK_FOLDER) {
            continue;
        }
        if (strcmp(names[index], ".git") == 0) {
            continue;
        }
        if (exists(git_entry) && clone_name_at(path, name, sizeof name) && strcmp(name, wanted) == 0) {
            snprintf(found, 1300, "%s", path);
            is_found = 1;
        } else {
            is_found = find_clone(path, wanted, found, depth + 1);
        }
    }
    disk_names_release(names, count);
    return is_found;
}

/** Where the clone `owner` now lists the worktree on `branch`. */
static int find_worktree(const char *clone, const char *branch, char *found) {
    const char *arguments[] = {"git", "worktree", "list", "--porcelain", NULL};
    char wanted[100];
    char path[1300] = "";
    naula_run_result result;
    int is_found = 0;
    snprintf(wanted, sizeof wanted, "branch refs/heads/%s", branch);
    if (!run_in(clone, arguments, NULL, &result)) {
        return 0;
    }
    for (char *line = strtok(result.output, "\r\n"); line != NULL; line = strtok(NULL, "\r\n")) {
        if (strncmp(line, "worktree ", 9) == 0) {
            snprintf(path, sizeof path, "%s", line + 9);
        } else if (strcmp(line, wanted) == 0) {
            snprintf(found, 1300, "%s", path);
            is_found = 1;
        }
    }
    naula_run_result_release(&result);
    return is_found;
}

static void write_everything_down(void) {
    for (size_t index = 0; index < tree_count; index++) {
        describe(&trees[index], trees[index].path, trees[index].record);
    }
}

/** Finds every tree where it stands now and holds it against what was written down before naula ran. */
static void expect_everything_there(const char *label) {
    static char now[RECORD_SIZE];
    for (size_t index = 0; index < tree_count; index++) {
        tree *each = &trees[index];
        char path[1300] = "";
        int is_found = each->owner >= 0 ? find_worktree(trees[each->owner].path, each->name, path)
                                        : find_clone(root, each->name, path, 0);
        if (each->may_go && strcmp(label, "after init") != 0) {
            CHECK(!is_found);
        }
        if (!is_found && each->may_go) {
            printf("%s: %s is gone, as it may be\n", label, each->name);
            continue;
        }
        if (!is_found) {
            fprintf(stderr, "%s: %s, once at %s, is nowhere\n", label, each->name, each->path);
            check_failures++;
            continue;
        }
        snprintf(each->path, sizeof each->path, "%s", path);
        describe(each, path, now);
        if (strcmp(now, each->record) != 0) {
            fprintf(stderr, "%s: %s at %s differs\nbefore:\n%s\nnow:\n%s\n", label, each->name, path, each->record, now);
            check_failures++;
        }
        printf("%s: %-14s %s\n", label, each->name, path);
    }
}

static void expect_file(const char *relative, const char *wanted) {
    char path[1300];
    char text[200];
    at_root(path, relative);
    read_text(path, text, sizeof text);
    check_text(text, wanted, relative);
}

static void expect_every_tree_takes_a_commit(void) {
    for (size_t index = 0; index < tree_count; index++) {
        char git_entry[1400];
        snprintf(git_entry, sizeof git_entry, "%s/.git", trees[index].path);
        if (exists(git_entry)) {
            git(trees[index].path, "commit", "--quiet", "--allow-empty", "--only", "-m", "still works", NULL);
        }
    }
}

static void make_the_hosts(void) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    serve_repo(103, "alpha", "installer", NULL);
    serve_repo(104, "alpha", "twice", NULL);
    serve_repo(203, "beta", "old", NULL);
    serve_repo(204, "beta", "older", NULL);
    serve_repo(205, "beta", "plain", NULL);
    serve_repo(206, "beta", "done", NULL);
    served(203)->archived = 1;
    served(204)->archived = 1;
    served(206)->archived = 1;
}

static void make_a_submodule(int owner) {
    char url[1100];
    char path[1300];
    forge_url("gamma-thing", url);
    git(trees[owner].path, "-c", "protocol.file.allow=always", "submodule", "add", "--quiet", url, "data", NULL);
    git(trees[owner].path, "commit", "--quiet", "-m", "a submodule", NULL);
    at_root(path, "installer-carried");
    add_worktree(owner, path, "installer-carried");
    git(path, "-c", "protocol.file.allow=always", "submodule", "update", "--quiet", "--init", NULL);
}

#ifndef NAULA_CMAKE
#error "NAULA_CMAKE names cmake, which renames a folder"
#endif

static void make_the_root(void) {
    char path[1300];
    char outside[1024];
    unsigned long error = 0;
    path_in(root, "root");
    path_in(outside, "outside");
    make_folder(root);

    clone_below("alpha-docs", "docs", "docs");
    int tool = clone_below("alpha-tool", "tools/tool", "tool");
    at_root(path, "tools");
    add_worktrees(tool, path, "beside", 8);
    snprintf(path, sizeof path, "%s/.worktrees", trees[tool].path);
    add_worktrees(tool, path, "inside", 3);
    add_worktrees(tool, outside, "far", 6);
    snprintf(path, sizeof path, "%s/far-1", outside);
    git(trees[tool].path, "worktree", "lock", path, NULL);
    snprintf(path, sizeof path, "%s/lost", outside);
    git(trees[tool].path, "worktree", "add", "--quiet", "-b", "lost", path, NULL);
    remove_folder(path);
    tree *renamed = add_worktree(tool, (at_root(path, "tools/before-renamed"), path), "renamed");
    at_root(renamed->path, "tools/after-renamed");
    const char *rename_folder[] = {NAULA_CMAKE, "-E", "rename", path, renamed->path, NULL};
    naula_run_result result;
    if (run_in(NULL, rename_folder, NULL, &result)) {
        naula_run_result_release(&result);
    }
    leave_work_everywhere(tool);

    int app = clone_below("beta-app", "beta/app", "app");
    at_root(path, "sandbox");
    add_worktrees(app, path, "sandbox", 4);
    leave_work_everywhere(app);
    snprintf(path, sizeof path, "%s/siblings/plain", trees[app].path);
    int nested = clone_to("beta-plain", path, "nested-plain");
    add_worktrees(nested, outside, "nested", 2);

    clone_below("beta-docs", "beta/docs", "beta-docs");
    clone_below("beta-plain", "elsewhere/deeper/plain", "plain");
    clone_below("beta-old", "beta/archive/old", "old");
    trees[clone_below("beta-done", "archived/done", "done")].may_go = 1;
    leave_work_everywhere(clone_below("beta-older", "beta/archive/older", "older"));

    make_a_submodule(clone_below("alpha-installer", "installer", "installer"));
    leave_work_everywhere(clone_below("alpha-twice", ".backup/twice", "twice-backup"));
    clone_below("alpha-twice", "archived/twice", "twice-archived");

    const char *files[] = {"README", "no org of the root knows it", NULL};
    make_repo("foreign", files);
    int foreign = clone_below("foreign", "vendor/foreign", "foreign");
    at_root(path, "vendor");
    add_worktrees(foreign, path, "foreign", 1);

    at_root(path, "workspace/notes.txt");
    write_text(path, "no repo here");
    at_root(path, "bundle.bin");
    write_text(path, "a file at the top");
    make_folder((at_root(path, "views"), path));
    CHECK(disk_link_make(root, "views/tool", trees[tool].path, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
}

static void expect_laid_out(const char *label) {
    expect_path(root, "tools/tool", 1, label);
    expect_path(root, "docs", 1, label);
    expect_path(root, "beta/app", 1, label);
    expect_path(root, "beta/docs", 1, label);
    expect_path(root, "beta/plain", 1, label);
    expect_path(root, "beta/archive/old/repo.json", 0, label);
    expect_path(root, "beta/archive/older/notes.md", 0, label);
    expect_path(root, "views/tool/repo.json", 0, label);
    expect_file("workspace/notes.txt", "no repo here");
    expect_file("bundle.bin", "a file at the top");
}

static void a_root_kept_by_hand_loses_nothing(void) {
    start_case();
    make_the_hosts();
    make_the_root();
    write_everything_down();
    expect_exit(naula("init", root, "forge:101", NULL), 0, "init");
    fputs(here.last.output, stdout);
    expect_everything_there("after init");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    fputs(here.last.output, stdout);
    expect_everything_there("after hold");
    expect_laid_out("after hold");
    for (int run = 0; run < 2; run++) {
        naula("sync", "--root", root, NULL);
        fputs(here.last.output, stdout);
        fputs(here.last.error, stdout);
        expect_output("\nmove ", 0, "a sync moves nothing more");
        expect_laid_out("after sync");
    }
    expect_everything_there("after two syncs");
    expect_output("left-alone worktree-in-the-way: ", 1, "the installer is named");
    expect_output("left-alone several-clones: ", 1, "and the repo cloned twice");
    expect_every_tree_takes_a_commit();
}

int main(void) {
    naula_json_use_allocator();
    a_root_kept_by_hand_loses_nothing();
    naula_run_result_release(&here.last);
    check_failures += fixture_check_failures();
    return check_summary("root_shape_test");
}
