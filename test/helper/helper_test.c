#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#include "check.h"
#include "cli_fixture.h"
#include "redirecting_home.h"
#include "disk.h"
#include "download/sha256.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/run.h"

#if !defined(NAULA_FAKE_GIT_FOLDER) || !defined(NAULA_REAL_GIT)
#error "NAULA_FAKE_GIT_FOLDER and NAULA_REAL_GIT name the stand-in git and the git it hands everything else to"
#endif
#ifndef NAULA_HELPER_FOLDER
#error "NAULA_HELPER_FOLDER names the folder holding the test build of git-remote-naula"
#endif

#if defined(_WIN32)
#define PATH_SEPARATOR ";"
#else
#define PATH_SEPARATOR ":"
#endif

/**
 * Runs git with git-remote-naula on a PATH only this run sees, the case's forge and cache, and `here.environment`;
 * the answer stays in `here.last`, as a naula run's does.
 */
static int git_through_helper_with(const char *directory, const char *first, va_list more) {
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
    char secrets[1100];
    snprintf(path, sizeof path, "PATH=%s" PATH_SEPARATOR "%s", NAULA_HELPER_FOLDER, inherited == NULL ? "" : inherited);
    snprintf(secrets, sizeof secrets, "NAULA_SECRETS=%s/secrets", here.folder);
    snprintf(forge, sizeof forge, "NAULA_TEST_FORGE=%s/forge.json", here.folder);
    snprintf(cache_entry, sizeof cache_entry, "NAULA_CACHE=%s/cache", here.folder);
    snprintf(banks, sizeof banks, "NAULA_MEMORY_BANKS=%s/banks", here.folder);
    const char *environment[13] = {NULL};
    size_t entries = 0;
    int own_secrets = 0;
    for (size_t index = 0; index < 4 && here.environment[index] != NULL; index++) {
        environment[entries++] = here.environment[index];
        own_secrets |= strncmp(here.environment[index], "NAULA_SECRETS=", 14) == 0;
    }
    const char *defaults[] = {path, forge, cache_entry, banks, own_secrets ? NULL : secrets, FIXTURE_GIT_CEILING,
                              "GIT_TERMINAL_PROMPT=0", FIXTURE_CREDENTIAL};
    for (size_t index = 0; index < sizeof defaults / sizeof defaults[0]; index++) {
        if (defaults[index] != NULL) {
            environment[entries++] = defaults[index];
        }
    }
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
    int code = git_through_helper_with(directory, first, more);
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
static void make_app_root_beside_docs(const char *extra, int mirror, char *root, char *checkout, char hex[65]) {
    char file[TEXT_SIZE];
    char app[1024];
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

static void make_app_root(const char *extra, int mirror, char *root, char *checkout, char hex[65]) {
    make_alpha_docs(NULL);
    make_app_root_beside_docs(extra, mirror, root, checkout, hex);
}

/** alpha lists `account`, which no org holds, in `incoming`, consenting to a home of its repos there. */
static void alpha_consents_to(const char *account) {
    char file[TEXT_SIZE];
    char extra[512];
    snprintf(extra, sizeof extra,
             ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"RULES.md\",\"projects\":{\"tools\":\"Programs.\"},"
             "\"incoming\":[{\"provider\":\"forge\",\"account\":\"%s\"}]}",
             account);
    homes_file(file, "docs", "alpha", NULL, extra);
    commit_file("alpha-docs", "repo.json", file);
}

/** Clones the bare repo `bare` into `work`, commits `name` there and pushes it back, as a second pusher would. */
static void extend_bare(const char *bare, const char *work, const char *name, const char *text) {
    char bare_path[1024];
    char work_path[1024];
    path_in(bare_path, bare);
    path_in(work_path, work);
    git(NULL, "clone", "--quiet", bare_path, work_path, NULL);
    commit_in(work_path, name, text);
    git(work_path, "push", "--quiet", "origin", "HEAD:main", NULL);
}

static void clone_by_id_reaches_the_true_tip(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char remote[80];
    char unknown[1100];
    char elsewhere[1100];
    make_app_root(NULL, 1, root, checkout, hex);
    extend_bare("app-mirror.git", "mirror-work", "later.txt", "only the mirror has this\n");
    snprintf(remote, sizeof remote, "naula::git:%s", hex);
    snprintf(unknown, sizeof unknown, "%s/unknown", here.folder);
    snprintf(elsewhere, sizeof elsewhere, "%s/elsewhere", here.folder);
    expect_git(git_through_helper(NULL, "clone", "--quiet", remote, unknown, NULL), 0,
               "a clone naming no home, though the cache holds records of the id");
    expect_output("no-homes-known", 1, "nothing names a home");
    expect_output("naula clone", 1, "the fix names naula clone");
    expect_git(git_through_helper(NULL, "clone", "--quiet", "--config", "remote.origin.naula-at=forge:501", remote,
                                  elsewhere, NULL),
               1, "a clone by id naming its at");
    expect_same_revision(elsewhere, "HEAD", served(502)->path, "refs/heads/main", 1,
                         "the clone holds the true tip, which the mirror published");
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
                         "the fetch reached the home");
}

static void a_quiet_list_alone_is_no_root_to_the_helper(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char file[1100];
    make_app_root(NULL, 0, root, checkout, hex);
    snprintf(file, sizeof file, "%s/.naula.json", root);
    write_text(file, "{\"quiet\":[\"old\"]}");
    commit_file("app", "news.txt", "new upstream");
    expect_git(git_through_helper(checkout, "fetch", "--quiet", "origin", NULL), 1, "a fetch below a quiet list");
    expect_text(here.last.error, "warning", 0, "a fetch below a quiet list");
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
                         "the home has the feature branch");
    CHECK(log_holds("topics 501 1") == 0);
}

