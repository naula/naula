#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "check.h"
#include "cli.h"
#include "cli_fixture.h"
#include "disk.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "status_internal.h"

#define FAR_HOME "https://host.invalid/a.git"
#define IGNORING {".gitignore", "ignored/\n", NULL}

static status_scan scan;

static void scan_below(const char *root, const char *below, int all) {
    naula_refusal refusal = cli_fresh_refusal();
    status_scan_release(&scan);
    if (status_scan_root(root, below, all, &scan, &refusal) != NAULA_OK) {
        fprintf(stderr, "the scan was refused: %s: %s\n", refusal.code, refusal.detail);
        check_failures++;
    }
}

static void scan_all(int all) {
    scan_below(here.folder, here.folder, all);
}

/** The repo shown as `shown`, or an empty one once its absence is counted as a failure. */
static const status_repo *repo_of(const char *shown) {
    static status_tree no_tree;
    static status_repo none;
    for (size_t index = 0; index < scan.count; index++) {
        if (strcmp(scan.repos[index].trees[0].shown, shown) == 0) {
            return &scan.repos[index];
        }
    }
    fprintf(stderr, "no repo is shown as %s; found:\n", shown);
    for (size_t index = 0; index < scan.count; index++) {
        fprintf(stderr, "  %s\n", scan.repos[index].trees[0].shown);
    }
    check_failures++;
    none.trees = &no_tree;
    none.tree_count = 1;
    return &none;
}

static void make_plain(const char *folder) {
    const char *files[] = {"file.txt", "one", NULL};
    make_repo(folder, files);
}

static void publish(const char *folder, const char *branch, const char *commit) {
    char path[1024];
    char reference[256];
    path_in(path, folder);
    snprintf(reference, sizeof reference, "refs/remotes/origin/%s", branch);
    git(path, "update-ref", reference, commit, NULL);
}

/** A repo on main with one commit, published to a remote no test can reach. */
static void make_published(const char *folder) {
    char path[1024];
    make_plain(folder);
    path_in(path, folder);
    git(path, "remote", "add", "origin", FAR_HOME, NULL);
    publish(folder, "main", "main");
    git(path, "symbolic-ref", "refs/remotes/origin/HEAD", "refs/remotes/origin/main", NULL);
    git(path, "branch", "--quiet", "--set-upstream-to=origin/main", "main", NULL);
}

static void local_urls_are_told_from_remote_ones(void) {
    const char *local[] = {"/a", "../a", "a", "C:/a", "c:\\a", "file:///a", "file://localhost/a", "FILE:///F:/a",
                           "file://C:/a"};
    const char *remote[] = {"https://h/a", "git@h:a",           "host:a",
                            "ssh://h/a",   "//server/a",        "\\\\server\\a",
                            "file://server/a", "naula::git:ab"};
    for (size_t index = 0; index < sizeof local / sizeof local[0]; index++) {
        if (!status_url_is_local(local[index])) {
            fprintf(stderr, "%s is on this machine\n", local[index]);
            check_failures++;
        }
    }
    for (size_t index = 0; index < sizeof remote / sizeof remote[0]; index++) {
        if (status_url_is_local(remote[index])) {
            fprintf(stderr, "%s is not on this machine\n", remote[index]);
            check_failures++;
        }
    }
}

