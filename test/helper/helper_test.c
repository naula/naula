#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "naula/json.h"
#include "naula/run.h"

#ifndef NAULA_HELPER_FOLDER
#error "NAULA_HELPER_FOLDER names the folder holding the test build of git-remote-naula"
#endif

#if defined(_WIN32)
#define PATH_SEPARATOR ";"
#else
#define PATH_SEPARATOR ":"
#endif

/**
 * Runs git with git-remote-naula on a PATH only this run sees, the case's forge, and `cache` as naula's cache (NULL
 * for the case's own); the answer stays in `here.last`, as a naula run's does.
 */
static int git_through_helper_with_cache(const char *directory, const char *cache, const char *first, va_list more) {
    const char *arguments[24] = {"git", first};
    size_t count = 2;
    for (const char *each = va_arg(more, const char *); each != NULL && count < 23; each = va_arg(more, const char *)) {
        arguments[count++] = each;
    }
    arguments[count] = NULL;
    write_forge();
    const char *inherited = getenv("PATH");
    static char path[16384];
    char forge[1100];
    char cache_entry[1100];
    char banks[1100];
    snprintf(path, sizeof path, "PATH=%s" PATH_SEPARATOR "%s", NAULA_HELPER_FOLDER, inherited == NULL ? "" : inherited);
    snprintf(forge, sizeof forge, "NAULA_TEST_FORGE=%s/forge.json", here.folder);
    if (cache == NULL) {
        snprintf(cache_entry, sizeof cache_entry, "NAULA_CACHE=%s/cache", here.folder);
    } else {
        snprintf(cache_entry, sizeof cache_entry, "NAULA_CACHE=%s", cache);
    }
    snprintf(banks, sizeof banks, "NAULA_MEMORY_BANKS=%s/banks", here.folder);
    const char *environment[] = {path, forge, cache_entry, banks, FIXTURE_GIT_CEILING, "GIT_TERMINAL_PROMPT=0", NULL};
    naula_run_result_release(&here.last);
    if (!run_in(directory, arguments, environment, &here.last)) {
        return -1;
    }
    read_forge();
    return here.last.exit_code;
}

static int git_through_helper(const char *directory, const char *first, ...) {
    va_list more;
    va_start(more, first);
    int code = git_through_helper_with_cache(directory, NULL, first, more);
    va_end(more);
    return code;
}

static int git_through_helper_in_cache(const char *directory, const char *cache, const char *first, ...) {
    va_list more;
    va_start(more, first);
    int code = git_through_helper_with_cache(directory, cache, first, more);
    va_end(more);
    return code;
}

static void expect_git(int code, int expected_zero, const char *label) {
    if ((code == 0) != expected_zero) {
        fprintf(stderr, "%s: git exited %d\nstdout:\n%s\nstderr:\n%s\n", label, code,
                here.last.output == NULL ? "" : here.last.output, here.last.error == NULL ? "" : here.last.error);
        check_failures++;
    }
}

/**
 * `app` of alpha, served at forge:501 from a repo that takes a push to its checked-out branch, with `mirror` at
 * forge:502 as a bare clone when asked, laid out in a root holding alpha. `checkout` is where naula cloned it.
 */