static void helper_pushes_to_no_address_a_host_redirects_to(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(NULL, 0, root, checkout, hex);
    git(checkout, "checkout", "--quiet", "-b", "feature", NULL);
    commit_in(checkout, "feature.txt", "a feature\n");
    redirecting_home_start("app");
    expect_git(git_through_helper(checkout, "push", "origin", "feature", NULL), 0, "a redirected push");
    redirecting_home_stop("the helper");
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
    check_text(after, before, "nothing reached the home");
}

static void helper_push_succeeds_once_one_admitted_home_has_it(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(NULL, 1, root, checkout, hex);
    commit_in(checkout, "notes.txt", "first\n");
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1,
               "a push while the mirror waits for acceptance");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1, "alpha has it");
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
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1, "alpha has it");
    expect_output("push-failed", 1, "the failed mirror is a warning");
    expect_output("forge:502", 1, "the warning names the mirror");
    expect_same_revision(checkout, "refs/heads/main", served(502)->path, "refs/heads/main", 0, "the mirror is behind");
}

/** Pushes a commit of the app through the helper with `variable` set, and expects no home written beyond the push. */
static void expect_the_helper_writes_nothing(const char *variable, const char *label) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(",\"topics\":[\"tools\"]", 0, root, checkout, hex);
    commit_in(checkout, "notes.txt", "work\n");
    here.environment[0] = variable;
    git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL);
    here.environment[0] = NULL;
    if (log_holds("topics 501 1") != 0) {
        fprintf(stderr, "%s: the helper wrote metadata although the gate could not judge\n", label);
        check_failures++;
    }
    expect_output("org-gate-unread", 1, label);
    naula_run_result_release(&here.last);
}

static void the_helper_writes_nothing_when_the_gate_cannot_judge(void) {
    expect_the_helper_writes_nothing("NAULA_TEST_GATE_UNREACHABLE=1", "an unfetchable declaring repo");
#if !defined(_WIN32)
    static char open_place[1200];
    char folder[1100];
    snprintf(folder, sizeof folder, "%s/open-secrets", NAULA_TEST_SCRATCH);
    make_folder(folder);
    chmod(folder, 0755);
    snprintf(open_place, sizeof open_place, "NAULA_SECRETS=%s", folder);
    expect_the_helper_writes_nothing(open_place, "a secrets place others may read");
#endif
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
                         "the home holds exactly what was pushed");
}

/**
 * A repo.json that drops every admitted home and names one of its own, holding the id and listing itself, as a pusher
 * of the working branch could commit, never takes a push, even one that would fast-forward it: no published version
 * made it known, so the home the cache admitted takes it.
 */
static void push_never_follows_a_home_only_the_checkout_names(void) {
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
    alpha_consents_to("mallory");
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
                         "the home the cache admitted takes the push");
}

/** Removes the record the case's cache keeps for `hex` under the `at` that `at_text` writes alone. */
static void forget_record(const char *hex, const char *at_text) {
    download_sha256 hash;
    char anchor[DOWNLOAD_SHA256_HEX_SIZE];
    download_sha256_start(&hash);
    download_sha256_add(&hash, (const uint8_t *)at_text, strlen(at_text));
    download_sha256_hex(&hash, anchor);
    char record[1300];
    snprintf(record, sizeof record, "%s/cache/identities/%s-%s.json", here.folder, hex, anchor);
    CHECK(exists(record));
    const char *arguments[] = {NAULA_CMAKE, "-E", "remove", record, NULL};
    naula_run_result result;
    if (run_in(NULL, arguments, NULL, &result)) {
        naula_run_result_release(&result);
    }
    CHECK(!exists(record));
}

/**
 * Another consumer of our id meets a copy first (a dependency naming the copy's number, read by naula check or
 * siblings), so the cache keeps a record of our id that admits the copy, which holds our root and lists only itself.
 * Our checkout's own record is gone. A fetch and a push of our checkout still reach our home alone.
 */
static void fetch_and_push_never_follow_another_consumers_record(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char file[TEXT_SIZE];
    char work[1024];
    char bare[1024];
    char copy_tip[65];
    char id[80];
    make_app_root(NULL, 0, root, checkout, hex);
    bare_clone("app", "copy.git");
    path_in(work, "copy-work");
    path_in(bare, "copy.git");
    git(NULL, "clone", "--quiet", bare, work, NULL);
    homes_file(file, "app", "mallory", NULL, NULL);
    commit_file("copy-work", "repo.json", file);
    git(work, "push", "--quiet", "origin", "main", NULL);
    revision(bare, "refs/heads/main", copy_tip);
    serve(702, "mallory", "app", "copy.git", NULL);
    snprintf(id, sizeof id, "git:%s", hex);
    expect_exit(naula("resolve", id, "--at", "forge:702", NULL), 0, "another consumer confirms the copy");
    forget_record(hex, "forge:501");
    commit_file("app", "later.txt", "only our home has this\n");
    expect_git(git_through_helper(checkout, "fetch", "--quiet", "origin", NULL), 1, "a fetch");
    expect_same_revision(checkout, "refs/remotes/origin/main", served(501)->path, "refs/heads/main", 1,
                         "the fetch reached our home");
    git(checkout, "merge", "--quiet", "--ff-only", "origin/main", NULL);
    commit_in(checkout, "notes.txt", "ours\n");
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1, "a push");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1,
                         "the push reached our home");
    char after[65];
    revision(bare, "refs/heads/main", after);
    check_text(after, copy_tip, "the copy took nothing");
}

/** Whether the file at `path` holds `text`. */
static int file_holds(const char *path, const char *text) {
    char content[TEXT_SIZE * 4];
    read_text(path, content, sizeof content);
    return strstr(content, text) != NULL;
}

/**
 * A home that advertises a name that is no ref, one git would read as an option, has its whole list refused: no
 * git is run with that name, and nothing the option would do happens. git puts its exec path first on the PATH it
 * hands the helper, so the stand-in git is that exec path; naula's own git calls never pass GIT_EXEC_PATH on.
 */