static void the_walk_finds_nested_checkouts_and_enters_no_link(void) {
    start_case();
    make_plain("a/b/outer");
    make_plain("a/b/outer/deep/inner");
    char target[1024];
    unsigned long error = 0;
    path_in(target, "a");
    CHECK(disk_link_make(here.folder, "link", target, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    scan_all(0);
    CHECK(scan.count == 2);
    CHECK(repo_of("a/b/outer")->fold == STATUS_NOT_FOLDED);
    CHECK(repo_of("a/b/outer/deep/inner")->fold == STATUS_NOT_FOLDED);
}

static void a_checkout_is_folded_by_the_first_rule_that_fits(void) {
    start_case();
    char path[1024];
    const char *files[] = IGNORING;
    make_repo("outer", files);
    make_published("outer/ignored/one");
    make_published("outer/ignored/one/two");
    make_plain("outer/plain");
    make_plain("outer/sub");
    path_in(path, "outer");
    git(path, "add", "sub", NULL);
    git(path, "commit", "--quiet", "-m", "hold a submodule", NULL);
    make_plain("archive/old");
    make_plain("kept/archive/hushed");
    path_in(path, ".naula.json");
    write_text(path, "{\"quiet\":[\"kept\"]}");
    scan_all(1);
    CHECK(repo_of("outer")->fold == STATUS_NOT_FOLDED);
    CHECK(repo_of("outer/ignored/one")->fold == STATUS_NESTED);
    CHECK(repo_of("outer/ignored/one/two")->fold == STATUS_NESTED);
    CHECK(repo_of("outer/plain")->fold == STATUS_NOT_FOLDED);
    CHECK(repo_of("outer/sub")->fold == STATUS_NESTED);
    CHECK(repo_of("archive/old")->fold == STATUS_ARCHIVED);
    CHECK(repo_of("kept/archive/hushed")->fold == STATUS_QUIET);
}

/** More paths than one question to git holds. */
static void many_ignored_checkouts_are_all_folded(void) {
    start_case();
    const char *files[] = IGNORING;
    make_repo("outer", files);
    for (unsigned index = 0; index < 60; index++) {
        char path[1024];
        char name[160];
        snprintf(name, sizeof name,
                 "outer/ignored/a-long-folder-name-that-fills-the-input-of-one-question-sooner-%02u/.git", index);
        path_in(path, name);
        make_folder(path);
    }
    scan_all(1);
    CHECK(scan.count == 61);
    size_t nested = 0;
    for (size_t index = 0; index < scan.count; index++) {
        nested += scan.repos[index].fold == STATUS_NESTED;
    }
    CHECK(nested == 60);
}

/** git refuses a question naming a path inside a submodule, here one whose own `.git` is gone. */
static void one_path_git_refuses_spoils_no_other(void) {
    start_case();
    char path[1024];
    const char *files[] = IGNORING;
    make_repo("outer", files);
    make_plain("outer/sub");
    path_in(path, "outer");
    git(path, "add", "sub", NULL);
    git(path, "commit", "--quiet", "-m", "hold a submodule", NULL);
    path_in(path, "outer/sub/.git");
    remove_folder(path);
    make_plain("outer/sub/lost");
    make_plain("outer/ignored/one");
    scan_all(1);
    CHECK(repo_of("outer/ignored/one")->fold == STATUS_NESTED);
    CHECK(repo_of("outer/sub/lost")->fold == STATUS_NOT_FOLDED);
}

static void a_broken_git_folder_is_unreadable_and_never_the_repo_around_it(void) {
    start_case();
    char path[1024];
    make_published("outer");
    path_in(path, "outer/broken/.git");
    make_folder(path);
    scan_all(0);
    CHECK(repo_of("outer/broken")->unreadable != NULL);
    CHECK(repo_of("outer/broken")->remote == NULL);
    CHECK(repo_of("outer")->unreadable == NULL);
}

static void a_repo_with_no_commit_is_read(void) {
    start_case();
    char path[1024];
    path_in(path, "empty");
    make_folder(path);
    git(path, "init", "--quiet", NULL);
    path_in(path, "empty/new.txt");
    write_text(path, "new");
    scan_all(0);
    const status_repo *empty = repo_of("empty");
    CHECK(empty->unreadable == NULL && empty->read);
    CHECK(empty->trees[0].untracked == 1 && empty->trees[0].changed == 0);
    CHECK(empty->branch_count == 0 && empty->tag_only == 0);
}

static void a_checkout_gone_before_it_is_read_is_unreadable(void) {
    start_case();
    char path[1024];
    path_in(path, "gone");
    status_tree tree;
    memset(&tree, 0, sizeof tree);
    tree.path = path;
    CHECK(status_open_tree(&tree) == NAULA_OK);
    CHECK(tree.unreadable != NULL);
    naula_memory_release(tree.unreadable);
}

static void make_with_submodule(const char *outer) {
    char path[1024];
    char inner[1024];
    make_published(outer);
    snprintf(inner, sizeof inner, "%s/sub", outer);
    make_plain(inner);
    path_in(path, outer);
    git(path, "add", "sub", NULL);
    git(path, "commit", "--quiet", "-m", "hold a submodule", NULL);
    publish(outer, "main", "main");
    commit_file(inner, "more.txt", "moved on");
}

static void a_moved_submodule_is_not_a_changed_file(void) {
    start_case();
    char path[1024];
    make_with_submodule("moved");
    make_with_submodule("staged");
    path_in(path, "staged");
    git(path, "add", "sub", NULL);
    make_with_submodule("edited");
    path_in(path, "edited/sub/file.txt");
    write_text(path, "edited");
    scan_all(1);
    CHECK(repo_of("moved")->trees[0].submodules_moved == 1 && repo_of("moved")->trees[0].changed == 0);
    check_text(repo_of("moved")->trees[0].first_moved_submodule, "sub", "the moved submodule");
    CHECK(repo_of("staged")->trees[0].submodules_moved == 0 && repo_of("staged")->trees[0].changed == 1);
    CHECK(repo_of("edited")->trees[0].changed == 0);
    CHECK(repo_of("edited/sub")->trees[0].changed == 1);
}

#define OTHER_SCRIPTS "named/\xC3\xA4 \xC3\xBC \xE6\x97\xA5\xE6\x9C\xAC"

static void names_with_newlines_and_other_scripts_are_counted_once(void) {
    start_case();
    unsigned long error = 0;
    size_t wanted = 1;
    make_published("named");
    CHECK(disk_file_replace(here.folder, OTHER_SCRIPTS, (const uint8_t *)"a", 1, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
#if !defined(_WIN32)
    char path[1024];
    path_in(path, "named/two\nlines");
    write_text(path, "b");
    wanted = 2;
#endif
    scan_all(0);
    CHECK(repo_of("named")->trees[0].untracked == wanted);
    CHECK(repo_of("named")->trees[0].changed == 0);
}

static void changed_staged_and_renamed_files_are_counted(void) {
    start_case();
    char path[1024];
    make_published("edited");
    commit_file("edited", "gone.txt", "gone");
    commit_file("edited", "dropped.txt", "dropped");
    commit_file("edited", "second.txt", "a file long enough that git sees the rename of it");
    path_in(path, "edited");
    git(path, "mv", "second.txt", "renamed.txt", NULL);
    path_in(path, "edited/file.txt");
    write_text(path, "two");
    path_in(path, "edited");
    git(path, "rm", "--quiet", "dropped.txt", NULL);
    path_in(path, "edited/gone.txt");
    CHECK(remove(path) == 0);
    scan_all(0);
    CHECK(repo_of("edited")->trees[0].changed == 3 && repo_of("edited")->trees[0].untracked == 0);
    CHECK(repo_of("edited")->trees[0].deleted == 1);
}

static void behind_and_ahead_are_read(void) {
    start_case();
    char path[1024];
    make_published("late");
    path_in(path, "late");
    commit_file("late", "theirs.txt", "theirs");
    publish("late", "main", "main");
    git(path, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    commit_file("late", "ours.txt", "ours");
    commit_file("late", "ours.txt", "ours again");
    make_plain("lone");
    scan_all(0);
    const status_tree *late = &repo_of("late")->trees[0];
    CHECK(late->behind == 1 && late->ahead == 2);
    check_text(late->upstream, "origin/main", "the upstream");
    check_text(late->branch, "main", "the branch");
    CHECK(repo_of("lone")->trees[0].upstream == NULL);
}

static void commits_already_on_the_remote_by_change_are_not_kept(void) {
    start_case();
    char path[1024];
    make_published("picked");
    path_in(path, "picked");
    git(path, "branch", "--quiet", "landed", NULL);
    commit_file("picked", "new.txt", "new");
    git(path, "checkout", "--quiet", "landed", NULL);
    commit_file("picked", "other.txt", "other");
    git(path, "cherry-pick", "main", NULL);
    publish("picked", "main", "landed");
    git(path, "checkout", "--quiet", "main", NULL);
    git(path, "branch", "--quiet", "-D", "landed", NULL);
    git(path, "branch", "--quiet", "--no-track", "no-upstream", "main", NULL);
    scan_all(0);
    const status_repo *picked = repo_of("picked");
    CHECK(picked->branch_count == 2);
    for (size_t index = 0; index < picked->branch_count; index++) {
        CHECK(picked->branches[index].commits == 1 && picked->branches[index].kept == 0);
    }
}

static void an_unpushed_merge_is_always_kept(void) {
    start_case();
    char path[1024];
    make_published("merged");
    path_in(path, "merged");
    git(path, "branch", "--quiet", "side", NULL);
    commit_file("merged", "main.txt", "main");
    git(path, "checkout", "--quiet", "side", NULL);
    commit_file("merged", "side.txt", "side");
    git(path, "checkout", "--quiet", "main", NULL);
    publish("merged", "main", "main");
    publish("merged", "side", "side");
    git(path, "merge", "--quiet", "--no-ff", "-m", "bring the side in", "side", NULL);
    scan_all(0);
    const status_repo *merged = repo_of("merged");
    CHECK(merged->branch_count == 1);
    CHECK(merged->branch_count == 1 && merged->branches[0].commits == 1 && merged->branches[0].kept == 1);
}

static void commits_by_another_author_are_marked(void) {
    start_case();
    char path[1024];
    make_published("theirs");
    commit_file("theirs", "a.txt", "a");
    path_in(path, "theirs");
    git(path, "config", "user.email", "someone.else@example.invalid", NULL);
    make_published("mine");
    commit_file("mine", "a.txt", "a");
    path_in(path, "mine");
    git(path, "config", "user.email", "Fixture@Example.invalid", NULL);
    scan_all(0);
    CHECK(repo_of("theirs")->branch_count == 1 && repo_of("theirs")->branches[0].by_others);
    CHECK(repo_of("mine")->branch_count == 1 && !repo_of("mine")->branches[0].by_others);
}

static void a_folder_remote_holds_nothing_safe(void) {
    start_case();
    char path[1024];
    make_published("copied");
    path_in(path, "copied");
    git(path, "remote", "set-url", "origin", "file:///F:/copy.git", NULL);
    scan_all(0);
    const status_repo *copied = repo_of("copied");
    CHECK(copied->far_remote_count == 0 && copied->has_local_remote);
    CHECK(copied->branch_count == 1 && copied->branches[0].kept == 1);
    check_text(copied->remote, "file:///F:/copy.git", "the remote is named");
}

static void only_a_far_remote_holds_a_commit_safely(void) {
    start_case();
    char path[1024];
    make_published("both");
    path_in(path, "both");
    git(path, "remote", "add", "backup", "../backup.git", NULL);
    commit_file("both", "a.txt", "a");
    git(path, "update-ref", "refs/remotes/backup/main", "main", NULL);
    scan_all(0);
    const status_repo *both = repo_of("both");
    CHECK(both->far_remote_count == 1);
    CHECK(both->branch_count == 1 && both->branches[0].kept == 1);
    check_text(both->remote, FAR_HOME, "the far remote is the one shown");
}

static void every_unfinished_operation_is_named(void) {
    start_case();
    const char *names[] = {"merge", "cherry-pick", "revert", "bisect", "rebase"};
    const char *marks[] = {"MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD", "BISECT_LOG", "rebase-merge/head-name"};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        char path[1024];
        char mark[256];
        char hex[65];
        make_published(names[index]);
        path_in(path, names[index]);
        revision(path, "main", hex);
        snprintf(mark, sizeof mark, "%s/.git/%s", names[index], marks[index]);
        path_in(path, mark);
        write_text(path, hex);
    }
    scan_all(0);
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        check_text(repo_of(names[index])->trees[0].in_progress, names[index], "the unfinished operation");
    }
}

static void stashes_and_commits_only_a_tag_reaches_are_counted(void) {
    start_case();
    char path[1024];
    make_published("kept");
    path_in(path, "kept/file.txt");
    write_text(path, "stashed");
    path_in(path, "kept");
    git(path, "stash", "--quiet", NULL);
    commit_file("kept", "tagged.txt", "tagged");
    git(path, "tag", "v1", NULL);
    git(path, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    scan_all(0);
    CHECK(repo_of("kept")->stashes == 1);
    CHECK(repo_of("kept")->tag_only == 1);
    CHECK(repo_of("kept")->branch_count == 0);
}

static void a_detached_head_keeps_its_commits_in_sight(void) {
    start_case();
    char path[1024];
    make_published("loose");
    path_in(path, "loose");
    git(path, "checkout", "--quiet", "--detach", NULL);
    commit_file("loose", "a.txt", "a");
    git(path, "tag", "here", NULL);
    scan_all(0);
    const status_repo *loose = repo_of("loose");
    CHECK(loose->trees[0].branch == NULL && loose->tag_only == 0);
    CHECK(loose->branch_count == 1);
    CHECK(loose->branch_count == 1 && loose->branches[0].name == NULL && loose->branches[0].kept == 1);
}

static void worktrees_belong_to_one_repo(void) {
    start_case();
    char path[1024];
    char inside[1024];
    char outside[1024];
    char root[1024];
    make_published("root/main");
    path_in(path, "root/main");
    path_in(inside, "root/beside");
    path_in(outside, "elsewhere");
    git(path, "worktree", "add", "--quiet", "-b", "beside", inside, NULL);
    git(path, "worktree", "add", "--quiet", "-b", "outer", outside, NULL);
    path_in(path, "elsewhere/new.txt");
    write_text(path, "unsaved");
    path_in(root, "root");
    scan_below(root, root, 0);
    CHECK(scan.count == 1);
    const status_repo *repo = repo_of("main");
    CHECK(repo->tree_count == 3);
    if (repo->tree_count == 3) {
        check_text(repo->trees[1].shown, "beside", "the worktree below the root");
        CHECK(!repo->trees[1].outside_root && repo->trees[2].outside_root);
        CHECK(repo->trees[2].untracked == 1 && repo->trees[0].untracked == 0);
    }
}

static void an_ignored_worktree_never_folds_its_repo(void) {
    start_case();
    char path[1024];
    const char *files[] = IGNORING;
    make_repo("holder", files);
    path_in(path, "holder");
    git(path, "worktree", "add", "--quiet", "-b", "side", "ignored/side", NULL);
    scan_all(0);
    CHECK(scan.count == 1);
    CHECK(repo_of("holder")->fold == STATUS_NOT_FOLDED && repo_of("holder")->read);
    CHECK(repo_of("holder")->tree_count == 2);
}

static void an_ignored_checkout_without_a_remote_is_counted_and_not_read(void) {
    start_case();
    const char *files[] = IGNORING;
    make_repo("outer", files);
    make_plain("outer/ignored/fixture");
    make_published("outer/ignored/real");
    scan_all(0);
    CHECK(!repo_of("outer/ignored/fixture")->read);
    CHECK(repo_of("outer/ignored/real")->read);
    scan_all(1);
    CHECK(repo_of("outer/ignored/fixture")->read);
}

static void a_linked_checkout_is_shown_under_its_link(void) {
    start_case();
    char root[1024];
    char roots[3][65];
    make_orgs(roots[0], roots[1], roots[2]);
    init_root(root);
    scan_below(root, root, 1);
    CHECK(scan.count > 0);
    char inner[2048];
    char shown[2048];
    snprintf(inner, sizeof inner, "%s/inner", scan.repos[0].trees[0].path + strlen(here.folder) + 1);
    snprintf(shown, sizeof shown, "%s/inner", scan.repos[0].trees[0].shown);
    make_plain(inner);
    scan_below(root, root, 1);
    CHECK(repo_of(shown)->read);
    for (size_t index = 0; index < scan.count; index++) {
        if (strstr(scan.repos[index].trees[0].shown, "repos/") != NULL) {
            fprintf(stderr, "%s is not shown under its link\n", scan.repos[index].trees[0].shown);
            check_failures++;
        }
    }
}

static void a_checkout_of_an_org_below_the_top_is_shown_by_both_names(void) {
    start_case();
    char root[1024];
    char roots[3][65];
    make_orgs(roots[0], roots[1], roots[2]);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    scan_below(root, root, 1);
    CHECK(repo_of("beta/app")->read);
    CHECK(repo_of("beta/docs")->read);
}

static void only_what_lies_below_the_folder_is_read(void) {
    start_case();
    char below[1024];
    make_plain("one/a");
    make_plain("two/b");
    path_in(below, "two");
    scan_below(here.folder, below, 0);
    CHECK(scan.count == 1);
    CHECK(repo_of("two/b")->read);
}

static void a_folder_inside_a_checkout_keeps_the_rules_of_the_checkout(void) {
    start_case();
    char below[1024];
    const char *files[] = IGNORING;
    make_repo("outer", files);
    make_published("outer/ignored/one");
    path_in(below, "outer/ignored");
    scan_below(here.folder, below, 0);
    CHECK(scan.count == 1);
    CHECK(repo_of("outer/ignored/one")->fold == STATUS_NESTED);
}

static void a_config_tells_only_what_it_surely_tells(void) {
    start_case();
    const char *local[] = {"", "[remote \"origin\"]\n\turl = file:///F:/a\n", "[remote \"o\"]\n\tURL = \"../a\"\n"};
    const char *unsure[] = {"[remote \"origin\"]\n\turl = https://h/a\n", "[remote \"o\"] url = git@h:a\n",
                            "[include]\n\tpath = other\n", "[includeIf \"gitdir:x\"]\n\tpath = other\n",
                            "[remote \"o\"]\n\turl = \\\n https://h/a\n"};
    char path[1024];
    char config[1024];
    make_plain("some");
    path_in(path, "some");
    path_in(config, "some/.git/config");
    for (size_t index = 0; index < sizeof local / sizeof local[0]; index++) {
        write_text(config, local[index]);
        CHECK(status_is_surely_local(path));
    }
    for (size_t index = 0; index < sizeof unsure / sizeof unsure[0]; index++) {
        write_text(config, unsure[index]);
        if (status_is_surely_local(path)) {
            fprintf(stderr, "%s was taken as local\n", unsure[index]);
            check_failures++;
        }
    }
}

static void a_packed_stash_is_counted(void) {
    start_case();
    char path[1024];
    make_published("packed");
    path_in(path, "packed/file.txt");
    write_text(path, "stashed");
    path_in(path, "packed");
    git(path, "stash", "--quiet", NULL);
    git(path, "pack-refs", "--all", NULL);
    scan_all(0);
    CHECK(repo_of("packed")->stashes == 1);
}

static void unpushed_and_tagged_commits_are_told_apart(void) {
    start_case();
    char path[1024];
    make_published("mixed");
    path_in(path, "mixed");
    commit_file("mixed", "tagged.txt", "tagged");
    git(path, "tag", "v1", NULL);
    git(path, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    commit_file("mixed", "kept.txt", "kept");
    scan_all(0);
    CHECK(repo_of("mixed")->tag_only == 1);
    CHECK(repo_of("mixed")->branch_count == 1);
}

static void a_detached_worktree_whose_folder_is_gone_keeps_its_commits_in_sight(void) {
    start_case();
    char path[1024];
    char tree[1024];
    make_published("held");
    path_in(path, "held");
    path_in(tree, "away");
    git(path, "worktree", "add", "--quiet", "--detach", tree, NULL);
    commit_file("away", "only.txt", "only here");
    remove_folder(tree);
    scan_all(0);
    const status_repo *held = repo_of("held");
    CHECK(held->branch_count == 1);
    CHECK(held->branch_count == 1 && held->branches[0].kept == 1 && held->branches[0].worktree != NULL);
}

static void another_repo_at_a_worktrees_path_is_not_its_worktree(void) {
    start_case();
    char path[1024];
    char tree[1024];
    make_published("held");
    path_in(path, "held");
    path_in(tree, "away/tree");
    git(path, "worktree", "add", "--quiet", "--detach", tree, NULL);
    commit_file("away/tree", "only.txt", "only here");
    remove_folder(tree);
    make_plain("away/tree");
    git(tree, "checkout", "--quiet", "--detach", NULL);
    commit_file("away/tree", "foreign.txt", "foreign");
    path_in(path, "held/new.txt");
    write_text(path, "new");
    scan_all(0);
    const status_repo *held = repo_of("held");
    CHECK(held->unreadable == NULL && held->trees[0].untracked == 1);
    CHECK(held->branch_count == 1 && held->branches[0].kept == 1);
}

/** git asks this program to check a signature wherever it is told to show one. */
static void no_program_a_repo_names_is_run(void) {
    start_case();
    char path[1024];
    char mark[1024];
    char script[1200];
    char program[1024];
    char tree[65];
    make_published("named");
    path_in(path, "named");
    path_in(mark, "ran");
    path_in(program, "check.sh");
    snprintf(script, sizeof script, "#!/bin/sh\necho ran > '%s'\nexit 1\n", mark);
    write_text(program, script);
#if !defined(_WIN32)
    const char *permit[] = {"chmod", "+x", program, NULL};
    naula_run_result result;
    CHECK(run_in(NULL, permit, NULL, &result));
    naula_run_result_release(&result);
#endif
    revision(path, "main^{tree}", tree);
    char commit[1024];
    char hex[65];
    char file[1024];
    snprintf(commit, sizeof commit,
             "tree %s\nauthor A <a@b> 1 +0000\ncommitter A <a@b> 1 +0000\ngpgsig -----BEGIN PGP SIGNATURE-----\n \n abcd\n"
             " -----END PGP SIGNATURE-----\n\nsigned\n",
             tree);
    path_in(file, "commit");
    write_text(file, commit);
    const char *make[] = {"git", "hash-object", "-t", "commit", "-w", file, NULL};
    naula_run_result made;
    CHECK(run_in(path, make, NULL, &made) && made.exit_code == 0);
    snprintf(hex, sizeof hex, "%.40s", made.output == NULL ? "" : made.output);
    naula_run_result_release(&made);
    git(path, "update-ref", "--create-reflog", "refs/stash", hex, NULL);
    git(path, "branch", "--quiet", "signed", hex, NULL);
    git(path, "config", "log.showSignature", "true", NULL);
    git(path, "config", "gpg.program", program, NULL);
    scan_all(0);
    CHECK(repo_of("named")->stashes == 1 && repo_of("named")->branch_count == 1);
    CHECK(!exists(mark));
}

static void one_failing_question_hides_no_other_answer(void) {
    start_case();
    char path[1024];
    make_published("half");
    path_in(path, "half/new.txt");
    write_text(path, "new");
    path_in(path, "half/file.txt");
    write_text(path, "edited");
    path_in(path, "half/.git/refs/tags/bad");
    write_text(path, "1111111111111111111111111111111111111111\n");
    expect_exit(naula("status", "--root", here.folder, NULL), 0, "status over a bad tag");
    expect_output("1 changed file; 1 untracked file", 1, "what was read is said");
    expect_output("bad", 1, "what could not be read is said");
}

static void an_unreadable_packed_refs_hides_no_stash(void) {
    start_case();
    char path[1024];
    make_published("packed");
    path_in(path, "packed/file.txt");
    write_text(path, "stashed");
    path_in(path, "packed");
    git(path, "stash", "--quiet", NULL);
    git(path, "pack-refs", "--all", NULL);
    path_in(path, "packed/.git/packed-refs");
    FILE *packed = fopen(path, "ab");
    char hex[65];
    char repository[1024];
    path_in(repository, "packed");
    revision(repository, "main", hex);
    CHECK(packed != NULL);
    for (unsigned index = 0; packed != NULL && index < 260000; index++) {
        fprintf(packed, "%s refs/zz/%08u-a-long-enough-name\n", hex, index);
    }
    if (packed != NULL) {
        fclose(packed);
    }
    scan_all(0);
    CHECK(repo_of("packed")->stashes == 1);
}

static void a_stash_whose_log_is_gone_is_still_one(void) {
    start_case();
    char path[1024];
    make_published("kept");
    path_in(path, "kept/file.txt");
    write_text(path, "stashed");
    path_in(path, "kept");
    git(path, "stash", "--quiet", NULL);
    path_in(path, "kept/.git/logs/refs/stash");
    CHECK(remove(path) == 0);
    scan_all(0);
    CHECK(repo_of("kept")->stashes == 1);
}

static void a_broken_nested_checkout_with_a_remote_is_unreadable(void) {
    start_case();
    char path[1024];
    const char *files[] = IGNORING;
    make_repo("outer", files);
    make_published("outer/ignored/real");
    path_in(path, "outer/ignored/real/.git/HEAD");
    write_text(path, "");
    scan_all(0);
    CHECK(repo_of("outer/ignored/real")->read && repo_of("outer/ignored/real")->unreadable != NULL);
}

static void a_failed_fetch_is_no_fetch(void) {
    start_case();
    char path[1024];
    make_published("tried");
    path_in(path, "tried/.git/FETCH_HEAD");
    write_text(path, "");
    make_published("fetched");
    path_in(path, "fetched/.git/FETCH_HEAD");
    write_text(path, "1111111111111111111111111111111111111111\t\tbranch 'main' of https://host.invalid/a\n");
    scan_all(0);
    CHECK(repo_of("tried")->fetched == 0);
    CHECK(repo_of("fetched")->fetched > 0);
    expect_exit(naula("status", "--root", here.folder, NULL), 0, "status over a failed fetch");
    expect_output("1 with no fetch on record", 1, "what was never fetched is counted");
}

static void a_tagged_commit_only_a_folder_remote_holds_is_counted(void) {
    start_case();
    char path[1024];
    make_published("both");
    path_in(path, "both");
    git(path, "remote", "add", "backup", "../backup.git", NULL);
    commit_file("both", "a.txt", "a");
    git(path, "update-ref", "refs/remotes/backup/main", "main", NULL);
    git(path, "tag", "v1", NULL);
    git(path, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    scan_all(0);
    CHECK(repo_of("both")->tag_only == 1);
}

static void a_file_named_like_a_ref_spoils_nothing(void) {
    start_case();
    char path[1024];
    make_published("odd");
    commit_file("odd", "a.txt", "a");
    path_in(path, "odd/refs/heads/main");
    write_text(path, "a file");
    path_in(path, "odd");
    git(path, "checkout", "--quiet", "--detach", NULL);
    scan_all(0);
    CHECK(repo_of("odd")->unreadable == NULL);
    CHECK(repo_of("odd")->branch_count == 1);
}

/** Every file below `folder` with its time and a sum of its bytes. */
static void fingerprint(const char *folder, char *out, size_t capacity, size_t *length) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    CHECK(disk_names(folder, &names, &count, &error) == NAULA_OK);
    for (size_t index = 0; index < count; index++) {
        char path[2048];
        snprintf(path, sizeof path, "%s/%s", folder, names[index]);
        if (cli_is_folder(path)) {
            fingerprint(path, out, capacity, length);
            continue;
        }
        int64_t seconds = 0;
        uint8_t *bytes = NULL;
        size_t size = 0;
        CHECK(cli_modified_time(path, &seconds) == NAULA_OK);
        CHECK(disk_file_read(path, &bytes, &size, &error) == NAULA_OK);
        unsigned long sum = 0;
        for (size_t each = 0; each < size; each++) {
            sum = sum * 31u + bytes[each];
        }
        naula_memory_release(bytes);
        int written = snprintf(out + *length, capacity - *length, "%s %lld %lu\n", path, (long long)seconds, sum);
        CHECK(written > 0 && (size_t)written < capacity - *length);
        *length += written > 0 && (size_t)written < capacity - *length ? (size_t)written : 0;
    }
    disk_names_release(names, count);
}

/** A second passes between, so a file written again by the run carries another time. */
static void reading_changes_nothing(void) {
    start_case();
    static char before[1024 * 256];
    static char after[1024 * 256];
    char path[1024];
    size_t length = 0;
    make_with_submodule("watched");
    path_in(path, "watched/file.txt");
    write_text(path, "one");
    fingerprint(here.folder, before, sizeof before, &length);
    cli_pause_milliseconds(1100);
    scan_all(1);
    length = 0;
    fingerprint(here.folder, after, sizeof after, &length);
    CHECK(length > 0 && strcmp(before, after) == 0);
    int64_t seconds = 0;
    CHECK(cli_modified_time("no-such-file-anywhere", &seconds) == NAULA_NOT_FOUND);
}

static void expect_printed(const char *wanted, const char *label) {
    char *text = here.last.output == NULL ? "" : here.last.output;
    char *kept = text;
    for (const char *each = text; *each != '\0'; each++) {
        if (*each != '\r') {
            *kept++ = *each;
        }
    }
    if (here.last.output != NULL) {
        *kept = '\0';
    }
    check_text(text, wanted, label);
}

static void status_prints_the_sections_in_order(void) {
    start_case();
    char path[1024];
    make_published("a-work");
    commit_file("a-work", "a.txt", "a");
    path_in(path, "a-work/file.txt");
    write_text(path, "edited");
    make_published("late");
    commit_file("late", "theirs.txt", "theirs");
    publish("late", "main", "main");
    path_in(path, "late");
    git(path, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    commit_file("late", "tagged.txt", "tagged");
    git(path, "tag", "v1", NULL);
    git(path, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    git(path, "remote", "set-url", "origin", "https://user:secret@host.invalid/late.git", NULL);
    path_in(path, "broken/.git");
    make_folder(path);
    make_published("twin");
    make_plain("lone");
    expect_exit(naula("status", "--root", here.folder, NULL), 0, "status");
    expect_printed("work only on this disk\n"
                   "  a-work  1 commit on main; 1 changed file\n"
                   "  lone    no remote; 1 commit on main\n"
                   "\n"
                   "out of date\n"
                   "  late    1 behind\n"
                   "\n"
                   "cannot be read\n"
                   "  broken  .git is there and git refuses it\n"
                   "\n"
                   "cloned more than once\n"
                   "  host.invalid/a  a-work, twin\n"
                   "\n"
                   "1 holds commits only a tag reaches (--all lists them)\n"
                   "3 with no fetch on record\n",
                   "the whole answer");
}

static const cJSON *json_repo(const cJSON *answer, const char *path) {
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, cJSON_GetObjectItemCaseSensitive(answer, "repos")) {
        const char *shown = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(repo, "path"));
        if (shown != NULL && strcmp(shown, path) == 0) {
            return repo;
        }
    }
    fprintf(stderr, "the JSON holds no repo %s: %s\n", path, here.last.output);
    check_failures++;
    return NULL;
}

static const char *json_text(const cJSON *object, const char *name) {
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, name));
}

static void status_json_holds_every_repo_folded_or_not(void) {
    start_case();
    char path[1024];
    const char *files[] = IGNORING;
    make_repo("outer", files);
    make_plain("outer/ignored/fixture");
    make_published("app");
    path_in(path, "app");
    git(path, "remote", "set-url", "origin", "https://user:secret@host.invalid/a.git", NULL);
    git(path, "checkout", "--quiet", "-b", "a\xC3\xA4{b}", NULL);
    commit_file("app", "a.txt", "a");
    make_published("archive/old");
    expect_exit(naula("status", "--root", here.folder, "--json", NULL), 0, "status --json");
    expect_output("secret", 0, "no password is printed");
    cJSON *answer = cJSON_Parse(here.last.output == NULL ? "" : here.last.output);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(answer, "complete")));
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(answer, "fetched")));
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(answer, "repos")) == 4);
    const cJSON *app = json_repo(answer, "app");
    const cJSON *finding = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(app, "findings"), 0);
    check_text(json_text(finding, "code"), "unpushed", "the code");
    check_text(json_text(finding, "branch"), "a\xC3\xA4{b}", "the branch");
    check_text(json_text(app, "remote"), "https://host.invalid/a.git", "the remote");
    CHECK(cJSON_GetObjectItemCaseSensitive(app, "read") == NULL);
    const cJSON *fixture = json_repo(answer, "outer/ignored/fixture");
    check_text(json_text(fixture, "folded"), "nested", "the fixture is folded");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(fixture, "read")));
    check_text(json_text(json_repo(answer, "archive/old"), "folded"), "archived", "the archived repo is folded");
    cJSON_Delete(answer);
}