static void make_app_root(const char *extra, int mirror, char *root, char *checkout, char hex[65]) {
    char file[TEXT_SIZE];
    char app[1024];
    make_alpha_docs(NULL);
    homes_file(file, "app", "alpha", mirror ? "mirror" : NULL, extra);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    git(app, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
    root_commit(app, hex);
    serve(501, "alpha", "app", "app", NULL);
    if (mirror) {
        bare_clone("app", "app-mirror.git");
        serve(502, "mirror", "app", "app-mirror.git", NULL);
    }
    init_root(root);
    char relative[128];
    checkout_of(hex, relative, NULL);
    snprintf(checkout, 1200, "%s/%s", root, relative);
}

static void commit_in(const char *repository, const char *name, const char *text) {
    char path[1300];
    snprintf(path, sizeof path, "%s/%s", repository, name);
    write_text(path, text);
    git(repository, "add", "-A", NULL);
    git(repository, "commit", "--quiet", "-m", name, NULL);
}

static void expect_same_revision(const char *left, const char *left_name, const char *right, const char *right_name,
                                 int same, const char *label) {
    char one[65];
    char other[65];
    revision(left, left_name, one);
    revision(right, right_name, other);
    if (one[0] == '\0' || (strcmp(one, other) == 0) != same) {
        fprintf(stderr, "%s: %s is %s and %s is %s\n", label, left_name, one, right_name, other);
        check_failures++;
    }
}

static unsigned commit_count(const char *repository) {
    const char *arguments[] = {"git", "rev-list", "--count", "--all", NULL};
    naula_run_result result;
    unsigned count = 0;
    if (run_in(repository, arguments, NULL, &result) && result.exit_code == 0) {
        count = (unsigned)strtoul(result.output, NULL, 10);
    }
    naula_run_result_release(&result);
    return count;
}

static void clone_by_id_reaches_the_primary(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char remote[80];
    char app[1024];
    char empty[1100];
    char unknown[1100];
    char elsewhere[1100];
    make_app_root(NULL, 1, root, checkout, hex);
    commit_file("app", "later.txt", "only the primary has this\n");
    path_in(app, "app");
    snprintf(remote, sizeof remote, "naula::git:%s", hex);
    snprintf(empty, sizeof empty, "%s/empty-cache", here.folder);
    snprintf(unknown, sizeof unknown, "%s/unknown", here.folder);
    snprintf(elsewhere, sizeof elsewhere, "%s/elsewhere", here.folder);
    expect_git(git_through_helper_in_cache(NULL, empty, "clone", "--quiet", remote, unknown, NULL), 0,
               "a clone by an id nothing records");
    expect_output("no-homes-known", 1, "nothing names a home");
    expect_output("naula clone", 1, "the fix names naula clone");
    expect_git(git_through_helper(NULL, "clone", "--quiet", remote, elsewhere, NULL), 1, "a clone by id");
    expect_same_revision(elsewhere, "HEAD", app, "refs/heads/main", 1, "the clone holds the primary's tip");
    expect_same_revision(elsewhere, "HEAD", served(502)->path, "refs/heads/main", 0, "not the mirror's");
}

static void fetch_relinks_after_a_rename(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char file[TEXT_SIZE];
    make_app_root(NULL, 0, root, checkout, hex);
    expect_path(root, "app", 1, "the link by the first name");
    homes_file(file, "app2", "alpha", NULL, NULL);
    commit_file("app", "repo.json", file);
    snprintf(served(501)->name, sizeof served(501)->name, "%s", "app2");
    expect_git(git_through_helper(checkout, "fetch", "--quiet", "origin", NULL), 1, "a fetch after the rename");
    expect_path(root, "app2", 1, "the link by the new name");
    expect_absent(root, "app", "the link by the old name");
    expect_same_revision(checkout, "refs/remotes/origin/main", served(501)->path, "refs/heads/main", 1,
                         "the fetch reached the primary");
}

static void push_of_a_feature_branch_never_reconciles(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(",\"topics\":[\"tools\"]", 0, root, checkout, hex);
    git(checkout, "checkout", "--quiet", "-b", "feature", NULL);
    commit_in(checkout, "feature.txt", "a feature\n");
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "feature", NULL), 1, "a feature push");
    expect_same_revision(checkout, "refs/heads/feature", served(501)->path, "refs/heads/feature", 1,
                         "the primary has the feature branch");
    CHECK(log_holds("topics 501 1") == 0);
}

static void push_refuses_a_rebase_across_the_root(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char before[65];
    make_app_root(NULL, 0, root, checkout, hex);
    revision(served(501)->path, "refs/heads/main", before);
    git(checkout, "checkout", "--quiet", "--orphan", "rewritten", NULL);
    git(checkout, "commit", "--quiet", "-m", "rewritten", NULL);
    expect_git(git_through_helper(checkout, "push", "origin", "+rewritten:main", NULL), 0, "a push across the root");
    expect_output("id-changed", 1, "the changed id is named");
    char after[65];
    revision(served(501)->path, "refs/heads/main", after);
    check_text(after, before, "nothing reached the primary");
}