static void a_ref_name_that_reads_as_an_option_is_refused(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char log_entry[1100];
    char log_path[1100];
    char real[1100];
    char marker[1100];
    char exec_path[1100];
    make_app_root(NULL, 0, root, checkout, hex);
    snprintf(exec_path, sizeof exec_path, "--exec-path=%s", NAULA_FAKE_GIT_FOLDER);
    snprintf(log_path, sizeof log_path, "%s/fake-git.log", here.folder);
    snprintf(log_entry, sizeof log_entry, "NAULA_FAKE_GIT_LOG=%s", log_path);
    snprintf(real, sizeof real, "NAULA_REAL_GIT=%s", NAULA_REAL_GIT);
    snprintf(marker, sizeof marker, "%s/pwned", here.folder);
    write_text(log_path, "");
    here.environment[0] = log_entry;
    here.environment[1] = real;
    here.environment[2] = "NAULA_FAKE_GIT_REF=--upload-pack=touch pwned";
    expect_git(git_through_helper(checkout, exec_path, "fetch", "origin", NULL), 0,
               "a fetch from a home advertising an option");
    here.environment[0] = NULL;
    expect_output("ref-name-invalid", 1, "the name is refused");
    CHECK(file_holds(log_path, "ls-remote"));
    CHECK(!file_holds(log_path, "upload-pack"));
    CHECK(!exists(marker));
}

static void helper_push_refuses_while_a_home_holds_a_commit_the_branch_lacks(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char before[65];
    make_app_root(NULL, 1, root, checkout, hex);
    extend_bare("app-mirror.git", "mirror-work", "theirs.txt", "pushed past the helper\n");
    revision(served(501)->path, "refs/heads/main", before);
    commit_in(checkout, "ours.txt", "local work\n");
    expect_git(git_through_helper(checkout, "push", "origin", "main", NULL), 0, "a push the mirror is ahead of");
    expect_output("fetch-first", 1, "the newer home is named");
    char after[65];
    revision(served(501)->path, "refs/heads/main", after);
    check_text(after, before, "nothing was sent to alpha");
}

static void an_unheard_home_warns_and_never_blocks_a_push(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(NULL, 1, root, checkout, hex);
    served(502)->timed_out = 1;
    commit_in(checkout, "notes.txt", "while the mirror is slow\n");
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1,
               "a push while one home times out");
    expect_output("home-unheard", 1, "the slow home is a warning");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1, "alpha has it");
}

/**
 * The true version moves app to account gamma, where nothing exists yet, so its home at alpha is admitted
 * move-pending; `drop` 0 pushes a further version that still asks for the move, 1 one that states alpha again.
 */
static int push_beside_a_pending_move(int drop, char *checkout_out) {
    char root[1024];
    char hex[65];
    char file[TEXT_SIZE];
    make_app_root(NULL, 0, root, checkout_out, hex);
    alpha_consents_to("gamma");
    homes_file(file, "app", "gamma", NULL, NULL);
    commit_in(checkout_out, "repo.json", file);
    expect_git(git_through_helper(checkout_out, "push", "--quiet", "origin", "main", NULL), 1,
               "the version asking for the move");
    if (drop) {
        homes_file(file, "app", "alpha", NULL, NULL);
        commit_in(checkout_out, "repo.json", file);
    } else {
        commit_in(checkout_out, "notes.txt", "more from the old account\n");
    }
    return git_through_helper(checkout_out, "push", "origin", "main", NULL);
}

static void helper_refuses_only_a_push_that_keeps_the_pending_move(void) {
    start_case();
    char checkout[1200];
    char before[65];
    int code = push_beside_a_pending_move(0, checkout);
    expect_git(code, 0, "a further version from the old account");
    expect_output("move-pending", 1, "the pending move is named");
    revision(served(501)->path, "refs/heads/main", before);
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 0,
                         "nothing further was published from alpha");
}

static void helper_lets_a_push_that_drops_the_pending_move_through(void) {
    start_case();
    char checkout[1200];
    int code = push_beside_a_pending_move(1, checkout);
    expect_git(code, 1, "a version taking the move back");
    expect_output("move-pending", 0, "nothing is refused");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1, "alpha has it");
}

/**
 * naula's own shape: `app` of alpha was on format 1 and its adopting version names only gamma, where nothing exists
 * yet; the root clones it through `naula::` while the move is pending. Then a further version from the old account,
 * or with `drop` 1 one taking the move back to alpha, is pushed through the helper.
 */
static int push_beside_a_first_homes_move(int drop, char *checkout_out) {
    char root[1024];
    char hex[65];
    char file[TEXT_SIZE];
    char app[1024];
    make_alpha_docs(NULL);
    const char *files[] = {"repo.json", "{\"format\":1,\"importName\":\"app\"}\n", NULL};
    make_repo("app", files);
    path_in(app, "app");
    git(app, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
    root_commit(app, hex);
    homes_file(file, "app", "gamma", NULL, NULL);
    commit_in(app, "repo.json", file);
    serve(501, "alpha", "app", "app", NULL);
    init_root(root);
    char relative[128];
    checkout_of(hex, relative, NULL);
    snprintf(checkout_out, 1200, "%s/%s", root, relative);
    if (drop) {
        homes_file(file, "app", "alpha", NULL, NULL);
        commit_in(checkout_out, "repo.json", file);
    } else {
        commit_in(checkout_out, "notes.txt", "more from the old account\n");
    }
    return git_through_helper(checkout_out, "push", "origin", "main", NULL);
}

static void helper_refuses_a_push_keeping_a_first_homes_move(void) {
    start_case();
    char checkout[1200];
    int code = push_beside_a_first_homes_move(0, checkout);
    expect_git(code, 0, "a further version from the old account");
    expect_output("move-pending", 1, "the pending move is named");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 0,
                         "nothing further was published from alpha");
}