static void status_folds_what_quiet_names(void) {
    start_case();
    char path[1024];
    make_plain("old/one");
    make_published("old/two");
    path_in(path, ".naula.json");
    write_text(path, "{\"quiet\":[\"old\"]}");
    expect_exit(naula("status", "--root", here.folder, NULL), 0, "status with a quiet folder");
    expect_printed("2 quiet, 1 with something to say (--all lists them)\n", "status with a quiet folder");
    expect_exit(naula("status", "--root", here.folder, "--all", NULL), 0, "status --all");
    expect_output("old/one  no remote; 1 commit on main", 1, "--all lists a quiet repo");
    write_text(path, "{\"quiet\":[\"../old\"]}");
    expect_exit(naula("status", "--root", here.folder, NULL), 1, "status with a quiet folder outside the root");
}

static void status_narrows_to_a_folder(void) {
    start_case();
    char inside[1024];
    char root[1024];
    make_plain("root/one/a");
    make_plain("root/two/b");
    make_plain("other");
    path_in(root, "root");
    path_in(inside, "root/two");
    expect_exit(naula("status", inside, "--root", root, NULL), 0, "status of one folder");
    expect_printed("work only on this disk\n  two/b  no remote; 1 commit on main\n", "status of one folder");
    path_in(inside, "other");
    expect_exit(naula("status", inside, "--root", root, NULL), 1, "status of a folder outside the root");
    expect_output("folder-outside-root", 1, "the refusal");
    path_in(inside, "nowhere");
    expect_exit(naula("status", "--root", inside, NULL), 1, "status of no folder");
    expect_output("no-such-folder", 1, "the refusal");
}