static void push_reports_success_once_the_primary_has_it_and_warns_on_a_failed_mirror(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(NULL, 1, root, checkout, hex);
    commit_in(checkout, "notes.txt", "first\n");
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1,
               "a push while the mirror waits for acceptance");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1, "the primary has it");
    expect_output("home-unaccepted", 1, "the unaccepted mirror is a warning");
    expect_output("naula sync --accept-home", 1, "the warning names the sync that accepts it");
    expect_output("forge:mirror", 1, "the warning names the home");
    expect_same_revision(checkout, "refs/heads/main", served(502)->path, "refs/heads/main", 0, "nothing reached it");
    expect_exit(naula("sync", "--root", root, "--accept-home", "forge:mirror", NULL), 0, "the mirror accepted");
    expect_same_revision(checkout, "refs/heads/main", served(502)->path, "refs/heads/main", 1, "the mirror caught up");
    git(served(502)->path, "config", "receive.maxInputSize", "1", NULL);
    commit_in(checkout, "notes.txt", "second\n");
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1,
               "a push while the mirror fails");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1, "the primary has it");
    expect_output("push-failed", 1, "the failed mirror is a warning");
    expect_output("forge:502", 1, "the warning names the mirror");
    expect_same_revision(checkout, "refs/heads/main", served(502)->path, "refs/heads/main", 0, "the mirror is behind");
}

static void helper_never_commits(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(",\"topics\":[\"tools\"]", 0, root, checkout, hex);
    commit_in(checkout, "notes.txt", "work\n");
    unsigned before = commit_count(checkout);
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1, "a working branch push");
    CHECK(log_holds("topics 501 1") == 1);
    expect_git(git_through_helper(checkout, "fetch", "--quiet", "origin", NULL), 1, "a fetch");
    CHECK(commit_count(checkout) == before);
    CHECK(commit_count(served(501)->path) == before);
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1,
                         "the primary holds exactly what was pushed");
}

/**
 * A repo.json that drops every home the cache confirmed and names one of its own, holding the id and listing itself,
 * as a pusher of the working branch could commit, never takes a push, even one that would fast-forward it: the
 * primary the cache confirmed stays the anchor and takes it.
 */
static void push_never_follows_a_primary_only_the_checkout_names(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char file[TEXT_SIZE];
    char bare[1024];
    char before[65];
    make_app_root(NULL, 0, root, checkout, hex);
    bare_clone("app", "mallory.git");
    path_in(bare, "mallory.git");
    serve(702, "mallory", "app", "mallory.git", NULL);
    homes_file(file, "app", "mallory", NULL, NULL);
    commit_in(checkout, "repo.json", file);
    git(checkout, "push", "--quiet", bare, "main", NULL);
    revision(bare, "refs/heads/main", before);
    commit_in(checkout, "notes.txt", "more\n");
    git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL);
    char after[65];
    revision(bare, "refs/heads/main", after);
    check_text(after, before, "the home only the checkout names takes nothing");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1,
                         "the primary the cache confirmed takes the push");
}

typedef struct test_entry {
    const char *name;
    void (*run)(void);
} test_entry;

static const test_entry tests[] = {
    {"clone_by_id_reaches_the_primary", clone_by_id_reaches_the_primary},
    {"fetch_relinks_after_a_rename", fetch_relinks_after_a_rename},
    {"push_of_a_feature_branch_never_reconciles", push_of_a_feature_branch_never_reconciles},
    {"push_refuses_a_rebase_across_the_root", push_refuses_a_rebase_across_the_root},
    {"push_reports_success_once_the_primary_has_it_and_warns_on_a_failed_mirror",
     push_reports_success_once_the_primary_has_it_and_warns_on_a_failed_mirror},
    {"helper_never_commits", helper_never_commits},
    {"push_never_follows_a_primary_only_the_checkout_names", push_never_follows_a_primary_only_the_checkout_names},
};

int main(int count, char **values) {
    naula_json_use_allocator();
    if (count != 2) {
        fprintf(stderr, "usage: helper_test <test name>\n");
        return 2;
    }
    for (size_t index = 0; index < sizeof tests / sizeof tests[0]; index++) {
        if (strcmp(values[1], tests[index].name) == 0) {
            case_number = index;
            tests[index].run();
            naula_run_result_release(&here.last);
            check_failures += fixture_check_failures();
            return check_summary(values[1]);
        }
    }
    fprintf(stderr, "no test named %s\n", values[1]);
    return 2;
}
