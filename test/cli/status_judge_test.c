#include <stdio.h>
#include <string.h>

#include "check.h"
#include "status_judge.h"

#define REPO_LIMIT 4

/** A scan of repos with one clean, published working tree each, for a case to change. */
static status_tree trees[REPO_LIMIT][2];
static status_repo repos[REPO_LIMIT];
static status_branch branches[2];
static status_scan scan;
static status_answer answer;

static char *text(const char *value) {
    return (char *)value;
}

static void start(size_t count) {
    static const char *const names[REPO_LIMIT] = {"a", "b", "c", "d"};
    static const char *const remotes[REPO_LIMIT] = {"https://h/a", "https://h/b", "https://h/c", "https://h/d"};
    memset(trees, 0, sizeof trees);
    memset(repos, 0, sizeof repos);
    memset(branches, 0, sizeof branches);
    for (size_t index = 0; index < count; index++) {
        trees[index][0].path = trees[index][0].shown = text(names[index]);
        trees[index][0].branch = text("main");
        trees[index][0].upstream = text("origin/main");
        trees[index][0].head = text("1111111111111111111111111111111111111111");
        repos[index].trees = trees[index];
        repos[index].tree_count = 1;
        repos[index].read = 1;
        repos[index].far_remote_count = 1;
        repos[index].remote = text(remotes[index]);
    }
    scan.repos = repos;
    scan.count = count;
}

static void judge(int all) {
    status_answer_release(&answer);
    CHECK(status_judge(&scan, all, &answer) == NAULA_OK);
    CHECK(answer.row_count == scan.count);
}

static const status_finding *finding(size_t row, status_code code) {
    static const status_finding none = {STATUS_UNREADABLE, 0, 0, NULL, NULL, 0};
    for (size_t index = 0; index < answer.rows[row].finding_count; index++) {
        if (answer.rows[row].findings[index].code == code) {
            return &answer.rows[row].findings[index];
        }
    }
    fprintf(stderr, "row %zu has no finding %s\n", row, status_code_text(code));
    check_failures++;
    return &none;
}

static void expect_section(size_t row, status_section section) {
    if (answer.rows[row].section != section || answer.rows[row].listed != (section != STATUS_NOTHING)) {
        fprintf(stderr, "row %zu is in section %d, listed %d, expected section %d\n", row, (int)answer.rows[row].section,
                answer.rows[row].listed, (int)section);
        check_failures++;
    }
}

static void a_clean_published_repo_says_nothing(void) {
    start(2);
    judge(0);
    CHECK(answer.rows[0].finding_count == 0 && answer.nothing == 2);
    expect_section(0, STATUS_NOTHING);
}

static void changed_and_untracked_are_found(void) {
    start(2);
    trees[0][0].changed = 2;
    trees[1][0].untracked = 3;
    judge(0);
    CHECK(finding(0, STATUS_CHANGED)->count == 2 && finding(1, STATUS_UNTRACKED)->count == 3);
    expect_section(0, STATUS_ONLY_HERE);
    expect_section(1, STATUS_ONLY_HERE);
}

static void deleted_files_are_no_work_only_here(void) {
    start(1);
    trees[0][0].deleted = 1097;
    judge(0);
    CHECK(finding(0, STATUS_DELETED)->count == 1097);
    check_text(status_code_text(STATUS_DELETED), "deleted", "the code");
    check_text(status_code_text(STATUS_ALREADY_THERE), "already-there", "the last code");
    expect_section(0, STATUS_OUT_OF_DATE);
}

static void unpushed_is_found_by_what_is_kept(void) {
    start(1);
    branches[0].name = text("topic");
    branches[0].commits = 9;
    branches[0].kept = 4;
    branches[0].by_others = 1;
    repos[0].branches = branches;
    repos[0].branch_count = 1;
    judge(0);
    CHECK(finding(0, STATUS_UNPUSHED)->count == 4 && finding(0, STATUS_UNPUSHED)->by_others);
    check_text(finding(0, STATUS_UNPUSHED)->text, "topic", "the branch");
    CHECK(answer.rows[0].finding_count == 1);
    expect_section(0, STATUS_ONLY_HERE);
}

static void already_there_is_said_only_with_all(void) {
    start(1);
    branches[0].name = text("landed");
    branches[0].commits = 8;
    repos[0].branches = branches;
    repos[0].branch_count = 1;
    judge(0);
    CHECK(answer.rows[0].finding_count == 0);
    expect_section(0, STATUS_NOTHING);
    judge(1);
    CHECK(finding(0, STATUS_ALREADY_THERE)->count == 8);
    expect_section(0, STATUS_FOR_INFORMATION);
}

static void tag_only_is_counted_and_listed_by_nothing(void) {
    start(2);
    repos[0].tag_only = 380;
    judge(0);
    CHECK(answer.tag_only == 1 && answer.rows[0].finding_count == 1);
    CHECK(finding(0, STATUS_TAG_ONLY)->count == 380);
    CHECK(!answer.rows[0].listed && answer.nothing == 1);
    judge(1);
    CHECK(answer.rows[0].listed && answer.tag_only == 0);
    trees[0][0].behind = 1;
    judge(0);
    CHECK(answer.rows[0].listed && answer.tag_only == 1);
}