static void status_finds_its_root_from_the_working_folder(void) {
    start_case();
    char path[1024];
    char folder[1024];
    make_plain("root/one/a");
    make_plain("root/two/b");
    path_in(path, "root/.naula.json");
    write_text(path, "{\"quiet\":[\"two\"]}");
    path_in(folder, "root/one");
    const char *arguments[] = {NAULA_PROGRAM, "status", NULL};
    naula_run_result_release(&here.last);
    CHECK(run_in(folder, arguments, NULL, &here.last) && here.last.exit_code == 0);
    expect_output("one/a", 1, "a repo is shown from the root");
    expect_output("1 quiet", 1, "the whole root is read");
    path_in(path, "root/.naula.json");
    const char *remove[] = {NAULA_CMAKE, "-E", "rm", path, NULL};
    naula_run_result_release(&here.last);
    CHECK(run_in(NULL, remove, NULL, &here.last));
    naula_run_result_release(&here.last);
    CHECK(run_in(folder, arguments, NULL, &here.last) && here.last.exit_code == 0);
    expect_output("  a  no remote", 1, "without a root file the working folder is the root");
}

static void status_is_the_same_twice(void) {
    start_case();
    static char first[TEXT_SIZE * 4];
    char name[32];
    for (unsigned index = 0; index < 12; index++) {
        snprintf(name, sizeof name, "r%02u", index);
        make_plain(name);
    }
    expect_exit(naula("status", "--root", here.folder, NULL), 0, "the first status");
    snprintf(first, sizeof first, "%s", here.last.output);
    expect_exit(naula("status", "--root", here.folder, NULL), 0, "the second status");
    check_text(here.last.output, first, "two answers about the same repos");
}