static void helper_lets_a_push_dropping_a_first_homes_move_through(void) {
    start_case();
    char checkout[1200];
    int code = push_beside_a_first_homes_move(1, checkout);
    expect_git(code, 1, "a version taking the move back");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1, "alpha has it");
}

/**
 * A copy of the app in mallory's account, holding the app's history plus a version listing itself, is named in the
 * remote's `naula-at` beside the app's own home: the clone still comes from the home admitted at the true tip.
 */
/** The account the forge serves `number` under now. */
static const char *account_now(unsigned number) {
    read_forge();
    const forge_repo *repo = find_served(number);
    return repo == NULL ? "" : repo->account;
}

/**
 * alpha's repos state no homes and its one placement moves by transfer; the root's secrets list a throwaway key,
 * which signs the declaring checkout's commits. `checkout` is that checkout.
 */
static void make_signed_alpha(char *root, char *checkout) {
    start_case();
    const char *docs = "{\"format\":2,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
                       "\"forge\",\"rename\":\"transfer\"}]}}\n";
    const char *docs_files[] = {"repo.json", docs, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    const char *tool_files[] = {"repo.json", "{\"format\":2,\"name\":\"tool\"}\n", NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    init_root(root);
    char docs_path[1024];
    path_in(docs_path, "alpha-docs");
    git(docs_path, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
    char hex[65];
    root_commit(docs_path, hex);
    char relative[128];
    checkout_of(hex, relative, NULL);
    snprintf(checkout, 1200, "%s/%s", root, relative);
    char key[1100];
    snprintf(key, sizeof key, "%s/signing_key", here.folder);
    const char *make[] = {"ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "fixture", "-f", key, NULL};
    naula_run_result result;
    if (run_in(NULL, make, NULL, &result)) {
        CHECK(result.exit_code == 0);
        naula_run_result_release(&result);
    }
    git(checkout, "config", "gpg.format", "ssh", NULL);
    git(checkout, "config", "user.signingkey", key, NULL);
    char public_path[1200];
    snprintf(public_path, sizeof public_path, "%s.pub", key);
    FILE *file = fopen(public_path, "rb");
    char line[2048] = "";
    if (file != NULL) {
        size_t length = fread(line, 1, sizeof line - 1, file);
        line[length] = '\0';
        fclose(file);
    }
    char signers[1200];
    snprintf(signers, sizeof signers, "%s/secrets/signers", here.folder);
    file = fopen(signers, "wb");
    if (file != NULL) {
        fputs(line, file);
        fclose(file);
    }
#if !defined(_WIN32)
    chmod(signers, 0600);
#endif
}

/** Renames alpha omega in the declaring checkout, committed signed through naula org commit. */
static void sign_the_rename(const char *root, const char *checkout) {
    char path[1300];
    snprintf(path, sizeof path, "%s/repo.json", checkout);
    FILE *file = fopen(path, "wb");
    if (file != NULL) {
        fputs("{\"format\":2,\"name\":\"docs\",\"org\":{\"name\":\"omega\",\"accounts\":[{\"provider\":\"forge\","
              "\"rename\":\"transfer\"}]}}\n",
              file);
        fclose(file);
    }
    expect_exit(naula("org", "commit", "alpha", "--root", root, NULL), 0, "the rename signed");
}

/** The commit the root recorded as its one org's applied state, or empty where it recorded none. */
static void applied_state(char out[41]) {
    out[0] = '\0';
    char applied[1100];
    snprintf(applied, sizeof applied, "%s/secrets/applied", here.folder);
    char **keys = NULL;
    size_t key_count = 0;
    unsigned long error = 0;
    if (disk_names(applied, &keys, &key_count, &error) != NAULA_OK || key_count != 1) {
        disk_names_release(keys, key_count);
        return;
    }
    char below[1300];
    snprintf(below, sizeof below, "%s/%s", applied, keys[0]);
    disk_names_release(keys, key_count);
    char **records = NULL;
    size_t record_count = 0;
    if (disk_names(below, &records, &record_count, &error) == NAULA_OK && record_count == 1) {
        char path[1600];
        snprintf(path, sizeof path, "%s/%s", below, records[0]);
        uint8_t *bytes = NULL;
        size_t length = 0;
        if (disk_file_read(path, &bytes, &length, &error) == NAULA_OK && bytes != NULL && length >= 40) {
            memcpy(out, bytes, 40);
            out[40] = '\0';
        }
        naula_memory_release(bytes);
    }
    disk_names_release(records, record_count);
}

static void push_the_signed_rename(const char *root, const char *checkout) {
    sign_the_rename(root, checkout);
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1, "his push of the rename");
}

static void a_change_signed_by_a_listed_key_runs_after_his_push_without_asking(void) {
    char root[1024];
    char checkout[1200];
    char before[41];
    char after[41];
    char rename[65];
    make_signed_alpha(root, checkout);
    applied_state(before);
    CHECK(before[0] != '\0');
    push_the_signed_rename(root, checkout);
    revision(checkout, "HEAD", rename);
    check_text(account_now(101), "omega", "the declaring repo moved");
    check_text(account_now(102), "omega", "the org's other repo moved");
    applied_state(after);
    CHECK(strncmp(after, rename, 40) == 0);

    naula_run_result_release(&here.last);
    make_signed_alpha(root, checkout);
    const char *taken_files[] = {"repo.json", "{\"format\":2,\"name\":\"tool\"}\n", NULL};
    make_repo("omega-tool", taken_files);
    serve(103, "omega", "tool", "omega-tool", NULL);
    applied_state(before);
    push_the_signed_rename(root, checkout);
    check_text(account_now(102), "alpha", "tool cannot move where its name is taken");
    applied_state(after);
    check_text(after, before, "a move that did not complete leaves the applied state where it was");
    expect_output("org-move-incomplete", 1, "the helper says the move did not finish");
}

static int forge_serves(const char *account, const char *name) {
    read_forge();
    for (size_t index = 0; index < here.repo_count; index++) {
        if (strcmp(here.repos[index].account, account) == 0 && strcmp(here.repos[index].name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * The signed rename reaches the declaring repo's host without the helper, and the checkout forgets it, so the fetch
 * through the helper brings it as the true tip. `before` is the applied state the root held.
 */
static void fetch_a_fresh_signed_rename(char *root, char *checkout, char before[41]) {
    make_signed_alpha(root, checkout);
    applied_state(before);
    sign_the_rename(root, checkout);
    git(checkout, "push", "--quiet", served(101)->path, "HEAD:main", NULL);
    git(checkout, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    git(checkout, "reflog", "expire", "--expire=now", "--all", NULL);
    git(checkout, "gc", "--quiet", "--prune=now", NULL);
    expect_git(git_through_helper(checkout, "fetch", "--quiet", "origin", NULL), 1, "a fetch of the signed rename");
}

/** Only naula sync and his push carry a move: a fetch that sees the signed rename as the true tip moves nothing. */
static void a_fetch_of_a_fresh_signed_rename_moves_no_repo(void) {
    char root[1024];
    char checkout[1200];
    char before[41];
    char after[41];
    fetch_a_fresh_signed_rename(root, checkout, before);
    check_text(account_now(102), "alpha", "a fetch moves no repo");
    check_text(account_now(101), "alpha", "a fetch moves not even the declaring repo");
    applied_state(after);
    check_text(after, before, "a fetch records nothing");
}

/** The fetch's relink lays the root out from the applied org, alpha, where its repos are still served. */
static void a_fetch_lays_out_from_the_applied_org_while_a_signed_rename_is_not_carried(void) {
    char root[1024];
    char checkout[1200];
    char before[41];
    fetch_a_fresh_signed_rename(root, checkout, before);
    expect_path(root, "docs", 1, "docs stays linked");
    expect_path(root, "tool", 1, "tool stays linked");
}

/**
 * The signed rename is on the host and no sync carried it: naula new works from the applied org, alpha, and knows no
 * org omega yet.
 */
static void new_works_from_the_applied_org_while_a_signed_rename_is_not_carried(void) {
    char root[1024];
    char checkout[1200];
    char before[41];
    char after[41];
    make_signed_alpha(root, checkout);
    applied_state(before);
    sign_the_rename(root, checkout);
    git(checkout, "push", "--quiet", served(101)->path, "HEAD:main", NULL);
    expect_exit(naula("new", "alpha", "widget", "--root", root, NULL), 0, "naula new in the applied org");
    CHECK(forge_serves("alpha", "widget") && !forge_serves("omega", "widget"));
    expect_exit(naula("new", "omega", "gadget", "--root", root, NULL), 1, "naula new in the org the tip names");
    expect_output("org-not-held", 1, "the tip's name is no org of the root yet");
    applied_state(after);
    check_text(after, before, "naula new records nothing");
}

static void clone_never_serves_from_a_copy_its_at_names(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char file[TEXT_SIZE];
    char remote[80];
    char elsewhere[1100];
    char copy_work[1024];
    make_app_root(NULL, 0, root, checkout, hex);
    bare_clone("app", "copy.git");
    path_in(copy_work, "copy-work");
    char copy_bare[1024];
    path_in(copy_bare, "copy.git");
    git(NULL, "clone", "--quiet", copy_bare, copy_work, NULL);
    homes_file(file, "app", "mallory", NULL, NULL);
    commit_in(copy_work, "repo.json", file);
    git(copy_work, "push", "--quiet", "origin", "HEAD:main", NULL);
    serve(702, "mallory", "app", "copy.git", NULL);
    snprintf(remote, sizeof remote, "naula::git:%s", hex);
    snprintf(elsewhere, sizeof elsewhere, "%s/elsewhere", here.folder);
    expect_git(git_through_helper(NULL, "clone", "--quiet", "--config", "remote.origin.naula-at=forge:501", "--config",
                                  "remote.origin.naula-at=forge:702", remote, elsewhere, NULL),
               1, "a clone whose at names the app and a copy");
    expect_same_revision(elsewhere, "HEAD", served(501)->path, "refs/heads/main", 1, "the clone holds the app's tip");
    expect_same_revision(elsewhere, "HEAD", served(702)->path, "refs/heads/main", 0, "never the copy's");
}

/**
 * The live proof's finding 1 (records/2026-12-04-naula-live-proof.md): the helper pushed a rename `naula check`
 * refuses. It refuses what check refuses, with check's code and line, and pushes once the import name is written.
 */
static void helper_refuses_a_rename_check_refuses(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char before[65];
    char after[65];
    make_app_root(NULL, 0, root, checkout, hex);
    revision(served(501)->path, "refs/heads/main", before);
    commit_in(checkout, "repo.json",
              "{\"format\":2,\"name\":\"app-two\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n");
    expect_git(git_through_helper(checkout, "push", "origin", "main", NULL), 0, "a rename losing its import name");
    expect_output("import-name-would-change", 1, "refused with check's code");
    expect_output("\"importName\": \"app\"", 1, "with check's line");
    revision(served(501)->path, "refs/heads/main", after);
    check_text(after, before, "nothing reached the home");
    commit_in(checkout, "repo.json",
              "{\"format\":2,\"name\":\"app-two\",\"importName\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":"
              "\"alpha\"}]}\n");
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1,
               "the rename keeping its import name");
    expect_same_revision(checkout, "refs/heads/main", served(501)->path, "refs/heads/main", 1, "the home has it");
}

/** Expects the push of the checkout's main to be refused with `code` and the home to keep the tip it had. */
static void expect_push_refused(const char *checkout, const char *code, const char *label) {
    char before[65];
    char after[65];
    revision(served(501)->path, "refs/heads/main", before);
    expect_git(git_through_helper(checkout, "push", "origin", "main", NULL), 0, label);
    expect_output(code, 1, "refused with check's code");
    revision(served(501)->path, "refs/heads/main", after);
    check_text(after, before, "nothing reached the home");
}

/** The review of 17h: a deletion of repo.json, which check refuses as `repo-file-deleted`, is refused before a push. */
static void helper_refuses_a_deleted_repo_file(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(NULL, 0, root, checkout, hex);
    git(checkout, "rm", "--quiet", "repo.json", NULL);
    git(checkout, "commit", "--quiet", "-m", "delete repo.json", NULL);
    expect_push_refused(checkout, "repo-file-deleted", "a push deleting repo.json");
}

/** A repo.json that no longer parses is refused with the code check gives it. */
static void helper_refuses_a_repo_file_that_does_not_parse(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(NULL, 0, root, checkout, hex);
    commit_in(checkout, "repo.json", "{\"format\":2,\"name\":\n");
    expect_push_refused(checkout, "repo-file-not-json", "a push of a repo.json that does not parse");
}

/** A rename the org's naming refuses, where the root holds the org, is refused as check refuses it. */
static void helper_refuses_a_rename_the_orgs_naming_refuses(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char docs[TEXT_SIZE];
    homes_file(docs, "docs", "alpha", NULL,
               ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
               "\"rules\":\"RULES.md\",\"naming\":{\"abbreviations\":[\"libs\"]}}");
    const char *files[] = {"repo.json", docs, "RULES.md", "alpha rules\n", NULL};
    make_repo("alpha-docs", files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    make_app_root_beside_docs(NULL, 0, root, checkout, hex);
    commit_in(checkout, "repo.json",
              "{\"format\":2,\"name\":\"app-libs\",\"importName\":\"app\",\"homes\":[{\"provider\":\"forge\","
              "\"account\":\"alpha\"}]}\n");
    expect_push_refused(checkout, "name-abbreviation", "a rename to an abbreviation the org states");
}

/**
 * A home in another org's account that org never consented to, and one in an account no org holds, are refused before
 * a push as check refuses them, so the reconcile never moves the repo there.
 */
static void helper_refuses_a_home_check_refuses(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    char beta[TEXT_SIZE];
    make_app_root(NULL, 0, root, checkout, hex);
    homes_file(beta, "docs", "beta", NULL,
               ",\"org\":{\"name\":\"beta\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}]}");
    const char *files[] = {"repo.json", beta, NULL};
    make_repo("beta-docs", files);
    serve(201, "beta", "docs", "beta-docs", NULL);
    char file[TEXT_SIZE];
    homes_file(file, "app", "alpha", "beta", NULL);
    commit_in(checkout, "repo.json", file);
    expect_push_refused(checkout, "home-unheld", "a home in an org that never consented");
    git(checkout, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    homes_file(file, "app", "alpha", "delta", NULL);
    commit_in(checkout, "repo.json", file);
    expect_push_refused(checkout, "home-outside-orgs", "a home in an account no org holds");
    if (strstr(here.log, "\"transfer ") != NULL) {
        fprintf(stderr, "a refused push transferred the repo\n");
        check_failures++;
    }
}

/** `app`'s repo.json implementing the standard `root` at `version`, held by `pinned` (NULL for none), then `extra`. */
static void implementing_app(char *out, const char *root, const char *version, const char *pinned, const char *extra) {
    char members[1024];
    char pin[64] = "";
    if (pinned != NULL) {
        snprintf(pin, sizeof pin, ",\"pinned\":\"%s\"", pinned);
    }
    snprintf(members, sizeof members,
             ",\"implements\":[{\"id\":\"git:%s\",\"at\":[\"forge:301\"],"
             "\"standards\":[{\"name\":\"kit\",\"version\":%s%s}]}]"
             "%s",
             root, version, pin, extra == NULL ? "" : extra);
    homes_file(out, "app", "alpha", NULL, members);
}

/** A push to the working branch that `naula check` refuses against its standard is refused before it is sent. */
static void helper_refuses_a_push_its_standard_refuses(void) {
    start_case();
    char standard_file[TEXT_SIZE];
    homes_file(standard_file, "std", "alpha", NULL, ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":2}]");
    const char *files[] = {"repo.json", standard_file, NULL};
    make_repo("std", files);
    serve(301, "alpha", "std", "std", NULL);
    char standard[1024];
    char standard_root[65];
    path_in(standard, "std");
    root_commit(standard, standard_root);
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(NULL, 0, root, checkout, hex);
    char file[TEXT_SIZE];
    implementing_app(file, standard_root, "2", NULL, NULL);
    commit_in(checkout, "repo.json", file);
    expect_push_refused(checkout, "standard-behind", "a push behind its standard");
    implementing_app(file, standard_root, "1", "S-4", NULL);
    commit_in(checkout, "repo.json", file);
    expect_push_refused(checkout, "standard-unsupported", "a push below the standard's oldest");
    implementing_app(file, standard_root, "2", "S-4", ",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]");
    commit_in(checkout, "repo.json", file);
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1,
               "a push behind its standard held by a task");
    implementing_app(file, standard_root, "2", "S-4", ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]");
    commit_in(checkout, "repo.json", file);
    expect_push_refused(checkout, "standard-lowered", "a push lowering its own standard");
    implementing_app(file, standard_root, "2", "S-4", NULL);
    commit_in(checkout, "repo.json", file);
    expect_push_refused(checkout, "standard-dropped", "a push dropping its own standard");
}

/** A force push back to a lower version is refused against `previous`, as `naula check` refuses it. */
static void helper_refuses_a_force_push_lowering_the_standard(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]", 0, root, checkout, hex);
    char file[TEXT_SIZE];
    homes_file(file, "app", "alpha", NULL, ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":1}]");
    commit_in(checkout, "repo.json", file);
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1, "raising the standard");
    git(checkout, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    commit_in(checkout, "OTHER.md", "a rewritten line\n");
    char before[65];
    char after[65];
    revision(served(501)->path, "refs/heads/main", before);
    expect_git(git_through_helper(checkout, "push", "--force", "origin", "main", NULL), 0,
               "a force push back to the lower version");
    expect_output("standard-lowered", 1, "refused with check's code");
    revision(served(501)->path, "refs/heads/main", after);
    check_text(after, before, "nothing reached the home");
}

/**
 * A home proposed while the org of the serving account cannot be heard is refused, as `naula check` fails it: for a
 * host that times out, and for one whose request budget is spent, which the run then asks nothing more.
 */
static void helper_refuses_a_proposed_home_while_an_org_is_unheard(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(NULL, 0, root, checkout, hex);
    served(101)->timed_out = 1;
    char file[TEXT_SIZE];
    homes_file(file, "app", "alpha", "delta", NULL);
    commit_in(checkout, "repo.json", file);
    expect_push_refused(checkout, "naming-unverifiable", "a proposed home while alpha's org times out");
    served(101)->timed_out = 0;
    here.environment[0] = "NAULA_TEST_FORGE_SPENT_AT=101";
    expect_push_refused(checkout, "naming-unverifiable", "a proposed home while the host's budget is spent");
    here.environment[0] = NULL;
    if (strstr(here.log, "\"transfer ") != NULL || strstr(here.log, "\"create ") != NULL) {
        fprintf(stderr, "a refused push wrote to the forge\n");
        check_failures++;
    }
}

/** A push to the working branch implementing no item of a standard its org requires is refused before it is sent. */
static void a_push_missing_a_required_standard_is_refused_on_the_working_branch(void) {
    start_case();
    char standard_file[TEXT_SIZE];
    homes_file(standard_file, "std", "alpha", NULL,
               ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1,\"required\":true}]");
    const char *standard_files[] = {"repo.json", standard_file, NULL};
    make_repo("std", standard_files);
    serve(301, "alpha", "std", "std", NULL);
    char standard[1024];
    char standard_root[65];
    path_in(standard, "std");
    root_commit(standard, standard_root);
    char org[1024];
    snprintf(org, sizeof org,
             ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"RULES.md\",\"projects\":{\"tools\":\"Programs.\"},\"standards\":[{\"id\":\"git:%s\","
             "\"at\":[\"forge:301\"]}]}",
             standard_root);
    char docs[TEXT_SIZE];
    homes_file(docs, "docs", "alpha", NULL, org);
    const char *files[] = {"repo.json", docs, "RULES.md", "alpha rules\n", NULL};
    make_repo("alpha-docs", files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root_beside_docs(NULL, 0, root, checkout, hex);
    commit_in(checkout, "OTHER.md", "a change\n");
    expect_push_refused(checkout, "standard-missing", "a push missing a required standard");
    char file[TEXT_SIZE];
    implementing_app(file, standard_root, "1", NULL, NULL);
    commit_in(checkout, "repo.json", file);
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1,
               "a push implementing the required standard");
}

#define KIT_AT_ONE "{\"name\":\"kit\",\"version\":1,\"oldest\":1,\"required\":true}"
#define KIT_AT_TWO "{\"name\":\"kit\",\"version\":2,\"oldest\":1,\"required\":true}"

/** Commits `app`, whose id is `root`, owning `owned` and implementing `items` of its own standards. */
static void commit_self_implementing(const char *checkout, const char *root, const char *owned, const char *items) {
    char members[1024];
    char file[TEXT_SIZE];
    snprintf(members, sizeof members,
             ",\"standards\":[%s],\"implements\":[{\"id\":\"git:%s\",\"at\":[\"forge:501\"],\"standards\":[%s]}]", owned,
             root, items);
    homes_file(file, "app", "alpha", NULL, members);
    commit_in(checkout, "repo.json", file);
}

/** alpha's docs repo requiring the standards of the repo `root` at forge:501. */
static void require_standards_of_app(const char *root) {
    char org[1024];
    char docs[TEXT_SIZE];
    snprintf(org, sizeof org,
             ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"RULES.md\",\"projects\":{\"tools\":\"Programs.\"},\"standards\":[{\"id\":\"git:%s\","
             "\"at\":[\"forge:501\"]}]}",
             root);
    homes_file(docs, "docs", "alpha", NULL, org);
    commit_file("alpha-docs", "repo.json", docs);
}

static void expect_push_sent(const char *checkout, const char *label) {
    expect_git(git_through_helper(checkout, "push", "--quiet", "origin", "main", NULL), 1, label);
}

/** A registry implementing its own standards is judged against the change pushed, not the tip it replaces. */
static void a_push_raising_a_repos_own_standard_is_judged_against_itself(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(",\"standards\":[" KIT_AT_ONE "]", 0, root, checkout, hex);
    require_standards_of_app(hex);
    commit_self_implementing(checkout, hex, KIT_AT_ONE, "{\"name\":\"kit\",\"version\":1}");
    expect_push_sent(checkout, "a push implementing its own standard");
    commit_self_implementing(checkout, hex, KIT_AT_TWO, "{\"name\":\"kit\",\"version\":1}");
    expect_push_refused(checkout, "standard-behind", "a push raising its standard alone");
    commit_self_implementing(checkout, hex, KIT_AT_TWO, "{\"name\":\"kit\",\"version\":2}");
    expect_push_sent(checkout, "a push raising its standard and its own item");
    commit_self_implementing(checkout, hex,
                             KIT_AT_TWO ",{\"name\":\"tools\",\"version\":1,\"oldest\":1,\"required\":true}",
                             "{\"name\":\"kit\",\"version\":2},{\"name\":\"tools\",\"version\":1}");
    expect_push_sent(checkout, "a push adding a required standard with its own item");
    commit_self_implementing(checkout, hex, KIT_AT_TWO, "{\"name\":\"kit\",\"version\":2}");
    expect_push_refused(checkout, "standard-dropped", "a push dropping an unretired standard with its own item");
}

/** A copy of the registry, served beside it, is held to what the registry's own tip requires. */
static void a_push_of_a_copy_never_decides_what_the_org_requires(void) {
    start_case();
    char root[1024];
    char checkout[1200];
    char hex[65];
    make_app_root(",\"standards\":[" KIT_AT_ONE "]", 0, root, checkout, hex);
    require_standards_of_app(hex);
    bare_clone("app", "app-copy.git");
    serve(503, "alpha", "app-copy", "app-copy.git", NULL);
    char file[TEXT_SIZE];
    homes_file(file, "app-copy", "alpha", NULL, ",\"standards\":[" KIT_AT_ONE "]");
    extend_bare("app-copy.git", "copy-work", "repo.json", file);
    git(checkout, "config", "--replace-all", "remote.origin.naula-at", "forge:503", NULL);
    git(checkout, "pull", "--quiet", served(503)->path, "main", NULL);
    homes_file(file, "app-copy", "alpha", NULL, ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]");
    commit_in(checkout, "repo.json", file);
    char before[65];
    char after[65];
    revision(served(503)->path, "refs/heads/main", before);
    expect_push_refused(checkout, "standard-missing", "a push of a copy that stops requiring a standard");
    revision(served(503)->path, "refs/heads/main", after);
    check_text(after, before, "nothing reached the copy");
}

typedef struct test_entry {
    const char *name;
    void (*run)(void);
} test_entry;

static const test_entry tests[] = {
    {"clone_by_id_reaches_the_true_tip", clone_by_id_reaches_the_true_tip},
    {"fetch_relinks_after_a_rename", fetch_relinks_after_a_rename},
    {"a_quiet_list_alone_is_no_root_to_the_helper", a_quiet_list_alone_is_no_root_to_the_helper},
    {"helper_pushes_to_no_address_a_host_redirects_to", helper_pushes_to_no_address_a_host_redirects_to},
    {"push_of_a_feature_branch_never_reconciles", push_of_a_feature_branch_never_reconciles},
    {"push_refuses_a_rebase_across_the_root", push_refuses_a_rebase_across_the_root},
    {"helper_push_succeeds_once_one_admitted_home_has_it", helper_push_succeeds_once_one_admitted_home_has_it},
    {"helper_never_commits", helper_never_commits},
    {"the_helper_writes_nothing_when_the_gate_cannot_judge", the_helper_writes_nothing_when_the_gate_cannot_judge},
    {"push_never_follows_a_home_only_the_checkout_names", push_never_follows_a_home_only_the_checkout_names},
    {"fetch_and_push_never_follow_another_consumers_record", fetch_and_push_never_follow_another_consumers_record},
    {"a_ref_name_that_reads_as_an_option_is_refused", a_ref_name_that_reads_as_an_option_is_refused},
    {"helper_push_refuses_while_a_home_holds_a_commit_the_branch_lacks",
     helper_push_refuses_while_a_home_holds_a_commit_the_branch_lacks},
    {"an_unheard_home_warns_and_never_blocks_a_push", an_unheard_home_warns_and_never_blocks_a_push},
    {"helper_refuses_only_a_push_that_keeps_the_pending_move", helper_refuses_only_a_push_that_keeps_the_pending_move},
    {"helper_refuses_a_push_keeping_a_first_homes_move", helper_refuses_a_push_keeping_a_first_homes_move},
    {"helper_lets_a_push_dropping_a_first_homes_move_through", helper_lets_a_push_dropping_a_first_homes_move_through},
    {"helper_lets_a_push_that_drops_the_pending_move_through", helper_lets_a_push_that_drops_the_pending_move_through},
    {"clone_never_serves_from_a_copy_its_at_names", clone_never_serves_from_a_copy_its_at_names},
    {"a_fetch_of_a_fresh_signed_rename_moves_no_repo", a_fetch_of_a_fresh_signed_rename_moves_no_repo},
    {"a_fetch_lays_out_from_the_applied_org_while_a_signed_rename_is_not_carried",
     a_fetch_lays_out_from_the_applied_org_while_a_signed_rename_is_not_carried},
    {"new_works_from_the_applied_org_while_a_signed_rename_is_not_carried", new_works_from_the_applied_org_while_a_signed_rename_is_not_carried},
    {"a_change_signed_by_a_listed_key_runs_after_his_push_without_asking",
     a_change_signed_by_a_listed_key_runs_after_his_push_without_asking},
    {"helper_refuses_a_rename_check_refuses", helper_refuses_a_rename_check_refuses},
    {"helper_refuses_a_deleted_repo_file", helper_refuses_a_deleted_repo_file},
    {"helper_refuses_a_repo_file_that_does_not_parse", helper_refuses_a_repo_file_that_does_not_parse},
    {"helper_refuses_a_rename_the_orgs_naming_refuses", helper_refuses_a_rename_the_orgs_naming_refuses},
    {"helper_refuses_a_home_check_refuses", helper_refuses_a_home_check_refuses},
    {"helper_refuses_a_proposed_home_while_an_org_is_unheard", helper_refuses_a_proposed_home_while_an_org_is_unheard},
    {"helper_refuses_a_push_its_standard_refuses", helper_refuses_a_push_its_standard_refuses},
    {"helper_refuses_a_force_push_lowering_the_standard", helper_refuses_a_force_push_lowering_the_standard},
    {"a_push_raising_a_repos_own_standard_is_judged_against_itself",
     a_push_raising_a_repos_own_standard_is_judged_against_itself},
    {"a_push_of_a_copy_never_decides_what_the_org_requires", a_push_of_a_copy_never_decides_what_the_org_requires},
    {"a_push_missing_a_required_standard_is_refused_on_the_working_branch",
     a_push_missing_a_required_standard_is_refused_on_the_working_branch},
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