static void stashed_is_found(void) {
    start(1);
    repos[0].stashes = 2;
    judge(0);
    CHECK(finding(0, STATUS_STASHED)->count == 2);
    expect_section(0, STATUS_ONLY_HERE);
}

static void no_remote_is_found_and_names_a_local_one(void) {
    start(2);
    repos[0].far_remote_count = repos[1].far_remote_count = 0;
    repos[0].remote = NULL;
    repos[1].has_local_remote = 1;
    repos[1].remote = text("file:///F:/b");
    judge(0);
    CHECK(finding(0, STATUS_NO_REMOTE)->text == NULL);
    check_text(finding(1, STATUS_NO_REMOTE)->text, "file:///F:/b", "the local remote");
    expect_section(0, STATUS_ONLY_HERE);
}

static void submodule_moved_is_found(void) {
    start(1);
    trees[0][0].submodules_moved = 1;
    trees[0][0].first_moved_submodule = text("data");
    judge(0);
    check_text(finding(0, STATUS_SUBMODULE_MOVED)->text, "data", "the submodule");
    expect_section(0, STATUS_OUT_OF_DATE);
}

static void in_progress_is_found(void) {
    start(1);
    trees[0][0].in_progress = "rebase";
    judge(0);
    check_text(finding(0, STATUS_IN_PROGRESS)->text, "rebase", "the operation");
    expect_section(0, STATUS_ONLY_HERE);
}

static void behind_is_found_and_diverged_replaces_it(void) {
    start(2);
    trees[0][0].behind = 6;
    trees[1][0].behind = 3;
    trees[1][0].ahead = 2;
    judge(0);
    CHECK(finding(0, STATUS_BEHIND)->behind == 6);
    CHECK(finding(1, STATUS_DIVERGED)->count == 2 && finding(1, STATUS_DIVERGED)->behind == 3);
    CHECK(answer.rows[1].finding_count == 1);
    expect_section(0, STATUS_OUT_OF_DATE);
    expect_section(1, STATUS_OUT_OF_DATE);
}

static void no_upstream_is_said_only_beside_another_finding(void) {
    start(3);
    trees[0][0].upstream = trees[1][0].upstream = trees[2][0].upstream = NULL;
    trees[1][0].changed = 1;
    trees[2][0].changed = 1;
    repos[2].far_remote_count = 0;
    repos[2].remote = NULL;
    judge(0);
    CHECK(answer.rows[0].finding_count == 0);
    expect_section(0, STATUS_NOTHING);
    finding(1, STATUS_NO_UPSTREAM);
    CHECK(answer.rows[2].finding_count == 2);
}

static void unreadable_is_found(void) {
    start(2);
    repos[0].unreadable = text("index file corrupt");
    trees[1][1].shown = text("wt");
    trees[1][1].unreadable = text("gone");
    repos[1].tree_count = 2;
    judge(0);
    check_text(finding(0, STATUS_UNREADABLE)->text, "index file corrupt", "the reason");
    CHECK(answer.rows[0].finding_count == 1);
    check_text(finding(1, STATUS_UNREADABLE)->worktree, "wt", "the worktree");
    expect_section(0, STATUS_CANNOT_READ);
    expect_section(1, STATUS_CANNOT_READ);
}

static void what_was_read_is_said_beside_what_could_not_be(void) {
    start(2);
    repos[0].unreadable = text("bad object bad");
    repos[0].stashes = 1;
    trees[0][0].changed = 2;
    repos[1].unreadable = trees[1][0].unreadable = text("gone");
    judge(0);
    CHECK(finding(0, STATUS_UNREADABLE)->count == 1 && finding(0, STATUS_CHANGED)->count == 2);
    CHECK(finding(0, STATUS_STASHED)->count == 1);
    expect_section(0, STATUS_ONLY_HERE);
    CHECK(answer.rows[1].finding_count == 1);
}

static void work_in_another_worktree_names_it(void) {
    start(1);
    trees[0][1].shown = text("C:/elsewhere");
    trees[0][1].branch = text("side");
    trees[0][1].upstream = text("origin/side");
    trees[0][1].changed = 1;
    trees[0][1].outside_root = 1;
    repos[0].tree_count = 2;
    judge(0);
    check_text(finding(0, STATUS_CHANGED)->worktree, "C:/elsewhere", "the worktree");
}

static void work_only_here_outranks_being_behind(void) {
    start(1);
    trees[0][0].behind = 6;
    trees[0][0].changed = 1;
    judge(0);
    CHECK(answer.rows[0].finding_count == 2);
    expect_section(0, STATUS_ONLY_HERE);
}