static void status_of_an_empty_folder_says_so(void) {
    start_case();
    expect_exit(naula("status", "--root", here.folder, NULL), 0, "status of an empty folder");
    expect_output("no repos beneath", 1, "status of an empty folder");
}

static void status_names_the_first_branches_and_counts_the_rest(void) {
    start_case();
    char path[1024];
    make_plain("many");
    path_in(path, "many");
    const char *names[] = {"b1", "b2", "b3", "b4"};
    for (size_t index = 0; index < 4; index++) {
        git(path, "branch", "--quiet", names[index], NULL);
    }
    expect_exit(naula("status", "--root", here.folder, NULL), 0, "status of many branches");
    expect_output("1 commit on b3; 2 more branches with commits only here", 1, "the rest is counted");
    expect_exit(naula("status", "--root", here.folder, "--all", NULL), 0, "status --all of many branches");
    expect_output("1 commit on main", 1, "--all names every branch");
}

static void status_says_many_nested_checkouts_in_one_line(void) {
    start_case();
    const char *files[] = IGNORING;
    make_repo("outer", files);
    make_repo("small", files);
    char name[64];
    for (unsigned index = 0; index < 4; index++) {
        snprintf(name, sizeof name, "outer/ignored/n%u", index);
        make_published(name);
        commit_file(name, "a.txt", "a");
    }
    make_published("small/ignored/one");
    commit_file("small/ignored/one", "a.txt", "a");
    expect_exit(naula("status", "--root", here.folder, NULL), 0, "status over many nested checkouts");
    expect_output("  outer/...  4 nested checkouts with work only here (--all names them)", 1, "one line for many");
    expect_output("outer/ignored/n0", 0, "one line for many");
    expect_output("small/ignored/one", 1, "a few are named");
    expect_exit(naula("status", "--root", here.folder, "--all", NULL), 0, "status --all");
    expect_output("outer/ignored/n3", 1, "--all names each");
    expect_output("/...", 0, "--all names each");
}

static void status_says_many_worktrees_in_one_phrase(void) {
    start_case();
    char path[1024];
    char tree[1024];
    make_published("held");
    path_in(path, "held");
    const char *names[] = {"away/one", "away/two"};
    for (size_t index = 0; index < 2; index++) {
        char file[1100];
        path_in(tree, names[index]);
        git(path, "worktree", "add", "--quiet", "--detach", tree, NULL);
        snprintf(file, sizeof file, "%s/new.txt", tree);
        write_text(file, "new");
        expect_exit(naula("status", path, "--root", here.folder, NULL), 0, "status over worktrees");
        expect_output(index == 0 ? "1 untracked file in " : "2 other worktrees with something to say", 1,
                      "what other worktrees hold");
    }
}

#define CASE(name) {#name, name}

static const struct {
    const char *name;
    void (*run)(void);
} tests[] = {
    CASE(local_urls_are_told_from_remote_ones),
    CASE(the_walk_finds_nested_checkouts_and_enters_no_link),
    CASE(a_checkout_is_folded_by_the_first_rule_that_fits),
    CASE(many_ignored_checkouts_are_all_folded),
    CASE(one_path_git_refuses_spoils_no_other),
    CASE(a_broken_git_folder_is_unreadable_and_never_the_repo_around_it),
    CASE(a_repo_with_no_commit_is_read),
    CASE(a_checkout_gone_before_it_is_read_is_unreadable),
    CASE(a_moved_submodule_is_not_a_changed_file),
    CASE(names_with_newlines_and_other_scripts_are_counted_once),
    CASE(changed_staged_and_renamed_files_are_counted),
    CASE(behind_and_ahead_are_read),
    CASE(commits_already_on_the_remote_by_change_are_not_kept),
    CASE(an_unpushed_merge_is_always_kept),
    CASE(commits_by_another_author_are_marked),
    CASE(a_folder_remote_holds_nothing_safe),
    CASE(only_a_far_remote_holds_a_commit_safely),
    CASE(every_unfinished_operation_is_named),
    CASE(stashes_and_commits_only_a_tag_reaches_are_counted),
    CASE(a_detached_head_keeps_its_commits_in_sight),
    CASE(worktrees_belong_to_one_repo),
    CASE(an_ignored_worktree_never_folds_its_repo),
    CASE(an_ignored_checkout_without_a_remote_is_counted_and_not_read),
    CASE(a_linked_checkout_is_shown_under_its_link),
    CASE(a_checkout_of_an_org_below_the_top_is_shown_by_both_names),
    CASE(only_what_lies_below_the_folder_is_read),
    CASE(a_folder_inside_a_checkout_keeps_the_rules_of_the_checkout),
    CASE(a_config_tells_only_what_it_surely_tells),
    CASE(a_packed_stash_is_counted),
    CASE(unpushed_and_tagged_commits_are_told_apart),
    CASE(a_detached_worktree_whose_folder_is_gone_keeps_its_commits_in_sight),
    CASE(another_repo_at_a_worktrees_path_is_not_its_worktree),
    CASE(no_program_a_repo_names_is_run),
    CASE(one_failing_question_hides_no_other_answer),
    CASE(an_unreadable_packed_refs_hides_no_stash),
    CASE(a_stash_whose_log_is_gone_is_still_one),
    CASE(a_broken_nested_checkout_with_a_remote_is_unreadable),
    CASE(a_failed_fetch_is_no_fetch),
    CASE(a_tagged_commit_only_a_folder_remote_holds_is_counted),
    CASE(a_file_named_like_a_ref_spoils_nothing),
    CASE(reading_changes_nothing),
    CASE(status_prints_the_sections_in_order),
    CASE(status_json_holds_every_repo_folded_or_not),
    CASE(status_says_many_nested_checkouts_in_one_line),
    CASE(status_says_many_worktrees_in_one_phrase),
    CASE(status_folds_what_quiet_names),
    CASE(status_narrows_to_a_folder),
    CASE(status_finds_its_root_from_the_working_folder),
    CASE(status_is_the_same_twice),
    CASE(status_of_an_empty_folder_says_so),
    CASE(status_names_the_first_branches_and_counts_the_rest),
};

int main(int count, char **values) {
    naula_json_use_allocator();
    if (count != 2) {
        fprintf(stderr, "usage: status_command_test <test name>\n");
        return 2;
    }
    for (size_t index = 0; index < sizeof tests / sizeof tests[0]; index++) {
        if (strcmp(values[1], tests[index].name) == 0) {
            case_number = index;
            tests[index].run();
            status_scan_release(&scan);
            naula_run_result_release(&here.last);
            check_failures += fixture_check_failures();
            return check_summary(values[1]);
        }
    }
    fprintf(stderr, "no test named %s\n", values[1]);
    return 2;
}