static void a_folded_repo_is_counted_and_not_listed(void) {
    start(4);
    repos[0].fold = STATUS_ARCHIVED;
    repos[1].fold = STATUS_ARCHIVED;
    repos[2].fold = STATUS_QUIET;
    repos[3].fold = STATUS_NESTED;
    trees[0][0].changed = 1;
    trees[2][0].behind = 1;
    judge(0);
    for (size_t row = 0; row < 4; row++) {
        CHECK(!answer.rows[row].listed);
    }
    CHECK(answer.archived.total == 2 && answer.archived.with_findings == 1);
    CHECK(answer.quiet.total == 1 && answer.quiet.with_findings == 1);
    CHECK(answer.nested.total == 1 && answer.nested.with_findings == 0);
    CHECK(answer.nothing == 0);
    judge(1);
    CHECK(answer.rows[0].listed && answer.rows[2].listed);
    CHECK(answer.archived.total == 0 && answer.quiet.total == 0);
}

static void a_nested_checkout_with_a_remote_and_work_is_listed(void) {
    start(3);
    repos[0].fold = repos[1].fold = repos[2].fold = STATUS_NESTED;
    trees[0][0].changed = 1;
    trees[1][0].behind = 4;
    trees[2][0].changed = 1;
    repos[2].far_remote_count = 0;
    repos[2].remote = NULL;
    judge(0);
    CHECK(answer.rows[0].listed && !answer.rows[1].listed && !answer.rows[2].listed);
    CHECK(answer.nested.total == 2 && answer.nested.with_findings == 2);
}

static void an_unread_repo_is_counted_apart(void) {
    start(1);
    repos[0].fold = STATUS_NESTED;
    repos[0].read = 0;
    repos[0].far_remote_count = 0;
    judge(0);
    CHECK(answer.not_read == 1 && answer.nested.total == 0 && answer.rows[0].finding_count == 0);
}

static void one_remote_written_many_ways_is_one(void) {
    const char *same[] = {"https://h.example/Org/app", "https://h.example/org/app.git", "git@h.example:org/app.git",
                          "ssh://git@h.example/org/app/", "HTTPS://user:secret@H.example/org/app.git/"};
    for (size_t index = 1; index < sizeof same / sizeof same[0]; index++) {
        if (!status_same_remote(same[0], same[index])) {
            fprintf(stderr, "%s is the same as %s\n", same[index], same[0]);
            check_failures++;
        }
    }
    CHECK(!status_same_remote(same[0], "https://h.example/org/app2"));
    CHECK(!status_same_remote(same[0], "https://other.example/org/app"));
    size_t length = 0;
    const char *name = status_remote_name(same[4], &length);
    CHECK(length == strlen("H.example/org/app") && strncmp(name, "H.example/org/app", length) == 0);
}

static void clones_of_one_remote_are_grouped_unless_folded(void) {
    start(4);
    repos[0].remote = text("https://h/x.git");
    repos[1].remote = text("git@h:x");
    repos[2].remote = text("https://h/x");
    repos[2].fold = STATUS_NESTED;
    judge(0);
    CHECK(answer.clone_group_count == 1);
    CHECK(answer.rows[0].clone_group == 1 && answer.rows[1].clone_group == 1);
    CHECK(answer.rows[2].clone_group == 0 && answer.rows[3].clone_group == 0);
    finding(0, STATUS_CLONED_TWICE);
    expect_section(0, STATUS_NOTHING);
    CHECK(answer.nothing == 1);
}

static void two_folded_clones_are_not_cloned_twice(void) {
    start(2);
    repos[1].remote = repos[0].remote;
    repos[0].fold = repos[1].fold = STATUS_ARCHIVED;
    judge(1);
    CHECK(answer.clone_group_count == 0);
}

static void the_oldest_fetch_is_of_a_repo_ever_fetched(void) {
    start(3);
    repos[0].fetched = 300;
    repos[1].fetched = 200;
    judge(0);
    CHECK(answer.oldest_fetch == 200 && answer.never_fetched == 1);
    repos[1].fold = repos[2].fold = STATUS_NESTED;
    judge(0);
    CHECK(answer.oldest_fetch == 300 && answer.never_fetched == 0);
}

int main(void) {
    a_clean_published_repo_says_nothing();
    changed_and_untracked_are_found();
    deleted_files_are_no_work_only_here();
    unpushed_is_found_by_what_is_kept();
    already_there_is_said_only_with_all();
    tag_only_is_counted_and_listed_by_nothing();
    stashed_is_found();
    no_remote_is_found_and_names_a_local_one();
    submodule_moved_is_found();
    in_progress_is_found();
    behind_is_found_and_diverged_replaces_it();
    no_upstream_is_said_only_beside_another_finding();
    unreadable_is_found();
    what_was_read_is_said_beside_what_could_not_be();
    work_in_another_worktree_names_it();
    work_only_here_outranks_being_behind();
    a_folded_repo_is_counted_and_not_listed();
    a_nested_checkout_with_a_remote_and_work_is_listed();
    an_unread_repo_is_counted_apart();
    one_remote_written_many_ways_is_one();
    clones_of_one_remote_are_grouped_unless_folded();
    two_folded_clones_are_not_cloned_twice();
    the_oldest_fetch_is_of_a_repo_ever_fetched();
    status_answer_release(&answer);
    return check_summary("status_judge_test");
}
