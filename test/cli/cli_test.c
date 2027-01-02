#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "check.h"
#include "cli_fixture.h"
#include "redirecting_home.h"
#include "disk.h"
#include "download/sha256.h"
#include "layout_internal.h"
#include "naula/json.h"
#include "naula/layout_apply.h"
#include "naula/memory.h"
#include "naula/org_change.h"
#include "naula/run.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

#ifndef NAULA_PROGRAM
#error "NAULA_PROGRAM names the test build of the naula program"
#endif
#ifndef NAULA_TEST_SCRATCH
#error "NAULA_TEST_SCRATCH names the folder a test may write into"
#endif
#ifndef NAULA_CMAKE
#error "NAULA_CMAKE names cmake, which removes a case's folder"
#endif
#ifndef NAULA_STOPPED_STEP
#error "NAULA_STOPPED_STEP names the helper that leaves an unfinished step"
#endif

#define SNAPSHOT_SIZE (64 * 1024)

static void check_refuses_a_rebased_root(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    commit_file("app", "second.txt", "second\n");
    char repo[1024];
    char first[65];
    char previous[65];
    path_in(repo, "app");
    revision(repo, "HEAD~1", first);
    revision(repo, "HEAD", previous);
    expect_exit(naula("check", "--repo", repo, "--previous", first, NULL), 0, "a fast-forward keeps the id");
    git(repo, "checkout", "--quiet", "--orphan", "rewritten", NULL);
    git(repo, "commit", "--quiet", "-m", "rewritten", NULL);
    expect_exit(naula("check", "--repo", repo, "--previous", previous, NULL), 1, "a rebased root");
    expect_output("id-changed", 1, "a rebased root");
}

static void check_warns_on_a_narrow_at_and_prints_the_line(void) {
    start_case();
    const char *library[] = {"repo.json",
                             "{\"format\":4,\"name\":\"lib\",\"importName\":\"lib\",\"homes\":[{\"provider\":\"forge\","
                             "\"account\":\"alpha\"},{\"provider\":\"forge\",\"account\":\"beta\"}]}\n",
                             NULL};
    make_repo("lib", library);
    serve(201, "alpha", "lib", "lib", NULL);
    serve(202, "beta", "lib", "lib", NULL);
    char lib[1024];
    char root[65];
    char head[65];
    path_in(lib, "lib");
    root_commit(lib, root);
    revision(lib, "HEAD", head);
    char dependency[512];
    char file[TEXT_SIZE];
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "],\"commit\":\"%s\"}]",
             root, head);
    app_file(file, "app", "alpha", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--repo", repo, NULL), 0, "a narrow at is a warning");
    expect_output("warning at-narrow", 1, "a narrow at");
    expect_output("\"at\": [" AT_LINE("201") ", " AT_LINE("202") "]", 1, "the line to commit");
}

static void check_warns_on_a_url_dependency(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha",
             ",\"dependencies\":[{\"url\":\"https://example.org/x/lib.git\","
             "\"commit\":\"0123456789abcdef0123456789abcdef01234567\"}]");
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--repo", repo, NULL), 0, "a url dependency is a warning");
    expect_output("warning url-dependency", 1, "a url dependency");
}

static void check_refuses_an_owner_repo_literal_outside_exempt_places(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *exempt[] = {"repo.json", file,
                            ".github/workflows/test.yml",
                            "jobs:\n  test:\n    uses: alpha/workflows/.github/workflows/test.yml@main\n",
                            "docs/specs/2026-01-01-history.md", "It once lived at alpha/old-name.\n", NULL};
    make_repo("app", exempt);
    serve(701, "alpha", "app", "app", NULL);
    const char *tool_files[] = {"README.md", "the other tool\n", NULL};
    make_repo("other-tool", tool_files);
    serve(702, "alpha", "other-tool", "other-tool", NULL);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--repo", repo, NULL), 0, "exempt places may name a repo");
    commit_file("app", "build.sh", "git clone alpha/other-tool\n");
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a literal outside the exempt places");
    expect_output("owner-repo-literal", 1, "the literal");
    expect_output("build.sh:1", 1, "where the literal is");
    expect_output(".github/workflows", 0, "the workflow is exempt");
}

#define FEATURE_REF "refs/heads/feature/x"
#define DEVELOPMENT_REF "refs/heads/development"

/** A repo `std` at forge number 201 owning the standards `declaration` writes, its id into `root`. */
static void make_standard(const char *declaration, char root[65]) {
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", declaration);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("std", files);
    serve(201, "alpha", "std", "std", NULL);
    char standard[1024];
    path_in(standard, "std");
    root_commit(standard, root);
}

/** `app`'s repo.json implementing the standard `root` at `version`, with `pinned` (NULL for none). */
static void implementing_file(char *out, const char *root, const char *version, const char *pinned) {
    char extra[512];
    char pin[64] = "";
    if (pinned != NULL) {
        snprintf(pin, sizeof pin, ",\"pinned\":\"%s\"", pinned);
    }
    snprintf(extra, sizeof extra,
             ",\"implements\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "],"
             "\"standards\":[{\"name\":\"kit\",\"version\":%s%s}]}]",
             root, version, pin);
    app_file(out, "app", "alpha", extra);
}

static void make_implementing_app(const char *root, const char *version, const char *pinned) {
    char file[TEXT_SIZE];
    implementing_file(file, root, version, pinned);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
}

static int check_app_at(const char *ref) {
    char repo[1024];
    path_in(repo, "app");
    return naula("check", "--repo", repo, "--ref", ref, NULL);
}

static void an_implementation_behind_its_standard_is_a_note_on_a_feature_branch_and_an_error_on_development(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":2}]", root);
    make_implementing_app(root, "3", NULL);
    expect_exit(check_app_at(DEVELOPMENT_REF), 0, "a current implementation passes on development");
    expect_output("standard-", 0, "a current implementation is not reported");
    char file[TEXT_SIZE];
    implementing_file(file, root, "2", NULL);
    commit_file("app", "repo.json", file);
    expect_exit(check_app_at(FEATURE_REF), 0, "behind on a feature branch passes");
    expect_output("note standard-behind", 1, "behind on a feature branch is a note");
    expect_output("implements version 2", 1, "the note names the implemented version");
    expect_output("current version is 3", 1, "the note names the standard's version");
    expect_exit(check_app_at(DEVELOPMENT_REF), 1, "behind on development fails");
    expect_output("error standard-behind", 1, "behind on development is an error");
    expect_output("fix: ", 1, "the error names its fix");
}

static void a_pinned_implementation_behind_is_only_noted_on_development(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":2}]", root);
    make_implementing_app(root, "2", "S-1");
    expect_exit(check_app_at(DEVELOPMENT_REF), 0, "a pinned implementation passes on development");
    expect_output("note standard-behind", 1, "a pinned implementation behind is a note");
    expect_output("S-1", 1, "the note names the task holding the pin");
}

static void an_implementation_outside_its_standard_is_unsupported(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":5,\"oldest\":3}]", root);
    make_implementing_app(root, "2", "S-1");
    expect_exit(check_app_at(FEATURE_REF), 1, "below oldest fails even pinned on a feature branch");
    expect_output("error standard-unsupported", 1, "below oldest is unsupported");
    expect_output("oldest accepted is 3", 1, "the error names the oldest accepted");
    char file[TEXT_SIZE];
    implementing_file(file, root, "6", NULL);
    commit_file("app", "repo.json", file);
    expect_exit(check_app_at(FEATURE_REF), 1, "above the standard's version fails");
    expect_output("error standard-unsupported", 1, "above the version is unsupported");
    expect_output("current version is 5", 1, "the error names the standard's version");
    char plain[TEXT_SIZE];
    app_file(plain, "std", "alpha", NULL);
    commit_file("std", "repo.json", plain);
    implementing_file(file, root, "5", NULL);
    commit_file("app", "repo.json", file);
    expect_exit(check_app_at(FEATURE_REF), 1, "a repo declaring no standard fails");
    expect_output("declares no standard", 1, "naming a repo with no standard is unsupported");
}

static void a_dependency_pinned_behind_its_standard_is_behind(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    char standard[1024];
    char first[65];
    path_in(standard, "std");
    revision(standard, "HEAD", first);
    char raised[TEXT_SIZE];
    app_file(raised, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]");
    commit_file("std", "repo.json", raised);
    char tip[65];
    revision(standard, "HEAD", tip);
    char dependency[512];
    char file[TEXT_SIZE];
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "],\"commit\":\"%s\"}]", root, tip);
    app_file(file, "app", "alpha", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    expect_exit(check_app_at(DEVELOPMENT_REF), 0, "a pin at the standard's tip passes");
    expect_output("standard-", 0, "a current pin is not reported");
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "],\"commit\":\"%s\"}]", root, first);
    app_file(file, "app", "alpha", dependency);
    commit_file("app", "repo.json", file);
    expect_exit(check_app_at(FEATURE_REF), 0, "a pin behind on a feature branch passes");
    expect_output("note standard-behind", 1, "a pin behind is a note on a feature branch");
    expect_output("version 1", 1, "the note names the pinned version");
    expect_exit(check_app_at(DEVELOPMENT_REF), 1, "a pin behind on development fails");
    expect_output("error standard-behind", 1, "a pin behind is an error on development");
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "],\"commit\":\"%s\",\"pinned\":\"S-2\"}]",
             root, first);
    app_file(file, "app", "alpha", dependency);
    commit_file("app", "repo.json", file);
    expect_exit(check_app_at(DEVELOPMENT_REF), 0, "a pin held by a task passes on development");
    expect_output("note standard-behind", 1, "a pin held by a task is a note");
}

static void behind_is_an_error_on_the_default_branch_of_a_repo_without_development(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":2}]", root);
    make_implementing_app(root, "2", NULL);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--repo", repo, "--home", "forge:701", "--ref", "refs/heads/main", NULL), 1,
                "behind on the default branch of a repo without development fails");
    expect_output("error standard-behind", 1, "the default branch is the working branch there");
    git(repo, "branch", "development", NULL);
    expect_exit(naula("check", "--repo", repo, "--home", "forge:701", "--ref", "refs/heads/main", NULL), 0,
                "behind on the default branch of a repo with development passes");
    expect_output("note standard-behind", 1, "the default branch is no working branch beside development");
}

/** `std` with `standard` written in three versions: none, then 1 with oldest 1, then 3 with oldest 2. */
static void make_standard_raised_past_its_window(char root[65], char none[65], char first[65]) {
    make_standard(NULL, root);
    char standard[1024];
    path_in(standard, "std");
    revision(standard, "HEAD", none);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    revision(standard, "HEAD", first);
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":2}]");
    commit_file("std", "repo.json", file);
}

static void pin_app_at(const char *root, const char *commit, const char *pinned, int first) {
    char dependency[512];
    char pin[64] = "";
    if (pinned != NULL) {
        snprintf(pin, sizeof pin, ",\"pinned\":\"%s\"", pinned);
    }
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "],\"commit\":\"%s\"%s}]", root, commit, pin);
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", dependency);
    if (first) {
        const char *files[] = {"repo.json", file, NULL};
        make_repo("app", files);
        serve(701, "alpha", "app", "app", NULL);
    } else {
        commit_file("app", "repo.json", file);
    }
}

static void a_dependency_pinned_below_oldest_is_unsupported_unless_pinned_by_a_task(void) {
    start_case();
    char root[65];
    char none[65];
    char first[65];
    make_standard_raised_past_its_window(root, none, first);
    pin_app_at(root, first, NULL, 1);
    expect_exit(check_app_at(FEATURE_REF), 1, "a pin below oldest fails on a feature branch");
    expect_output("error standard-unsupported", 1, "a pin below oldest is unsupported");
    expect_output("oldest accepted is 2", 1, "the error names the oldest accepted");
    pin_app_at(root, first, "S-3", 0);
    expect_exit(check_app_at(DEVELOPMENT_REF), 0, "a pin below oldest held by a task passes on development");
    expect_output("note standard-unsupported", 1, "a pin below oldest held by a task is a note");
    expect_output("S-3", 1, "the note names the task");
    pin_app_at(root, none, NULL, 0);
    expect_exit(check_app_at(FEATURE_REF), 0, "a pin stating no standard passes on a feature branch");
    expect_output("note standard-behind", 1, "a pin stating no standard is behind");
    expect_output("states no version", 1, "the note says the pin states none");
}

static int check_standard_since(const char *previous) {
    char repo[1024];
    path_in(repo, "std");
    return naula("check", "--repo", repo, "--previous", previous, "--ref", FEATURE_REF, NULL);
}

static void lowering_or_dropping_a_standard_is_refused_and_raising_oldest_is_noted(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":1}]", root);
    char standard[1024];
    char before[65];
    path_in(standard, "std");
    revision(standard, "HEAD", before);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    expect_exit(check_standard_since(before), 1, "lowering the version fails");
    expect_output("error standard-lowered", 1, "lowering the version is refused");
    expect_output("from 3 to 2", 1, "the error names both versions");
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    revision(standard, "HEAD", before);
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":2}]");
    commit_file("std", "repo.json", file);
    expect_exit(check_standard_since(before), 0, "raising oldest passes");
    expect_output("note standard-window-closed", 1, "raising oldest is noted");
    expect_output("closes the migration window", 1, "the note says it closes the window");
    revision(standard, "HEAD", before);
    app_file(file, "std", "alpha", NULL);
    commit_file("std", "repo.json", file);
    expect_exit(check_standard_since(before), 1, "dropping the standard fails");
    expect_output("error standard-dropped", 1, "dropping the standard is refused");
}

static void clone_of(const char *folder, const char *local, char *path);

/** `std` with alpha at 201 and a beta mirror at 202 left at version 2 while alpha moves to 3, its old tip kept. */
static void make_mirrored_standard(char root[65], char old_tip[65]) {
    char file[TEXT_SIZE];
    homes_file(file, "std", "alpha", "beta", ",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]");
    const char *files[] = {"repo.json", file, NULL};
    make_repo("std", files);
    serve(201, "alpha", "std", "std", NULL);
    char standard[1024];
    path_in(standard, "std");
    root_commit(standard, root);
    revision(standard, "HEAD", old_tip);
    bare_clone("std", "beta-std.git");
    serve(202, "beta", "std", "beta-std.git", NULL);
    homes_file(file, "std", "alpha", "beta", ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
}

static void make_gamma_app(const char *extra) {
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", extra);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(701, "gamma", "app", "app", NULL);
}

static void an_implementation_whose_standard_is_half_heard_is_unverifiable(void) {
    start_case();
    char root[65];
    char old_tip[65];
    make_mirrored_standard(root, old_tip);
    char extra[512];
    snprintf(extra, sizeof extra,
             ",\"implements\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "," AT("202") "],\"standards\":[{\"name\":\"kit\",\"version\":2}]}]", root);
    make_gamma_app(extra);
    served(201)->timed_out = 1;
    expect_exit(check_app_at(DEVELOPMENT_REF), 1,
                "an implementation whose standard is half heard fails on development");
    expect_output("error standard-unverifiable", 1, "the gate cannot prove it current on the working branch");
    expect_exit(check_app_at(FEATURE_REF), 0, "elsewhere it passes");
    expect_output("warning standard-unverifiable", 1, "elsewhere it is warned");
}

static void a_pin_whose_standard_is_half_heard_is_unverifiable(void) {
    start_case();
    char root[65];
    char old_tip[65];
    make_mirrored_standard(root, old_tip);
    char extra[512];
    snprintf(extra, sizeof extra,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "," AT("202") "],\"commit\":\"%s\"}]", root,
             old_tip);
    make_gamma_app(extra);
    served(201)->timed_out = 1;
    check_app_at(DEVELOPMENT_REF);
    expect_output("warning standard-unverifiable", 1, "a pin whose standard is half heard is warned");
}

static void a_pin_answered_only_from_the_cache_is_unverifiable(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    char standard[1024];
    char first[65];
    path_in(standard, "std");
    revision(standard, "HEAD", first);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    pin_app_at(root, first, NULL, 1);
    expect_exit(check_app_at(FEATURE_REF), 0, "the first run is heard");
    served(201)->timed_out = 1;
    snprintf(served(201)->facts, sizeof served(201)->facts, "\"listed_in_part\":true,");
    check_app_at(FEATURE_REF);
    expect_output("dependency-stale", 1, "the second run answers from the cache");
    expect_output("warning standard-unverifiable", 1, "a stale pin is warned");
}

/** The listing tells the standard's repo whole, so its number needs no lookup, while its host gives no file at the pin. */
static void a_pin_whose_listed_home_is_silent_is_unverifiable(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    char standard[1024];
    char first[65];
    path_in(standard, "std");
    revision(standard, "HEAD", first);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    pin_app_at(root, first, NULL, 1);
    expect_exit(check_app_at(FEATURE_REF), 0, "the first run is heard");
    served(201)->timed_out = 1;
    check_app_at(FEATURE_REF);
    expect_output("warning standard-unverifiable", 1, "a silent home is warned about");
    expect_output("dependency-stale", 0, "and nothing older answers for it");
    expect_output("error standard-", 0, "its silence is no verdict on the pin");
}

static void an_implementation_naming_part_of_its_homes_is_narrow(void) {
    start_case();
    char file[TEXT_SIZE];
    homes_file(file, "std", "alpha", "beta", ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]");
    const char *files[] = {"repo.json", file, NULL};
    make_repo("std", files);
    serve(201, "alpha", "std", "std", NULL);
    bare_clone("std", "beta-std.git");
    serve(202, "beta", "std", "beta-std.git", NULL);
    char standard[1024];
    char root[65];
    path_in(standard, "std");
    root_commit(standard, root);
    char extra[512];
    snprintf(extra, sizeof extra, ",\"implements\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "],\"standards\":[{\"name\":\"kit\",\"version\":1}]}]", root);
    make_gamma_app(extra);
    expect_exit(check_app_at(FEATURE_REF), 0, "a narrow at is a warning");
    expect_output("warning at-narrow", 1, "an implementation's narrow at is warned");
    expect_output("\"at\": [" AT_LINE("201") ", " AT_LINE("202") "]", 1, "with the line to commit");
}

static void a_force_push_lowering_the_standard_is_judged_against_the_replaced_tip(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]", root);
    char standard[1024];
    char first[65];
    path_in(standard, "std");
    revision(standard, "HEAD", first);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    char raised[65];
    revision(standard, "HEAD", raised);
    char local[1024];
    clone_of("std", "forced", local);
    git(local, "reset", "--quiet", "--hard", first, NULL);
    commit_file("forced", "OTHER.md", "a rewritten line\n");
    expect_exit(naula("check", "--repo", local, "--home", "forge:201", "--previous", raised, "--ref", DEVELOPMENT_REF,
                      NULL),
                1, "a force push lowering the standard fails");
    expect_output("error standard-lowered", 1, "the replaced tip's version is the one it lowers");
    expect_output("from 3 to 2", 1, "naming both versions");
}

static void a_pin_above_its_standards_tip_says_the_standard_was_lowered(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":2}]", root);
    char standard[1024];
    char raised[65];
    path_in(standard, "std");
    revision(standard, "HEAD", raised);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":2}]");
    commit_file("std", "repo.json", file);
    pin_app_at(root, raised, NULL, 1);
    expect_exit(check_app_at(FEATURE_REF), 1, "a pin above the standard's tip fails");
    expect_output("error standard-lowered", 1, "it proves the standard was lowered");
    expect_output("version 3", 1, "naming the pinned version");
    expect_output("version 2", 1, "naming the tip's version");
}

static void a_pin_whose_file_cannot_be_read_is_unresolved(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    char standard[1024];
    char first[65];
    path_in(standard, "std");
    revision(standard, "HEAD", first);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    pin_app_at(root, first, NULL, 1);
    served(201)->contents_forbidden = 1;
    expect_exit(check_app_at(FEATURE_REF), 1, "a pin its host refuses to read fails");
    expect_output("error standard-unresolved", 1, "a permanent refusal is an error, never a warning");
}

static void a_pin_by_url_to_a_standard_repo_is_judged(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    char standard[1024];
    char first[65];
    path_in(standard, "std");
    revision(standard, "HEAD", first);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"kit\",\"version\":2,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    char url[1100];
    char home[1024];
    char config[1100];
    static char home_variable[1100];
    static char profile_variable[1100];
    static char rewrite[TEXT_SIZE];
    forge_url("std", url);
    path_in(home, "home");
    make_folder(home);
    snprintf(config, sizeof config, "%s/.gitconfig", home);
    snprintf(rewrite, sizeof rewrite,
             "[core]\n\tlongpaths = true\n[url \"%s\"]\n"
             "\tinsteadOf = https://standard.example/std.git\n",
             url);
    write_text(config, rewrite);
    snprintf(home_variable, sizeof home_variable, "HOME=%s", home);
    snprintf(profile_variable, sizeof profile_variable, "USERPROFILE=%s", home);
    here.environment[0] = home_variable;
    here.environment[1] = profile_variable;
    char dependency[512];
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"url\":\"https://standard.example/std.git\",\"commit\":\"%s\"}]", first);
    app_file(file, "app", "alpha", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    expect_exit(check_app_at(FEATURE_REF), 0, "a url pin behind passes on a feature branch");
    expect_output("note standard-behind", 1, "a url pin behind its standard is judged");
}

static void an_undecided_working_branch_is_warned(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":2}]", root);
    make_implementing_app(root, "2", NULL);
    char repo[1024];
    path_in(repo, "app");
    naula("check", "--repo", repo, "--home", "forge:701", NULL);
    expect_output("warning standard-unverifiable", 1, "a check without --ref warns the working branch is undecided");
    naula("check", "--repo", repo, "--ref", "refs/heads/main", NULL);
    expect_output("warning standard-unverifiable", 1, "a clone without origin HEAD warns the same");
}

static void the_clone_decides_the_working_branch_without_a_place(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":3,\"oldest\":2}]", root);
    make_implementing_app(root, "2", NULL);
    char local[1024];
    clone_of("app", "local", local);
    expect_exit(naula("check", "--repo", local, "--ref", "refs/heads/main", NULL), 1,
                "behind on the clone's default branch with no development fails");
    expect_output("error standard-behind", 1, "origin's HEAD names the working branch");
}

typedef struct proxy_entry {
    const char *repo;
    const char *revision;
    const char *path;
} proxy_entry;

/** Writes the file at `path` into `repository` as an object of `type`, however malformed. */
static void hash_into(const char *repository, const char *type, const char *path, char id[65]) {
    const char *arguments[] = {"git", "hash-object", "-t", type, "-w", "--literally", path, NULL};
    naula_run_result result;
    id[0] = '\0';
    if (run_in(repository, arguments, NULL, &result)) {
        CHECK(result.exit_code == 0);
        snprintf(id, 65, "%.40s", result.output);
        naula_run_result_release(&result);
    }
}

/** A tree of one entry, naming `id` whatever kind of object that is. */
static void write_tree_naming(const char *path, const char *mode_and_name, const char *id) {
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    if (file == NULL) {
        return;
    }
    fputs(mode_and_name, file);
    fputc('\0', file);
    for (size_t byte = 0; byte < 20; byte++) {
        unsigned value = 0;
        sscanf(id + byte * 2, "%2x", &value);
        fputc((int)value, file);
    }
    fclose(file);
}

static size_t count_git_starts(const char *trace) {
    size_t count = 0;
    char line[4096];
    FILE *file = fopen(trace, "rb");
    CHECK(file != NULL);
    while (file != NULL && fgets(line, sizeof line, file) != NULL) {
        count += strstr(line, "\"event\":\"start\"") != NULL;
    }
    if (file != NULL) {
        fclose(file);
    }
    return count;
}

static void siblings_clones_nested_paths(void) {
    start_case();
    static const char *const names[] = {"typescript", "core", "standard", "conformance", "forebay-library", "library",
                                        "c"};
    char roots[7][65];
    for (size_t index = 0; index < 7; index++) {
        char file[TEXT_SIZE];
        app_file(file, names[index], "alpha", NULL);
        const char *files[] = {"repo.json", file, NULL};
        make_repo(names[index], files);
        commit_file(names[index], "second.txt", "second\n");
        commit_file(names[index], "third.txt", "third\n");
        serve(400 + (unsigned)index, "alpha", names[index], names[index], NULL);
        char path[1024];
        path_in(path, names[index]);
        root_commit(path, roots[index]);
    }
    static const proxy_entry entries[] = {
        {"typescript", "HEAD", NULL},
        {"core", "HEAD~1", "siblings/typescript/siblings/core"},
        {"standard", "HEAD", "siblings/typescript/siblings/standard"},
        {"conformance", "HEAD~2", "siblings/typescript/siblings/conformance"},
        {"forebay-library", "HEAD", NULL},
        {"library", "HEAD~1", "siblings/forebay-library/siblings/library"},
        {"core", "HEAD", "siblings/forebay-library/siblings/core"},
        {"standard", "HEAD", "siblings/forebay-library/siblings/standard"},
        {"c", "HEAD", "siblings/forebay-library/siblings/c"},
        {"library", "HEAD", NULL},
        {"core", "HEAD", "siblings/library/siblings/core"},
        {"standard", "HEAD~1", "siblings/library/siblings/standard"},
        {"c", "HEAD", "siblings/library/siblings/c"},
    };
    static char dependencies[TEXT_SIZE * 2];
    char commits[13][65];
    size_t length = (size_t)snprintf(dependencies, sizeof dependencies, ",\"dependencies\":[");
    for (size_t index = 0; index < 13; index++) {
        size_t which = 0;
        while (strcmp(names[which], entries[index].repo) != 0) {
            which++;
        }
        char path[1024];
        path_in(path, names[which]);
        revision(path, entries[index].revision, commits[index]);
        char member[160] = "";
        if (entries[index].path != NULL) {
            snprintf(member, sizeof member, ",\"path\":\"%s\"", entries[index].path);
        }
        length += (size_t)snprintf(dependencies + length, sizeof dependencies - length,
                                   "%s{\"id\":\"git:%s\",\"at\":[" AT("%u") "],\"commit\":\"%s\"%s}",
                                   index == 0 ? "" : ",", roots[which],
                                   400 + (unsigned)which, 400 + (unsigned)which, commits[index], member);
    }
    snprintf(dependencies + length, sizeof dependencies - length, "]");
    static char file[TEXT_SIZE * 2];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"claude-code-proxy\",\"importName\":\"claude-code-proxy\",\"homes\":[{\"provider\":"
             "\"forge\",\"account\":\"alpha\"}]%s}\n",
             dependencies);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("proxy", files);
    char proxy[1024];
    path_in(proxy, "proxy");
    expect_exit(naula("siblings", "--repo", proxy, NULL), 0, "thirteen siblings");
    for (size_t index = 0; index < 13; index++) {
        char relative[256];
        char target[1100];
        char head[65];
        if (entries[index].path == NULL) {
            snprintf(relative, sizeof relative, "siblings/%s", entries[index].repo);
        } else {
            snprintf(relative, sizeof relative, "%s", entries[index].path);
        }
        snprintf(target, sizeof target, "%s/%s", proxy, relative);
        CHECK(!is_link(target));
        revision(target, "HEAD", head);
        check_text(head, commits[index], relative);
    }
    expect_exit(naula("siblings", "--repo", proxy, NULL), 0, "a second run keeps them");
    expect_output("kept siblings/library/siblings/c", 1, "kept on a second run");
}

/**
 * A copy holding, on a branch of its own, a tag named as repo.json whose message reads like git's answer for the true
 * repo's file and states the copy as its home. Nothing a stranger writes may answer for a commit of the true repo.
 */
static void a_copy_never_rewrites_the_true_repos_file(void) {
    start_case();
    char file[TEXT_SIZE];
    char forged[TEXT_SIZE];
    char lib[1024];
    char copy[1024];
    char object[1024];
    char root[65];
    char head[65];
    char blob[65];
    char tag[65];
    char id[80];
    static char text[TEXT_SIZE * 2];
    app_file(file, "lib", "alpha", NULL);
    app_file(forged, "lib", "mallory", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("lib", files);
    serve(301, "alpha", "lib", "lib", NULL);
    path_in(lib, "lib");
    root_commit(lib, root);
    revision(lib, "HEAD", head);
    revision(lib, "HEAD:repo.json", blob);
    bare_clone("lib", "copy.git");
    path_in(copy, "copy.git");
    path_in(object, "object");
    snprintf(text, sizeof text, "object %s\ntype blob\ntag z\ntagger A <a@b> 1700000000 +0000\n\n%s blob %zu\n%s\n", blob, blob,
             strlen(forged), forged);
    write_text(object, text);
    hash_into(copy, "tag", object, tag);
    write_tree_naming(object, "100644 repo.json", tag);
    hash_into(copy, "tree", object, tag);
    snprintf(text, sizeof text, "tree %s\nparent %s\nauthor A <a@b> 2000000000 +0000\ncommitter A <a@b> 2000000000 +0000\n\nx\n",
             tag, head);
    write_text(object, text);
    hash_into(copy, "commit", object, tag);
    git(copy, "update-ref", "refs/heads/x", tag, NULL);
    serve(302, "mallory", "lib", "copy.git", NULL);
    snprintf(id, sizeof id, "git:%s", root);
    naula("resolve", id, "--at", "forge:302", NULL);
    expect_output("home forge:301", 1, "the true home is found from the copy");
    expect_output("verdict forge:302 copy-of", 1, "the copy is named as one");
}

/**
 * `lib` of alpha, whose file lists `core` at its first commit, `kit` without a path, and `tool`, which lists `core` too, and
 * an app naming `nested` of lib.
 */
static void make_app_with_nested(const char *nested, char *app, char core_first[65]) {
    char file[TEXT_SIZE];
    char path[1024];
    char roots[4][65];
    char heads[4][65];
    static char dependencies[TEXT_SIZE * 2];
    static const char *const names[] = {"core", "kit", "tool", "lib"};
    for (size_t index = 0; index < 4; index++) {
        dependencies[0] = '\0';
        if (index == 2) {
            snprintf(dependencies, sizeof dependencies,
                     ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("410") "],\"commit\":\"%s\"}]", roots[0], heads[0]);
        } else if (index == 3) {
            snprintf(dependencies, sizeof dependencies,
                     ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("410") "],\"commit\":\"%s\",\"path\":\"siblings/core\"},"
                     "{\"id\":\"git:%s\",\"at\":[" AT("411") "],\"commit\":\"%s\"},"
                     "{\"id\":\"git:%s\",\"at\":[" AT("412") "],\"commit\":\"%s\"}]",
                     roots[0], core_first, roots[1], heads[1], roots[2], heads[2]);
        }
        static char large[TEXT_SIZE * 3];
        snprintf(large, sizeof large,
                 "{\"format\":4,\"name\":\"%s\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]%s}\n", names[index],
                 dependencies);
        const char *files[] = {"repo.json", large, NULL};
        make_repo(names[index], files);
        path_in(path, names[index]);
        if (index == 0) {
            revision(path, "HEAD", core_first);
            commit_file("core", "second.txt", "second\n");
        }
        serve(410 + (unsigned)index, "alpha", names[index], names[index], NULL);
        root_commit(path, roots[index]);
        revision(path, "HEAD", heads[index]);
    }
    char entry[1024];
    snprintf(entry, sizeof entry,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("413") "],\"commit\":\"%s\",\"nested\":%s}]", roots[3], heads[3],
             nested);
    app_file(file, "app", "gamma", entry);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
}

static void make_app_with_lib(unsigned number, const char *dependency_extra, char *app);

static void expect_sibling_at(const char *app, const char *relative, const char *commit) {
    char path[1200];
    char head[65] = "";
    snprintf(path, sizeof path, "%s/%s", app, relative);
    if (exists(path)) {
        revision(path, "HEAD", head);
    }
    check_text(head, commit, relative);
}

static void siblings_places_what_nested_names_at_the_dependencys_own_commits(void) {
    start_case();
    char app[1024];
    char core_first[65];
    char core_head[65];
    char core[1024];
    make_app_with_nested("[\"core\",\"kit\",\"tool/core\"]", app, core_first);
    path_in(core, "core");
    revision(core, "HEAD", core_head);
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "nested dependencies");
    expect_sibling_at(app, "siblings/lib/siblings/core", core_first);
    expect_sibling_at(app, "siblings/lib/siblings/tool/siblings/core", core_head);
    char path[1200];
    snprintf(path, sizeof path, "%s/siblings/lib/siblings/kit/repo.json", app);
    CHECK(exists(path));
    snprintf(path, sizeof path, "%s/siblings/lib/siblings/tool/repo.json", app);
    CHECK(!exists(path));
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "a second run");
    expect_output("kept siblings/lib/siblings/core", 1, "a second run keeps them");
    expect_exit(naula("check", "--repo", app, NULL), 0, "a check of nested dependencies");
}

static void a_nested_name_the_dependency_does_not_list_is_refused(void) {
    start_case();
    char app[1024];
    char core_first[65];
    make_app_with_nested("[\"nothing\"]", app, core_first);
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "an unknown nested name");
    expect_output("nested-unknown", 1, "an unknown nested name");
    expect_output("it lists core, kit, tool", 1, "the names there are");
    char path[1200];
    snprintf(path, sizeof path, "%s/siblings", app);
    CHECK(!exists(path));
    expect_exit(naula("check", "--repo", app, NULL), 1, "a check of an unknown nested name");
    expect_output("nested-unknown", 1, "the check names it");
}

/** The file `lib` serves, and the app pins, with `entries` as its dependencies beside `core` and `kit`, both of alpha. */
static void make_app_over(const char *format, const char *nested, char *app) {
    char path[1024];
    char ids[3][65];
    char heads[3][65];
    char first[65];
    static char entries[TEXT_SIZE];
    static char file[TEXT_SIZE * 2];
    static const char *const names[] = {"core", "kit"};
    for (size_t index = 0; index < 2; index++) {
        app_file(file, names[index], "alpha", NULL);
        const char *files[] = {"repo.json", file, NULL};
        make_repo(names[index], files);
        path_in(path, names[index]);
        revision(path, "HEAD", first);
        commit_file(names[index], "second.txt", "second\n");
        serve(410 + (unsigned)index, "alpha", names[index], names[index], NULL);
        root_commit(path, ids[index]);
        revision(path, "HEAD", heads[index]);
    }
    path_in(path, "core");
    revision(path, "HEAD~1", first);
    snprintf(entries, sizeof entries, format, ids[1], heads[1], ids[0], first, ids[0], heads[0]);
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],\"dependencies\":[%s]}\n",
             entries);
    const char *lib_files[] = {"repo.json", file, NULL};
    make_repo("lib", lib_files);
    path_in(path, "lib");
    serve(413, "alpha", "lib", "lib", NULL);
    root_commit(path, ids[2]);
    revision(path, "HEAD", heads[2]);
    snprintf(entries, sizeof entries,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("413") "],\"commit\":\"%s\",\"nested\":%s}]", ids[2], heads[2],
             nested);
    app_file(file, "app", "gamma", entries);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
}

#define CORE_FIRST_AT(path) "{\"id\":\"git:%s\",\"at\":[" AT("410") "],\"commit\":\"%s\",\"path\":\"" path "\"}"
#define CORE_AT(path) CORE_FIRST_AT(path)
#define CORE_WITHOUT_PATH "{\"id\":\"git:%s\",\"at\":[" AT("410") "],\"commit\":\"%s\"}"
#define KIT_WITHOUT_PATH "{\"id\":\"git:%s\",\"at\":[" AT("411") "],\"commit\":\"%s\"}"

static void a_nested_name_never_means_a_copied_entry(void) {
    start_case();
    char app[1024];
    char head[65];
    char core[1024];
    make_app_over(KIT_WITHOUT_PATH "," CORE_FIRST_AT("siblings/tool/siblings/core") "," CORE_AT("siblings/core"),
                  "[\"core\"]", app);
    path_in(core, "core");
    revision(core, "HEAD", head);
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "a copied entry of the same name");
    expect_sibling_at(app, "siblings/lib/siblings/core", head);
}

static void a_nested_name_of_two_entries_is_refused(void) {
    start_case();
    char app[1024];
    make_app_over(KIT_WITHOUT_PATH "," CORE_FIRST_AT("vendor/core") "," CORE_AT("siblings/core"),
                  "[\"core\"]", app);
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "two entries of one name");
    expect_output("nested-ambiguous", 1, "two entries of one name");
    expect_exit(naula("check", "--repo", app, NULL), 1, "a check of two entries of one name");
}

static void nested_dependencies_on_disk_need_no_home(void) {
    start_case();
    char app[1024];
    make_app_over(KIT_WITHOUT_PATH "," CORE_FIRST_AT("siblings/old") "," CORE_AT("siblings/core"),
                  "[\"core\",\"kit\"]", app);
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "the first run");
    expect_exit(naula("siblings", "--repo", app, "--offline", NULL), 0, "a run offline over what is there");
    served(413)->timed_out = 1;
    served(411)->timed_out = 1;
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "a run while the homes are down");
}

static void a_home_that_is_down_is_no_error_of_a_nested_name(void) {
    start_case();
    char app[1024];
    make_app_over(KIT_WITHOUT_PATH "," CORE_FIRST_AT("siblings/old") "," CORE_AT("siblings/core"),
                  "[\"core\"]", app);
    expect_exit(naula("check", "--repo", app, NULL), 0, "a check while the home answers");
    served(413)->timed_out = 1;
    expect_exit(naula("check", "--repo", app, NULL), 0, "a check while the home is down");
    expect_output("dependency-unverifiable", 1, "the outage is named");
}

static void an_entry_that_cannot_be_read_blocks_no_other_name(void) {
    start_case();
    char app[1024];
    make_app_over(KIT_WITHOUT_PATH "," CORE_FIRST_AT("siblings/old") "," CORE_AT("siblings/core"),
                  "[\"core\"]", app);
    served(411)->gone = 1;
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "an unreadable entry beside the one named");
    expect_exit(naula("check", "--repo", app, NULL), 0, "a check of the same");
}

static void an_unreadable_entry_before_the_one_named_is_passed_over(void) {
    start_case();
    char app[1024];
    make_app_over(KIT_WITHOUT_PATH "," CORE_FIRST_AT("siblings/old") "," CORE_WITHOUT_PATH, "[\"core\"]", app);
    served(411)->gone = 1;
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "an unreadable entry before the one named");
}

static void nested_dependencies_without_a_path_need_no_home_once_there(void) {
    start_case();
    char app[1024];
    make_app_over(KIT_WITHOUT_PATH "," CORE_FIRST_AT("siblings/old") "," CORE_WITHOUT_PATH, "[\"core\",\"kit\"]", app);
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "the first run");
    expect_exit(naula("siblings", "--repo", app, "--offline", NULL), 0, "a run offline over what is there");
    served(410)->timed_out = 1;
    served(411)->timed_out = 1;
    served(413)->timed_out = 1;
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "a run while the homes are down");
}

/** `one` and `two` list the same commit of kit, one at a home that is gone and the other at the one that serves it. */
static void a_dead_home_of_one_dependency_blocks_no_other(void) {
    start_case();
    char path[1024];
    char kit_root[65];
    char kit[65];
    char roots[2][65];
    char heads[2][65];
    static char file[TEXT_SIZE * 2];
    static char entries[TEXT_SIZE];
    static const char *const names[] = {"one", "two"};
    app_file(file, "kit", "alpha", NULL);
    const char *kit_files[] = {"repo.json", file, NULL};
    make_repo("kit", kit_files);
    path_in(path, "kit");
    serve(411, "alpha", "kit", "kit", NULL);
    root_commit(path, kit_root);
    revision(path, "HEAD", kit);
    for (size_t index = 0; index < 2; index++) {
        snprintf(entries, sizeof entries,
                 ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("%d") "],\"commit\":\"%s\"},{\"id\":\"git:%s\",\"at\":"
                 "[" AT("411") "],\"commit\":\"%s\",\"path\":\"siblings/other\"}]",
                 kit_root, index == 0 ? 499 : 411, index == 0 ? 499 : 411, kit, kit_root, kit);
        app_file(file, names[index], "alpha", entries);
        const char *files[] = {"repo.json", file, NULL};
        make_repo(names[index], files);
        path_in(path, names[index]);
        serve(420 + (unsigned)index, "alpha", names[index], names[index], NULL);
        root_commit(path, roots[index]);
        revision(path, "HEAD", heads[index]);
    }
    snprintf(entries, sizeof entries,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("420") "],\"commit\":\"%s\",\"nested\":[\"nothing\"]},"
             "{\"id\":\"git:%s\",\"at\":[" AT("421") "],\"commit\":\"%s\",\"nested\":[\"kit\"]}]",
             roots[0], heads[0], roots[1], heads[1]);
    app_file(file, "app", "gamma", entries);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(path, "app");
    naula("check", "--repo", path, NULL);
    expect_output("dependencies[0].nested[0]", 1, "the name that is not there");
    expect_output("dependencies[1].nested[0]", 0, "the name a home that answers holds");
}

/** A host whose file API answers another file than the commit it serves holds. */
static void nested_is_read_from_the_commit_and_never_from_the_hosts_word(void) {
    start_case();
    char app[1024];
    char head[65];
    char core[1024];
    char variable[1200];
    char forged[1024];
    make_app_over(KIT_WITHOUT_PATH "," CORE_FIRST_AT("siblings/old") "," CORE_AT("siblings/core"),
                  "[\"core\"]", app);
    path_in(core, "core");
    revision(core, "HEAD", head);
    path_in(forged, "forged.json");
    write_text(forged, "{\"format\":4,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n");
    snprintf(variable, sizeof variable, "NAULA_TEST_FORGED_FILE=413=%s", forged);
    here.environment[0] = variable;
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "a host that lies about the file");
    expect_sibling_at(app, "siblings/lib/siblings/core", head);
}

static void nested_beside_a_url_is_refused_by_check_too(void) {
    start_case();
    char app[1024];
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma",
             ",\"dependencies\":[{\"url\":\"https://host.invalid/a.git\",\"commit\":\"1111111111111111111111111111111111111111\","
             "\"path\":\"siblings/a\",\"nested\":[\"b\"]}]");
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    expect_exit(naula("check", "--repo", app, NULL), 1, "nested beside a url");
    expect_output("nested-unread", 1, "nested beside a url");
}

static void read_app_file(const char *app, char *text, size_t capacity) {
    char path[1200];
    snprintf(path, sizeof path, "%s/repo.json", app);
    read_text(path, text, capacity);
}

static void update_moves_every_dependency_to_the_tip_of_its_branch(void) {
    start_case();
    char app[1024];
    char before[TEXT_SIZE];
    char after[TEXT_SIZE];
    char lib[1024];
    char tip[65];
    char line[160];
    make_app_with_lib(401, "", app);
    path_in(lib, "lib");
    commit_file("lib", "a.txt", "a");
    commit_file("lib", "b.txt", "b");
    revision(lib, "HEAD", tip);
    read_app_file(app, before, sizeof before);
    expect_exit(naula("update", "--repo", app, "--dry-run", NULL), 0, "a dry run");
    snprintf(line, sizeof line, "to %.12s, 2 commits", tip);
    expect_output("update lib ", 1, "the dependency is named");
    expect_output(line, 1, "how far it moves");
    read_app_file(app, after, sizeof after);
    check_text(after, before, "a dry run writes nothing");
    expect_exit(naula("update", "--repo", app, NULL), 0, "an update");
    read_app_file(app, after, sizeof after);
    expect_text(after, tip, 1, "the new commit is written");
    expect_exit(naula("update", "--repo", app, NULL), 0, "a second update");
    expect_output("current lib", 1, "nothing is left to move");
    expect_output("repo.json is as it was", 1, "nothing is written twice");
}

static void update_never_moves_a_pin_back_or_aside(void) {
    start_case();
    char app[1024];
    char lib[1024];
    char text[TEXT_SIZE];
    char pinned[65];
    make_app_with_lib(401, "", app);
    path_in(lib, "lib");
    git(lib, "checkout", "--quiet", "-b", "ahead", NULL);
    commit_file("lib", "ahead.txt", "ahead");
    revision(lib, "HEAD", pinned);
    git(lib, "checkout", "--quiet", "main", NULL);
    commit_file("lib", "aside.txt", "aside");
    char old[65];
    revision(lib, "main~1", old);
    read_app_file(app, text, sizeof text);
    char *at = strstr(text, "\"commit\":\"");
    CHECK(at != NULL);
    if (at != NULL) {
        memcpy(at + strlen("\"commit\":\""), pinned, 40);
    }
    commit_file("app", "repo.json", text);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a pin the branch does not hold");
    expect_output("left lib: its development branch does not hold", 1, "why it is left");
    read_app_file(app, text, sizeof text);
    expect_text(text, pinned, 1, "the pin stays");
}

static void update_leaves_a_pin_its_task_holds(void) {
    start_case();
    char app[1024];
    make_app_with_lib(401, ",\"pinned\":\"S-155\"", app);
    commit_file("lib", "a.txt", "a");
    expect_exit(naula("update", "--repo", app, NULL), 0, "a pinned dependency");
    expect_output("left lib: pinned by S-155", 1, "the task is named");
    expect_output("repo.json is as it was", 1, "nothing is written");
}

static void update_moves_a_repo_not_on_naula_only_when_named(void) {
    start_case();
    char app[1024];
    char outside[1024];
    char root[65];
    char dependency[512];
    char file[TEXT_SIZE];
    const char *outside_files[] = {"code.c", "int a;\n", NULL};
    make_repo("outside", outside_files);
    serve(430, "strangers", "outside", "outside", NULL);
    path_in(outside, "outside");
    root_commit(outside, root);
    commit_file("outside", "more.c", "int b;\n");
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("430") "],\"commit\":\"%s\",\"path\":\"siblings/outside\"}]", root,
             root);
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    expect_exit(naula("update", "--repo", app, NULL), 0, "a repo not on naula");
    expect_output("left outside: 1 commit behind, and not on naula", 1, "it is listed and left");
    expect_exit(naula("update", "outside", "--repo", app, NULL), 0, "the same one named");
    expect_output("update outside ", 1, "it moves when it is named");
    expect_exit(naula("update", "nothing", "--repo", app, NULL), 1, "a name the repo does not list");
    expect_output("dependency-unknown", 1, "a name the repo does not list");
}

static void update_turns_copied_entries_into_nested(void) {
    start_case();
    char app[1024];
    char text[TEXT_SIZE];
    char core_first[65];
    char core[1024];
    char root[65];
    static char larger[TEXT_SIZE * 2];
    make_app_with_nested("[\"kit\"]", app, core_first);
    path_in(core, "core");
    root_commit(core, root);
    read_app_file(app, text, sizeof text);
    char *end = strstr(text, "]}]");
    CHECK(end != NULL);
    if (end == NULL) {
        return;
    }
    *end = '\0';
    snprintf(larger, sizeof larger,
             "%s]},{\"id\":\"git:%s\",\"at\":[" AT("410") "],\"commit\":\"%s\",\"path\":\"siblings/lib/siblings/core\"},"
             "{\"id\":\"git:%s\",\"at\":[" AT("410") "],\"commit\":\"%s\",\"path\":\"siblings/lib/siblings/stranger\"}]}\n",
             text, root, core_first, root, core_first);
    commit_file("app", "repo.json", larger);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a copied entry");
    expect_output("nest core in lib", 1, "the copied entry is named");
    expect_output("lists no dependency stranger at its commit", 1, "another one stays, and why");
    read_app_file(app, text, sizeof text);
    expect_text(text, "siblings/lib/siblings/core", 0, "the copied entry is gone");
    expect_text(text, "siblings/lib/siblings/stranger", 1, "the entry lib does not state is kept");
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "the checkout of what update wrote");
    expect_sibling_at(app, "siblings/lib/siblings/core", core_first);
}

/** `app` listing `lib`, whose file lists core at its first commit, and `copy`, of core's root and that commit, beside it. */
static void make_app_with_copy(const char *nested, const char *copy, char *app, char core_first[65], char core_head[65]) {
    char text[TEXT_SIZE];
    char core[1024];
    char root[65];
    static char larger[TEXT_SIZE * 2];
    static char entry[TEXT_SIZE];
    make_app_with_nested(nested, app, core_first);
    path_in(core, "core");
    root_commit(core, root);
    revision(core, "HEAD", core_head);
    read_app_file(app, text, sizeof text);
    char *end = strrchr(text, ']');
    CHECK(end != NULL);
    if (end != NULL) {
        *end = '\0';
    }
    snprintf(entry, sizeof entry, copy, root, core_first);
    snprintf(larger, sizeof larger, "%s,%s]}\n", text, entry);
    commit_file("app", "repo.json", larger);
}

static void update_folds_no_copy_that_says_more_than_its_place(void) {
    static const char *const more[] = {",\"pinned\":\"S-9\"", ",\"nested\":[\"deep\"]", ""};
    static const char *const why[] = {"pinned by S-9", "nested of its own", "does not hold the commit pinned here"};
    for (size_t index = 0; index < 3; index++) {
        naula_run_result_release(&here.last);
        start_case();
        char app[1024];
        char first[65];
        char head[65];
        char copy[512];
        char core[1024];
        char text[TEXT_SIZE];
        make_app_with_nested("[\"kit\"]", app, first);
        path_in(core, "core");
        revision(core, "HEAD", head);
        start_case();
        snprintf(copy, sizeof copy,
                 "{\"id\":\"git:%%s\",\"at\":[" AT("410") "],\"commit\":\"%s\",\"path\":\"siblings/lib/siblings/core\"%s}", head,
                 more[index]);
        make_app_with_copy("[\"kit\"]", copy, app, first, head);
        expect_exit(naula("update", "--repo", app, NULL), 0, why[index]);
        expect_output(why[index], 1, "why the copy stays");
        read_app_file(app, text, sizeof text);
        expect_text(text, "siblings/lib/siblings/core", 1, "the copy stays");
    }
}

static void update_says_why_a_copy_stays(void) {
    start_case();
    char app[1024];
    char first[65];
    char head[65];
    make_app_with_copy("[\"kit\"]",
                       "{\"id\":\"git:%s\",\"at\":[" AT("410") "],\"commit\":\"%s\","
                       "\"path\":\"siblings/gone/siblings/core\"}",
                       app, first, head);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a copy in no dependency listed");
    expect_output("left siblings/gone/siblings/core: no dependency listed here lies around it", 1, "why the copy stays");
}

static void update_keeps_a_home_that_is_only_down(void) {
    start_case();
    char file[TEXT_SIZE];
    char app[1024];
    char lib[1024];
    char root[65];
    char head[65];
    char dependency[512];
    char text[TEXT_SIZE];
    const char *lib_files[] = {"repo.json",
                               "{\"format\":4,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
                               "{\"provider\":\"forge\",\"account\":\"second\"},{\"provider\":\"forge\",\"account\":\"third\"}]}\n",
                               NULL};
    make_repo("lib", lib_files);
    path_in(lib, "lib");
    root_commit(lib, root);
    revision(lib, "HEAD", head);
    bare_clone("lib", "lib-two.git");
    bare_clone("lib", "lib-three.git");
    serve(501, "alpha", "lib", "lib", NULL);
    serve(502, "second", "lib", "lib-two.git", NULL);
    serve(503, "third", "lib", "lib-three.git", NULL);
    served(502)->timed_out = 1;
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("501") "," AT("502") "],\"commit\":\"%s\"}]", root, head);
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    expect_exit(naula("update", "--repo", app, NULL), 0, "a home that is down for now");
    read_app_file(app, text, sizeof text);
    expect_text(text, "forge:502", 1, "the home that is down stays");
    expect_text(text, "forge:503", 1, "the one missing is added");
}

static void update_leaves_a_pin_whose_new_commit_drops_a_nested_name(void) {
    start_case();
    char app[1024];
    char first[65];
    char before[TEXT_SIZE];
    char after[TEXT_SIZE];
    make_app_with_nested("[\"core\"]", app, first);
    commit_file("lib", "repo.json",
                "{\"format\":4,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n");
    read_app_file(app, before, sizeof before);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a new commit that lists core no more");
    expect_output("left lib: ", 1, "the dependency is left");
    expect_output("lists no dependency core", 1, "the name is said");
    expect_output(" is its newest commit; no CI says whether it works, but ", 1, "the commit it was weighed at is said");
    read_app_file(app, after, sizeof after);
    check_text(after, before, "the pin stays");
}

static void update_goes_on_past_a_home_that_is_down(void) {
    start_case();
    char app[1024];
    char lib[1024];
    char tip[65];
    char text[TEXT_SIZE];
    char file[TEXT_SIZE];
    char entry[1024];
    char root[65];
    char commit[65];
    char other[1024];
    make_app_with_lib(401, "", app);
    app_file(file, "other", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("other", files);
    serve(402, "alpha", "other", "other", NULL);
    path_in(other, "other");
    root_commit(other, root);
    revision(other, "HEAD", commit);
    read_app_file(app, text, sizeof text);
    char *list = strstr(text, "\"dependencies\":[");
    CHECK(list != NULL);
    if (list == NULL) {
        return;
    }
    list += strlen("\"dependencies\":[");
    snprintf(entry, sizeof entry,
             "{\"id\":\"git:%s\",\"at\":[" AT("402") "],\"commit\":\"%s\",\"path\":\"siblings/other\"},", root, commit);
    static char larger[TEXT_SIZE * 2];
    snprintf(larger, sizeof larger, "%.*s%s%s", (int)(list - text), text, entry, list);
    commit_file("app", "repo.json", larger);
    path_in(lib, "lib");
    commit_file("lib", "a.txt", "a");
    revision(lib, "HEAD", tip);
    served(402)->timed_out = 1;
    expect_exit(naula("update", "--repo", app, NULL), 1, "one home of two is down");
    expect_output("left other: ", 1, "the one that is down is named");
    read_app_file(app, text, sizeof text);
    expect_text(text, tip, 1, "the other one moved");
}

static void update_keeps_the_folder_of_a_dependency_that_changed_its_name(void) {
    start_case();
    char app[1024];
    char text[TEXT_SIZE];
    make_app_with_lib(401, "", app);
    commit_file("lib", "repo.json",
                "{\"format\":4,\"name\":\"lib\",\"importName\":\"renamed\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"alpha\"}]}\n");
    expect_exit(naula("update", "--repo", app, NULL), 0, "a dependency that changed its import name");
    expect_output("keep lib at siblings/lib: its import name is renamed now", 1, "the folder is said to stay");
    read_app_file(app, text, sizeof text);
    expect_text(text, "siblings/lib", 1, "the folder is written down");
}

/** The copies are listed deepest first, so the order in the file decides nothing. */
static void update_keeps_a_copy_inside_a_copy_that_stays(void) {
    start_case();
    char app[1024];
    char first[65];
    char head[65];
    char text[TEXT_SIZE];
    char copy[1024];
    char tool[1024];
    char tool_root[65];
    char tool_head[65];
    make_app_with_nested("[\"kit\"]", app, first);
    path_in(tool, "tool");
    root_commit(tool, tool_root);
    revision(tool, "HEAD", tool_head);
    start_case();
    snprintf(copy, sizeof copy,
             "{\"id\":\"git:%%s\",\"at\":[" AT("410") "],\"commit\":\"%s\",\"path\":\"siblings/lib/siblings/tool/siblings/core\"},"
             "{\"id\":\"git:%s\",\"at\":[" AT("412") "],\"commit\":\"%s\",\"path\":\"siblings/lib/siblings/tool\",\"pinned\":\"S-9\"}",
             first, tool_root, tool_head);
    make_app_with_copy("[\"kit\"]", copy, app, first, head);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a copy inside a copy that stays");
    expect_output("left siblings/lib/siblings/tool: pinned by S-9", 1, "the outer copy stays");
    expect_output("left siblings/lib/siblings/tool/siblings/core: the copy it lies in stays", 1, "so the inner one stays");
    read_app_file(app, text, sizeof text);
    expect_text(text, "siblings/lib/siblings/tool/siblings/core", 1, "the inner copy is kept");
}

static void update_names_homes_that_diverged(void) {
    start_case();
    char file[TEXT_SIZE];
    char app[1024];
    char lib[1024];
    char root[65];
    char dependency[512];
    homes_file(file, "lib", "alpha", "mirror", NULL);
    const char *lib_files[] = {"repo.json", file, NULL};
    make_repo("lib", lib_files);
    path_in(lib, "lib");
    root_commit(lib, root);
    bare_clone("lib", "lib-mirror.git");
    serve(501, "alpha", "lib", "lib", NULL);
    serve(502, "mirror", "lib", "lib-mirror.git", NULL);
    char mirror[1024];
    char aside[65];
    path_in(mirror, "lib-mirror.git");
    git(lib, "checkout", "--quiet", "-b", "aside", NULL);
    commit_file("lib", "theirs.txt", "theirs");
    revision(lib, "HEAD", aside);
    git(lib, "push", "--quiet", mirror, "aside:main", NULL);
    git(lib, "checkout", "--quiet", "main", NULL);
    git(lib, "branch", "--quiet", "-D", "aside", NULL);
    commit_file("lib", "ours.txt", "ours");
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("501") "," AT("502") "],\"commit\":\"%s\"}]", root, root);
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    expect_exit(naula("update", "--repo", app, NULL), 1, "homes that diverged");
    expect_output("homes-diverged", 1, "the verdict is shown");
    expect_output("did not answer", 0, "nobody is told to wait");
}

static void update_ends_red_on_a_rewritten_history_of_a_nested_repo(void) {
    start_case();
    char app[1024];
    char first[65];
    char head[65];
    char core[1024];
    char copy[512];
    make_app_with_nested("[\"kit\"]", app, first);
    path_in(core, "core");
    revision(core, "HEAD", head);
    start_case();
    snprintf(copy, sizeof copy,
             "{\"id\":\"git:%%s\",\"at\":[" AT("410") "],\"commit\":\"%s\",\"path\":\"siblings/lib/siblings/core\"}", head);
    make_app_with_copy("[\"kit\"]", copy, app, first, head);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a run that remembers core's tip");
    git(core, "checkout", "--quiet", "--orphan", "other", NULL);
    commit_file("core", "repo.json",
                "{\"format\":4,\"name\":\"core\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n");
    git(core, "branch", "--quiet", "-M", "main", NULL);
    expect_exit(naula("update", "--repo", app, NULL), 1, "a history that was rewritten");
    expect_output("left siblings/lib/siblings/core", 1, "the copy stays");
}

static void update_says_a_folder_is_unknown_where_a_home_is_down(void) {
    start_case();
    char app[1024];
    char first[65];
    char head[65];
    make_app_with_copy("[\"kit\"]",
                       "{\"id\":\"git:%s\",\"at\":[" AT("410") "],\"commit\":\"%s\","
                       "\"path\":\"siblings/lib/siblings/core\"}",
                       app, first, head);
    served(413)->timed_out = 1;
    expect_exit(naula("update", "--repo", app, NULL), 1, "the dependency around a copy is down");
    expect_output("no dependency listed here lies around it", 0, "nothing false is said");
    expect_output("the folder of at least one dependency could not be read", 1, "why the copy stays");
}

static void update_names_every_home_in_at(void) {
    start_case();
    char file[TEXT_SIZE];
    char app[1024];
    char root[65];
    char head[65];
    char lib[1024];
    char dependency[512];
    char text[TEXT_SIZE];
    homes_file(file, "lib", "alpha", "mirror", NULL);
    const char *lib_files[] = {"repo.json", file, NULL};
    make_repo("lib", lib_files);
    path_in(lib, "lib");
    root_commit(lib, root);
    revision(lib, "HEAD", head);
    serve(501, "alpha", "lib", "lib", NULL);
    bare_clone("lib", "lib-mirror.git");
    serve(502, "mirror", "lib", "lib-mirror.git", NULL);
    snprintf(dependency, sizeof dependency, ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("501") "],\"commit\":\"%s\"}]", root,
             head);
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    expect_exit(naula("update", "--repo", app, NULL), 0, "an at that names one of two homes");
    expect_output("widen lib: its at names every home now", 1, "the at grows");
    read_app_file(app, text, sizeof text);
    expect_text(text, "forge:502", 1, "the second home is named");
}

static void a_copied_entry_deeper_down_is_named_whole(void) {
    start_case();
    char app[1024];
    make_app_with_lib(401, ",\"path\":\"siblings/a/siblings/library/siblings/lib\"", app);
    naula("check", "--repo", app, NULL);
    expect_output("library/lib", 1, "every folder below the outer one");
}

static void a_copied_entry_is_warned_of(void) {
    start_case();
    char app[1024];
    make_app_with_lib(401, ",\"path\":\"siblings/outer/siblings/lib\"", app);
    naula("check", "--repo", app, NULL);
    expect_output("warning dependency-copied", 1, "a copied entry");
}

static void siblings_refuses_a_copy(void) {
    start_case();
    char original_file[TEXT_SIZE];
    char copy_file[TEXT_SIZE];
    app_file(original_file, "lib", "alpha", NULL);
    app_file(copy_file, "lib", "beta", NULL);
    const char *original_files[] = {"repo.json", original_file, NULL};
    const char *copy_files[] = {"repo.json", copy_file, "copy.txt", "a copy with its own history\n", NULL};
    make_repo("original", original_files);
    make_repo("copy", copy_files);
    serve(301, "alpha", "lib", "original", NULL);
    serve(302, "beta", "lib", "copy", NULL);
    char path[1024];
    char root[65];
    char head[65];
    path_in(path, "original");
    root_commit(path, root);
    path_in(path, "copy");
    revision(path, "HEAD", head);
    char dependency[512];
    char file[TEXT_SIZE];
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("302") "],\"commit\":\"%s\"}]",
             root, head);
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    char siblings[1100];
    path_in(app, "app");
    snprintf(siblings, sizeof siblings, "%s/siblings", app);
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a copy at another root");
    expect_output("commit-not-in-id", 1, "why the copy was refused");
    CHECK(!exists(siblings));
}

/** Every path under `folder` with its link target or file bytes, never entering a link, `.git` or a journal. */
static void snapshot(const char *folder, char *out, size_t *length) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (disk_names(folder, &names, &count, &error) != NAULA_OK) {
        return;
    }
    for (size_t index = 0; index < count; index++) {
        if (strcmp(names[index], ".git") == 0 || strcmp(names[index], ".naula-journal") == 0) {
            continue;
        }
        char path[1100];
        snprintf(path, sizeof path, "%s/%s", folder, names[index]);
        disk_kind kind = DISK_MISSING;
        disk_kind_of(path, &kind, &error);
        char *target = NULL;
        uint8_t *bytes = NULL;
        size_t size = 0;
        if (kind == DISK_LINK && disk_link_target(path, &target, &error) == NAULA_OK) {
            *length += (size_t)snprintf(out + *length, SNAPSHOT_SIZE - *length, "%s -> %s\n", path, target);
        } else if (kind == DISK_FILE && disk_file_read(path, &bytes, &size, &error) == NAULA_OK) {
            *length += (size_t)snprintf(out + *length, SNAPSHOT_SIZE - *length, "%s = %.*s\n", path, (int)size,
                                        (const char *)bytes);
        } else if (kind == DISK_FOLDER) {
            *length += (size_t)snprintf(out + *length, SNAPSHOT_SIZE - *length, "%s/\n", path);
            snapshot(path, out, length);
        }
        naula_memory_release(target);
        naula_memory_release(bytes);
    }
    disk_names_release(names, count);
}

static void sync_is_a_no_op_on_a_laid_out_root(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char checkout[128];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    checkout_of(alpha, checkout, NULL);
    expect_path(root, checkout, 0, "the docs checkout");
    expect_path(root, "docs", 1, "the docs link");
    expect_path(root, "tool", 1, "the tool link");
    expect_path(root, "CLAUDE.md", 0, "the rules import");
    static char before[SNAPSHOT_SIZE];
    static char after[SNAPSHOT_SIZE];
    size_t before_length = 0;
    size_t after_length = 0;
    snapshot(root, before, &before_length);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a second sync");
    expect_output("clone ", 0, "a second sync clones nothing");
    expect_output("move ", 0, "a second sync moves nothing");
    expect_output("unlink ", 0, "a second sync removes no link");
    snapshot(root, after, &after_length);
    check_text(after, before, "the root after a second sync");
}

static void hold_adds_an_org_and_lays_it_out(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char checkout[128];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_absent(root, "beta", "before hold");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    checkout_of(beta_app, checkout, "beta");
    expect_path(root, checkout, 0, "beta's app checkout");
    expect_path(root, "beta/app", 1, "beta's app link");
    expect_path(root, "beta/docs", 1, "beta's docs link");
    expect_path(root, "beta/CLAUDE.md", 0, "beta's rules import");
}

static void init_keeps_the_quiet_list_of_a_root_not_yet_made(void) {
    start_case();
    char roots[3][65];
    char root[1024];
    char file[1100];
    char text[TEXT_SIZE];
    make_orgs(roots[0], roots[1], roots[2]);
    path_in(root, "root");
    snprintf(file, sizeof file, "%s/.naula.json", root);
    write_text(file, "{\"quiet\":[\"old\"]}");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync where only quiet is named");
    expect_output("naula init", 1, "the refusal names naula init");
    expect_exit(init_and_sync(root, "forge:101"), 0, "init over a quiet list alone");
    read_text(file, text, sizeof text);
    expect_text(text, "\"top\"", 1, "the root file names its top org");
    expect_text(text, "\"old\"", 1, "the root file keeps its quiet folders");
    expect_exit(naula("init", root, "forge:101", NULL), 1, "init over a root");
    expect_output("root-exists", 1, "a root is not made twice");
}

static void release_removes_an_orgs_links_but_never_a_dirty_clone(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char checkout[128];
    char dirty[1200];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    checkout_of(beta_app, checkout, "beta");
    snprintf(dirty, sizeof dirty, "%s/%s/work-in-progress.txt", root, checkout);
    write_text(dirty, "not committed anywhere\n");
    expect_exit(naula("release", "beta", "--root", root, NULL), 0, "release beta");
    expect_output("naula-test: root lock held as the rules are removed", 1, "the root stays held for the whole release");
    expect_absent(root, "beta/app", "beta's app link");
    expect_absent(root, "beta/docs", "beta's docs link");
    expect_absent(root, "beta/CLAUDE.md", "beta's generated rules import");
    CHECK(exists(dirty));
    expect_path(root, "docs", 1, "alpha's docs link stays");
}

/** What release leaves is found by the org's name as long as there is any, and then the name goes too. */
static void a_released_orgs_link_goes_with_the_last_of_its_clones(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char path[1100];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    expect_exit(naula("release", "beta", "--root", root, NULL), 0, "release beta");
    expect_path(root, "beta", 1, "the link to the clones it leaves");
    snprintf(path, sizeof path, "%s/beta/repos", root);
    remove_folder(path);
    make_folder(path);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once the clones are gone");
    expect_absent(root, "beta", "the link to nothing");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after it");
    expect_output("unlink ", 0, "has nothing left to do");
}

static void clone_names_the_folder_by_twelve_hex(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char checkout[128];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("clone", "forge:301", "--root", root, NULL), 0, "clone gamma's thing");
    checkout_of(gamma, checkout, NULL);
    expect_path(root, checkout, 0, "the checkout named by twelve hex");
    expect_path(root, "thing", 1, "the link by name");
    char path[1200];
    char expected[80];
    snprintf(path, sizeof path, "%s/%s", root, checkout);
    snprintf(expected, sizeof expected, "naula::git:%s", gamma);
    const char *arguments[] = {"git", "remote", "get-url", "origin", NULL};
    naula_run_result result;
    if (run_in(path, arguments, NULL, &result)) {
        result.output[strcspn(result.output, "\r\n")] = '\0';
        check_text(result.output, expected, "the remote names the id");
        naula_run_result_release(&result);
    }
    const char *recorded[] = {"git", "config", "--get-all", "remote.origin.naula-at", NULL};
    if (run_in(path, recorded, NULL, &result)) {
        result.output[strcspn(result.output, "\r\n")] = '\0';
        check_text(result.output, "forge:301", "the remote keeps the at the repo was resolved with");
        naula_run_result_release(&result);
    }
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after the clone");
    expect_output("clone ", 0, "the kept repo is not cloned again");
}

static void make_link(const char *folder, const char *name, const char *target) {
    unsigned long error = 0;
    CHECK(disk_link_make(folder, name, target, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
}

static void remove_file(const char *path) {
    const char *remove[] = {NAULA_CMAKE, "-E", "rm", "-f", path, NULL};
    naula_run_result result;
    if (run_in(NULL, remove, NULL, &result)) {
        naula_run_result_release(&result);
    }
}

/** A repo `app` of account gamma depending on `lib` of alpha, served as forge:<number>, its dependency extra appended. */
/** Writes `size` bytes to `path` that no compression shrinks, so a fetch of them takes long enough to be stopped. */
static void write_noise(const char *path, size_t size) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        fprintf(stderr, "cannot write %s\n", path);
        check_failures++;
        return;
    }
    uint32_t state = 2463534242u;
    unsigned char block[4096];
    for (size_t written = 0; written < size; written += sizeof block) {
        for (size_t index = 0; index < sizeof block; index++) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            block[index] = (unsigned char)state;
        }
        fwrite(block, 1, sizeof block, file);
    }
    fclose(file);
}

/** An app depending on lib, served at `number`, whose history holds `noise` bytes beside its repo.json. */
static void make_app_with_lib_holding(unsigned number, const char *dependency_extra, size_t noise, char *app) {
    char lib_file[TEXT_SIZE];
    app_file(lib_file, "lib", "alpha", NULL);
    const char *lib_files[] = {"repo.json", lib_file, "payload.txt", "written outside\n", NULL};
    make_repo("lib", lib_files);
    serve(number, "alpha", "lib", "lib", NULL);
    char lib[1024];
    char root[65];
    char head[65];
    path_in(lib, "lib");
    if (noise > 0) {
        char noise_path[1100];
        snprintf(noise_path, sizeof noise_path, "%s/noise.bin", lib);
        write_noise(noise_path, noise);
        git(lib, "add", "-A", NULL);
        git(lib, "commit", "--quiet", "-m", "noise", NULL);
    }
    root_commit(lib, root);
    revision(lib, "HEAD", head);
    char dependency[1024];
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("%u") "],\"commit\":\"%s\"%s}]",
             root, number, number, head, dependency_extra == NULL ? "" : dependency_extra);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
}

static void make_app_with_lib(unsigned number, const char *dependency_extra, char *app) {
    make_app_with_lib_holding(number, dependency_extra, 0, app);
}

/**
 * A git started for each commit made a first check take half an hour over a few thousand of them. Custody walks them all
 * where the dependency's file states no home.
 */
static void a_first_check_never_starts_git_for_each_commit(void) {
    start_case();
    char app[1024];
    char lib[1024];
    char trace[1024];
    char variable[1100];
    make_app_with_lib(1, "", app);
    path_in(lib, "lib");
    commit_file("lib", "repo.json", "{\"format\":4,\"name\":\"lib\",\"importName\":\"lib\"}\n");
    for (unsigned index = 0; index < 150; index++) {
        git(lib, "commit", "--quiet", "--allow-empty", "-m", "another commit", NULL);
    }
    path_in(trace, "trace.json");
    snprintf(variable, sizeof variable, "GIT_TRACE2_EVENT=%s", trace);
    here.environment[0] = variable;
    naula("check", "--repo", app, NULL);
    size_t started = count_git_starts(trace);
    if (started == 0 || started > 60) {
        fprintf(stderr, "a first check over 152 commits started git %zu times\n", started);
        check_failures++;
    }
}

static void siblings_refuses_a_link_in_its_own_siblings_folder(void) {
    start_case();
    char app[1024];
    char escaped[1024];
    char link[1100];
    char written[1200];
    make_app_with_lib(711, NULL, app);
    path_in(escaped, "escaped");
    make_folder(escaped);
    snprintf(link, sizeof link, "%s/siblings", app);
    make_link(app, "siblings", escaped);
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a linked siblings folder");
    expect_output("path-linked", 1, "why the link was refused");
    snprintf(written, sizeof written, "%s/lib", escaped);
    CHECK(!exists(written));
}

#if !defined(_WIN32)
static void siblings_refuses_a_link_a_dependency_tracks(void) {
    start_case();
    char escaped[1024];
    path_in(escaped, "escaped");
    make_folder(escaped);
    char outer_file[TEXT_SIZE];
    app_file(outer_file, "outer", "alpha", NULL);
    const char *outer_files[] = {"repo.json", outer_file, NULL};
    make_repo("outer", outer_files);
    char outer[1024];
    char link[1100];
    path_in(outer, "outer");
    snprintf(link, sizeof link, "%s/inner", outer);
    CHECK(symlink(escaped, link) == 0);
    git(outer, "add", "-A", NULL);
    git(outer, "commit", "--quiet", "-m", "link", NULL);
    char inner_file[TEXT_SIZE];
    app_file(inner_file, "lib", "alpha", NULL);
    const char *inner_files[] = {"repo.json", inner_file, "payload.txt", "written outside\n", NULL};
    make_repo("lib", inner_files);
    serve(701, "alpha", "outer", "outer", NULL);
    serve(702, "alpha", "lib", "lib", NULL);
    char lib[1024];
    char outer_root[65];
    char outer_head[65];
    char lib_root[65];
    char lib_head[65];
    path_in(lib, "lib");
    root_commit(outer, outer_root);
    revision(outer, "HEAD", outer_head);
    root_commit(lib, lib_root);
    revision(lib, "HEAD", lib_head);
    char dependencies[2048];
    snprintf(dependencies, sizeof dependencies,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("701") "],\"commit\":\"%s\"},"
             "{\"id\":\"git:%s\",\"at\":[" AT("702") "],\"commit\":\"%s\","
             "\"path\":\"siblings/outer/inner/x\"}]",
             outer_root, outer_head, lib_root, lib_head);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", dependencies);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    char written[1200];
    path_in(app, "app");
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a link the outer dependency tracks");
    expect_output("path-linked", 1, "why the nested clone was refused");
    snprintf(written, sizeof written, "%s/x", escaped);
    CHECK(!exists(written));
}
#else
static void siblings_refuses_a_link_a_dependency_tracks(void) {
    fprintf(stderr, "git for Windows checks a tracked link out as a file, so no clone can follow one there\n");
}
#endif

static void siblings_compares_paths_ignoring_case(void) {
    start_case();
    char lib_file[TEXT_SIZE];
    app_file(lib_file, "lib", "alpha", NULL);
    const char *lib_files[] = {"repo.json", lib_file, NULL};
    make_repo("lib", lib_files);
    serve(721, "alpha", "lib", "lib", NULL);
    char lib[1024];
    char root[65];
    char head[65];
    path_in(lib, "lib");
    root_commit(lib, root);
    revision(lib, "HEAD", head);
    char dependencies[1024];
    snprintf(dependencies, sizeof dependencies,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("721") "],\"commit\":\"%s\","
             "\"path\":\"siblings/Lib\"},{\"id\":\"git:%s\",\"at\":[" AT("721") "],"
             "\"commit\":\"%s\",\"path\":\"siblings/lib\"}]",
             root, head, root, head);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", dependencies);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    path_in(app, "app");
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "two paths one case apart");
    expect_output("sibling-path-repeated", 1, "the repeated path");
}

/**
 * `lib`'s pinned commit exists only on a fork of it, which another dependency names and the run fetches first, so it
 * sits in the shared history store; a branch of a home serving lib's true tip must hold it, and the refusal comes before
 * any clone.
 */
static void siblings_checks_every_commit_on_its_own_home_before_cloning(void) {
    start_case();
    char lib_file[TEXT_SIZE];
    app_file(lib_file, "lib", "alpha", NULL);
    const char *lib_files[] = {"repo.json", lib_file, NULL};
    make_repo("lib", lib_files);
    char lib[1024];
    char fork[1024];
    char url[1100];
    char lib_root[65];
    char own[65];
    char fork_head[65];
    path_in(lib, "lib");
    path_in(fork, "fork");
    root_commit(lib, lib_root);
    snprintf(url, sizeof url, "file://%s", lib);
    git(NULL, "clone", "--quiet", url, fork, NULL);
    commit_file("fork", "own.txt", "the fork's own work\n");
    revision(fork, "HEAD", own);
    char fork_file[TEXT_SIZE];
    char stated[100];
    snprintf(stated, sizeof stated, ",\"id\":\"git:%s\"", own);
    app_file(fork_file, "fork", "beta", stated);
    commit_file("fork", "repo.json", fork_file);
    revision(fork, "HEAD", fork_head);
    serve(731, "alpha", "lib", "lib", NULL);
    serve(732, "beta", "fork", "fork", NULL);
    char dependencies[1024];
    snprintf(dependencies, sizeof dependencies,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("732") "],\"commit\":\"%s\","
             "\"path\":\"siblings/a-fork\"},{\"id\":\"git:%s\",\"at\":[" AT("731") "],"
             "\"commit\":\"%s\"}]",
             own, fork_head, lib_root, own);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", dependencies);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    char siblings[1100];
    path_in(app, "app");
    snprintf(siblings, sizeof siblings, "%s/siblings", app);
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a commit only a fork holds");
    expect_output("commit-not-on-home", 1, "why the commit was refused");
    CHECK(!exists(siblings));
}

/** Whether `folder` holds a file git writes while a pack arrives, which only a fetch cut short leaves. */
static int holds_a_temporary_pack(const char *folder) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    int found = 0;
    if (disk_names(folder, &names, &count, &error) == NAULA_OK) {
        for (size_t index = 0; index < count; index++) {
            if (strncmp(names[index], "tmp_pack_", 9) == 0 || strncmp(names[index], "tmp_idx_", 8) == 0) {
                fprintf(stderr, "left in %s: %s\n", folder, names[index]);
                found = 1;
            }
        }
        disk_names_release(names, count);
    }
    return found;
}

/** Where the suite found the git.exe a person's PATH holds, which starts the real one, this case runs with that one. */
static void expect_the_git_a_person_has(void) {
#if defined(_WIN32)
    const char *wanted = getenv("NAULA_TEST_PERSONS_GIT");
    const char *where[] = {"where.exe", "git", NULL};
    naula_run_result result;
    if (wanted != NULL && run_in(NULL, where, NULL, &result)) {
        result.output[strcspn(result.output, "\r\n")] = '\0';
        for (char *each = result.output; *each != '\0'; each++) {
            *each = *each == '\\' ? '/' : *each;
        }
        check_text(result.output, wanted, "the git this case runs with");
        naula_run_result_release(&result);
    }
#endif
}

static void siblings_stops_a_fetch_past_its_byte_limit(void) {
    expect_the_git_a_person_has();
    start_case();
    char app[1024];
    make_app_with_lib(741, NULL, app);
    here.environment[0] = "NAULA_FETCH_BYTE_LIMIT=1";
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a fetch past its byte limit");
    expect_output("fetch-too-large", 1, "the byte limit");
    char cache[1100];
    char packs[1200];
    snprintf(cache, sizeof cache, "%s/cache", here.folder);
    snprintf(packs, sizeof packs, "%s/history/sha1.git/objects/pack", cache);
    CHECK(!holds_a_temporary_pack(packs));
    remove_folder(cache);
    here.environment[0] = "NAULA_FETCH_TIME_LIMIT_MS=1";
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a fetch past its time limit");
    expect_output("fetch-too-slow", 1, "the time limit");
}

/** A fresh history cache, holding the temporary pack `name` another run's fetch is writing unless that is NULL. */
static void prepare_cache(const char *cache, const char *packs, const char *name) {
    remove_folder(cache);
    char scratch[1200];
    snprintf(scratch, sizeof scratch, "%s/history/sha1.git", cache);
    git(NULL, "init", "--quiet", "--bare", scratch, NULL);
    if (name != NULL) {
        char planted[1300];
        snprintf(planted, sizeof planted, "%s/%s", packs, name);
        write_text(planted, "another run's fetch\n");
    }
}

static int holds_file(const char *folder, const char *name) {
    char path[1300];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    return exists(path);
}

/** The history cache's pack folder for this case, the cache itself in `cache`. */
static void cache_paths(char cache[1100], char packs[1200]) {
    snprintf(cache, 1100, "%s/cache", here.folder);
    snprintf(packs, 1200, "%s/history/sha1.git/objects/pack", cache);
}

/**
 * A fetch refused past its byte limit, leaving a temporary pack that something still holds open: naula tries again
 * until the file is gone and only then refuses for the limit, and names the file when it never goes.
 */
static void siblings_removes_a_held_temporary_pack_of_a_stopped_fetch(void) {
    expect_the_git_a_person_has();
    start_case();
    char app[1024];
    make_app_with_lib_holding(743, NULL, 4u * 1024u * 1024u, app);
    char cache[1100];
    char packs[1200];
    cache_paths(cache, packs);
    prepare_cache(cache, packs, NULL);
    here.environment[0] = "NAULA_FETCH_BYTE_LIMIT=1";
    here.environment[1] = "NAULA_TEST_PLANT_TEMPORARY_PACK=tmp_pack_during";
    here.environment[2] = "NAULA_TEST_TEMPORARY_PACK_HELD=3";
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a refused fetch whose pack is held a moment");
    expect_output("fetch-too-large", 1, "refused for the byte limit once the pack is gone");
    CHECK(!holds_a_temporary_pack(packs));
    prepare_cache(cache, packs, NULL);
    here.environment[0] = "NAULA_FETCH_BYTE_LIMIT=1";
    here.environment[1] = "NAULA_TEST_PLANT_TEMPORARY_PACK=tmp_pack_during";
    here.environment[2] = "NAULA_TEST_TEMPORARY_PACK_HELD=100000";
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a refused fetch whose pack stays held");
    expect_output("temporary-pack-held", 1, "refused for the file still held");
    expect_output("which cannot be removed", 1, "a file is named");
}

/** A temporary pack another run's fetch was writing before ours began survives our refused fetch; ours does not. */
static void siblings_keeps_a_temporary_pack_that_was_there_before_the_fetch(void) {
    expect_the_git_a_person_has();
    start_case();
    char app[1024];
    make_app_with_lib_holding(744, NULL, 4u * 1024u * 1024u, app);
    char cache[1100];
    char packs[1200];
    cache_paths(cache, packs);
    prepare_cache(cache, packs, "tmp_pack_before");
    here.environment[0] = "NAULA_FETCH_BYTE_LIMIT=1";
    here.environment[1] = "NAULA_TEST_PLANT_TEMPORARY_PACK=tmp_pack_during";
    here.environment[2] = "NAULA_TEST_TEMPORARY_PACK_HELD=100000";
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a refused fetch beside another run's pack");
    expect_output("temporary-pack-held", 1, "only the fetch's own pack is tried");
    expect_output("tmp_pack_during", 1, "and named");
    here.environment[2] = NULL;
    prepare_cache(cache, packs, "tmp_pack_before");
    here.environment[0] = "NAULA_FETCH_BYTE_LIMIT=1";
    here.environment[1] = "NAULA_TEST_PLANT_TEMPORARY_PACK=tmp_pack_during";
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a refused fetch beside another run's pack");
    expect_output("fetch-too-large", 1, "refused for the byte limit");
    CHECK(holds_file(packs, "tmp_pack_before"));
    CHECK(!holds_file(packs, "tmp_pack_during"));
}

/**
 * Another run holds the history cache's lock, here the test itself: a fetch waits for it and then refuses, naming the
 * lock file and leaving that run's temporary pack alone, and fetches once the lock is let go.
 */
static void siblings_waits_for_another_runs_lock_on_the_history_cache(void) {
    start_case();
    char app[1024];
    make_app_with_lib(745, NULL, app);
    char cache[1100];
    char packs[1200];
    char history[1100];
    cache_paths(cache, packs);
    prepare_cache(cache, packs, "tmp_pack_holder");
    snprintf(history, sizeof history, "%s/history", cache);
    disk_lock *lock = NULL;
    int busy = 0;
    unsigned long error = 0;
    CHECK(disk_lock_try(history, "sha1.git.lock", &busy, &lock, &error) == NAULA_OK);
    here.environment[0] = "NAULA_TEST_CACHE_WAIT_MS=1000";
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a fetch while another run holds the cache");
    expect_output("cache-busy", 1, "refused once the wait ends");
    expect_output("history/sha1.git.lock in the history cache", 1, "the fix names the lock file");
    CHECK(holds_file(packs, "tmp_pack_holder"));
    disk_lock_release(lock);
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "a fetch once the other run let go");
    CHECK(holds_file(packs, "tmp_pack_holder"));
}

/** A fresh history cache and no siblings laid out yet, so the next run of `app` fetches. */
static void prepare_fetch(const char *app, const char *cache, const char *packs) {
    char siblings[1100];
    snprintf(siblings, sizeof siblings, "%s/siblings", app);
    remove_folder(siblings);
    prepare_cache(cache, packs, NULL);
}

/**
 * The lock file stays in the cache whatever left it: empty as a crash between creating and writing it would leave it,
 * naming a process that still runs, or locked by a run that was killed mid-fetch. None of them stops the next fetch.
 */
static void siblings_fetches_beside_a_lock_file_no_run_holds(void) {
    start_case();
    char app[1024];
    make_app_with_lib(746, NULL, app);
    char cache[1100];
    char packs[1200];
    char lock[1200];
    char text[64];
    cache_paths(cache, packs);
    snprintf(lock, sizeof lock, "%s/history/sha1.git.lock", cache);
    here.environment[0] = "NAULA_TEST_CACHE_WAIT_MS=10000";
    prepare_fetch(app, cache, packs);
    write_text(lock, "");
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "a fetch beside an empty lock file");
    prepare_fetch(app, cache, packs);
    snprintf(text, sizeof text, "%lu 0\n", disk_process_id());
    write_text(lock, text);
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "a fetch beside a lock file naming a running process");
    prepare_fetch(app, cache, packs);
    here.environment[1] = "NAULA_TEST_PLANT_TEMPORARY_PACK=tmp_pack_killed";
    here.environment[2] = "NAULA_TEST_DIE_HOLDING_CACHE=1";
    expect_exit(naula("siblings", "--repo", app, NULL), 70, "a run that dies holding the lock");
    here.environment[1] = NULL;
    here.environment[2] = NULL;
    CHECK(exists(lock));
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "a fetch after the holder died");
    expect_output("cache-busy", 0, "the dead run's lock went with it");
    CHECK(exists(lock));
}

/** One naula run of this case on its own result and environment, so two can run at once. */
typedef struct concurrent_run {
    char settings[4][1100];
    const char *environment[12];
    const char *arguments[5];
    naula_run_result result;
    int ran;
} concurrent_run;

static void prepare_concurrent(concurrent_run *run, const char *app, const char *const *extra) {
    memset(run, 0, sizeof *run);
    snprintf(run->settings[0], sizeof run->settings[0], "NAULA_TEST_FORGE=%s/forge.json", here.folder);
    snprintf(run->settings[1], sizeof run->settings[1], "NAULA_CACHE=%s/cache", here.folder);
    snprintf(run->settings[2], sizeof run->settings[2], "NAULA_MEMORY_BANKS=%s/banks", here.folder);
    snprintf(run->settings[3], sizeof run->settings[3], "NAULA_SECRETS=%s/secrets", here.folder);
    size_t count = 0;
    for (size_t index = 0; extra[index] != NULL; index++) {
        run->environment[count++] = extra[index];
    }
    for (size_t index = 0; index < 4; index++) {
        run->environment[count++] = run->settings[index];
    }
    run->environment[count] = NULL;
    run->arguments[0] = NAULA_PROGRAM;
    run->arguments[1] = "siblings";
    run->arguments[2] = "--repo";
    run->arguments[3] = app;
}

static void run_concurrent(concurrent_run *run) {
    run->ran = run_in(NULL, run->arguments, run->environment, &run->result);
}

#if defined(_WIN32)
static DWORD WINAPI concurrent_thread(LPVOID context) {
    run_concurrent(context);
    return 0;
}

static void pause_test(unsigned milliseconds) {
    Sleep(milliseconds);
}
#else
static void *concurrent_thread(void *context) {
    run_concurrent(context);
    return NULL;
}

static void pause_test(unsigned milliseconds) {
    struct timespec pause = {(time_t)(milliseconds / 1000u), (long)(milliseconds % 1000u) * 1000000L};
    nanosleep(&pause, NULL);
}
#endif

static int concurrent_said(const concurrent_run *run, const char *text) {
    return (run->result.output != NULL && strstr(run->result.output, text) != NULL) ||
           (run->result.error != NULL && strstr(run->result.error, text) != NULL);
}

/**
 * Two runs fetch into one cache at once. The first is stopped past its byte limit and removes the temporary packs it
 * did not find; the second starts while the first holds the cache and must not fetch until it lets go, or the first
 * would remove the pack the second is writing.
 */
static void siblings_fetches_into_one_cache_one_run_at_a_time(void) {
    start_case();
    char app[1024];
    char second[1100];
    make_app_with_lib(747, NULL, app);
    snprintf(second, sizeof second, "%s-second", app);
    git(NULL, "clone", "--quiet", app, second, NULL);
    char cache[1100];
    char packs[1200];
    cache_paths(cache, packs);
    prepare_cache(cache, packs, NULL);
    write_forge();
    const char *stopped_settings[] = {"NAULA_FETCH_BYTE_LIMIT=1", "NAULA_TEST_PLANT_TEMPORARY_PACK=tmp_pack_stopped",
                                      "NAULA_TEST_CACHE_HOLD_MS=4000", NULL};
    const char *fetched_settings[] = {"NAULA_TEST_PLANT_TEMPORARY_PACK=tmp_pack_fetched", NULL};
    static concurrent_run stopped;
    static concurrent_run fetched;
    prepare_concurrent(&stopped, app, stopped_settings);
    prepare_concurrent(&fetched, second, fetched_settings);
#if defined(_WIN32)
    HANDLE thread = CreateThread(NULL, 0, concurrent_thread, &stopped, 0, NULL);
#else
    pthread_t thread;
    pthread_create(&thread, NULL, concurrent_thread, &stopped);
#endif
    for (int polls = 0; polls < 600 && !holds_file(packs, "tmp_pack_stopped"); polls++) {
        pause_test(50);
    }
    run_concurrent(&fetched);
#if defined(_WIN32)
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
#else
    pthread_join(thread, NULL);
#endif
    CHECK(stopped.ran && stopped.result.exit_code == 1);
    CHECK(concurrent_said(&stopped, "fetch-too-large"));
    CHECK(fetched.ran && fetched.result.exit_code == 0);
    if (fetched.result.exit_code != 0 || stopped.result.exit_code != 1) {
        fprintf(stderr, "stopped:\n%s\n%s\nfetched:\n%s\n%s\n", stopped.result.output, stopped.result.error,
                fetched.result.output, fetched.result.error);
    }
    CHECK(holds_file(packs, "tmp_pack_fetched"));
    CHECK(!holds_file(packs, "tmp_pack_stopped"));
    naula_run_result_release(&stopped.result);
    naula_run_result_release(&fetched.result);
}

static void sync_refuses_while_a_listed_repo_is_unread(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char tool[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_path(root, "tool", 1, "the tool link");
    path_in(tool, "alpha-tool");
    git(tool, "branch", "-m", "main", "trunk", NULL);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a listed repo without its branch");
    expect_output("repos-unread", 1, "the refusal");
    expect_output("no-working-branch", 1, "the cause");
    expect_path(root, "tool", 1, "the unread repo's link is kept");
}

static void read_whole(const char *path, char *out, size_t capacity) {
    uint8_t *bytes = NULL;
    size_t size = 0;
    unsigned long error = 0;
    out[0] = '\0';
    if (disk_file_read(path, &bytes, &size, &error) == NAULA_OK) {
        snprintf(out, capacity, "%.*s", (int)size, (const char *)bytes);
        naula_memory_release(bytes);
    }
}

static void clone_of_a_refused_repo_writes_nothing(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    char copy_file[TEXT_SIZE];
    snprintf(copy_file, sizeof copy_file,
             "{\"format\":4,\"name\":\"thing\",\"importName\":\"thing\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"delta\"},{\"provider\":\"forge\",\"account\":\"gamma\"}]}\n");
    char thing[1024];
    char copy[1024];
    char url[1100];
    path_in(thing, "gamma-thing");
    path_in(copy, "copy");
    snprintf(url, sizeof url, "file://%s", thing);
    git(NULL, "clone", "--quiet", url, copy, NULL);
    commit_file("copy", "repo.json", copy_file);
    serve(801, "delta", "thing", "copy", NULL);
    served(801)->fork_parent = 301;
    init_root(root);
    char file[1100];
    static char before[TEXT_SIZE];
    static char after[TEXT_SIZE];
    snprintf(file, sizeof file, "%s/.naula.json", root);
    read_whole(file, before, sizeof before);
    expect_exit(naula("clone", "forge:801", "--root", root, NULL), 1, "a fork of the repo serving the id");
    read_whole(file, after, sizeof after);
    check_text(after, before, "the root file after a refused clone");
}

static void check_passes_the_adoption_of_an_existing_repo(void) {
    start_case();
    const char *host_files[] = {"README.md", "an existing repo\n", NULL};
    make_repo("host", host_files);
    serve(901, "alpha", "app", "host", NULL);
    char host[1024];
    char local[1024];
    char url[1100];
    path_in(host, "host");
    path_in(local, "local");
    snprintf(url, sizeof url, "file://%s", host);
    git(NULL, "clone", "--quiet", url, local, NULL);
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    commit_file("local", "repo.json", file);
    expect_exit(naula("check", "--repo", local, NULL), 0, "adopting the repo the name already belongs to");
    expect_output("name-taken", 0, "the name is this repo's own");
}

static void check_refuses_a_shallow_checkout(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("host", files);
    commit_file("host", "second.txt", "2\n");
    commit_file("host", "third.txt", "3\n");
    serve(911, "alpha", "app", "host", NULL);
    char host[1024];
    char local[1024];
    char url[1100];
    path_in(host, "host");
    path_in(local, "local");
    snprintf(url, sizeof url, "file://%s", host);
    git(NULL, "clone", "--quiet", "--depth", "1", url, local, NULL);
    expect_exit(naula("check", "--repo", local, NULL), 1, "a shallow checkout");
    expect_output("shallow-checkout", 1, "why it was refused");
    expect_output("fetch-depth: 0", 1, "the fix");
    expect_output("name-taken", 0, "no false name-taken");
}

static void check_fails_closed_past_its_finding_limit(void) {
    start_case();
    static char dependencies[TEXT_SIZE * 16];
    size_t length = (size_t)snprintf(dependencies, sizeof dependencies, ",\"dependencies\":[");
    for (int index = 0; index < 300; index++) {
        length += (size_t)snprintf(dependencies + length, sizeof dependencies - length,
                                   "%s{\"url\":\"https://example.org/x/l%d.git\","
                                   "\"commit\":\"0123456789abcdef0123456789abcdef01234567\"}",
                                   index == 0 ? "" : ",", index);
    }
    snprintf(dependencies + length, sizeof dependencies - length, "]");
    static char file[TEXT_SIZE * 16];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"app\",\"importName\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}]%s}\n",
             dependencies);
    const char *files[] = {"repo.json", file, "build.sh", "git clone alpha/other-tool\n", NULL};
    make_repo("app", files);
    char app[1024];
    path_in(app, "app");
    expect_exit(naula("check", "--offline", "--repo", app, NULL), 1, "an error past the finding limit");
    expect_output("too-many-findings", 1, "the overflow");
}

static void check_takes_zeros_as_no_previous(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    path_in(app, "app");
    expect_exit(naula("check", "--offline", "--repo", app, "--previous", "0000000000000000000000000000000000000000",
                      NULL),
                0, "a new branch's before");
}

static void check_ignores_an_inherited_git_dir(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    commit_file("app", "second.txt", "2\n");
    const char *other_files[] = {"README.md", "other\n", NULL};
    make_repo("other", other_files);
    char app[1024];
    char other[1024];
    char first[65];
    char git_dir[1200];
    path_in(app, "app");
    path_in(other, "other");
    revision(app, "HEAD~1", first);
    snprintf(git_dir, sizeof git_dir, "GIT_DIR=%s/.git", other);
    here.environment[0] = git_dir;
    expect_exit(naula("check", "--offline", "--repo", app, "--previous", first, NULL), 0, "a GIT_DIR left by a hook");
}

static void check_prints_findings_as_json_with_the_verdict(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file, "build.sh", "git clone alpha/app\n", NULL};
    make_repo("app", files);
    char app[1024];
    path_in(app, "app");
    expect_exit(naula("check", "--offline", "--json", "--repo", app, NULL), 1, "a refused check as JSON");
    expect_output("\"code\":\"owner-repo-literal\"", 1, "the finding");
    expect_output("\"passed\":false", 1, "the verdict");
}

/**
 * The org `alpha` holds `app` and `tool`, and `app` keeps a folder named `alpha`: an include path through it, a file,
 * a longer path and a name no repo of the org has are no literal; `alpha/tool` alone is.
 */
static void a_literal_names_a_repo_the_org_holds(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file,
                           "include/alpha/status.h", "int alpha_status;\n",
                           "include/alpha/home.h", "#include \"alpha/status.h\"\n#include <alpha/app/x.h>\n",
                           "build.sh", "cat alpha/app/README.md alpha/tools/run alpha/nothing\n", NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    const char *tool_files[] = {"README.md", "a tool\n", NULL};
    make_repo("tool", tool_files);
    serve(702, "alpha", "tool", "tool", NULL);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--repo", repo, NULL), 0, "an include path, a file and a longer path are no literal");
    expect_output("owner-repo-literal", 0, "no literal");
    commit_file("app", "notes.sh", "git clone alpha/tool\n");
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a repo the org holds, named by owner and name");
    expect_output("notes.sh:1 names alpha/tool", 1, "the literal");
}

/**
 * A `..` after a variable the gate cannot read is not judged, since it cannot know where the variable points; a
 * literal relative path that climbs, and one from a variable naming the repo's root, still climb out.
 */
static void a_climb_after_an_unknown_variable_is_not_judged(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file,
                           "CMakeLists.txt",
                           "add_subdirectory(${WEIVEL_C_CORE_INCLUDE_DIRECTORY}/../test/echo)\n",
                           "build.sh", "cp $(OUT)/../y z\ncp $HOME_DIR/../z y\n", NULL};
    make_repo("app", files);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--offline", "--repo", repo, NULL), 0, "climbs after unknown variables");
    expect_output("climbs-out", 0, "none judged");
    const char *climbing[][2] = {{"cmake/a.cmake", "include(../../other/x.cmake)\n"},
                                 {"cmake/b.cmake", "include(${CMAKE_SOURCE_DIR}/../x.cmake)\n"},
                                 {"cmake/c.cmake", "include(${PROJECT_SOURCE_DIR}/../x.cmake)\n"},
                                 {"cmake/d.cmake", "include(${CMAKE_CURRENT_SOURCE_DIR}/../../x.cmake)\n"}};
    for (size_t index = 0; index < 4; index++) {
        commit_file("app", climbing[index][0], climbing[index][1]);
        expect_exit(naula("check", "--offline", "--repo", repo, NULL), 1, "a climb the gate can judge");
        char where[200];
        snprintf(where, sizeof where, "%s:1 climbs out of the repo", climbing[index][0]);
        expect_output(where, 1, "refused where it climbs");
        git(repo, "rm", "--quiet", climbing[index][0], NULL);
        git(repo, "commit", "--quiet", "-m", "remove", NULL);
    }
}

/**
 * An owner right after `@` is a package scope, a compiler-facing coordinate and never an owner and name (spec 3.1),
 * while a git URL's `@` precedes its host and leaves the owner and name a literal.
 */
static void a_package_scope_is_no_literal(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file,
                           "package.json", "{\n  \"name\": \"@alpha/beta\"\n}\n",
                           "src/index.ts", "import x from \"@alpha/beta\";\n", NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    const char *beta_files[] = {"README.md", "beta\n", NULL};
    make_repo("beta", beta_files);
    serve(702, "alpha", "beta", "beta", NULL);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--repo", repo, NULL), 0, "a package scope in package.json and an import");
    expect_output("owner-repo-literal", 0, "a scope is no literal");
    commit_file("app", "fetch.sh", "git clone git@github.com:alpha/beta.git\n");
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a git URL's @ precedes its host");
    expect_output("fetch.sh:1 names alpha/beta", 1, "the URL's owner and name");
}

/** A URL's owner and name execute: a `/` that ends a host keeps them a literal, where a folder's `/` does not. */
static void an_owner_and_name_after_a_host_stay_a_literal(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file, "build.sh", "cc -I include/alpha/c x.c\n", NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    const char *beta_files[] = {"README.md", "beta\n", NULL};
    make_repo("beta", beta_files);
    serve(702, "alpha", "beta", "beta", NULL);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--repo", repo, NULL), 0, "a path through a folder");
    const char *urls[] = {"https://github.com/alpha/beta", "github.com/alpha/beta", "git@github.com:alpha/beta.git"};
    const char *places[] = {"fetch.sh", ".github/workflows/fetch.yml"};
    for (size_t url = 0; url < 3; url++) {
        for (size_t place = 0; place < 2; place++) {
            char text[400];
            if (place == 0) {
                snprintf(text, sizeof text, "git clone %s\n", urls[url]);
            } else {
                snprintf(text, sizeof text, "jobs:\n  t:\n    steps:\n      - run: git clone %s\n", urls[url]);
            }
            commit_file("app", places[place], text);
            expect_exit(naula("check", "--repo", repo, NULL), 1, urls[url]);
            char where[200];
            snprintf(where, sizeof where, "%s:%s names alpha/beta", places[place], place == 0 ? "1" : "4");
            expect_output(where, 1, "a URL's owner and name");
            git(repo, "rm", "--quiet", places[place], NULL);
            git(repo, "commit", "--quiet", "-m", "remove", NULL);
        }
    }
}

/** A name with `/` before it is a path through a folder, as `include/alpha/c` and `include/alpha/core.h` are. */
static void a_name_after_a_slash_is_a_path(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file,
                           "cmake/paths.cmake", "include_directories(include/alpha/c)\n",
                           "src/x.c", "#include \"include/alpha/core.h\"\n", NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    const char *c_files[] = {"README.md", "c\n", NULL};
    make_repo("c", c_files);
    serve(702, "alpha", "c", "c", NULL);
    const char *core_files[] = {"README.md", "core\n", NULL};
    make_repo("core", core_files);
    serve(703, "alpha", "core", "core", NULL);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--repo", repo, NULL), 0, "paths through a folder named as the account");
    expect_output("owner-repo-literal", 0, "no literal");
}

/**
 * A literal is refused only where it executes: Markdown prose may name a repo of the org, and a workflow's run line,
 * a CMakeLists.txt and C source may not.
 */
static void only_files_where_a_literal_executes_are_checked(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file,
                           "README.md", "Build it beside alpha/beta.\n",
                           "DECISIONS.md", "We chose alpha/beta.\n",
                           "docs/x.md", "See alpha/beta.\n", NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
    const char *beta_files[] = {"README.md", "beta\n", NULL};
    make_repo("beta", beta_files);
    serve(702, "alpha", "beta", "beta", NULL);
    char repo[1024];
    path_in(repo, "app");
    expect_exit(naula("check", "--repo", repo, NULL), 0, "Markdown prose names a repo of the org");
    expect_output("owner-repo-literal", 0, "prose is exempt");
    const char *places[][2] = {{".github/workflows/test.yml", "jobs:\n  t:\n    steps:\n      - run: echo alpha/beta\n"},
                               {"CMakeLists.txt", "set(BETA alpha/beta)\n"},
                               {"src/main.c", "const char *beta = \"alpha/beta\";\n"}};
    for (size_t index = 0; index < 3; index++) {
        commit_file("app", places[index][0], places[index][1]);
        expect_exit(naula("check", "--repo", repo, NULL), 1, "a literal where it executes");
        char where[200];
        snprintf(where, sizeof where, "%s:%s names alpha/beta", places[index][0], index == 0 ? "4" : "1");
        expect_output(where, 1, "named where it executes");
        git(repo, "rm", "--quiet", places[index][0], NULL);
        git(repo, "commit", "--quiet", "-m", "remove", NULL);
    }
}

static void check_exempts_uses_only_as_a_step_key(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file, ".github/workflows/test.yml",
                           "jobs:\n  test:\n    steps:\n      - uses: alpha/workflows/.github/actions/x@main\n"
                           "      - run: echo \"uses: alpha/app\"\n",
                           NULL};
    make_repo("app", files);
    char app[1024];
    path_in(app, "app");
    expect_exit(naula("check", "--offline", "--repo", app, NULL), 1, "uses: inside a run line");
    expect_output("names alpha/app", 1, "the literal in the run line");
    expect_output("alpha/workflows", 0, "the step's own uses key");
}

static void check_reads_a_repo_in_a_folder_named_outside_the_code_page(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("plain", files);
    char plain[1024];
    char named[1024];
    path_in(plain, "plain");
    path_in(named, "r\xc3\xa9po-\xe2\x82\xac");
    const char *rename[] = {NAULA_CMAKE, "-E", "rename", plain, named, NULL};
    naula_run_result result;
    if (run_in(NULL, rename, NULL, &result)) {
        naula_run_result_release(&result);
    }
    expect_exit(naula("check", "--offline", "--repo", named, NULL), 0, "a folder name in UTF-8");
    expect_output("note offline", 1, "its repo.json was read");
    expect_output("unadopted", 0, "the repo was found");
}

/** The one entry in `folder`, empty when it holds none or several. */
static void only_entry(const char *folder, char *name, size_t capacity) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    name[0] = '\0';
    if (disk_names(folder, &names, &count, &error) == NAULA_OK) {
        if (count == 1) {
            snprintf(name, capacity, "%s", names[0]);
        }
        disk_names_release(names, count);
    }
}

/** Finds the boundary where the checkout has moved and its memory bank has not, leaving that journal unfinished. */
static int stop_between_move_and_bank(const char *root, const char *from, const char *to, const char *banks) {
    for (unsigned long stop = 1; stop <= 12; stop++) {
        char key[400];
        char bank[1500];
        char text[16];
        snprintf(text, sizeof text, "%lu", stop);
        remove_folder(root);
        remove_folder(banks);
        make_folder(from);
        git(from, "init", "--quiet", "-b", "main", NULL);
        naula_memory_bank_key(from, key, sizeof key);
        snprintf(bank, sizeof bank, "%s/%s", banks, key);
        make_folder(bank);
        const char *arguments[] = {NAULA_STOPPED_STEP, "move", root, from, to, banks, text, NULL};
        naula_run_result result;
        if (!run_in(NULL, arguments, NULL, &result)) {
            return 0;
        }
        int stopped = result.exit_code == 0;
        naula_run_result_release(&result);
        if (stopped && exists(to) && exists(bank)) {
            char lock[1100];
            snprintf(lock, sizeof lock, "%s/.naula-journal/lock", root);
            remove_file(lock);
            return 1;
        }
    }
    return 0;
}

static void sync_resumes_a_move_with_its_memory_bank(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char from[1100];
    char to[1100];
    char banks[1024];
    char key[400];
    char name[400];
    make_orgs(alpha, beta_app, gamma);
    path_in(root, "root");
    path_in(banks, "banks");
    snprintf(from, sizeof from, "%s/old-place", root);
    snprintf(to, sizeof to, "%s/new-place", root);
    CHECK(stop_between_move_and_bank(root, from, to, banks));
    expect_exit(naula("init", root, "forge:101", NULL), 0, "init resumes the unfinished move");
    expect_output("resume ", 1, "the resume");
    naula_memory_bank_key(to, key, sizeof key);
    only_entry(banks, name, sizeof name);
    check_text(name, key, "the memory bank follows the resumed move");
}

static void names_in(const char *root, const char *below, char *out, size_t capacity);

/** Makes a memory bank for the checkout at `relative` below `root`, as a session there would have. */
static void bank_for(const char *banks, const char *root, const char *relative) {
    char path[1300];
    char key[400];
    char bank[1800];
    snprintf(path, sizeof path, "%s/%s", root, relative);
    naula_memory_bank_key(path, key, sizeof key);
    snprintf(bank, sizeof bank, "%s/%s", banks, key);
    make_folder(bank);
}

static int has_bank_for(const char *banks, const char *root, const char *relative) {
    char path[1300];
    char key[400];
    char bank[1800];
    snprintf(path, sizeof path, "%s/%s", root, relative);
    naula_memory_bank_key(path, key, sizeof key);
    snprintf(bank, sizeof bank, "%s/%s", banks, key);
    return exists(bank);
}

static int file_holds_text(const char *path, const char *text) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    int holds = 0;
    if (disk_file_read(path, &bytes, &length, &error) == NAULA_OK && bytes != NULL) {
        char *terminated = naula_memory_allocate(length + 1);
        if (terminated != NULL) {
            memcpy(terminated, bytes, length);
            terminated[length] = '\0';
            holds = strstr(terminated, text) != NULL;
        }
        naula_memory_release(terminated);
    }
    naula_memory_release(bytes);
    return holds;
}

/** Whether a journal `names` lists, one name a line, holds `text`. */
static int journal_holds(const char *root, const char *names, const char *text) {
    for (const char *line = names; *line != '\0';) {
        size_t length = strcspn(line, "\n");
        char path[1600];
        snprintf(path, sizeof path, "%s/.naula-journal/%.*s", root, (int)length, line);
        if (file_holds_text(path, text)) {
            return 1;
        }
        line += length + (line[length] == '\n' ? 1 : 0);
    }
    return 0;
}

/**
 * beta, held beside the top org, is renamed delta: its folder, unlike the top org's, is its own, so the rename moves
 * it, journalled, and the memory banks of the checkouts inside follow them.
 */
/** The folder of the sub-org `name` of the repo `declaring`, which has no repo of its own, below the top org's. */
static void entry_folder(const char *declaring, const char *name, char folder[32]) {
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    id.kind = NAULA_ID_GIT;
    snprintf(id.commit, sizeof id.commit, "%s", declaring);
    char leaf[13];
    layout_org_folder_name(NULL, &id, name, leaf);
    snprintf(folder, 32, "orgs/%s", leaf);
}

#define ALPHA_WITH_ENTRY(name)                                                                                        \
    "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"}],\"rules\":"           \
    "\"RULES.md\",\"suborgs\":{\"" name "\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"kit\"}],\"rules\":"           \
    "\"RULES.md\"}}}}\n"

/** A sub-org that is an entry alone is known by its name, so a new name is a new folder. */
static void the_folder_of_a_renamed_entry_moves_journalled_with_its_memory_banks(void) {
    start_case();
    char alpha[65];
    char gear[65];
    char root[1024];
    char banks[1024];
    char path[1024];
    char before[32];
    char after[32];
    char gear_before[128];
    char gear_after[128];
    const char *docs_files[] = {"repo.json", ALPHA_WITH_ENTRY("kit"), "RULES.md", "rules\n", NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    path_in(path, "alpha-docs");
    root_commit(path, alpha);
    char gear_file[TEXT_SIZE];
    char member_of[300];
    snprintf(member_of, sizeof member_of, ",\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}}", alpha);
    app_file(gear_file, "gear", "kit", member_of);
    const char *gear_files[] = {"repo.json", gear_file, NULL};
    make_repo("kit-gear", gear_files);
    serve(401, "kit", "gear", "kit-gear", NULL);
    path_in(path, "kit-gear");
    root_commit(path, gear);
    init_root(root);
    expect_path(root, "kit/gear", 1, "kit holds its gear");
    entry_folder(alpha, "kit", before);
    entry_folder(alpha, "box", after);
    checkout_of(gear, gear_before, before);
    checkout_of(gear, gear_after, after);
    path_in(banks, "banks");
    bank_for(banks, root, gear_before);
    static char journals_before[TEXT_SIZE];
    static char journals_after[TEXT_SIZE];
    names_in(root, ".naula-journal", journals_before, sizeof journals_before);
    commit_file("alpha-docs", "repo.json", ALPHA_WITH_ENTRY("box"));
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", "--accept-account", "forge:kit", NULL), 0,
                "the rename accepted");
    expect_path(root, gear_after, 0, "the gear checkout under box");
    expect_path(root, "box/gear", 1, "and its link");
    expect_path(root, "box/CLAUDE.md", 0, "box's rules are written");
    expect_absent(root, before, "the folder kit had");
    expect_absent(root, "kit", "and its link");
    names_in(root, ".naula-journal", journals_after, sizeof journals_after);
    CHECK(strcmp(journals_after, journals_before) != 0);
    char move[3000];
    snprintf(move, sizeof move, "\"kind\":4,\"path\":\"%s/%s\",\"target\":\"%s/%s\"", root, gear_before, root,
             gear_after);
    CHECK(journal_holds(root, journals_after, move));
    CHECK(has_bank_for(banks, root, gear_after) && !has_bank_for(banks, root, gear_before));
}

static void init_and_sync_take_a_root_with_a_trailing_separator(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char given[1100];
    make_orgs(alpha, beta_app, gamma);
    path_in(root, "root");
    snprintf(given, sizeof given, "%s/", root);
    expect_exit(init_and_sync(given, "forge:101"), 0, "init with a trailing separator");
    expect_path(root, "tool", 1, "the tool link");
    expect_exit(naula("sync", "--root", given, NULL), 0, "sync with a trailing separator");
    expect_output("unlink ", 0, "the same root, not another");
}

/** gamma's thing copied into alpha, its repo.json pointing at beta's app, which holds another id and disowns it. */
static void sync_skips_a_fork_whose_parent_serves_its_id(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char thing[1024];
    char copy[1024];
    char url[1100];
    make_orgs(alpha, beta_app, gamma);
    path_in(thing, "gamma-thing");
    path_in(copy, "alpha-copy");
    snprintf(url, sizeof url, "file://%s", thing);
    git(NULL, "clone", "--quiet", url, copy, NULL);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file, "{\"format\":4,\"name\":\"%s\",\"importName\":\"%s\",\"homes\":["
             "{\"provider\":\"forge\",\"account\":\"alpha\"},{\"provider\":\"forge\",\"account\":\"beta\"}]}\n",
             "app", "app");
    commit_file("alpha-copy", "repo.json", file);
    serve(103, "alpha", "app", "alpha-copy", NULL);
    served(103)->fork_parent = 301;
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:101"), 0, "a copy in a held account");
    expect_output("copy-skipped", 1, "the copy is named");
    expect_output("repos-unread", 0, "and the run goes on");
    expect_path(root, "tool", 1, "the rest is laid out");
}

/**
 * Our linked tool states a second home in beta, where beta's own tool is another repo: custody admits only homes that
 * serve the id, so our tool stays ours and keeps its link, and the write the file asks for in beta is refused.
 */
static void sync_keeps_our_repo_when_a_stated_home_holds_another_repo(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file, "{\"format\":4,\"name\":\"%s\",\"importName\":\"%s\",\"homes\":["
             "{\"provider\":\"forge\",\"account\":\"alpha\"},{\"provider\":\"forge\",\"account\":\"beta\"}],"
             "\"topics\":[\"tools\"]}\n",
             "tool", "tool");
    commit_file("alpha-tool", "repo.json", file);
    char other[TEXT_SIZE];
    app_file(other, "tool", "beta", NULL);
    const char *other_files[] = {"repo.json", other, NULL};
    make_repo("beta-tool", other_files);
    serve(203, "beta", "tool", "beta-tool", NULL);
    expect_exit(naula("sync", "--root", root, NULL), 1, "our own repo with a mistake in its homes");
    expect_output("copy-linked", 0, "our repo is never taken for a copy");
    expect_output("home-unaccepted", 1, "the write the file asks for in beta is refused");
    expect_path(root, "tool", 1, "its link is kept");
}

static void sync_notes_an_empty_repo_as_unadopted(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char empty[1024];
    make_orgs(alpha, beta_app, gamma);
    path_in(empty, "alpha-empty");
    make_folder(empty);
    git(empty, "init", "--quiet", "-b", "main", NULL);
    serve(104, "alpha", "empty", "alpha-empty", NULL);
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:101"), 0, "an empty repo in a held account");
    expect_output("note unadopted", 1, "the empty repo is a note");
    expect_output("repos-unread", 0, "never a refusal");
    expect_path(root, "tool", 1, "the rest is laid out");
}

static void check_counts_an_unheard_home_as_unverifiable(void) {
    start_case();
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("host", files);
    serve(921, "alpha", "app", "host", NULL);
    char host[1024];
    path_in(host, "host");
    here.environment[0] = "NAULA_FETCH_TIME_LIMIT_MS=1";
    expect_exit(naula("check", "--home", "forge:921", "--repo", host, NULL), 1,
                "a place whose history cannot be read in time");
    expect_output("error naming-unverifiable", 1, "the org of a place that was not heard fails closed");
    expect_output("name-unverifiable", 1, "the warning");
    expect_output("name-taken", 0, "never taken for unheard");
}

static void sync_takes_the_lock_before_cloning(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char tool[1024];
    char tool_root[65];
    char checkout[128];
    char path[1200];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    path_in(tool, "alpha-tool");
    root_commit(tool, tool_root);
    checkout_of(tool_root, checkout, NULL);
    snprintf(path, sizeof path, "%s/%s", root, checkout);
    remove_folder(path);
    char lock[1100];
    char holder[32];
    snprintf(lock, sizeof lock, "%s/.naula-journal/lock", root);
    snprintf(holder, sizeof holder, "%lu\n", disk_process_id());
    write_text(lock, holder);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a root another naula holds");
    expect_output("root-locked", 1, "the lock");
    CHECK(!exists(path));
    remove_file(lock);
}

/**
 * Our tool lists a second home in zeta, whose repo of the same id does not list it back, so the tool is disowned; a
 * self-listing fork of the tool's id, `fork_name`, sits in alpha, which the root holds.
 */
static void make_tool_disowned_by_zeta(const char *tool_name);

static void make_tool_disowned_beside_a_fork(const char *tool_name, const char *fork_name) {
    char tool[1024];
    char fork[1024];
    char url[1100];
    path_in(tool, "alpha-tool");
    path_in(fork, "alpha-fork");
    snprintf(url, sizeof url, "file://%s", tool);
    git(NULL, "clone", "--quiet", url, fork, NULL);
    char fork_file[TEXT_SIZE];
    app_file(fork_file, fork_name, "alpha", NULL);
    commit_file("alpha-fork", "repo.json", fork_file);
    serve(103, "alpha", fork_name, "alpha-fork", NULL);
    make_tool_disowned_by_zeta(tool_name);
}

/** Our tool lists a second home in zeta, whose repo of the same id and name does not list it back. */
static void make_tool_disowned_by_zeta(const char *tool_name) {
    char tool[1024];
    char zeta[1024];
    char url[1100];
    path_in(tool, "alpha-tool");
    path_in(zeta, "zeta-tool");
    snprintf(url, sizeof url, "file://%s", tool);
    git(NULL, "clone", "--quiet", url, zeta, NULL);
    char zeta_file[TEXT_SIZE];
    app_file(zeta_file, tool_name, "zeta", NULL);
    commit_file("zeta-tool", "repo.json", zeta_file);
    serve(901, "zeta", tool_name, "zeta-tool", NULL);
    char tool_file[TEXT_SIZE];
    snprintf(tool_file, sizeof tool_file,
             "{\"format\":4,\"name\":\"%s\",\"importName\":\"%s\",\"topics\":[\"tools\"],\"homes\":[{\"provider\":"
             "\"forge\",\"account\":\"alpha\"},{\"provider\":\"forge\",\"account\":\"zeta\"}]}\n",
             tool_name, tool_name);
    commit_file("alpha-tool", "repo.json", tool_file);
}

static void expect_tool_left_as_it_was(const char *root, const char *before_target, const char *label) {
    char link[1100];
    char *target = NULL;
    unsigned long error = 0;
    snprintf(link, sizeof link, "%s/tool", root);
    expect_path(root, "tool", 1, label);
    if (disk_link_target(link, &target, &error) == NAULA_OK) {
        check_text(target, before_target, label);
        naula_memory_release(target);
    }
    expect_absent(root, "evil", "the fork gets no link");
}

static void tool_link_target(const char *root, char *target_out, size_t capacity) {
    char link[1100];
    char *target = NULL;
    unsigned long error = 0;
    snprintf(link, sizeof link, "%s/tool", root);
    target_out[0] = '\0';
    if (disk_link_target(link, &target, &error) == NAULA_OK) {
        snprintf(target_out, capacity, "%s", target);
        naula_memory_release(target);
    }
}

static void sync_keeps_a_linked_copys_checkout_from_a_fork_of_its_id(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char before[1100];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    tool_link_target(root, before, sizeof before);
    make_tool_disowned_beside_a_fork("tool", "evil");
    expect_exit(naula("sync", "--root", root, NULL), 1, "our linked repo beside a fork of its id");
    expect_output("id-contested", 1, "the fork may not take the checkout naula linked");
    expect_tool_left_as_it_was(root, before, "the tool keeps its link and checkout");
}

/** A repo no run can place would otherwise ask for the same acceptance in every run, and for the root's first one too. */
static void an_acceptance_is_recorded_though_another_repo_is_refused(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    make_tool_disowned_beside_a_fork("tool", "evil");
    commit_file("alpha-docs", "OTHER.md", "other rules\n");
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
                "\"rules\":\"OTHER.md\",\"projects\":{\"tools\":\"Programs.\"}}}\n");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync beside the fork");
    expect_output("org-change-pending", 1, "alpha's other rules wait");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", NULL), 1, "they are accepted, the fork is not");
    expect_output("id-contested", 1, "the fork is still named");
    expect_exit(naula("sync", "--root", root, NULL), 1, "the sync after it");
    expect_output("id-contested", 1, "names the fork again");
    expect_output("org-change-pending", 0, "and asks for no acceptance again");
}

static void sync_refuses_a_fork_taking_a_checkout_naula_linked(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char before[1100];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    tool_link_target(root, before, sizeof before);
    make_tool_disowned_beside_a_fork("renamed", "evil");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a fork of our id beside our renamed copy");
    expect_output("id-contested", 1, "the fork may not take the checkout naula linked");
    expect_output("copy-linked", 0, "a link is never matched by its id alone");
    expect_tool_left_as_it_was(root, before, "the tool keeps its link and checkout");
}

static void sync_refuses_an_empty_repo_naula_linked(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char empty[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    path_in(empty, "alpha-tool-emptied");
    make_folder(empty);
    git(empty, "init", "--quiet", "-b", "main", NULL);
    for (size_t index = 0; index < here.repo_count; index++) {
        if (here.repos[index].number == 102) {
            snprintf(here.repos[index].path, sizeof here.repos[index].path, "%s", empty);
        }
    }
    expect_exit(naula("sync", "--root", root, NULL), 1, "our linked repo emptied on its host");
    expect_output("empty-linked", 1, "the empty repo naula linked refuses");
    expect_output("note unadopted", 0, "never a note");
    expect_path(root, "tool", 1, "its link is kept");
}

static void release_keeps_an_edited_one_line_rules_file(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char rules[1100];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    snprintf(rules, sizeof rules, "%s/beta/CLAUDE.md", root);
    write_text(rules, "@docs/MY-OWN-RULES.md\n");
    expect_exit(naula("release", "beta", "--root", root, NULL), 0, "release beta");
    expect_output("rules-file-edited", 1, "the edited import is named");
    expect_path(root, "beta/CLAUDE.md", 0, "the edited import stays");
}

/** beta, held beside alpha, holds a self-listing fork of alpha's tool under the tool's own name and topic. */
static void make_fork_of_our_name_in_beta(const char *root) {
    char tool[1024];
    char fork[1024];
    char url[1100];
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    path_in(tool, "alpha-tool");
    path_in(fork, "beta-tool");
    snprintf(url, sizeof url, "file://%s", tool);
    git(NULL, "clone", "--quiet", url, fork, NULL);
    char fork_file[TEXT_SIZE];
    app_file(fork_file, "tool", "beta", ",\"topics\":[\"tools\"]");
    commit_file("beta-tool", "repo.json", fork_file);
    serve(203, "beta", "tool", "beta-tool", NULL);
}

static void expect_checkout_where_it_was(const char *root, const char *label) {
    char tool[1024];
    char tool_root[65];
    char checkout[128];
    path_in(tool, "alpha-tool");
    root_commit(tool, tool_root);
    checkout_of(tool_root, checkout, NULL);
    expect_path(root, checkout, 0, label);
}

static void sync_refuses_a_fork_of_our_name_in_another_held_account(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char before[1100];
    char after[1100];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    tool_link_target(root, before, sizeof before);
    make_fork_of_our_name_in_beta(root);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a fork of our name and id in another held account");
    expect_output("id-contested", 1, "the contested id refuses");
    expect_output("unlink ", 0, "no link is removed");
    tool_link_target(root, after, sizeof after);
    check_text(after, before, "the tool keeps its link");
    expect_checkout_where_it_was(root, "the tool keeps its checkout");
}

static void sync_moves_nothing_when_our_repo_beside_a_fork_of_its_name_is_made_a_copy(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char before[1100];
    char after[1100];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    tool_link_target(root, before, sizeof before);
    make_fork_of_our_name_in_beta(root);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a fork of our name and id in another held account");
    make_tool_disowned_by_zeta("tool");
    expect_exit(naula("sync", "--root", root, NULL), 1, "our repo beside the fork");
    expect_output("id-contested", 1, "the contested id refuses");
    expect_output("move ", 0, "nothing moves");
    expect_output("unlink ", 0, "no link is removed");
    tool_link_target(root, after, sizeof after);
    check_text(after, before, "the tool keeps its link");
    expect_checkout_where_it_was(root, "the tool keeps its checkout");
}

static void expect_tool_held(const char *root, const char *before, const char *label) {
    char after[1100];
    expect_exit(naula("sync", "--root", root, NULL), 1, label);
    expect_output("id-contested", 1, "the contested id is named");
    expect_output("repos-unread", 0, "the rest of the root is read");
    expect_output("unlink ", 0, "no link is removed");
    tool_link_target(root, after, sizeof after);
    check_text(after, before, "the tool keeps its link");
    expect_checkout_where_it_was(root, "the tool keeps its checkout");
}

/**
 * The live proof's C (records/2026-12-04-naula-live-proof.md, finding 2): a second repo of alpha serving the tool's
 * history. The tool's version renames it, so a run that laid it out would move its link: sync holds the tool's id
 * alone, its link and checkout as they are, and lays out the rest of the root in the same run.
 */
static void sync_holds_an_id_two_repos_of_one_account_serve_and_lays_out_the_rest(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char before[1100];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    tool_link_target(root, before, sizeof before);
    char renamed[TEXT_SIZE];
    app_file(renamed, "tool-two", "alpha", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", renamed);
    bare_clone("alpha-tool", "alpha-tool-copy.git");
    serve(103, "alpha", "tool-copy", "alpha-tool-copy.git", NULL);
    char widget[TEXT_SIZE];
    app_file(widget, "widget", "alpha", ",\"topics\":[\"tools\"]");
    const char *files[] = {"repo.json", widget, NULL};
    make_repo("alpha-widget", files);
    serve(104, "alpha", "widget", "alpha-widget", NULL);
    expect_tool_held(root, before, "a second repo of alpha serving the tool's id");
    expect_path(root, "widget", 1, "the rest of the root is laid out in that run");
    expect_absent(root, "tool-two", "the held tool is never relinked by its new name");
    expect_tool_held(root, before, "a second sync while the id stays contested");
    expect_absent(root, "tool-two", "still not relinked");
}

static void delete_on_the_forge(unsigned number) {
    for (size_t index = 0; index < here.repo_count; index++) {
        if (here.repos[index].number == number) {
            memmove(&here.repos[index], &here.repos[index + 1], (here.repo_count - index - 1) * sizeof here.repos[0]);
            here.repo_count--;
            return;
        }
    }
}

/**
 * The live proof's last sync (records/2026-12-04-naula-live-proof.md): a repo deleted on its host leaves a checkout
 * that may hold the only copy of its work. It is kept and noted every run, and no run fails for it.
 */
/** A root holding alpha whose tool was then deleted on the forge; `checkout` is the tool's checkout below the root. */
static void delete_the_laid_out_tool(char *root, char *checkout) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char tool[1024];
    char tool_root[65];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    path_in(tool, "alpha-tool");
    root_commit(tool, tool_root);
    checkout_of(tool_root, checkout, NULL);
    delete_on_the_forge(102);
}

static void sync_keeps_the_checkout_of_a_deleted_repo_and_passes(void) {
    start_case();
    char root[1024];
    char checkout[128];
    delete_the_laid_out_tool(root, checkout);
    here.environment[0] = FIXTURE_CREDENTIAL;
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 0, run == 0 ? "a sync after the tool was deleted" : "again");
        expect_output("note orphaned-checkout", 1, "the kept checkout is noted");
        expect_output("if the repo was deleted on purpose, the folder is yours to keep", 1, "the note names the fix");
        expect_output("no-home-found", 0, "never a refusal");
        expect_path(root, checkout, 0, "the checkout is kept");
    }
}

/**
 * A 404 is also what a token that lost access answers (the review of 17h): a missing repo whose account was listed with
 * no credential is never called deleted, and one whose account could not be listed stays the failure it was.
 */
static void sync_fails_for_a_missing_repo_its_account_does_not_confirm_gone(void) {
    start_case();
    char root[1024];
    char checkout[128];
    delete_the_laid_out_tool(root, checkout);
    here.environment[0] = NO_CREDENTIAL;
    expect_exit(naula("sync", "--root", root, NULL), 0, "no credential lists the account");
    expect_output("note repo-may-be-hidden:", 1, "the repo may only be hidden");
    expect_output("orphaned-checkout", 0, "never called deleted");
    here.environment[0] = FIXTURE_CREDENTIAL;
    here.environment[1] = "NAULA_TEST_LIST_FAILS_AT=1";
    expect_exit(naula("sync", "--root", root, NULL), 1, "the account's listing fails");
    expect_output("no-home-found", 1, "the failure it was");
    expect_output("orphaned-checkout", 0, "never called deleted");
    expect_path(root, checkout, 0, "the checkout is kept");
}

static void make_alpha_placed_by_transfer(char *root);
static size_t count_text(const char *text, const char *wanted);
static void make_alpha_and_beta(char alpha[65]);

static void hint_folder(char *out, size_t capacity) {
    snprintf(out, capacity, "%s/cache/homes", here.folder);
}

/** The home hint naula keeps for the id `hex` in `out`, empty when it keeps none. */
static void read_hint_of(const char *hex, char *out, size_t capacity) {
    char folder[1100];
    hint_folder(folder, sizeof folder);
    out[0] = '\0';
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (disk_names(folder, &names, &count, &error) != NAULA_OK) {
        return;
    }
    for (size_t index = 0; index < count; index++) {
        if (strncmp(names[index], hex, strlen(hex)) == 0) {
            char path[1400];
            snprintf(path, sizeof path, "%s/%s", folder, names[index]);
            read_text(path, out, capacity);
        }
    }
    disk_names_release(names, count);
}

static void forget_hints_of(const char *hex) {
    char folder[1100];
    hint_folder(folder, sizeof folder);
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (disk_names(folder, &names, &count, &error) != NAULA_OK) {
        return;
    }
    for (size_t index = 0; index < count; index++) {
        if (strncmp(names[index], hex, strlen(hex)) == 0) {
            char path[1400];
            snprintf(path, sizeof path, "%s/%s", folder, names[index]);
            remove(path);
        }
    }
    disk_names_release(names, count);
}

/**
 * The checkout of the repo at fixture `folder`, below the folder of `org` unless that is NULL, replaced by a plain
 * clone made before naula: no naula remote, no naula-at and no home hint. `hex` receives the repo's id.
 */
static void place_a_pre_naula_checkout(const char *root, const char *folder, const char *org, char hex[65]) {
    char source[1024];
    char checkout[128];
    char path[1200];
    char url[1100];
    path_in(source, folder);
    root_commit(source, hex);
    checkout_of(hex, checkout, org);
    snprintf(path, sizeof path, "%s/%s", root, checkout);
    remove_folder(path);
    forget_hints_of(hex);
    forge_url(folder, url);
    git(NULL, "clone", "--quiet", url, path, NULL);
}

/**
 * An adopted file states no homes where its org's placements derive them (spec 8.2.1), so a checkout cloned before
 * naula finds its serving home under the account the root's held org places it in.
 */
static void sync_finds_the_serving_home_of_a_pre_naula_checkout_whose_file_states_no_homes(void) {
    start_case();
    char root[1024];
    char tool[65];
    char hint[TEXT_SIZE];
    char before[sizeof here.log];
    make_alpha_placed_by_transfer(root);
    place_a_pre_naula_checkout(root, "alpha-tool", NULL, tool);
    snprintf(before, sizeof before, "%s", here.log);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync of a pre-naula checkout");
    expect_output("no-home-found", 0, "the held account serving the tool is found");
    check_text(here.log, before, "nothing is written");
    read_hint_of(tool, hint, sizeof hint);
    expect_text(hint, "\"account\":\"alpha\",\"number\":102", 1, "the tool is served from forge:102");
}

/**
 * alpha holds forge accounts alpha and alpha2, its declaring repo homed in both, alpha2 first and the root's `at`; its
 * repos state no homes, so the first placement, alpha, is where they live. The tool is served at forge:102 in alpha.
 */
static void make_alpha_in_two_accounts(char *root) {
    const char *docs = "{\"format\":4,\"name\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha2\"},"
                       "{\"provider\":\"forge\",\"account\":\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":["
                       "{\"provider\":\"forge\",\"account\":\"alpha\"},{\"provider\":\"forge\",\"account\":\"alpha2\"}]}}\n";
    const char *docs_files[] = {"repo.json", docs, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha2", "docs", "alpha-docs", NULL);
    bare_clone("alpha-docs", "alpha-docs-one.git");
    serve(100, "alpha", "docs", "alpha-docs-one.git", NULL);
    const char *tool_files[] = {"repo.json", "{\"format\":4,\"name\":\"tool\"}\n", NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    init_root(root);
}

/** Two held accounts serving the id of a file that states no homes leave nothing to choose by: nothing is written. */
static void sync_refuses_a_pre_naula_checkout_two_held_accounts_serve(void) {
    start_case();
    char root[1024];
    char tool[65];
    char before[sizeof here.log];
    make_alpha_in_two_accounts(root);
    bare_clone("alpha-tool", "alpha-tool-two.git");
    serve(112, "alpha2", "tool", "alpha-tool-two.git", NULL);
    place_a_pre_naula_checkout(root, "alpha-tool", NULL, tool);
    snprintf(before, sizeof before, "%s", here.log);
    expect_exit(naula("sync", "--root", root, NULL), 1, "the tool's id served in alpha2 and alpha");
    expect_output("id-contested", 1, "the two places are refused");
    expect_output("under accounts of the root's orgs", 1, "the checkout's run refuses them");
    expect_output("forge:112", 1, "the copy's place is named");
    expect_output("forge:102", 1, "the tool's place is named");
    check_text(here.log, before, "nothing is written");
}

/** A held account that is not where the org places the repo never serves it. */
static void sync_refuses_a_pre_naula_checkout_served_outside_its_placement(void) {
    start_case();
    char root[1024];
    char tool[65];
    char before[sizeof here.log];
    make_alpha_in_two_accounts(root);
    snprintf(served(102)->account, sizeof served(102)->account, "%s", "alpha2");
    place_a_pre_naula_checkout(root, "alpha-tool", NULL, tool);
    snprintf(before, sizeof before, "%s", here.log);
    expect_exit(naula("sync", "--root", root, NULL), 1, "the tool served only in alpha2");
    expect_output("serving-misplaced", 1, "alpha2 is not where alpha places the tool");
    check_text(here.log, before, "nothing is written");
}

/**
 * The repo is unique only once every account has answered: an account that cannot be heard may hold another repo of
 * the id, so the run refuses until it answers, and then finds the held account that serves it.
 */
static void sync_finds_a_pre_naula_checkout_only_once_every_account_answers(void) {
    start_case();
    char root[1024];
    char tool[65];
    char hint[TEXT_SIZE];
    char before[sizeof here.log];
    make_alpha_in_two_accounts(root);
    place_a_pre_naula_checkout(root, "alpha-tool", NULL, tool);
    snprintf(before, sizeof before, "%s", here.log);
    here.environment[0] = "NAULA_TEST_FIND_TIMES_OUT_FOR=alpha2/tool";
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync while alpha2 cannot be heard");
    expect_output("home-unheard", 1, "the unheard account is named");
    check_text(here.log, before, "nothing is written");
    here.environment[0] = NULL;
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once every account answers");
    read_hint_of(tool, hint, sizeof hint);
    expect_text(hint, "\"account\":\"alpha\",\"number\":102", 1, "the tool is served from forge:102");
}

/** Sub-org beta's tool, stating no homes, in beta's own account, which no run accepted, laid out in a root. */
static void make_beta_tool(char *root) {
    char alpha[65];
    make_alpha_and_beta(alpha);
    const char *tool_files[] = {"repo.json", "{\"format\":4,\"name\":\"tool\",\"topics\":[\"tools\"]}\n", NULL};
    make_repo("beta-tool", tool_files);
    serve(202, "beta", "tool", "beta-tool", NULL);
    init_root(root);
}

/**
 * A non-fork copy of sub-org beta's tool in alpha's account carries its id too. beta's own account is not held, as no
 * run accepted it, yet it names the account; serving from the copy would write to it, so the run refuses both and
 * writes nothing.
 */
static void sync_refuses_a_pre_naula_checkout_whose_copy_sits_in_the_parent_orgs_account(void) {
    start_case();
    char root[1024];
    char tool[65];
    char before[sizeof here.log];
    make_beta_tool(root);
    bare_clone("beta-tool", "alpha-tool-copy.git");
    serve(102, "alpha", "tool", "alpha-tool-copy.git", NULL);
    place_a_pre_naula_checkout(root, "beta-tool", "beta", tool);
    snprintf(before, sizeof before, "%s", here.log);
    expect_exit(naula("sync", "--root", root, NULL), 1, "the tool's id served in alpha and beta");
    expect_output("id-contested", 1, "the copy and the tool are refused");
    expect_output("under accounts of the root's orgs", 1, "the checkout's run refuses them too");
    check_text(here.log, before, "nothing is written to the copy or the tool");
}

/** While the account holding the tool cannot be heard, the copy in alpha is the only repo found, and never serves. */
static void sync_refuses_a_pre_naula_checkout_whose_placement_is_unheard(void) {
    start_case();
    char root[1024];
    char tool[65];
    char before[sizeof here.log];
    make_beta_tool(root);
    bare_clone("beta-tool", "alpha-tool-copy.git");
    serve(102, "alpha", "tool", "alpha-tool-copy.git", NULL);
    place_a_pre_naula_checkout(root, "beta-tool", "beta", tool);
    snprintf(before, sizeof before, "%s", here.log);
    here.environment[0] = "NAULA_TEST_FIND_TIMES_OUT_FOR=beta/tool";
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync while beta cannot be heard");
    expect_output("home-unheard", 1, "beta is named as unheard");
    check_text(here.log, before, "nothing is written to the copy");
}

/** One repo nobody can read leaves open which org holds its account; that is no account the root does not hold. */
static void sync_never_calls_an_org_it_could_not_read_unheld(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    const char *plain[] = {"repo.json", "{\"format\":4,\"name\":\"plain\",\"topics\":[\"tools\"]}\n", NULL};
    make_repo("alpha-plain", plain);
    serve(108, "alpha", "plain", "alpha-plain", NULL);
    init_root(root);
    const char *broken[] = {"repo.json", "{\"format\":4,\n", NULL};
    make_repo("alpha-broken", broken);
    serve(109, "alpha", "broken", "alpha-broken", NULL);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync beside a repo nobody can read");
    expect_output("no org of this root holds the account", 0, "the root holds it");
    expect_output("of the account alpha that serves", 1, "what could not be read");
}

/** An account the root's orgs name but no run accepted never serves, even as the only one holding the repo. */
static void sync_refuses_to_serve_a_pre_naula_checkout_from_an_unaccepted_account(void) {
    start_case();
    char root[1024];
    char tool[65];
    char before[sizeof here.log];
    make_beta_tool(root);
    place_a_pre_naula_checkout(root, "beta-tool", "beta", tool);
    snprintf(before, sizeof before, "%s", here.log);
    expect_exit(naula("sync", "--root", root, NULL), 1, "the tool served only in beta's unaccepted account");
    expect_output("serving-unaccepted", 1, "beta's account is not accepted");
    expect_output("--accept-home forge:beta", 1, "the fix names the acceptance");
    check_text(here.log, before, "nothing is written");
}

static void sync_serves_a_pre_naula_checkout_from_an_account_accepted_for_the_run(void) {
    start_case();
    char root[1024];
    char tool[65];
    char hint[TEXT_SIZE];
    make_beta_tool(root);
    place_a_pre_naula_checkout(root, "beta-tool", "beta", tool);
    naula("sync", "--root", root, "--accept-home", "forge:beta", NULL);
    expect_output("serving-unaccepted", 0, "beta's account is accepted for this run");
    expect_output("no-home-found", 0, "the tool is found");
    read_hint_of(tool, hint, sizeof hint);
    expect_text(hint, "\"account\":\"beta\",\"number\":202", 1, "the tool is served from forge:202");
    CHECK(log_holds("topics 202 1") == 1);
}

/** A repo no account of the root's orgs serves is refused naming the accounts searched. */
static void sync_names_the_accounts_searched_for_a_pre_naula_checkout_found_nowhere(void) {
    start_case();
    char root[1024];
    char tool[65];
    make_alpha_placed_by_transfer(root);
    snprintf(served(102)->account, sizeof served(102)->account, "%s", "gamma");
    place_a_pre_naula_checkout(root, "alpha-tool", NULL, tool);
    expect_exit(naula("sync", "--root", root, NULL), 1, "the tool served only in an account no org names");
    expect_output("no-home-found", 1, "the tool is found nowhere");
    expect_output("searched: forge:alpha", 1, "the searched account is named");
}

/** `app` of alpha, mirrored as a bare clone in account `mirror`, laid out in a root that holds alpha. */
static void make_app_with_mirror(char *root) {
    make_alpha_docs(NULL);
    char file[TEXT_SIZE];
    homes_file(file, "app", "alpha", "mirror", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    bare_clone("app", "app-mirror.git");
    serve(501, "alpha", "app", "app", NULL);
    serve(502, "mirror", "app", "app-mirror.git", NULL);
    init_root(root);
}

static void sync_converges_after_a_home_refused_the_rename(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    make_app_with_mirror(root);
    homes_file(file, "app2", "alpha", "mirror", NULL);
    commit_file("app", "repo.json", file);
    served(502)->refuse_rename = 1;
    expect_exit(naula("sync", "--root", root, "--accept-home", "forge:mirror", NULL), 1, "a mirror refuses the rename");
    expect_output("rename-refused", 1, "the refusing home is reported");
    check_text(served(501)->name, "app2", "the home is renamed");
    check_text(served(502)->name, "app", "the refusing home keeps its name");
    expect_path(root, "app2", 1, "the link follows the true version");
    served(502)->refuse_rename = 0;
    expect_exit(naula("sync", "--root", root, NULL), 0, "the next sync converges");
    check_text(served(502)->name, "app2", "the mirror is renamed on the retry");
    CHECK(log_holds("rename 501 app2") == 1);
    CHECK(log_holds("rename 502 app2") == 1);
    size_t written = strlen(here.log);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a converged repo");
    CHECK(strlen(here.log) == written);
}

static void file_of_three_homes(char *out, const char *name) {
    snprintf(out, TEXT_SIZE,
             "{\"format\":4,\"name\":\"%s\",\"importName\":\"%s\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
             "{\"provider\":\"forge\",\"account\":\"mirror\"},{\"provider\":\"forge\",\"account\":\"second\"}],"
             "\"topics\":[\"tools\"]}\n",
             name, name);
}

/** `app` of alpha with the mirrors 502 and 503, each home as its file wants it. */
static void make_app_with_two_mirrors(char *root) {
    make_alpha_docs(NULL);
    char file[TEXT_SIZE];
    file_of_three_homes(file, "app");
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    bare_clone("app", "app-mirror.git");
    bare_clone("app", "app-second.git");
    serve(501, "alpha", "app", "app", "\"tools\"");
    serve(502, "mirror", "app", "app-mirror.git", "\"tools\"");
    serve(503, "second", "app", "app-second.git", "\"tools\"");
    init_root(root);
}

static int sync_every_home(const char *root) {
    return naula("sync", "--root", root, "--accept-home", "forge:mirror", "--accept-home", "forge:second", NULL);
}

/** Syncs while somebody changes a repo by hand, `change` as the forge's `NAULA_TEST_FORGE_CHANGED_AFTER` takes it. */
static int sync_while(const char *root, const char *change) {
    static char variable[1200];
    snprintf(variable, sizeof variable, "NAULA_TEST_FORGE_CHANGED_AFTER=%s", change);
    here.environment[0] = variable;
    sync_every_home(root);
    here.environment[0] = NULL;
    return here.last.exit_code;
}

/** Syncs while somebody moves `moving` to a stranger once the last read of the plan is answered. */
static void sync_while_a_home_moves(const char *root, unsigned moving) {
    char change[100];
    snprintf(change, sizeof change, "read_metadata 503 1 %u account stranger", moving);
    sync_while(root, change);
    expect_exit(here.last.exit_code, 1, "a sync while a home moves");
    CHECK(count_text(here.last.output, "warning home-moved: ") >= 1);
    check_text(served(moving)->account, "stranger", "it moved");
}

static void expect_only_the_moved_home_was_left_out(void) {
    CHECK(count_text(here.last.output, "warning home-moved: ") == 1);
    expect_output("forge:502 was in account mirror", 1, "the home is named");
}

static void a_home_that_moved_after_the_plan_takes_no_push(void) {
    start_case();
    char root[1024];
    char before[65];
    char after[65];
    make_app_with_two_mirrors(root);
    commit_file("app", "newer.txt", "newer\n");
    revision(served(502)->path, "refs/heads/main", before);
    sync_while_a_home_moves(root, 502);
    revision(served(502)->path, "refs/heads/main", after);
    check_text(after, before, "the stranger's repo takes nothing");
    expect_same_branch(served(501)->path, served(503)->path, 1, "the other mirror caught up");
    expect_only_the_moved_home_was_left_out();
}

static void a_home_that_moved_after_the_plan_takes_no_rename(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    make_app_with_two_mirrors(root);
    file_of_three_homes(file, "app2");
    commit_file("app", "repo.json", file);
    sync_while_a_home_moves(root, 502);
    check_text(served(502)->name, "app", "the stranger's repo keeps its name");
    CHECK(log_holds("rename 501 app2") == 1 && log_holds("rename 503 app2") == 1);
    expect_same_branch(served(501)->path, served(502)->path, 0, "and takes no push after it");
    expect_only_the_moved_home_was_left_out();
}

static void a_home_that_moved_after_the_plan_takes_no_settings(void) {
    start_case();
    char root[1024];
    make_app_with_two_mirrors(root);
    for (unsigned number = 501; number <= 503; number++) {
        snprintf(served(number)->topics, sizeof served(number)->topics, "\"old\"");
    }
    sync_while_a_home_moves(root, 502);
    CHECK(log_holds("topics 502 1") == 0);
    CHECK(log_holds("topics 501 1") == 1 && log_holds("topics 503 1") == 1);
    expect_only_the_moved_home_was_left_out();
}

/** The branches a push sends come from the serving home, so one a stranger holds by now gives none of them. */
static void a_serving_home_that_moved_after_the_plan_gives_no_branches(void) {
    start_case();
    char root[1024];
    make_app_with_two_mirrors(root);
    commit_file("app", "newer.txt", "newer\n");
    sync_while_a_home_moves(root, 501);
    expect_same_branch(served(501)->path, served(502)->path, 0, "the first mirror takes nothing");
    expect_same_branch(served(501)->path, served(503)->path, 0, "nor does the second");
    expect_output("forge:501 was in account alpha", 1, "the serving home is named");
}

/** alpha's tool, whose file places it in beta, an account the root holds. */
static void make_tool_bound_for_beta(char *root) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    app_file(file, "tool", "beta", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
}

static void a_home_that_moved_after_the_plan_is_not_transferred(void) {
    start_case();
    char root[1024];
    make_tool_bound_for_beta(root);
    expect_exit(sync_while(root, "read_metadata 102 1 102 account stranger"), 1, "a sync while the tool moves");
    expect_output("warning home-moved: forge:102 was in account alpha", 1, "the tool is named");
    CHECK(log_holds("transfer 102 beta") == 0 && log_holds("topics 102 1") == 0);
    check_text(served(102)->account, "stranger", "the stranger keeps it");
}

static void a_home_somebody_moved_where_the_file_wants_it_is_taken_by_the_next_sync(void) {
    start_case();
    char root[1024];
    make_tool_bound_for_beta(root);
    expect_exit(sync_while(root, "read_metadata 102 1 102 account beta"), 1, "a sync while somebody moves the tool to beta");
    expect_output("warning home-moved: forge:102 was in account alpha", 1, "the tool is named");
    expect_text(here.last.error, "run naula sync again if", 1, "the fix covers it");
    expect_exit(naula("sync", "--root", root, NULL), 0, "the next sync");
    CHECK(log_holds("transfer 102 beta") == 0 && log_holds("topics 102 1") == 1);
}

static void a_home_whose_host_still_shows_the_account_it_left_takes_its_settings(void) {
    start_case();
    char root[1024];
    make_tool_bound_for_beta(root);
    snprintf(served(102)->facts, sizeof served(102)->facts, "\"old_account_shown_for\":1,");
    expect_exit(sync_every_home(root), 0, "a sync whose host shows the transfer late");
    CHECK(log_holds("transfer 102 beta") == 1 && log_holds("topics 102 1") == 1);
}

/** `app` of alpha, whose file names a mirror nobody made yet. */
static void make_app_wanting_a_mirror(char *root) {
    char file[TEXT_SIZE];
    make_alpha_docs(NULL);
    homes_file(file, "app", "alpha", "mirror", ",\"topics\":[\"tools\"]");
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(501, "alpha", "app", "app", "\"tools\"");
    init_root(root);
}

static void expect_the_mirror_made_by_the_next_sync(const char *root) {
    CHECK(log_holds("create 900 mirror/app") == 0);
    snprintf(served(501)->account, sizeof served(501)->account, "alpha");
    expect_exit(sync_every_home(root), 0, "the next sync");
    CHECK(log_holds("create 900 mirror/app") == 1);
    if (find_served(900) != NULL) {
        expect_same_branch(served(501)->path, served(900)->path, 1, "the new mirror holds the branches");
    }
}

static void no_mirror_is_made_while_the_serving_home_is_elsewhere(void) {
    start_case();
    char root[1024];
    make_app_wanting_a_mirror(root);
    expect_exit(sync_while(root, "read_metadata 501 1 501 account stranger"), 1, "a sync while the serving home moves");
    expect_output("warning home-moved: forge:501 was in account alpha", 1, "the serving home is named");
    expect_the_mirror_made_by_the_next_sync(root);
}

static void no_mirror_is_made_while_the_serving_home_is_silent(void) {
    start_case();
    char root[1024];
    make_app_wanting_a_mirror(root);
    expect_exit(sync_while(root, "read_metadata 501 1 501 timed_out true"), 1, "a sync while the serving home is silent");
    expect_output("warning home-unheard: ", 1, "the silence is said");
    expect_the_mirror_made_by_the_next_sync(root);
}

/** `app` with its two mirrors, renamed in its file once a sync cloned a checkout that knows the old name alone. */
static void make_app_renamed_in_its_file(char *root) {
    char file[TEXT_SIZE];
    make_app_with_two_mirrors(root);
    expect_exit(sync_every_home(root), 0, "the first sync");
    file_of_three_homes(file, "app2");
    commit_file("app", "repo.json", file);
}

static void expect_the_next_sync_converges(const char *root) {
    expect_exit(sync_every_home(root), 0, "the next sync");
    for (unsigned number = 501; number <= 503; number++) {
        check_text(served(number)->name, "app2", "the home has the new name");
        expect_same_branch(served(501)->path, served(number)->path, 1, "and the branches");
    }
    size_t written = strlen(here.log);
    expect_exit(sync_every_home(root), 0, "a converged repo");
    CHECK(strlen(here.log) == written);
}

static void a_serving_home_left_out_after_its_rename_is_found_again(void) {
    start_case();
    char root[1024];
    make_app_renamed_in_its_file(root);
    snprintf(served(501)->topics, sizeof served(501)->topics, "\"old\"");
    expect_exit(sync_while(root, "lookup 503 2 501 account stranger"), 1, "a sync while the renamed home moves");
    CHECK(log_holds("rename 501 app2") == 1);
    expect_output("warning home-moved: forge:501 was in account alpha", 1, "the serving home is named");
    snprintf(served(501)->account, sizeof served(501)->account, "alpha");
    expect_the_next_sync_converges(root);
}

/** Gives the serving home a new address once `times` lookups of it are answered; the old one holds `foreign` too. */
static int sync_while_the_serving_home_gets_a_new_address(const char *root, unsigned times) {
    char change[1200];
    char moved[1024];
    bare_clone("app", "app-moved.git");
    git(served(501)->path, "update-ref", "refs/heads/foreign", "refs/heads/main", NULL);
    path_in(moved, "app-moved.git");
    snprintf(change, sizeof change, "lookup 501 %u 501 path %s", times, moved);
    return sync_while(root, change);
}

static void refs_of(const char *repository, char *out, size_t capacity);

static void expect_nothing_foreign_in_the_mirrors(void) {
    for (unsigned number = 502; number <= 503; number++) {
        static char refs[TEXT_SIZE];
        refs_of(served(number)->path, refs, sizeof refs);
        expect_text(refs, "refs/heads/foreign", 0, "no mirror holds a branch of the repo at the old address");
    }
}

static void branches_come_from_the_address_the_serving_home_has_now(void) {
    start_case();
    char root[1024];
    make_app_renamed_in_its_file(root);
    expect_exit(sync_while_the_serving_home_gets_a_new_address(root, 2), 0, "a sync while the address changes");
    expect_nothing_foreign_in_the_mirrors();
    expect_the_next_sync_converges(root);
}

static void branches_fetched_while_the_address_changed_are_sent_nowhere(void) {
    start_case();
    char root[1024];
    make_app_renamed_in_its_file(root);
    expect_exit(sync_while_the_serving_home_gets_a_new_address(root, 3), 1, "a sync while the address changes");
    expect_output("warning home-moved: forge:501 got another address", 1, "the serving home is named");
    expect_nothing_foreign_in_the_mirrors();
    expect_the_next_sync_converges(root);
}

/** Clones the bare repo `bare` into `work`, commits `name` holding `text` there and pushes it back. */
static void extend_bare(const char *bare, const char *work, const char *name, const char *text) {
    char bare_path[1024];
    char work_path[1024];
    char path[1100];
    path_in(bare_path, bare);
    path_in(work_path, work);
    git(NULL, "clone", "--quiet", bare_path, work_path, NULL);
    snprintf(path, sizeof path, "%s/%s", work_path, name);
    write_text(path, text);
    git(work_path, "add", "-A", NULL);
    git(work_path, "commit", "--quiet", "-m", name, NULL);
    git(work_path, "push", "--quiet", "origin", "HEAD:main", NULL);
}

/** The mirror took a version alpha has not: sync brings every host to that true version and pushes it to alpha. */
static void sync_reconciles_from_the_true_tip_and_catches_up_stale_homes(void) {
    start_case();
    char root[1024];
    char app[1024];
    char file[TEXT_SIZE];
    make_app_with_mirror(root);
    path_in(app, "app");
    git(app, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
    homes_file(file, "app", "alpha", "mirror", ",\"topics\":[\"tools\"]");
    extend_bare("app-mirror.git", "mirror-work", "repo.json", file);
    expect_exit(naula("sync", "--root", root, "--accept-home", "forge:mirror", NULL), 0, "a sync after the mirror moved on");
    CHECK(log_holds("topics 501 1") == 1);
    expect_same_branch(app, served(502)->path, 1, "alpha caught up to the true tip");
    expect_path(root, "app", 1, "the link follows the true version");
}

/** Each home took a commit the other lacks while the other was down: resolve stops at their base and names the merge. */
static void two_homes_extended_while_each_was_down_diverge_and_resolve_prints_the_merge(void) {
    start_case();
    char root[1024];
    char app[1024];
    char app_root[65];
    char before[65];
    char id[80];
    make_app_with_mirror(root);
    path_in(app, "app");
    root_commit(app, app_root);
    revision(app, "refs/heads/main", before);
    commit_file("app", "alpha.txt", "while the mirror was down\n");
    extend_bare("app-mirror.git", "mirror-work", "mirror.txt", "while alpha was down\n");
    snprintf(id, sizeof id, "git:%s", app_root);
    expect_exit(naula("resolve", id, "--at", "forge:501", NULL), 0, "two homes extended apart");
    expect_output("homes-diverged", 1, "both homes are named");
    expect_output("merge", 1, "the merge to make is printed");
    expect_output(before, 1, "the true tip stays at their base");
}

/** `naula resolve --json` names the true tip as `tip`, where trust started as `start`, and marks each home `admitted`. */
static void resolve_prints_tip_and_admitted_as_json(void) {
    start_case();
    char root[1024];
    char app[1024];
    char app_root[65];
    char tip[65];
    char id[80];
    char wanted[120];
    make_app_with_mirror(root);
    path_in(app, "app");
    root_commit(app, app_root);
    revision(app, "refs/heads/main", tip);
    snprintf(id, sizeof id, "git:%s", app_root);
    expect_exit(naula("resolve", id, "--at", "forge:501", "--json", NULL), 0, "resolve as json");
    snprintf(wanted, sizeof wanted, "\"tip\":\"%s\"", tip);
    expect_output(wanted, 1, "the true tip under tip");
    expect_output("\"admitted\":true", 1, "each admitted home");
    expect_output("\"primary\"", 0, "no primary");
    expect_output("\"start\":\"record\"", 1, "the app's at was resolved before, so trust starts at its record");
    expect_exit(naula("resolve", id, "--at", "forge:502", NULL), 0, "resolve from the mirror alone");
    expect_output("start first-contact", 1, "no record of the mirror's at, and none it grew from");
    expect_exit(naula("resolve", id, "--at", "forge:501", "--at", "forge:502", NULL), 0, "resolve from both");
    expect_output("start lineage", 1, "an at that grew from the app's record starts at its lineage");
}

/**
 * The live proof's finding 4 (records/2026-12-04-naula-live-proof.md): a repo that merged a second root is a home of
 * its first-parent root's id alone, at first contact too (spec 5.3).
 */
static void first_contact_takes_the_id_as_the_first_parent_root(void) {
    start_case();
    char file[TEXT_SIZE];
    char roots[1024];
    char merged[1024];
    char own_root[65];
    char merged_root[65];
    char id[80];
    homes_file(file, "roots", "alpha", NULL, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("roots", files);
    path_in(roots, "roots");
    root_commit(roots, own_root);
    const char *other[] = {"other.txt", "a history merged in\n", NULL};
    make_repo("merged", other);
    path_in(merged, "merged");
    root_commit(merged, merged_root);
    git(roots, "fetch", "--quiet", merged, "main", NULL);
    git(roots, "merge", "--quiet", "--allow-unrelated-histories", "-m", "merge a second root", "FETCH_HEAD", NULL);
    serve(601, "alpha", "roots", "roots", NULL);
    snprintf(id, sizeof id, "git:%s", merged_root);
    expect_exit(naula("resolve", id, "--at", "forge:601", NULL), 1, "the id of the history merged in");
    expect_output("not-in-history", 1, "a home whose first-parent root differs is no home of that id");
    snprintf(id, sizeof id, "git:%s", own_root);
    expect_exit(naula("resolve", id, "--at", "forge:601", NULL), 0, "the repo's own id");
    expect_output("admitted", 1, "its home is admitted");
}

static void rename_is_refused_before_push_when_a_home_has_the_name(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    char other[TEXT_SIZE];
    make_app_with_mirror(root);
    app_file(other, "taken", "mirror", NULL);
    const char *other_files[] = {"repo.json", other, "other.txt", "another repo\n", NULL};
    make_repo("other", other_files);
    serve(503, "mirror", "taken", "other", NULL);
    homes_file(file, "taken", "alpha", "mirror", NULL);
    commit_file("app", "repo.json", file);
    expect_exit(naula("sync", "--root", root, "--accept-home", "forge:mirror", NULL), 1, "a home holds the new name");
    expect_output("name-taken", 1, "the taken name");
    CHECK(log_holds("rename 501 taken") == 0);
    CHECK(log_holds("rename 502 taken") == 0);
    check_text(served(501)->name, "app", "nothing is renamed");
}

static void rename_is_refused_for_a_reusable_workflow_repo(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    make_alpha_docs(NULL);
    homes_file(file, "workflows", "alpha", NULL, NULL);
    const char *files[] = {"repo.json", file, ".github/workflows/check.yml",
                           "on:\n  workflow_call:\n    inputs: {}\njobs: {}\n", NULL};
    make_repo("workflows", files);
    serve(501, "alpha", "workflows", "workflows", NULL);
    init_root(root);
    homes_file(file, "shared-workflows", "alpha", NULL, NULL);
    commit_file("workflows", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a reusable workflow repo is renamed");
    expect_output("literal-consumers", 1, "why the rename is refused");
    expect_output(".github/workflows/check.yml", 1, "the workflow is named");
    CHECK(log_holds("rename 501 shared-workflows") == 0);
}

/**
 * naula's own shape end to end: `legacy` in alpha was on format 1, and the version adopting format 2 names only beta,
 * where it has no repo yet. Resolve notes `move-pending`, sync clones it and then transfers it, and resolve then
 * admits it under beta.
 */
static void a_repo_adopting_and_moving_in_one_version_resolves_and_transfers(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    const char *old_files[] = {"repo.json", "{\"format\":1,\"importName\":\"legacy\"}\n", NULL};
    make_repo("alpha-legacy", old_files);
    serve(150, "alpha", "legacy", "alpha-legacy", NULL);
    char file[TEXT_SIZE];
    app_file(file, "legacy", "beta", NULL);
    commit_file("alpha-legacy", "repo.json", file);
    char legacy[1024];
    char legacy_root[65];
    char id[80];
    path_in(legacy, "alpha-legacy");
    root_commit(legacy, legacy_root);
    snprintf(id, sizeof id, "git:%s", legacy_root);
    expect_exit(naula("resolve", id, "--at", "forge:150", NULL), 0, "the adopting version resolves");
    expect_output("move-pending", 1, "the home it moves from stays admitted");
    expect_exit(naula("sync", "--root", root, "--accept-home", "forge:beta", NULL), 0, "the first sync clones it");
    expect_exit(naula("sync", "--root", root, "--accept-home", "forge:beta", NULL), 0, "the next sync moves it");
    expect_output("transfer forge:150 from alpha to beta", 1, "the transfer");
    check_text(served(150)->account, "beta", "the host holds it under beta");
    expect_exit(naula("resolve", id, "--at", "forge:150", NULL), 0, "resolved after the move");
    expect_output("move-pending", 0, "the move has landed");
}

static void transfer_moves_the_checkout_only_across_orgs(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char tool_root[65];
    char before[128];
    char after[128];
    char docs[128];
    char tool[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    path_in(tool, "alpha-tool");
    root_commit(tool, tool_root);
    checkout_of(tool_root, before, NULL);
    checkout_of(tool_root, after, "beta");
    checkout_of(alpha, docs, NULL);
    expect_path(root, before, 0, "the tool's checkout in alpha");
    char file[TEXT_SIZE];
    app_file(file, "tool", "beta", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 0, "the tool moves to beta");
    expect_output("transfer forge:102 from alpha to beta", 1, "the home is transferred");
    check_text(served(102)->account, "beta", "the host holds it under beta");
    expect_path(root, after, 0, "the checkout moved into beta's repos");
    expect_absent(root, before, "the checkout left alpha's repos");
    expect_path(root, "beta/tool", 1, "the link under beta");
    expect_path(root, docs, 0, "alpha's docs stay where they were");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a second sync");
    expect_output("move ", 0, "a second sync moves nothing");
    CHECK(log_holds("transfer 102 beta") == 1);
}

static int starts_with_a_write(const char *line, size_t length) {
    static const char *const verbs[] = {"rename ", "transfer ", "create ", "push ", "metadata ", "clone ",
                                        "folder ",  "file ",     "link ",   "move ", "unlink ",   "remove "};
    for (size_t index = 0; index < sizeof verbs / sizeof verbs[0]; index++) {
        size_t verb = strlen(verbs[index]);
        if (length >= verb && strncmp(line, verbs[index], verb) == 0) {
            return 1;
        }
    }
    return 0;
}

/** The writes the last run said, one per line: a dry run's `would` lines without it, else every line naming a write. */
static void writes_said(int dry, char *out, size_t capacity) {
    size_t used = 0;
    out[0] = '\0';
    for (const char *line = here.last.output; line != NULL && *line != '\0';) {
        size_t length = strcspn(line, "\r\n");
        const char *write = dry && length > 6 && strncmp(line, "would ", 6) == 0 ? line + 6 : dry ? NULL : line;
        size_t write_length = write == NULL ? 0 : length - (size_t)(write - line);
        if (write != NULL && starts_with_a_write(write, write_length) && used + write_length + 2 < capacity) {
            memcpy(out + used, write, write_length);
            used += write_length;
            out[used++] = '\n';
            out[used] = '\0';
        }
        line += length;
        line += strspn(line, "\r\n");
    }
}

/** The names in `root`'s folder `below`, one per line, in the order the disk lists them. */
static void names_in(const char *root, const char *below, char *out, size_t capacity) {
    char folder[1300];
    snprintf(folder, sizeof folder, "%s/%s", root, below);
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    size_t used = 0;
    out[0] = 0;
    if (disk_names(folder, &names, &count, &error) != NAULA_OK) {
        return;
    }
    for (size_t index = 0; index < count && used + strlen(names[index]) + 2 < capacity; index++) {
        used += (size_t)snprintf(out + used, capacity - used, "%s\n", names[index]);
    }
    disk_names_release(names, count);
}

static void refs_of(const char *repository, char *out, size_t capacity) {
    const char *arguments[] = {"git", "-C", repository, "for-each-ref", NULL};
    naula_run_result result;
    out[0] = '\0';
    if (run_in(NULL, arguments, NULL, &result)) {
        snprintf(out, capacity, "%s", result.output == NULL ? "" : result.output);
        naula_run_result_release(&result);
    }
}

/**
 * The tool moves from alpha to beta: a dry run sends no write to the host and changes nothing on the disk, and says
 * exactly the writes the real run then makes, in its order; a dry run of the laid-out root then says none.
 */
static void sync_dry_run_writes_nothing_and_says_what_the_real_run_does(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char tool_root[65];
    char before[128];
    char after[128];
    char tool[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    path_in(tool, "alpha-tool");
    root_commit(tool, tool_root);
    checkout_of(tool_root, before, NULL);
    checkout_of(tool_root, after, "beta");
    char file[TEXT_SIZE];
    app_file(file, "tool", "beta", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    char checkout[1300];
    snprintf(checkout, sizeof checkout, "%s/%s", root, before);
    char links[1300];
    snprintf(links, sizeof links, "%s/.naula-journal/links.json", root);
    static char refs_before[TEXT_SIZE];
    static char refs_after[TEXT_SIZE];
    static char links_before[TEXT_SIZE];
    static char links_after[TEXT_SIZE];
    static char log_before[TEXT_SIZE * 2];
    git(checkout, "update-ref", "refs/naula-reconcile/heads/kept", "HEAD", NULL);
    refs_of(checkout, refs_before, sizeof refs_before);
    read_text(links, links_before, sizeof links_before);
    read_forge();
    snprintf(log_before, sizeof log_before, "%s", here.log);
    char leftover[1200];
    snprintf(leftover, sizeof leftover, "%s/cache/rehearsals/999999999-20260101T000000Z/identities/left.json",
             here.folder);
    write_text(leftover, "not a record\n");
    char unknown[1200];
    snprintf(unknown, sizeof unknown, "%s/cache/rehearsals/mine/work.txt", here.folder);
    write_text(unknown, "none of naula's\n");
    char lock[1300];
    snprintf(lock, sizeof lock, "%s/.naula-journal/lock", root);
    write_text(lock, "999999999\n");
    static char journals_before[TEXT_SIZE];
    static char journals_after[TEXT_SIZE];
    names_in(root, ".naula-journal", journals_before, sizeof journals_before);

    expect_exit(naula("sync", "--root", root, "--dry-run", NULL), 0, "the dry run takes no lock, even a stale one");
    static char planned[TEXT_SIZE];
    writes_said(1, planned, sizeof planned);
    expect_text(planned, "transfer forge:102 from alpha to beta", 1, "the dry run says the transfer");
    read_forge();
    check_text(here.log, log_before, "the dry run sent the host no write");
    check_text(served(102)->account, "alpha", "the host still holds it under alpha");
    expect_path(root, before, 0, "the checkout stays in alpha's repos");
    expect_absent(root, after, "no checkout in beta's repos");
    expect_absent(root, "beta/tool", "no link under beta");
    refs_of(checkout, refs_after, sizeof refs_after);
    check_text(refs_after, refs_before, "the checkout's refs are as they were");
    read_text(links, links_after, sizeof links_after);
    check_text(links_after, links_before, "the link record is as it was");
    names_in(root, ".naula-journal", journals_after, sizeof journals_after);
    check_text(journals_after, journals_before, "the dry run wrote no journal");
    remove(lock);
    char rehearsals[1100];
    snprintf(rehearsals, sizeof rehearsals, "%s/cache/rehearsals", here.folder);
    char **left = NULL;
    size_t left_count = 0;
    unsigned long error = 0;
    if (exists(rehearsals) && disk_names(rehearsals, &left, &left_count, &error) == NAULA_OK) {
        CHECK(left_count == 1 && exists(unknown));
        disk_names_release(left, left_count);
    }

    expect_exit(naula("sync", "--root", root, NULL), 0, "the real run");
    static char made[TEXT_SIZE];
    writes_said(0, made, sizeof made);
    check_text(made, planned, "the real run makes exactly the writes the dry run said");
    expect_path(root, after, 0, "the checkout moved into beta's repos");

    expect_exit(naula("sync", "--root", root, "--dry-run", NULL), 0, "a dry run of the laid-out root");
    writes_said(1, planned, sizeof planned);
    check_text(planned, "", "nothing is left to do");
}

/** The forge keeps no description: the run claims no metadata write and says the member was not kept. */
static void sync_says_the_metadata_members_the_host_took(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    make_alpha_docs(NULL);
    homes_file(file, "app", "alpha", NULL, ",\"description\":\"An app.\",\"topics\":[\"tools\"]");
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(501, "alpha", "app", "app", NULL);
    init_root(root);
    naula("sync", "--root", root, NULL);
    naula("sync", "--root", root, NULL);
    expect_output("metadata forge:501", 0, "no write the host did not take");
    expect_output("does not keep description", 1, "the member it did not take");
}

static void planned_move_creates_the_new_home_and_pushes_every_ref(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    char app[1024];
    make_alpha_docs(NULL);
    homes_file(file, "app", "alpha", NULL, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    git(app, "branch", "feature", NULL);
    git(app, "tag", "v1", NULL);
    serve(501, "alpha", "app", "app", NULL);
    init_root(root);
    homes_file(file, "app", "fresh", "alpha", NULL);
    commit_file("app", "repo.json", file);
    naula("sync", "--root", root, NULL);
    expect_output("home-unaccepted", 1, "an account no held org owns waits for acceptance");
    CHECK(find_served(900) == NULL);
    naula("sync", "--root", root, "--accept-home", "forge:fresh", NULL);
    expect_output("create forge fresh/app", 1, "the new home is created");
    expect_output("note created: forge fresh/app is forge:900", 1, "its number is said");
    const forge_repo *created = find_served(900);
    CHECK(created != NULL);
    if (created != NULL) {
        static const char *const refs[] = {"refs/heads/main", "refs/heads/feature", "refs/tags/v1"};
        for (size_t index = 0; index < 3; index++) {
            char wanted[65];
            char pushed[65];
            revision(app, refs[index], wanted);
            revision(created->path, refs[index], pushed);
            check_text(pushed, wanted, refs[index]);
        }
    }
    naula("sync", "--root", root, "--accept-home", "forge:fresh", NULL);
    CHECK(log_holds("create 900 fresh/app") == 1);
}

static void new_and_sync_push_to_no_address_a_host_redirects_to(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    make_alpha_docs(NULL);
    homes_file(file, "app", "alpha", NULL, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(501, "alpha", "app", "app", NULL);
    init_root(root);
    redirecting_home_start("created-900.git");
    naula("new", "alpha", "widget", "--root", root, NULL);
    redirecting_home_stop("new");
    homes_file(file, "app", "fresh", "alpha", NULL);
    commit_file("app", "repo.json", file);
    redirecting_home_start("created-901.git");
    naula("sync", "--root", root, "--accept-home", "forge:fresh", NULL);
    redirecting_home_stop("sync");
    expect_output("push-failed", 1, "the code sync gives");
}

/** `lib` moved from account old (601, a bare clone) to account new (602); `pushed` 0 leaves old on the first file. */
static void make_moved_lib(int pushed, char *lib) {
    char file[TEXT_SIZE];
    homes_file(file, "lib", pushed ? "new" : "old", pushed ? "old" : NULL, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("lib", files);
    bare_clone("lib", "old.git");
    if (!pushed) {
        homes_file(file, "lib", "new", "old", NULL);
        commit_file("lib", "repo.json", file);
    }
    serve(601, "old", "lib", "old.git", NULL);
    serve(602, "new", "lib", "lib", NULL);
    path_in(lib, "lib");
}

static void retire_refuses_while_a_dependent_lacks_the_new_home(void) {
    start_case();
    char root[1024];
    char lib[1024];
    char lib_root[65];
    char head[65];
    make_alpha_docs(NULL);
    make_moved_lib(1, lib);
    root_commit(lib, lib_root);
    revision(lib, "HEAD", head);
    char dependency[512];
    char file[TEXT_SIZE];
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("601") "],\"commit\":\"%s\"}]",
             lib_root, head);
    app_file(file, "app", "alpha", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(501, "alpha", "app", "app", NULL);
    init_root(root);
    expect_exit(naula("retire", "forge:601", "--repo", lib, "--root", root, NULL), 1, "a dependent lacks the new home");
    expect_output("dependent-lacks-home", 1, "the dependent is named");
    CHECK(log_holds("archive 601") == 0);
    char app_root[65];
    char app[1024];
    char checkout[128];
    char dependent[1300];
    path_in(app, "app");
    root_commit(app, app_root);
    checkout_of(app_root, checkout, NULL);
    snprintf(dependent, sizeof dependent, "%s/%s/repo.json", root, checkout);
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("601") "," AT("602") "],"
             "\"commit\":\"%s\"}]",
             lib_root, head);
    app_file(file, "app", "alpha", dependency);
    write_text(dependent, file);
    expect_exit(naula("retire", "forge:601", "--repo", lib, "--root", root, NULL), 0, "every dependent has the new home");
    CHECK(log_holds("archive 601") == 1);
    CHECK(served(601)->archived);
}

static void retire_refuses_while_the_old_home_times_out(void) {
    start_case();
    char root[1024];
    char lib[1024];
    make_alpha_docs(NULL);
    make_moved_lib(1, lib);
    init_root(root);
    served(601)->timed_out = 1;
    expect_exit(naula("retire", "forge:601", "--repo", lib, "--root", root, NULL), 1, "the old home is slow");
    expect_output("home-unheard", 1, "a slow home is never retired");
    CHECK(log_holds("archive 601") == 0);
    CHECK(!served(601)->archived);
}

static void retire_archives_only_after_the_listing_commit_is_pushed(void) {
    start_case();
    char root[1024];
    char lib[1024];
    char old[1024];
    make_alpha_docs(NULL);
    make_moved_lib(0, lib);
    init_root(root);
    expect_exit(naula("retire", "forge:601", "--repo", lib, "--root", root, NULL), 1, "the listing is not pushed");
    expect_output("listing-not-pushed", 1, "why the old home stays");
    CHECK(log_holds("archive 601") == 0);
    path_in(old, "old.git");
    git(lib, "push", "--quiet", old, "main", NULL);
    expect_exit(naula("retire", "forge:601", "--repo", lib, "--root", root, NULL), 0,
                "the listing is pushed");
    CHECK(log_holds("archive 601") == 1);
    char file[1100];
    char text[TEXT_SIZE];
    snprintf(file, sizeof file, "%s/repo.json", lib);
    read_text(file, text, sizeof text);
    expect_text(text, "\"new\"", 1, "the new home stays stated");
    expect_text(text, "\"old\"", 0, "the retired home is dropped from homes");
    expect_output("commit it", 1, "retire says to commit the file, as add does");
}

/** `lib` of alpha served as 401 with two commits, and `app`, whose format 1 file depends on it twice, cloned locally. */
static void make_format_one_app(const char *extra_members, char *local, char first[65], char second[65]) {
    char lib_file[TEXT_SIZE];
    char lib[1024];
    app_file(lib_file, "lib", "alpha", NULL);
    const char *lib_files[] = {"repo.json", lib_file, NULL};
    make_repo("lib", lib_files);
    commit_file("lib", "second.txt", "second\n");
    serve(401, "alpha", "lib", "lib", NULL);
    path_in(lib, "lib");
    revision(lib, "HEAD~1", first);
    revision(lib, "HEAD", second);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":1,\"importName\":\"app\",\"hosts\":[\"forge:alpha\"],\"dependencies\":["
             "{\"id\":\"forge:401\",\"importName\":\"lib\",\"commit\":\"%s\",\"path\":\"siblings/x/siblings/lib\"},"
             "{\"id\":\"forge:401\",\"importName\":\"lib\",\"commit\":\"%s\"}]%s}\n",
             first, second, extra_members == NULL ? "" : extra_members);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(501, "alpha", "app", "app", NULL);
    char url[1100];
    forge_url("app", url);
    path_in(local, "app-local");
    git(NULL, "clone", "--quiet", url, local, NULL);
}

static void adopt_keeps_paths_and_repeats(void) {
    start_case();
    char local[1024];
    char first[65];
    char second[65];
    char lib_root[65];
    char lib[1024];
    make_format_one_app(NULL, local, first, second);
    path_in(lib, "lib");
    root_commit(lib, lib_root);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "adopt a format 1 file");
    char path[1100];
    char text[TEXT_SIZE * 2];
    char wanted[200];
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, text, sizeof text);
    expect_text(text, "\"format\": 4", 1, "format 3");
    expect_text(text, "\"name\": \"app\"", 1, "the name from the host");
    expect_text(text, "\"provider\": \"forge\"", 1, "the home");
    snprintf(wanted, sizeof wanted, "\"id\": \"git:%s\"", lib_root);
    expect_text(text, wanted, 1, "the dependency's id from its history");
    expect_text(text, "\"forge:401\"", 1, "the dependency's at");
    expect_text(text, "\"path\": \"siblings/x/siblings/lib\"", 1, "the path is kept");
    expect_text(text, first, 1, "the first commit is kept");
    expect_text(text, second, 1, "the repeated dependency is kept");
    const char *at = strstr(text, wanted);
    CHECK(at != NULL && strstr(at + 1, wanted) != NULL);
}

static void adopt_is_idempotent(void) {
    start_case();
    char local[1024];
    char first[65];
    char second[65];
    make_format_one_app(",\"description\":\"An app.\",\"topics\":[\"tools\"]", local, first, second);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "the first adopt");
    char path[1100];
    static char once[TEXT_SIZE * 2];
    static char twice[TEXT_SIZE * 2];
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, once, sizeof once);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "a second adopt");
    expect_output("kept repo.json", 1, "the second run writes nothing");
    read_text(path, twice, sizeof twice);
    check_text(twice, once, "a second run changes no byte");
}

static void adopt_proposes_the_fork_exception_on_a_shared_root(void) {
    start_case();
    const char *shelf_files[] = {"README.md", "shelf data\n", NULL};
    make_repo("shelf", shelf_files);
    char shelf[1024];
    char inventree[1024];
    path_in(shelf, "shelf");
    path_in(inventree, "inventree");
    git(NULL, "clone", "--quiet", shelf, inventree, NULL);
    commit_file("inventree", "own.txt", "the copy's own work\n");
    char own[65];
    revision(inventree, "HEAD", own);
    commit_file("inventree", "repo.json", "{\"format\":1,\"importName\":\"inventree\",\"hosts\":[\"forge:alpha\"]}\n");
    serve(601, "alpha", "shelf", "shelf", NULL);
    serve(602, "alpha", "inventree", "inventree", NULL);
    char url[1100];
    char local[1024];
    forge_url("inventree", url);
    path_in(local, "inventree-local");
    git(NULL, "clone", "--quiet", url, local, NULL);
    char path[1100];
    char text[TEXT_SIZE];
    snprintf(path, sizeof path, "%s/repo.json", local);
    expect_exit(naula("adopt", "--repo", local, NULL), 1, "a root shelf shares");
    expect_output("root-shared", 1, "the shared root");
    expect_output(own, 1, "the proposed fork id");
    read_text(path, text, sizeof text);
    expect_text(text, "\"format\":1", 1, "nothing is written while it is undecided");
    expect_exit(naula("adopt", "--repo", local, "--fork-id", own, NULL), 0, "the fork exception taken");
    char wanted[100];
    snprintf(wanted, sizeof wanted, "\"id\": \"git:%s\"", own);
    read_text(path, text, sizeof text);
    expect_text(text, wanted, 1, "the stated id");
}

/** A format 1 file naming no hosts: the home comes from the remote and the name from that home's host. */
static void adopt_takes_the_home_and_the_name_from_the_remote(void) {
    start_case();
    const char *files[] = {"repo.json", "{\"format\":1,\"importName\":\"solo\"}\n", NULL};
    make_repo("solo", files);
    serve(701, "alpha", "solo", "solo", NULL);
    char url[1100];
    char local[1024];
    forge_url("solo", url);
    path_in(local, "solo-local");
    git(NULL, "clone", "--quiet", url, local, NULL);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "adopt a file naming no hosts");
    char path[1100];
    char text[TEXT_SIZE];
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, text, sizeof text);
    expect_text(text, "\"format\": 4", 1, "format 3");
    expect_text(text, "\"name\": \"solo\"", 1, "the name from the host");
    expect_text(text, "\"account\": \"alpha\"", 1, "the home from the remote");
}

/** The two ssh forms of one home are one home, and the remotes stay as the person wrote them. */
static void adopt_takes_the_home_from_an_ssh_remote(void) {
    static const char first[] = "git@forge.invalid:alpha/solo.git";
    static const char second[] = "ssh://git@forge.invalid:22/alpha/solo";
    start_case();
    const char *files[] = {"repo.json", "{\"format\":1,\"importName\":\"solo\"}\n", NULL};
    make_repo("solo", files);
    serve(701, "alpha", "solo", "solo", NULL);
    char url[1100];
    char local[1024];
    char path[1100];
    char text[TEXT_SIZE];
    forge_url("solo", url);
    path_in(local, "solo-local");
    git(NULL, "clone", "--quiet", url, local, NULL);
    git(local, "remote", "set-url", "origin", first, NULL);
    git(local, "remote", "add", "other", second, NULL);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "adopt a clone made over ssh");
    expect_output("remote-not-a-home", 0, "both remotes name a home");
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, text, sizeof text);
    expect_text(text, "\"name\": \"solo\"", 1, "the name from the host");
    const char *account = strstr(text, "\"account\": \"alpha\"");
    CHECK(account != NULL && strstr(account + 1, "\"account\"") == NULL);
    snprintf(path, sizeof path, "%s/.git/config", local);
    read_text(path, text, sizeof text);
    expect_text(text, first, 1, "the first remote stays");
    expect_text(text, second, 1, "the second remote stays");
}

/** A token in a remote's url is nobody's to read, wherever the remote leads. */
static void adopt_shows_no_credential_of_a_remote(void) {
    start_case();
    const char *files[] = {"repo.json", "{\"format\":1,\"importName\":\"solo\"}\n", NULL};
    make_repo("solo", files);
    serve(701, "alpha", "solo", "solo", NULL);
    char url[1100];
    char local[1024];
    char path[1100];
    char text[TEXT_SIZE];
    forge_url("solo", url);
    path_in(local, "solo-local");
    git(NULL, "clone", "--quiet", url, local, NULL);
    git(local, "remote", "set-url", "origin", "https://me:hunter2@forge.invalid/alpha/solo.git", NULL);
    git(local, "remote", "add", "other", "https://me:hunter2@git.example.org/alpha/solo.git", NULL);
    git(local, "remote", "add", "port", "https://me:hunter2@forge.invalid:8443/alpha/solo.git", NULL);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "adopt a clone whose remotes hold a token");
    expect_output("remote-not-a-home: https://git.example.org/alpha/solo.git: naula knows no host git.example.org", 1,
                  "the remote of no known host");
    expect_output("https://forge.invalid:8443/alpha/solo.git: naula knows the host forge.invalid, but", 1,
                  "the one at another port");
    expect_output("hunter2", 0, "and no token");
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, text, sizeof text);
    expect_text(text, "\"account\": \"alpha\"", 1, "the home from the remote");
    expect_text(text, "hunter2", 0, "and no token");
}

/** A dependency whose home still serves format 1 states no id, so its id is its history's root. */
static void adopt_derives_the_id_of_a_dependency_still_on_format_one(void) {
    start_case();
    const char *lib_files[] = {"repo.json", "{\"format\":1,\"importName\":\"lib\"}\n", NULL};
    make_repo("lib", lib_files);
    serve(401, "alpha", "lib", "lib", NULL);
    char lib[1024];
    char lib_root[65];
    path_in(lib, "lib");
    root_commit(lib, lib_root);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":1,\"importName\":\"app\",\"hosts\":[\"forge:alpha\"],\"dependencies\":["
             "{\"id\":\"forge:401\",\"importName\":\"lib\",\"commit\":\"%s\"}]}\n",
             lib_root);
    const char *app_files[] = {"repo.json", file, NULL};
    make_repo("app", app_files);
    serve(501, "alpha", "app", "app", NULL);
    char url[1100];
    char local[1024];
    forge_url("app", url);
    path_in(local, "app-local");
    git(NULL, "clone", "--quiet", url, local, NULL);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "adopt beside a format 1 dependency");
    char path[1100];
    char text[TEXT_SIZE * 2];
    char wanted[200];
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, text, sizeof text);
    snprintf(wanted, sizeof wanted, "\"id\": \"git:%s\"", lib_root);
    expect_text(text, wanted, 1, "the dependency's id from its history");
}

static void adopt_drops_claims_and_place(void) {
    start_case();
    char local[1024];
    char first[65];
    char second[65];
    make_format_one_app(",\"place\":\"tools/app\",\"claims\":[\"forge:beta\"]", local, first, second);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "adopt drops what format 2 removed");
    char path[1100];
    char text[TEXT_SIZE * 2];
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, text, sizeof text);
    expect_text(text, "\"format\": 4", 1, "format 3");
    expect_text(text, "claims", 0, "claims are dropped");
    expect_text(text, "place", 0, "place is dropped");
}

static void new_creates_every_home_and_the_link(void) {
    start_case();
    char root[1024];
    make_alpha_docs("alphamirror");
    init_root(root);
    expect_exit(naula("new", "alpha", "widget", "--project", "tools", "--root", root, NULL), 0, "a new repo");
    CHECK(log_holds("create 900 alpha/widget") == 1);
    CHECK(log_holds("create 901 alphamirror/widget") == 1);
    CHECK(log_holds("topics 900 1") == 1);
    expect_path(root, "widget", 1, "the new repo's link");
    const forge_repo *first = find_served(900);
    const forge_repo *mirror = find_served(901);
    CHECK(first != NULL && mirror != NULL);
    if (first != NULL && mirror != NULL) {
        CHECK(first->is_private);
        char main_tip[65];
        char development[65];
        char mirrored[65];
        revision(first->path, "refs/heads/main", main_tip);
        revision(first->path, "refs/heads/development", development);
        revision(mirror->path, "refs/heads/development", mirrored);
        CHECK(main_tip[0] != '\0');
        check_text(development, main_tip, "both branches at the first commit");
        check_text(mirrored, main_tip, "the mirror holds it too");
    }
    expect_exit(naula("new", "alpha", "widget", "--root", root, NULL), 1, "the name is taken now");
    expect_output("name-taken", 1, "a second new refuses");
}

/** A root holding alpha, whose org states `visibility` as `visibility`. */
static void make_alpha_of_visibility(const char *visibility, char *root) {
    char file[TEXT_SIZE];
    char org[512];
    snprintf(org, sizeof org,
             ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"RULES.md\",\"visibility\":\"%s\"}",
             visibility);
    homes_file(file, "docs", "alpha", NULL, org);
    const char *files[] = {"repo.json", file, "RULES.md", "alpha rules\n", NULL};
    make_repo("alpha-docs", files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    init_root(root);
}

/**
 * The live proof's finding 0 (records/2026-12-04-naula-live-proof.md): `--private` makes a private repo in a public
 * org, and no option widens a repo past what its org makes it.
 */
static void new_makes_a_private_repo_in_a_public_org_and_nothing_widens(void) {
    start_case();
    char root[1024];
    make_alpha_of_visibility("public", root);
    expect_exit(naula("new", "alpha", "secret", "--private", "--root", root, NULL), 0, "a private repo, public org");
    read_forge();
    const forge_repo *secret = find_served(900);
    CHECK(secret != NULL && secret->is_private);
    expect_exit(naula("new", "alpha", "open", "--public", "--root", root, NULL), 2, "no option widens");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after");
    read_forge();
    secret = find_served(900);
    CHECK(secret != NULL && secret->is_private);
}

/** The org states public and marks `kit` a resource repo: kit is public on main alone, widget public on both. */
static void new_takes_visibility_and_resources_from_the_org(void) {
    start_case();
    char file[TEXT_SIZE];
    homes_file(file, "docs", "alpha", NULL,
               ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
               "\"rules\":\"RULES.md\",\"visibility\":\"public\",\"resources\":[\"kit\"]}");
    const char *files[] = {"repo.json", file, "RULES.md", "alpha rules\n", NULL};
    make_repo("alpha-docs", files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char root[1024];
    init_root(root);
    expect_exit(naula("new", "alpha", "kit", "--root", root, NULL), 0, "a resource repo");
    expect_exit(naula("new", "alpha", "widget", "--root", root, NULL), 0, "a repo developed against");
    read_forge();
    const forge_repo *kit = find_served(900);
    const forge_repo *widget = find_served(901);
    CHECK(kit != NULL && widget != NULL);
    if (kit != NULL && widget != NULL) {
        CHECK(!kit->is_private);
        CHECK(!widget->is_private);
        char tip[65];
        revision(kit->path, "refs/heads/main", tip);
        CHECK(tip[0] != '\0');
        revision(kit->path, "refs/heads/development", tip);
        check_text(tip, "", "a resource repo has no development branch");
        revision(widget->path, "refs/heads/development", tip);
        CHECK(tip[0] != '\0');
    }
}

static void add_writes_id_at_and_commit(void) {
    start_case();
    char lib_file[TEXT_SIZE];
    char lib[1024];
    char lib_root[65];
    char head[65];
    app_file(lib_file, "lib", "alpha", NULL);
    const char *lib_files[] = {"repo.json", lib_file, NULL};
    make_repo("lib", lib_files);
    commit_file("lib", "second.txt", "second\n");
    serve(401, "alpha", "lib", "lib", NULL);
    path_in(lib, "lib");
    root_commit(lib, lib_root);
    revision(lib, "HEAD", head);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    path_in(app, "app");
    expect_exit(naula("add", "forge:401", "--repo", app, NULL), 0, "add a dependency");
    char path[1100];
    char text[TEXT_SIZE];
    char wanted[200];
    snprintf(path, sizeof path, "%s/repo.json", app);
    read_text(path, text, sizeof text);
    snprintf(wanted, sizeof wanted, "\"id\": \"git:%s\"", lib_root);
    expect_text(text, wanted, 1, "the id from its history");
    expect_text(text, "\"forge:401\"", 1, "at from the admitted homes");
    expect_text(text, "\"importName\": \"lib\"", 0, "no import name: the dependency's own file gives it");
    snprintf(wanted, sizeof wanted, "\"commit\": \"%s\"", head);
    expect_text(text, wanted, 1, "the true tip");
    expect_exit(naula("add", "forge:401", "--repo", app, NULL), 1, "a second add");
    expect_output("dependency-present", 1, "the dependency is there already");
}

static void reconcile_refuses_a_home_no_held_org_owns(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    make_alpha_docs(NULL);
    homes_file(file, "app", "alpha", NULL, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(501, "alpha", "app", "app", NULL);
    init_root(root);
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"app\",\"importName\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"},{\"provider\":\"forge\",\"host\":\"elsewhere.example\",\"account\":\"outsider\"}]}\n");
    commit_file("app", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a home in an account no held org owns");
    expect_output("home-unaccepted", 1, "the unaccepted home is refused");
    expect_output("forge@elsewhere.example:outsider", 1, "the home is named as --accept-home takes it");
    CHECK(log_holds("create 900 outsider/app") == 0);
    CHECK(find_served(900) == NULL);
    expect_exit(naula("sync", "--root", root, "--accept-home", "forge@elsewhere.example:outsider", NULL), 0,
                "the home accepted for this run");
    CHECK(log_holds("create 900 outsider/app") == 1);
    const forge_repo *created = find_served(900);
    if (created != NULL) {
        char app[1024];
        char wanted[65];
        char pushed[65];
        path_in(app, "app");
        revision(app, "refs/heads/main", wanted);
        revision(created->path, "refs/heads/main", pushed);
        check_text(pushed, wanted, "the accepted home holds the branch");
    }
}

static void reconcile_creates_in_a_held_account_without_acceptance(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    homes_file(file, "tool", "alpha", "beta", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    naula("sync", "--root", root, NULL);
    expect_output("home-unaccepted", 0, "a held account needs no acceptance");
    CHECK(log_holds("create 900 beta/tool") == 1);
}

static void sync_of_an_org_reconciles_only_its_repos(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    app_file(file, "tool2", "alpha", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    app_file(file, "app2", "beta", NULL);
    commit_file("beta-app", "repo.json", file);
    naula("sync", "beta", "--root", root, NULL);
    CHECK(log_holds("rename 202 app2") == 1);
    CHECK(log_holds("rename 102 tool2") == 0);
    check_text(served(102)->name, "tool", "alpha's repo is left alone");
}

static void adopt_refuses_to_invent_an_org(void) {
    start_case();
    char local[1024];
    char first[65];
    char second[65];
    make_format_one_app(",\"projects\":{\"tools\":\"Programs.\"}", local, first, second);
    expect_exit(naula("adopt", "--repo", local, NULL), 1, "format 1 projects name no org");
    expect_output("org-undeclared", 1, "the org is refused, never invented");
    char path[1100];
    char text[TEXT_SIZE * 2];
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, text, sizeof text);
    expect_text(text, "\"format\":1", 1, "nothing is written");
}

/** Writes `hints` as the hint file of the checkout of `root_hex` whose history listed the homes `anchor` joins. */
static void plant_hints(const char *root_hex, const char *anchor, const char *hints) {
    download_sha256 hash;
    char key[DOWNLOAD_SHA256_HEX_SIZE];
    download_sha256_start(&hash);
    download_sha256_add(&hash, (const uint8_t *)anchor, strlen(anchor));
    download_sha256_hex(&hash, key);
    char homes[1100];
    char name[200];
    snprintf(homes, sizeof homes, "%s/cache/homes", here.folder);
    snprintf(name, sizeof name, "%s-%s.json", root_hex, key);
    make_folder(homes);
    unsigned long error = 0;
    CHECK(disk_file_replace(homes, name, (const uint8_t *)hints, strlen(hints), DISK_FOR_NAULA_FILE, &error) ==
          NAULA_OK);
}

/**
 * A hint naming an account the checkout's own repo.json never listed, as one another checkout of the id (a fork)
 * would leave behind, is never taken as the serving home.
 */
static void sync_never_serves_from_a_hint_the_checkout_never_listed(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    char app[1024];
    char app_root[65];
    make_alpha_docs(NULL);
    homes_file(file, "app", "alpha", NULL, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    root_commit(app, app_root);
    serve(501, "alpha", "app", "app", NULL);
    init_root(root);
    bare_clone("app", "fork.git");
    char fork_file[TEXT_SIZE];
    homes_file(fork_file, "app", "zeta", NULL, ",\"topics\":[\"stolen\"]");
    char fork_work[1024];
    char fork_bare[1024];
    path_in(fork_work, "fork-work");
    path_in(fork_bare, "fork.git");
    git(NULL, "clone", "--quiet", fork_bare, fork_work, NULL);
    commit_file("fork-work", "repo.json", fork_file);
    git(fork_work, "push", "--quiet", "origin", "main", NULL);
    serve(702, "zeta", "app", "fork.git", NULL);
    snprintf(served(501)->name, sizeof served(501)->name, "%s", "renamed-by-hand");
    plant_hints(app_root, "forge@:alpha", "{\"homes\":[{\"provider\":\"forge\",\"account\":\"zeta\",\"number\":702}]}");
    naula("sync", "--root", root, NULL);
    expect_output("serving-unproven", 1, "the fork's hint is not taken");
    CHECK(log_holds("topics 702 1") == 0);
}

/** `app` of alpha with `mallory`, a bare clone of it at forge:502, added to its homes in a later commit. */
static void make_app_mallory_lists(char *root, char *app) {
    char file[TEXT_SIZE];
    make_alpha_docs(NULL);
    homes_file(file, "app", "alpha", NULL, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    serve(501, "alpha", "app", "app", NULL);
    init_root(root);
    bare_clone("app", "mallory.git");
    serve(502, "mallory", "app", "mallory.git", NULL);
    homes_file(file, "app", "alpha", "mallory", NULL);
    commit_file("app", "repo.json", file);
}

/**
 * Someone who can push the working branch lists their own account and pre-creates a repo there holding our root and
 * a repo.json listing the serving home: it receives nothing until a run accepts it, and from then on every push.
 */
static void sync_pushes_into_a_home_outside_the_root_only_once_accepted(void) {
    start_case();
    char root[1024];
    char app[1024];
    make_app_mallory_lists(root, app);
    const char *mallory = served(502)->path;
    expect_exit(naula("sync", "--root", root, NULL), 1, "a home no held org owns");
    expect_output("home-unaccepted", 1, "the unaccepted home is refused");
    expect_output("forge:mallory", 1, "the home is named as --accept-home takes it");
    expect_same_branch(app, mallory, 0, "nothing is pushed to it");
    expect_exit(naula("sync", "--root", root, "--accept-home", "forge:mallory", NULL), 0, "the home accepted");
    expect_same_branch(app, mallory, 1, "the accepted home receives the push");
    commit_file("app", "notes.txt", "more\n");
    expect_exit(naula("sync", "--root", root, NULL), 0, "the acceptance is kept for this checkout");
    expect_same_branch(app, mallory, 1, "the accepted home receives the next push");
}

static void sync_pushes_into_a_held_accounts_home_without_acceptance(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char file[TEXT_SIZE];
    char tool[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    bare_clone("alpha-tool", "beta-tool.git");
    serve(250, "beta", "tool", "beta-tool.git", NULL);
    homes_file(file, "tool", "alpha", "beta", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a held account");
    expect_output("home-unaccepted", 0, "a held account needs no acceptance");
    path_in(tool, "alpha-tool");
    expect_same_branch(tool, served(250)->path, 1, "the held home receives the push");
}

/** A home a sync only found and had nothing to write to is not accepted by that, so a later write waits for one. */
static void sync_never_accepts_a_home_it_only_found(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("clone", "forge:301", "--root", root, NULL), 0, "clone gamma's thing");
    expect_exit(naula("sync", "--root", root, NULL), 0, "nothing to write to gamma");
    app_file(file, "thing", "gamma", ",\"topics\":[\"things\"]");
    commit_file("gamma-thing", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a write to gamma");
    expect_output("home-unaccepted", 1, "the write waits for acceptance");
    CHECK(log_holds("topics 301 1") == 0);
}

/** A transfer moves the repo found under an old account, so that account must be held or accepted as well. */
static void transfer_refuses_a_source_never_accepted(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    bare_clone("alpha-tool", "stranger-tool.git");
    serve(150, "stranger", "tool", "stranger-tool.git", NULL);
    homes_file(file, "tool", "alpha", "stranger", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    homes_file(file, "tool", "alpha", "beta", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a transfer from an account never accepted");
    expect_output("transfer-source-unaccepted", 1, "the source is refused");
    CHECK(log_holds("transfer 150 beta") == 0);
    check_text(served(150)->account, "stranger", "the repo stays where it is");
}

/**
 * A home once listed in the checkout's history and dropped since, never accepted nor held, is not taken as the serving
 * home from a hint, though the history still lists it.
 */
static void sync_never_serves_from_a_dropped_home_never_accepted(void) {
    start_case();
    char root[1024];
    char file[TEXT_SIZE];
    char app[1024];
    char app_root[65];
    make_alpha_docs(NULL);
    homes_file(file, "app", "alpha", NULL, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    root_commit(app, app_root);
    homes_file(file, "app", "alpha", "mallory", NULL);
    commit_file("app", "repo.json", file);
    homes_file(file, "app", "alpha", NULL, NULL);
    commit_file("app", "repo.json", file);
    serve(501, "alpha", "app", "app", NULL);
    init_root(root);
    bare_clone("app", "mallory.git");
    char mallory_file[TEXT_SIZE];
    homes_file(mallory_file, "app", "mallory", "alpha", ",\"topics\":[\"stolen\"]");
    char work[1024];
    char bare[1024];
    path_in(work, "mallory-work");
    path_in(bare, "mallory.git");
    git(NULL, "clone", "--quiet", bare, work, NULL);
    commit_file("mallory-work", "repo.json", mallory_file);
    git(work, "push", "--quiet", "origin", "main", NULL);
    serve(702, "mallory", "app", "mallory.git", NULL);
    snprintf(served(501)->name, sizeof served(501)->name, "%s", "renamed-by-hand");
    plant_hints(app_root, "forge@:alpha\nforge@:mallory",
                "{\"homes\":[{\"provider\":\"forge\",\"account\":\"mallory\",\"number\":702}]}");
    naula("sync", "--root", root, NULL);
    expect_output("serving-unproven", 1, "the dropped home's hint is not taken");
    CHECK(log_holds("topics 702 1") == 0);
    CHECK(log_holds("create 900 alpha/app") == 0);
}

/**
 * A host showing the file's metadata when the run plans and other metadata by the time it writes, on a home no held
 * org owns and no run accepted, is never written to: the write is held to the same gate as every other.
 */
static void sync_writes_metadata_only_into_a_home_the_run_may_write(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("clone", "forge:301", "--root", root, NULL), 0, "clone gamma's thing");
    app_file(file, "thing", "gamma", ",\"topics\":[\"things\"]");
    commit_file("gamma-thing", "repo.json", file);
    snprintf(served(301)->topics, sizeof served(301)->topics, "%s", "\"things\"");
    served(301)->topics_shown_for_reads = 1;
    naula("sync", "--root", root, NULL);
    expect_output("metadata forge:301", 0, "the run sends only what it planned from the host's first answer");
    CHECK(log_holds("topics 301 1") == 0);
}

/** An org's declaring repo `docs` in `account`, served at `number`, holding `account` and `org_extra` in its org. */
static void make_declaring(const char *folder, unsigned number, const char *account, const char *org_extra,
                           char root[65]) {
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"%s\"}],\"org\":{\"name\":\"%s\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"%s\"}]%s}}\n",
             account, account, account, org_extra == NULL ? "" : org_extra);
    const char *files[] = {"repo.json", file, NULL};
    make_repo(folder, files);
    serve(number, account, "docs", folder, NULL);
    char path[1024];
    path_in(path, folder);
    root_commit(path, root);
}

/** The text of a member's repo.json, `memberOf` naming the org declared at `org_root` unless that is NULL. */
static void member_file(char *out, const char *name, const char *import_name, const char *homes,
                        const char *org_root, unsigned org_number, const char *extra) {
    char member_of[256] = "";
    if (org_root != NULL) {
        snprintf(member_of, sizeof member_of, ",\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("%u") "]}}",
                 org_root, org_number, org_number);
    }
    snprintf(out, TEXT_SIZE, "{\"format\":4,\"name\":\"%s\",\"importName\":\"%s\",\"homes\":[%s]%s%s}\n", name,
             import_name, homes, extra == NULL ? "" : extra, member_of);
}

static void forge_home(char *out, size_t capacity, const char *account) {
    snprintf(out, capacity, "{\"provider\":\"forge\",\"account\":\"%s\"}", account);
}

/** A repo at `folder` homed and served at `number` in `account`, a member of the org at `org_root` unless NULL. */
static void make_member(const char *folder, unsigned number, const char *name, const char *import_name,
                        const char *account, const char *org_root, unsigned org_number, const char *extra,
                        char *path) {
    char home[128];
    char file[TEXT_SIZE];
    forge_home(home, sizeof home, account);
    member_file(file, name, import_name, home, org_root, org_number, extra);
    const char *files[] = {"repo.json", file, NULL};
    make_repo(folder, files);
    serve(number, account, name, folder, NULL);
    path_in(path, folder);
}

/** A local clone of the served `folder`, at `local`, with `text` committed as its repo.json and never pushed. */
static void clone_and_change(const char *folder, const char *local, const char *text, char *path) {
    char url[1100];
    forge_url(folder, url);
    path_in(path, local);
    git(NULL, "clone", "--quiet", url, path, NULL);
    commit_file(local, "repo.json", text);
}

/** The org alpha, placing its repos in account alpha alone and holding alpha-extra as a second account. */
static void make_alpha_with_extra_account(char alpha[65]) {
    const char *files[] = {"repo.json",
                           "{\"format\":4,\"name\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
                           "\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"},{\"provider\":\"forge\","
                           "\"account\":\"alpha-extra\"}]}}\n",
                           NULL};
    make_repo("alpha-docs", files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char path[1024];
    path_in(path, "alpha-docs");
    root_commit(path, alpha);
}

static void served_file(const char *folder, unsigned number, const char *account, const char *name, const char *text,
                        char *path) {
    const char *files[] = {"repo.json", text, NULL};
    make_repo(folder, files);
    serve(number, account, name, folder, NULL);
    path_in(path, folder);
}

static void confirms_a_home_derived_from_its_org(void) {
    start_case();
    char alpha[65];
    make_alpha_with_extra_account(alpha);
    char repo[1024];
    served_file("hub", 102, "alpha", "hub",
                "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", repo);
    char local[1024];
    clone_and_change("hub", "local", "{\"format\":4,\"name\":\"hub\"}\n", local);
    expect_exit(naula("check", "--home", "forge:102", "--repo", local, NULL), 0, "homes left to the org");
    expect_output("home-not-placed", 0, "the org found from the host places it there");
    expect_output("homes-underivable", 0, "the homes are derived");
    expect_output("error", 0, "nothing refused");
}

static void refuses_a_derived_home_whose_account_org_does_not_place_it(void) {
    start_case();
    char alpha[65];
    make_alpha_with_extra_account(alpha);
    char text[TEXT_SIZE];
    char repo[1024];
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"spare\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha-extra\"}],"
             "\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}}}\n",
             alpha);
    served_file("spare", 201, "alpha-extra", "spare", text, repo);
    snprintf(text, sizeof text, "{\"format\":4,\"name\":\"spare\",\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":["
             "" AT("101") "]}}}\n", alpha);
    char local[1024];
    clone_and_change("spare", "local", text, local);
    expect_exit(naula("check", "--home", "forge:201", "--repo", local, NULL), 1, "an account the org holds and places nothing in");
    expect_output("error home-not-placed", 1, "the org's placement is account alpha");
    served_file("loose", 301, "zeta", "loose",
                "{\"format\":4,\"name\":\"loose\",\"homes\":[{\"provider\":\"forge\",\"account\":\"zeta\"}]}\n", repo);
    clone_and_change("loose", "loose-local", "{\"format\":4,\"name\":\"loose\"}\n", local);
    expect_exit(naula("check", "--home", "forge:301", "--repo", local, NULL), 1, "an account no org holds");
    expect_output("error homes-underivable", 1, "nothing derives its homes");
}

static void rename_with_a_defaulted_import_name_is_refused_with_the_line(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char repo[1024];
    served_file("hub", 102, "alpha", "hub",
                "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", repo);
    char local[1024];
    clone_and_change("hub", "renamed",
                     "{\"format\":4,\"name\":\"hub-two\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n",
                     local);
    expect_exit(naula("check", "--home", "forge:102", "--repo", local, NULL), 1, "a rename losing its import name");
    expect_output("error import-name-would-change", 1, "the rename is refused");
    expect_output("\"importName\": \"hub\"", 1, "with the line that keeps it");
    clone_and_change("hub", "kept",
                     "{\"format\":4,\"name\":\"hub-two\",\"importName\":\"hub\",\"homes\":[{\"provider\":\"forge\","
                     "\"account\":\"alpha\"}]}\n",
                     local);
    expect_exit(naula("check", "--home", "forge:102", "--repo", local, NULL), 0, "a rename writing the old name");
    expect_output("import-name-would-change", 0, "the import name is kept");
}

static void check_notes_derivable_homes(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char repo[1024];
    served_file("hub", 102, "alpha", "hub",
                "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", repo);
    expect_exit(naula("check", "--home", "forge:102", "--repo", repo, NULL), 0, "homes the org derives");
    expect_output("note homes-derivable", 1, "the homes are noted");
    expect_output("\"homes\": [{\"provider\": \"forge\", \"account\": \"alpha\"}]", 1, "with the lines to delete");
}

static void homes_derivable_is_never_noted_on_a_list_that_drops_a_home(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char repo[1024];
    served_file("hub", 102, "alpha", "hub",
                "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"},{\"provider\":"
                "\"forge\",\"account\":\"beta\"}]}\n",
                repo);
    commit_file("hub", "repo.json",
                "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n");
    expect_exit(naula("check", "--home", "forge:102", "--repo", repo, NULL), 0, "a list that dropped beta");
    expect_output("homes-derivable", 0, "the drop is kept for good");
}

/** lib at 401 in alpha: its first commit names import name `kit`, its tip `kit-two`; `first` is that first commit. */
static void make_renamed_import_lib(char root[65], char first[65]) {
    char lib[1024];
    served_file("lib", 401, "alpha", "lib",
                "{\"format\":4,\"name\":\"lib\",\"importName\":\"kit\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"alpha\"}]}\n",
                lib);
    revision(lib, "HEAD", first);
    root_commit(lib, root);
    commit_file("lib", "repo.json",
                "{\"format\":4,\"name\":\"lib\",\"importName\":\"kit-two\",\"homes\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"}]}\n");
}

static void siblings_reads_import_name_from_the_dependency_at_its_commit(void) {
    start_case();
    char lib_root[65];
    char first[65];
    make_renamed_import_lib(lib_root, first);
    char tool[1024];
    char tool_root[65];
    char tool_head[65];
    served_file("tool", 402, "alpha", "tool",
                "{\"format\":4,\"name\":\"tool\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", tool);
    root_commit(tool, tool_root);
    revision(tool, "HEAD", tool_head);
    char dependencies[1024];
    snprintf(dependencies, sizeof dependencies,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("401") "],\"commit\":\"%s\"},{\"id\":\"git:%s\","
             "\"at\":[" AT("402") "],\"commit\":\"%s\"}]",
             lib_root, first, tool_root, tool_head);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", dependencies);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    char path[1200];
    path_in(app, "app");
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "dependencies naming no import name");
    snprintf(path, sizeof path, "%s/siblings/kit/repo.json", app);
    CHECK(exists(path));
    snprintf(path, sizeof path, "%s/siblings/kit-two", app);
    CHECK(!exists(path));
    snprintf(path, sizeof path, "%s/siblings/tool/repo.json", app);
    CHECK(exists(path));
}

static void an_entry_without_path_for_such_a_pin_is_refused(void) {
    start_case();
    char lib[1024];
    char lib_root[65];
    char first[65];
    served_file("lib", 401, "alpha", "lib", "{\"format\":1,\"importName\":\"lib\"}\n", lib);
    root_commit(lib, lib_root);
    revision(lib, "HEAD", first);
    commit_file("lib", "repo.json",
                "{\"format\":4,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n");
    char dependencies[1024];
    snprintf(dependencies, sizeof dependencies,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("401") "],\"commit\":\"%s\"}]", lib_root, first);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", dependencies);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    char siblings[1100];
    path_in(app, "app");
    snprintf(siblings, sizeof siblings, "%s/siblings", app);
    expect_exit(naula("siblings", "--repo", app, NULL), 1, "a pin made before the dependency adopted");
    expect_output("import-name-unknown", 1, "no import name at that commit");
    CHECK(!exists(siblings));
    snprintf(dependencies, sizeof dependencies,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("401") "],\"commit\":\"%s\","
             "\"path\":\"siblings/lib\"}]",
             lib_root, first);
    app_file(file, "app", "gamma", dependencies);
    commit_file("app", "repo.json", file);
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "the same pin with its path");
}

static void adopt_leaves_out_what_is_derivable(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char local[1024];
    char first[65];
    char second[65];
    make_format_one_app(NULL, local, first, second);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "adopt in an org's account");
    char path[1100];
    char text[TEXT_SIZE * 2];
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, text, sizeof text);
    expect_text(text, "\"name\": \"app\"", 1, "the name");
    expect_text(text, "importName", 0, "an import name equal to the name");
    expect_text(text, "\"homes\"", 0, "the homes the org places it in");
    expect_text(text, "\"path\": \"siblings/x/siblings/lib\"", 1, "a path elsewhere is kept");
    expect_text(text, "\"path\": \"siblings/lib\"", 0, "the default path is left out");
}

static void adopt_writes_path_for_a_pin_whose_file_gives_no_import_name(void) {
    start_case();
    const char *lib_files[] = {"repo.json", "{\"format\":1,\"importName\":\"lib\"}\n", NULL};
    make_repo("lib", lib_files);
    serve(401, "alpha", "lib", "lib", NULL);
    char lib[1024];
    char lib_root[65];
    path_in(lib, "lib");
    root_commit(lib, lib_root);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":1,\"importName\":\"app\",\"hosts\":[\"forge:alpha\"],\"dependencies\":["
             "{\"id\":\"forge:401\",\"importName\":\"lib\",\"commit\":\"%s\"}]}\n",
             lib_root);
    const char *app_files[] = {"repo.json", file, NULL};
    make_repo("app", app_files);
    serve(501, "alpha", "app", "app", NULL);
    char url[1100];
    char local[1024];
    forge_url("app", url);
    path_in(local, "app-local");
    git(NULL, "clone", "--quiet", url, local, NULL);
    expect_exit(naula("adopt", "--repo", local, NULL), 0, "adopt beside a pin made before its dependency adopted");
    char path[1100];
    char text[TEXT_SIZE * 2];
    snprintf(path, sizeof path, "%s/repo.json", local);
    read_text(path, text, sizeof text);
    expect_text(text, "\"path\": \"siblings/lib\"", 1, "the path the format 1 import name gave");
    expect_text(text, "\"importName\": \"lib\"", 0, "no import name in the entry");
}

static void check_enforces_only_the_naming_an_org_states(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"abbreviations\":[\"libs\"]}", alpha);
    char repo[1024];
    make_member("hub", 102, "hub-libs", "hub-libs", "alpha", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "an abbreviation the org states");
    expect_output("error name-abbreviation", 1, "the abbreviation is refused");
    expect_output("\"libs\"", 1, "the word is named");
    expect_output("name-retired", 0, "a retired name the org never stated");
    make_member("other", 103, "Hub_Tool", "hub-tool", "alpha", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 0, "words and capitals the org never stated");
    expect_output("error ", 0, "nothing the org did not state");
}

static void naming_applies_downward_to_a_suborg(void) {
    start_case();
    char alpha[65];
    char gamma[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"naming\":{\"retired\":[\"hub\"]},\"suborgs\":{\"beta\":{\"accounts\":[{\"provider\":\"forge\","
                   "\"account\":\"beta\"}],\"naming\":{\"abbreviations\":[\"libs\"]}},\"gamma\":{\"accounts\":[{"
                   "\"provider\":\"forge\",\"account\":\"gamma\"}]}}",
                   alpha);
    char parent[256];
    snprintf(parent, sizeof parent, ",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}", alpha);
    make_declaring("gamma-docs", 301, "gamma", parent, gamma);
    char repo[1024];
    make_member("beta-hub", 201, "hub-libs", "hub-libs", "beta", alpha, 101, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a sub-org entry's repo");
    expect_output("error name-retired: the naming of alpha", 1, "the parent's naming reaches the sub-org");
    expect_output("error name-abbreviation: the naming of beta", 1, "the sub-org adds its own");
    make_member("alpha-tool", 102, "tool-libs", "tool-libs", "alpha", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 0, "the sub-org's naming never reaches its parent's repos");
    make_member("gamma-hub", 302, "hub-thing", "hub-thing", "gamma", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a sub-org with a declaring repo of its own");
    expect_output("error name-retired: the naming of alpha", 1, "a listing parent's naming reaches it");
}

static void a_parent_that_does_not_list_the_org_imposes_nothing(void) {
    start_case();
    char alpha[65];
    char gamma[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    char parent[256];
    snprintf(parent, sizeof parent, ",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}", alpha);
    make_declaring("gamma-docs", 301, "gamma", parent, gamma);
    char repo[1024];
    make_member("gamma-hub", 302, "hub-thing", "hub-thing", "gamma", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 0, "a parent naming a child it never listed");
    expect_output("note parent-not-listing", 1, "why the parent's naming does not apply");
    expect_output("name-retired", 0, "no policy taken from a parent that never agreed");
}

static void naming_of_an_org_not_holding_the_account_is_refused(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    char repo[1024];
    make_member("mallory", 501, "tool", "tool", "mallory", alpha, 101, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "memberOf an org that does not hold the account");
    expect_output("error member-of-unlisted", 1, "the org does not hold the repo");
}

static void naming_of_an_unheard_org_fails_closed(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    served(101)->timed_out = 1;
    char repo[1024];
    make_member("hub", 102, "hub-thing", "hub-thing", "alpha", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "an org whose declaring repo does not answer");
    expect_output("error naming-unverifiable", 1, "the policy that could not be read fails the check");
}

static void naming_refuses_a_name_another_account_of_the_org_holds(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"naming\":{\"unique\":true},\"suborgs\":{\"beta\":{\"accounts\":[{\"provider\":\"forge\","
                   "\"account\":\"beta\"}]}}",
                   alpha);
    const char *other[] = {"README.md", "another tool\n", NULL};
    make_repo("beta-tool", other);
    serve(202, "beta", "tool", "beta-tool", NULL);
    char repo[1024];
    make_member("alpha-tool", 102, "tool", "tool", "alpha", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a name a sub-org's account already holds");
    expect_output("error name-not-unique", 1, "the name is unique within the org");
}

static void naming_keeps_uniqueness_an_error_in_an_account_the_repo_lists(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"naming\":{\"unique\":true},\"suborgs\":{\"beta\":{\"accounts\":[{\"provider\":\"forge\","
                   "\"account\":\"beta\"}]}}",
                   alpha);
    const char *other[] = {"README.md", "another tool\n", NULL};
    make_repo("beta-tool", other);
    serve(202, "beta", "tool", "beta-tool", NULL);
    served(202)->timed_out = 1;
    char homes[256];
    snprintf(homes, sizeof homes, "{\"provider\":\"forge\",\"account\":\"alpha\"},{\"provider\":\"forge\","
             "\"account\":\"beta\"}");
    char file[TEXT_SIZE];
    member_file(file, "tool", "tool", homes, NULL, 0, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("alpha-tool", files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    char repo[1024];
    path_in(repo, "alpha-tool");
    expect_exit(naula("check", "--repo", repo, NULL), 1, "an unheard name in an org account the repo lists as a home");
    expect_output("error naming-unverifiable", 1, "listing the account downgrades nothing to a warning");
}

static void shared_repo_depending_on_an_application_repo_is_refused(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"projects\":{\"shared\":\"What every application uses.\",\"game\":\"An application.\"},"
                   "\"naming\":{\"shared\":[\"shared\"],\"applications\":[\"game\",\"beta\"]},\"suborgs\":{\"beta\":{"
                   "\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}]}}",
                   alpha);
    char game_file[TEXT_SIZE];
    app_file(game_file, "engine", "alpha", ",\"topics\":[\"game\"]");
    const char *game_files[] = {"repo.json", game_file, NULL};
    make_repo("alpha-engine", game_files);
    serve(103, "alpha", "engine", "alpha-engine", NULL);
    char base_file[TEXT_SIZE];
    app_file(base_file, "base", "alpha", ",\"topics\":[\"shared\"]");
    const char *base_files[] = {"repo.json", base_file, NULL};
    make_repo("alpha-base", base_files);
    serve(104, "alpha", "base", "alpha-base", NULL);
    char beta_file[TEXT_SIZE];
    app_file(beta_file, "client", "beta", NULL);
    const char *beta_files[] = {"repo.json", beta_file, NULL};
    make_repo("beta-client", beta_files);
    serve(201, "beta", "client", "beta-client", NULL);
    char path[1024];
    char engine_root[65];
    char engine_head[65];
    char base_root[65];
    char base_head[65];
    char client_root[65];
    char client_head[65];
    path_in(path, "alpha-engine");
    root_commit(path, engine_root);
    revision(path, "HEAD", engine_head);
    path_in(path, "alpha-base");
    root_commit(path, base_root);
    revision(path, "HEAD", base_head);
    path_in(path, "beta-client");
    root_commit(path, client_root);
    revision(path, "HEAD", client_head);
    char extra[TEXT_SIZE];
    snprintf(extra, sizeof extra,
             ",\"topics\":[\"shared\"],\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("104") "],"
             "\"commit\":\"%s\"}]",
             base_root, base_head);
    char repo[1024];
    make_member("kit", 105, "kit", "kit", "alpha", NULL, 0, extra, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 0, "a shared repo depending on a shared one");
    expect_output("shared-depends-on-application", 0, "nothing refused");
    snprintf(extra, sizeof extra,
             ",\"topics\":[\"shared\"],\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("103") "],"
             "\"commit\":\"%s\"},{\"id\":\"git:%s\",\"at\":[" AT("201") "],"
             "\"commit\":\"%s\"}]",
             engine_root, engine_head, client_root, client_head);
    make_member("toolkit", 106, "toolkit", "toolkit", "alpha", NULL, 0, extra, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a shared repo depending on application repos");
    char named[200];
    snprintf(named, sizeof named, "(git:%s) is in the application game", engine_root);
    expect_output(named, 1, "a repo in an application project");
    snprintf(named, sizeof named, "(git:%s) is in the application beta", client_root);
    expect_output(named, 1, "a repo in an application sub-org");
}

static void an_org_without_naming_gets_the_shape_only(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char repo[1024];
    make_member("hub", 102, "Hub_libs.ctl", "hub-libs.ctl", "alpha", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 0, "an org that states no naming");
    expect_output("error ", 0, "nothing beyond the shape");
    commit_file("hub", "repo.json",
                "{\"format\":4,\"name\":\"a b\",\"importName\":\"a\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"alpha\"}]}\n");
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a name out of shape");
    expect_output("repo-file-invalid", 1, "the shape is the format's");
}

static void a_repo_whose_account_no_org_holds_gets_the_shape_only(void) {
    start_case();
    char repo[1024];
    make_member("tool", 701, "hub-libs", "hub-libs", "delta", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 0, "an account no org holds");
    expect_output("note org-unheld", 1, "why only the shape is checked");
}

static void a_member_of_naming_another_org_cannot_relax_the_accounts_own(void) {
    start_case();
    char alpha[65];
    char mallory[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    make_declaring("mallory-docs", 501, "mallory",
                   ",\"suborgs\":{\"alpha\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}}",
                   mallory);
    char repo[1024];
    make_member("hub", 102, "hub-thing", "hub-thing", "alpha", mallory, 501, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "memberOf another org in an org's declaring account");
    expect_output("error member-of-contested", 1, "the account is contested, which fails the check");
}

static void the_working_tree_cannot_take_a_repo_out_of_its_org(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    char repo[1024];
    make_member("hub", 102, "hub-thing", "hub-thing", "alpha", NULL, 0, NULL, repo);
    char local[1024];
    clone_and_change("hub", "fake-org",
                     "{\"format\":4,\"name\":\"hub-thing\",\"importName\":\"hub-thing\",\"homes\":[{\"provider\":"
                     "\"forge\",\"account\":\"alpha\"}],\"org\":{\"name\":\"fake\",\"accounts\":[{\"provider\":"
                     "\"forge\",\"account\":\"alpha\"}]}}\n",
                     local);
    expect_exit(naula("check", "--repo", local, NULL), 1, "an org declared only in the working tree");
    expect_output("error name-retired: the naming of alpha", 1, "the account's org still applies");
    char member[TEXT_SIZE];
    char home[128];
    forge_home(home, sizeof home, "alpha");
    member_file(member, "hub-tool", "hub-tool", home, alpha, 101, NULL);
    const char *files[] = {"repo.json", member, NULL};
    make_repo("confirmed", files);
    serve(103, "alpha", "hub-tool", "confirmed", NULL);
    char plain[TEXT_SIZE];
    member_file(plain, "hub-tool", "hub-tool", home, NULL, 0, NULL);
    clone_and_change("confirmed", "dropped", plain, local);
    expect_exit(naula("check", "--repo", local, NULL), 1, "a memberOf dropped from the working tree");
    expect_output("error name-retired: the naming of alpha", 1, "dropping memberOf opts nothing out");
}

static void deleting_repo_json_sheds_no_rule(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    char repo[1024];
    make_member("hub", 102, "hub-thing", "hub-thing", "alpha", NULL, 0, NULL, repo);
    char url[1100];
    forge_url("hub", url);
    path_in(repo, "local");
    git(NULL, "clone", "--quiet", url, repo, NULL);
    git(repo, "rm", "--quiet", "repo.json", NULL);
    git(repo, "commit", "--quiet", "-m", "drop the file", NULL);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a repo.json its primary still serves, deleted");
    expect_output("error repo-file-deleted", 1, "deleting the file is refused");
}

static void a_declarer_in_an_account_others_confirm_is_contested(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"naming\":{\"retired\":[\"hub\"]},\"suborgs\":{}", alpha);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"},{\"provider\":\"forge\",\"account\":\"extra\"}],\"naming\":{\"retired\":["
                "\"hub\"]}}}\n");
    char repo[1024];
    make_member("member", 302, "hub-member", "hub-member", "extra", alpha, 101, NULL, repo);
    const char *files[] = {"repo.json",
                           "{\"format\":4,\"name\":\"hub-rogue\",\"importName\":\"hub-rogue\",\"homes\":[{\"provider\":"
                           "\"forge\",\"account\":\"extra\"}],\"org\":{\"name\":\"rogue\",\"accounts\":[{\"provider\":"
                           "\"forge\",\"account\":\"extra\"}]}}\n",
                           NULL};
    make_repo("rogue", files);
    serve(309, "extra", "hub-rogue", "rogue", NULL);
    char rogue[1024];
    path_in(rogue, "rogue");
    expect_exit(naula("check", "--repo", rogue, NULL), 1, "a declarer where others confirm an org");
    expect_output("error member-of-contested", 1, "the declarer is contested");
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a member in the contested account");
    expect_output("error member-of-contested", 1, "every repo of the account is");
}

static void naming_refuses_an_org_nested_past_its_depth(void) {
    start_case();
    char roots[10][65];
    char extra[2048];
    for (unsigned level = 0; level < 10; level++) {
        char account[16];
        char folder[32];
        char suborg[256] = "";
        char parent[256] = "";
        snprintf(account, sizeof account, "l%u", level);
        snprintf(folder, sizeof folder, "l%u-docs", level);
        if (level < 9) {
            snprintf(suborg, sizeof suborg,
                     ",\"suborgs\":{\"l%u\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"l%u\"}]}}",
                     level + 1, level + 1);
        }
        if (level > 0) {
            snprintf(parent, sizeof parent, ",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("%u") "]}", roots[level - 1],
                     600 + level - 1, 600 + level - 1);
        }
        snprintf(extra, sizeof extra, "%s%s%s", level == 0 ? ",\"naming\":{\"retired\":[\"hub\"]}" : "", suborg,
                 parent);
        make_declaring(folder, 600 + level, account, extra, roots[level]);
    }
    char repo[1024];
    make_member("deep", 619, "hub-thing", "hub-thing", "l9", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "an org ten levels deep");
    expect_output("error parent-chain-too-deep", 1, "the depth bound fails closed");
    make_member("shallow", 613, "hub-thing", "hub-thing", "l3", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "an org four levels deep");
    expect_output("error name-retired: the naming of l0", 1, "the top org's naming reaches four levels down");
}

static void naming_refuses_orgs_that_name_each_other_as_parents(void) {
    start_case();
    char alpha[65];
    char beta[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    char extra[1024];
    snprintf(extra, sizeof extra,
             ",\"suborgs\":{\"alpha\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}},"
             "\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}",
             alpha);
    make_declaring("beta-docs", 201, "beta", extra, beta);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("201") "]},"
             "\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],\"naming\":{\"retired\":[\"hub\"]},"
             "\"suborgs\":{\"beta\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}]}}}}\n",
             beta);
    commit_file("alpha-docs", "repo.json", file);
    char repo[1024];
    make_member("hub", 102, "hub-thing", "hub-thing", "alpha", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "two orgs naming each other as parents");
    expect_output("error parent-cycle", 1, "the cycle is refused");
}

static void an_unreadable_repo_file_in_the_account_fails_closed(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    char repo[1024];
    make_member("hub", 102, "hub-thing", "hub-thing", "alpha", NULL, 0, NULL, repo);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"}],\"naming\":{\"retired\":[\"hub\"]},\"futureMember\":1}}\n");
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a declaring repo whose repo.json does not parse");
    expect_output("error naming-unverifiable: the repo.json of docs", 1, "the unreadable repo is named");
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"}],\"naming\":{\"retired\":[\"hub\"]}}}\n");
    served(101)->contents_forbidden = 1;
    expect_exit(naula("check", "--repo", repo, NULL), 1, "a listed repo whose contents are forbidden");
    expect_output("error naming-unverifiable: the repo.json of docs", 1, "forbidden is unreadable, never no file");
}

/** A repo of the account still on format 1 declares no org and confirms none, so the check reads past it. */
static void a_format_one_repo_in_the_account_claims_nothing(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char repo[1024];
    make_member("tool", 102, "alpha-tool", "alpha-tool", "alpha", NULL, 0, NULL, repo);
    const char *old_files[] = {"repo.json", "{\"format\":1,\"importName\":\"old\"}\n", NULL};
    make_repo("alpha-old", old_files);
    serve(103, "alpha", "old", "alpha-old", NULL);
    expect_exit(naula("check", "--repo", repo, NULL), 0, "an account holding a repo on format 1");
    expect_output("naming-unverifiable", 0, "a format 1 file is no unreadable one");
}

static void a_second_declaring_repo_in_the_account_is_refused(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    const char *files[] = {"repo.json",
                           "{\"format\":4,\"name\":\"rogue\",\"importName\":\"rogue\",\"homes\":[{\"provider\":"
                           "\"forge\",\"account\":\"alpha\"}],\"org\":{\"name\":\"rogue\",\"accounts\":[{\"provider\":"
                           "\"forge\",\"account\":\"alpha\"}]}}\n",
                           NULL};
    make_repo("rogue", files);
    serve(109, "alpha", "rogue", "rogue", NULL);
    char repo[1024];
    make_member("tool", 102, "tool", "tool", "alpha", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 1, "two repos declaring an org in one account");
    expect_output("error account-held-twice", 1, "neither declaration is taken");
}

static void a_dependency_outside_the_orgs_is_never_scanned(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"projects\":{\"shared\":\"S.\",\"game\":\"A.\"},\"naming\":{\"shared\":[\"shared\"],"
                   "\"applications\":[\"game\"]}",
                   alpha);
    char lib_file[TEXT_SIZE];
    app_file(lib_file, "lib", "zeta", NULL);
    const char *lib_files[] = {"repo.json", lib_file, NULL};
    make_repo("zeta-lib", lib_files);
    serve(801, "zeta", "lib", "zeta-lib", NULL);
    const char *slow_files[] = {"README.md", "a large third-party account\n", NULL};
    make_repo("zeta-slow", slow_files);
    serve(802, "zeta", "slow", "zeta-slow", NULL);
    served(802)->timed_out = 1;
    char path[1024];
    char lib_root[65];
    char lib_head[65];
    path_in(path, "zeta-lib");
    root_commit(path, lib_root);
    revision(path, "HEAD", lib_head);
    char extra[TEXT_SIZE];
    snprintf(extra, sizeof extra,
             ",\"topics\":[\"shared\"],\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("801") "],"
             "\"commit\":\"%s\"}]",
             lib_root, lib_head);
    char repo[1024];
    make_member("kit", 105, "kit", "kit", "alpha", NULL, 0, extra, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 0, "a shared repo depending on a third party");
    expect_output("naming-unverifiable", 0, "the third party's account is never read");
}

static void a_rename_is_found_under_the_name_it_starts_from(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    char repo[1024];
    make_member("tool", 102, "old-tool", "tool", "alpha", NULL, 0, NULL, repo);
    char file[TEXT_SIZE];
    char home[128];
    forge_home(home, sizeof home, "alpha");
    member_file(file, "new-tool", "tool", home, NULL, 0, NULL);
    char local[1024];
    clone_and_change("tool", "renamed", file, local);
    expect_exit(naula("check", "--repo", local, NULL), 0, "a rename not pushed yet");
    expect_output("naming-unverifiable", 0, "found under the name the change starts from");
}

static const char ZEROS[] = "0000000000000000000000000000000000000000";

/** The served `hub` of alpha at 102, named hub-thing, its homes stated as alpha; `base` is its tip. */
static void make_alpha_hub(const char *org_extra, char alpha[65], char base[65]) {
    make_declaring("alpha-docs", 101, "alpha", org_extra, alpha);
    char repo[1024];
    make_member("hub", 102, "hub-thing", "hub-thing", "alpha", NULL, 0, NULL, repo);
    revision(repo, "HEAD", base);
}

/** A local clone of the served `folder` at `local`, changed by nothing yet. */
static void clone_of(const char *folder, const char *local, char *path) {
    char url[1100];
    forge_url(folder, url);
    path_in(path, local);
    git(NULL, "clone", "--quiet", url, path, NULL);
}

static void homes_two(char *out, size_t capacity, const char *first, const char *second) {
    snprintf(out, capacity, "{\"provider\":\"forge\",\"account\":\"%s\"},{\"provider\":\"forge\",\"account\":\"%s\"}",
             first, second);
}

/**
 * A repo at `folder` named `name`, homed in `account` and the account `wit`, served at `number` and mirrored bare at
 * `number` + 800: a repo with a second home in another account.
 */
static void make_mirrored_member(const char *folder, unsigned number, const char *name, const char *account,
                                 const char *extra, char *path) {
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, account, "wit");
    member_file(file, name, name, homes, NULL, 0, extra);
    const char *files[] = {"repo.json", file, NULL};
    make_repo(folder, files);
    serve(number, account, name, folder, NULL);
    char mirror[128];
    snprintf(mirror, sizeof mirror, "%s-wit.git", folder);
    bare_clone(folder, mirror);
    serve(number + 800, "wit", name, mirror, NULL);
    path_in(path, folder);
}

/** alpha's hub at 102 with its mirror at 902, as make_alpha_hub. */
static void make_mirrored_hub(const char *org_extra, char alpha[65], char base[65]) {
    make_declaring("alpha-docs", 101, "alpha", org_extra, alpha);
    char repo[1024];
    make_mirrored_member("hub", 102, "hub-thing", "alpha", NULL, repo);
    revision(repo, "HEAD", base);
}

static void homes_three(char *out, size_t capacity, const char *first, const char *second, const char *third) {
    snprintf(out, capacity,
             "{\"provider\":\"forge\",\"account\":\"%s\"},{\"provider\":\"forge\",\"account\":\"%s\"},"
             "{\"provider\":\"forge\",\"account\":\"%s\"}",
             first, second, third);
}

/** Commits `count` versions of `folder`'s repo.json that state only url homes, as a flood of history would. */
static void flood_with_url_homes(const char *folder, int count) {
    for (int index = 0; index < count; index++) {
        char homes[200];
        snprintf(homes, sizeof homes, "{\"url\":\"https://git.example.org/a/hub-%d.git\"}", index);
        char file[TEXT_SIZE];
        member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
        commit_file(folder, "repo.json", file);
    }
}

/** A file of `name` that states its own id `id` and the one home in `account`. */
static void stated_id_file(char *out, const char *account, const char *id) {
    char home[128];
    char extra[128];
    forge_home(home, sizeof home, account);
    snprintf(extra, sizeof extra, ",\"id\":\"git:%s\"", id);
    member_file(out, "hub-thing", "hub-thing", home, NULL, 0, extra);
}

static void h1_a_copy_serving_its_own_file_never_decides_the_org(void) {
    start_case();
    char alpha[65];
    char mallory[65];
    char base[65];
    make_alpha_hub(",\"naming\":{\"retired\":[\"hub\"]}", alpha, base);
    make_declaring("mallory-docs", 501, "mallory", NULL, mallory);
    char home[128];
    char file[TEXT_SIZE];
    forge_home(home, sizeof home, "mallory");
    member_file(file, "hub-thing", "hub-thing", home, NULL, 0, NULL);
    char copy[1024];
    clone_and_change("hub", "mallory-copy", file, copy);
    serve(702, "mallory", "hub-thing", "mallory-copy", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", copy, NULL), 1,
                "the copy's change, checked at alpha");
    expect_output("error name-retired: the naming of alpha", 1, "alpha's org applies at alpha");
}

static void h1_a_proposed_home_in_an_unheld_account_is_refused(void) {
    start_case();
    char alpha[65];
    char mallory[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    make_declaring("mallory-docs", 501, "mallory", NULL, mallory);
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "mallory");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    char local[1024];
    clone_and_change("hub", "pr", file, local);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL), 1,
                "a pull request to alpha adding mallory as a home");
    expect_output("error home-unheld: the change proposes forge account mallory", 1, "mallory is not alpha's to add");
}

static void h2_a_move_behind_33_url_only_commits_is_judged_at_its_home(void) {
    start_case();
    char alpha[65];
    char mallory[65];
    char base[65];
    make_alpha_hub(",\"naming\":{\"retired\":[\"hub\"]}", alpha, base);
    make_declaring("mallory-docs", 501, "mallory", NULL, mallory);
    char home[128];
    char file[TEXT_SIZE];
    forge_home(home, sizeof home, "mallory");
    member_file(file, "hub-thing", "hub-thing", home, NULL, 0, NULL);
    char local[1024];
    clone_and_change("hub", "local", file, local);
    flood_with_url_homes("local", 33);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL), 1,
                "a move to mallory behind 33 url-only commits");
    expect_output("error name-retired: the naming of alpha", 1, "judged at the place it was pushed to");
    expect_output("error home-unheld: the change proposes forge account mallory", 1, "the hidden move is still read");
}

static void h3_a_deletion_behind_33_commits_is_refused(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    const char *plain[] = {"README.md", "before adoption\n", NULL};
    make_repo("hub", plain);
    char repo[1024];
    char root[65];
    path_in(repo, "hub");
    revision(repo, "HEAD", root);
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "wit");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    commit_file("hub", "repo.json", file);
    serve(102, "alpha", "hub-thing", "hub", NULL);
    bare_clone("hub", "hub-wit.git");
    serve(902, "wit", "hub-thing", "hub-wit.git", NULL);
    char base[65];
    revision(repo, "HEAD", base);
    char local[1024];
    clone_of("hub", "rewritten", local);
    git(local, "reset", "--quiet", "--hard", root, NULL);
    for (int index = 0; index < 33; index++) {
        char text[64];
        snprintf(text, sizeof text, "commit %d\n", index);
        commit_file("rewritten", "notes.txt", text);
    }
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                1, "a history rewritten from before adoption behind 33 commits");
    expect_output("error repo-file-deleted", 1, "the witnessed true tip's file still binds the rewrite");
    clone_of("hub", "flooded", local);
    flood_with_url_homes("flooded", 33);
    git(local, "rm", "--quiet", "repo.json", NULL);
    git(local, "commit", "--quiet", "-m", "drop the file", NULL);
    expect_exit(naula("check", "--repo", local, NULL), 1, "a deletion behind 33 url-only commits");
    expect_output("error repo-file-deleted", 1, "every ancestor is read, uncapped");
}

static void h4_a_stated_id_at_a_home_of_the_original_is_refused(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_mirrored_hub(NULL, alpha, base);
    char local[1024];
    clone_of("hub", "local", local);
    commit_file("local", "README.md", "the fork's own first commit\n");
    char own[65];
    revision(local, "HEAD", own);
    char homes[256];
    char extra[128];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "wit");
    snprintf(extra, sizeof extra, ",\"id\":\"git:%s\"", own);
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, extra);
    commit_file("local", "repo.json", file);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                1, "a home of the original stating an id");
    expect_output("error id-changed", 1, "a place that served the original may not fork it");
}

static void h4_a_stated_id_inside_the_original_history_is_refused(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    commit_file("hub", "README.md", "the original's second commit\n");
    char repo[1024];
    char middle[65];
    path_in(repo, "hub");
    revision(repo, "HEAD", middle);
    commit_file("hub", "NOTES.md", "the original's third commit\n");
    char file[TEXT_SIZE];
    stated_id_file(file, "mallory", middle);
    char local[1024];
    clone_and_change("hub", "fork", file, local);
    serve(702, "mallory", "hub-thing", "fork", NULL);
    expect_exit(naula("check", "--home", "forge:702", "--ref", "refs/heads/main", "--previous", ZEROS,
                      "--repo", local, NULL),
                1, "a fork stating a commit of the original as its id");
    expect_output("error fork-id-in-original", 1, "the original holds the stated commit");
}

static void h4_a_deletion_after_a_stated_id_is_refused(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    char local[1024];
    clone_of("hub", "local", local);
    commit_file("local", "README.md", "an ordinary commit\n");
    char forged[65];
    revision(local, "HEAD", forged);
    char file[TEXT_SIZE];
    stated_id_file(file, "alpha", forged);
    commit_file("local", "repo.json", file);
    git(local, "rm", "--quiet", "repo.json", NULL);
    git(local, "commit", "--quiet", "-m", "drop the file", NULL);
    expect_exit(naula("check", "--repo", local, NULL), 1, "a deletion after a commit stating a forged id");
    expect_output("error repo-file-deleted", 1, "the deletion is refused under any id");
}

/** A fork of alpha's hub at mallory's 702: alpha's history, the fork's own commit, then a file stating it. */
static void make_mallory_fork(char own[65]) {
    char local[1024];
    clone_of("hub", "fork", local);
    commit_file("fork", "README.md", "the fork's own first commit\n");
    revision(local, "HEAD", own);
    char file[TEXT_SIZE];
    stated_id_file(file, "mallory", own);
    commit_file("fork", "repo.json", file);
    serve(702, "mallory", "hub-thing", "fork", NULL);
}

static void a_place_that_never_served_x_unstated_may_state_its_first_own_commit(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    char own[65];
    make_mallory_fork(own);
    char local[1024];
    path_in(local, "fork");
    expect_exit(naula("check", "--home", "forge:702", "--ref", "refs/heads/main", "--previous", ZEROS,
                      "--repo", local, NULL),
                0, "a new place stating its own first commit");
    expect_output("id-changed", 0, "never a home of the original");
    expect_output("fork-id-in-original", 0, "the original never held it");
}

static void a_place_whose_number_was_an_admitted_home_of_x_may_never_state_an_id(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "beta");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("hub", files);
    serve(102, "alpha", "hub-thing", "hub", NULL);
    bare_clone("hub", "beta-hub.git");
    serve(202, "beta", "hub-thing", "beta-hub.git", NULL);
    char home[128];
    forge_home(home, sizeof home, "alpha");
    member_file(file, "hub-thing", "hub-thing", home, NULL, 0, NULL);
    commit_file("hub", "repo.json", file);
    char local[1024];
    clone_of("beta-hub.git", "beta-fork", local);
    commit_file("beta-fork", "README.md", "beta's own commit\n");
    char own[65];
    revision(local, "HEAD", own);
    stated_id_file(file, "beta", own);
    commit_file("beta-fork", "repo.json", file);
    git(local, "push", "--quiet", "origin", "HEAD:main", NULL);
    expect_exit(naula("check", "--home", "forge:202", "--ref", "refs/heads/main", "--previous", ZEROS,
                      "--repo", local, NULL),
                1, "a place the original once admitted stating an id");
    expect_output("error id-changed", 1, "the original's other home witnesses that beta was a home");
}

static void a_mirror_never_listed_as_a_home_may_state_its_first_own_commit(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    bare_clone("hub", "mallory-mirror.git");
    serve(702, "mallory", "hub-mirror", "mallory-mirror.git", NULL);
    char local[1024];
    clone_of("mallory-mirror.git", "fork", local);
    commit_file("fork", "README.md", "the fork's own first commit\n");
    char own[65];
    revision(local, "HEAD", own);
    char file[TEXT_SIZE];
    stated_id_file(file, "mallory", own);
    commit_file("fork", "repo.json", file);
    git(local, "push", "--quiet", "origin", "HEAD:main", NULL);
    expect_exit(naula("check", "--home", "forge:702", "--previous", base, "--repo", local, NULL),
                0, "a place whose previous tip was a version of the original stating its own first commit");
    expect_output("id-changed", 0, "no version of the original lists 702 as a home");
}

static void with_no_witness_a_stated_id_on_a_new_branch_is_the_single_home_residual(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    const char *files[] = {"repo.json", "{\"format\":4,\"name\":\"hub-thing\",\"importName\":\"hub-thing\"}\n", NULL};
    make_repo("hub", files);
    serve(102, "alpha", "hub-thing", "hub", NULL);
    char local[1024];
    clone_of("hub", "local", local);
    git(local, "checkout", "--quiet", "-b", "own", NULL);
    commit_file("local", "README.md", "a commit of the branch\n");
    char own[65];
    revision(local, "HEAD", own);
    char text[TEXT_SIZE];
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"hub-thing\",\"importName\":\"hub-thing\",\"id\":\"git:%s\"}\n", own);
    commit_file("local", "repo.json", text);
    git(local, "push", "--quiet", "origin", "own", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/own", "--previous", ZEROS,
                      "--repo", local, NULL), 0,
                "the residual: one home, no other listed, a new branch");
    expect_output("note fork-unwitnessed", 1, "the residual is stated, never judged");
}

static void a_home_outside_the_tree_needs_incoming(void) {
    start_case();
    char alpha[65];
    char beta[65];
    char base[65];
    make_mirrored_hub(NULL, alpha, base);
    make_declaring("beta-docs", 201, "beta", NULL, beta);
    char homes[256];
    char file[TEXT_SIZE];
    homes_three(homes, sizeof homes, "alpha", "wit", "beta");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    char local[1024];
    clone_and_change("hub", "pr", file, local);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                1, "a home in another org's tree");
    expect_output("error home-unheld", 1, "beta never consented");
    char root[65];
    root_commit(local, root);
    char consent[TEXT_SIZE];
    snprintf(consent, sizeof consent,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"beta\"}],\"org\":{\"name\":\"beta\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}],"
             "\"incoming\":[\"git:%s\"]}}\n",
             root);
    commit_file("beta-docs", "repo.json", consent);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                0, "a home whose org lists the repo in incoming");
    expect_output("home-unheld", 0, "the consent is enough");
}

static void a_repo_whose_home_no_org_holds_may_propose_any_home(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char repo[1024];
    make_mirrored_member("hub", 801, "hub-thing", "delta", NULL, repo);
    char base[65];
    revision(repo, "HEAD", base);
    char homes[256];
    char file[TEXT_SIZE];
    homes_three(homes, sizeof homes, "delta", "wit", "alpha");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    char local[1024];
    clone_and_change("hub", "pr", file, local);
    expect_exit(naula("check", "--home", "forge:801", "--previous", base, "--repo", local, NULL),
                0, "a repo no org holds proposing a home in alpha");
    expect_output("home-unheld", 0, "there is no org to protect");
}

static void a_home_in_an_account_no_org_holds_needs_incoming(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_mirrored_hub(NULL, alpha, base);
    char homes[256];
    char file[TEXT_SIZE];
    homes_three(homes, sizeof homes, "alpha", "wit", "delta");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    char local[1024];
    clone_and_change("hub", "pr", file, local);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                1, "a home in an account no org holds");
    expect_output("error home-outside-orgs: the change proposes forge account delta", 1, "refused without consent");
    expect_output("--accept-home", 1, "the write still needs the person's acceptance");
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"}],\"incoming\":[{\"provider\":\"forge\",\"account\":\"delta\"}]}}\n");
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                0, "an account the repo's org lists in incoming");
    expect_output("home-outside-orgs", 0, "the org consented");
}

static void fork_conditions_are_judged_once_at_the_stating_version(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    char fork[1024];
    clone_of("hub", "fork", fork);
    commit_file("fork", "README.md", "the fork's own first commit\n");
    char own[65];
    revision(fork, "HEAD", own);
    char homes[256];
    char extra[128];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "mallory", "mallory-two");
    snprintf(extra, sizeof extra, ",\"id\":\"git:%s\"", own);
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, extra);
    commit_file("fork", "repo.json", file);
    serve(702, "mallory", "hub-thing", "fork", NULL);
    char stating[65];
    revision(fork, "HEAD", stating);
    expect_exit(naula("check", "--home", "forge:702", "--ref", "refs/heads/main", "--previous", ZEROS,
                      "--repo", fork, NULL),
                0, "the stating version, judged against the original's homes");
    char repo[1024];
    path_in(repo, "hub");
    git(repo, "fetch", "--quiet", fork, "main", NULL);
    git(repo, "merge", "--quiet", "--no-edit", "-s", "ours", "FETCH_HEAD", NULL);
    commit_file("fork", "NOTES.md", "a later change of the fork\n");
    expect_exit(naula("check", "--home", "forge:702", "--previous", stating, "--repo", fork, NULL), 0,
                "a later push on top of the stating version");
    expect_output("fork-id-in-original", 0, "an id its base states is not judged again");
}

static void a_force_push_is_judged_against_base_and_merge_base(void) {
    start_case();
    char alpha[65];
    char first[65];
    make_mirrored_hub(NULL, alpha, first);
    commit_file("hub", "README.md", "the place's second commit\n");
    char repo[1024];
    char base[65];
    path_in(repo, "hub");
    revision(repo, "HEAD", base);
    char local[1024];
    clone_of("hub", "forced", local);
    git(local, "reset", "--quiet", "--hard", first, NULL);
    commit_file("forced", "OTHER.md", "a rewritten line\n");
    char own[65];
    revision(local, "HEAD", own);
    char homes[256];
    char extra[128];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "wit");
    snprintf(extra, sizeof extra, ",\"id\":\"git:%s\"", own);
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, extra);
    commit_file("forced", "repo.json", file);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                1, "a force push stating an id at a home of the original");
    expect_output("warning history-replaced", 1, "the force push is said");
    expect_output("error id-changed", 1, "the merge base's version lists alpha, so alpha was a home");
    clone_of("hub", "dropped", local);
    git(local, "reset", "--quiet", "--hard", first, NULL);
    git(local, "rm", "--quiet", "repo.json", NULL);
    git(local, "commit", "--quiet", "-m", "drop the file", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                1, "a force push dropping the file");
    expect_output("error repo-file-deleted", 1, "the previous tip and the merge base carry it");
}

/** alpha's shared `kit` at 105 and its application `engine` at 103; `dependency` is the line naming the engine. */
static void make_shared_kit(char *dependency, size_t capacity) {
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"projects\":{\"shared\":\"S.\",\"game\":\"A.\"},\"naming\":{\"shared\":[\"shared\"],"
                   "\"applications\":[\"game\"]}",
                   alpha);
    char game_file[TEXT_SIZE];
    app_file(game_file, "engine", "alpha", ",\"topics\":[\"game\"]");
    const char *game_files[] = {"repo.json", game_file, NULL};
    make_repo("alpha-engine", game_files);
    serve(103, "alpha", "engine", "alpha-engine", NULL);
    char path[1024];
    char engine_root[65];
    char engine_head[65];
    path_in(path, "alpha-engine");
    root_commit(path, engine_root);
    revision(path, "HEAD", engine_head);
    char repo[1024];
    make_mirrored_member("kit", 105, "kit", "alpha", ",\"topics\":[\"shared\"]", repo);
    snprintf(dependency, capacity,
             ",\"topics\":[\"game\"],\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("103") "],"
             "\"commit\":\"%s\"}]",
             engine_root, engine_head);
}

static void a_derived_home_matches_its_account_ignoring_case(void) {
    start_case();
    char repo[1024];
    served_file("alpha-docs", 101, "Alpha", "docs",
                "{\"format\":4,\"name\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":\"Alpha\"}],"
                "\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"}]}}\n",
                repo);
    served_file("hub", 102, "Alpha", "hub",
                "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"Alpha\"}]}\n", repo);
    expect_exit(naula("check", "--home", "forge:102", "--repo", repo, NULL), 0, "a home whose account differs in case");
    expect_output("note homes-derivable", 1, "the stated home is the derived one, case aside");
    char local[1024];
    clone_and_change("hub", "local", "{\"format\":4,\"name\":\"hub\"}\n", local);
    expect_exit(naula("check", "--home", "forge:102", "--repo", local, NULL), 0, "homes left to the org");
    expect_output("home-not-placed", 0, "the host's Alpha is the org's alpha");
}

static void deleting_homes_the_org_does_not_derive_is_refused(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char repo[1024];
    served_file("hub", 102, "alpha", "hub",
                "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"},{\"provider\":"
                "\"forge\",\"account\":\"beta\"}]}\n",
                repo);
    char local[1024];
    clone_and_change("hub", "local", "{\"format\":4,\"name\":\"hub\"}\n", local);
    expect_exit(naula("check", "--home", "forge:102", "--repo", local, NULL), 1, "deleting homes the org does not give");
    expect_output("error homes-not-derivable", 1, "the deletion is refused");
    expect_output("\"homes\": [{\"provider\": \"forge\", \"account\": \"alpha\"}, {\"provider\": \"forge\", \"account\": "
                  "\"beta\"}]",
                  1, "with the line to keep");
    served_file("tool", 103, "alpha", "tool",
                "{\"format\":4,\"name\":\"tool\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", repo);
    clone_and_change("tool", "tool-local", "{\"format\":4,\"name\":\"tool\"}\n", local);
    expect_exit(naula("check", "--home", "forge:103", "--repo", local, NULL), 0, "deleting homes the org gives");
    expect_output("homes-not-derivable", 0, "a derivable list may go");
}

static void add_refuses_a_repo_already_listed_with_a_path(void) {
    start_case();
    char lib_file[TEXT_SIZE];
    char lib[1024];
    char lib_root[65];
    char head[65];
    app_file(lib_file, "lib", "alpha", NULL);
    const char *lib_files[] = {"repo.json", lib_file, NULL};
    make_repo("lib", lib_files);
    serve(401, "alpha", "lib", "lib", NULL);
    path_in(lib, "lib");
    root_commit(lib, lib_root);
    revision(lib, "HEAD", head);
    char dependencies[512];
    snprintf(dependencies, sizeof dependencies,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("401") "],\"commit\":\"%s\",\"path\":\"vendor/lib\"}]",
             lib_root, head);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", dependencies);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    path_in(app, "app");
    expect_exit(naula("add", "forge:401", "--repo", app, NULL), 1, "a repo listed already, at a path of its own");
    expect_output("dependency-present", 1, "the dependency is there already");
}

static void new_leaves_derivable_homes_unwritten(void) {
    start_case();
    char root[1024];
    make_alpha_docs(NULL);
    init_root(root);
    expect_exit(naula("new", "alpha", "widget", "--root", root, NULL), 0, "a new repo in alpha alone");
    read_forge();
    const forge_repo *created = find_served(900);
    CHECK(created != NULL);
    if (created != NULL) {
        const char *show[] = {"git", "-C", created->path, "show", "main:repo.json", NULL};
        naula_run_result result;
        CHECK(run_in(NULL, show, NULL, &result) && result.exit_code == 0 && result.output != NULL);
        expect_text(result.output == NULL ? "" : result.output, "\"homes\"", 0, "the org's placements give them");
        expect_text(result.output == NULL ? "" : result.output, "\"name\": \"widget\"", 1, "the name");
        naula_run_result_release(&result);
    }
}

static void a_change_is_never_name_taken_at_the_place_it_was_pushed_to(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char repo[1024];
    served_file("hub", 102, "alpha", "hub",
                "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", repo);
    char local[1024];
    clone_of("hub", "local", local);
    git(local, "checkout", "--quiet", "-b", "own", NULL);
    commit_file("local", "README.md", "a commit of the branch\n");
    char own[65];
    revision(local, "HEAD", own);
    char text[TEXT_SIZE];
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],\"id\":\"git:%s\"}\n",
             own);
    commit_file("local", "repo.json", text);
    git(local, "push", "--quiet", "origin", "own", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/own", "--previous", ZEROS, "--repo", local,
                      NULL),
                1, "a stated id pushed to its own place");
    expect_output("error id-changed", 1, "refused for the id, which a home of the original may not state");
    expect_output("name-taken", 0, "the place it was pushed to holds this change");
}

static void siblings_finds_a_checked_out_dependency_offline(void) {
    start_case();
    char lib_root[65];
    char first[65];
    make_renamed_import_lib(lib_root, first);
    char dependencies[1024];
    snprintf(dependencies, sizeof dependencies,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("401") "],\"commit\":\"%s\"}]", lib_root, first);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", dependencies);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    path_in(app, "app");
    expect_exit(naula("siblings", "--repo", app, NULL), 0, "the first check out");
    served(401)->timed_out = 1;
    expect_exit(naula("siblings", "--offline", "--repo", app, NULL), 0, "the dependency is already there");
    expect_output("kept siblings/kit", 1, "found at its pinned commit on disk");
}

static void siblings_never_reads_a_replaced_commit_under_siblings(void) {
    start_case();
    char lib_root[65];
    char first[65];
    make_renamed_import_lib(lib_root, first);
    char dependencies[1024];
    snprintf(dependencies, sizeof dependencies,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("401") "],\"commit\":\"%s\"}]", lib_root, first);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", dependencies);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    char app[1024];
    char url[1100];
    char planted[1200];
    path_in(app, "app");
    forge_url("lib", url);
    snprintf(planted, sizeof planted, "%s/siblings/evil", app);
    git(NULL, "clone", "--quiet", url, planted, NULL);
    git(planted, "checkout", "--quiet", "-b", "fake", first, NULL);
    commit_file("app/siblings/evil", "repo.json", "{\"format\":4,\"name\":\"evil\"}\n");
    char fake[65];
    revision(planted, "HEAD", fake);
    git(planted, "checkout", "--quiet", "--detach", first, NULL);
    git(planted, "replace", first, fake, NULL);
    served(401)->timed_out = 1;
    naula("siblings", "--offline", "--repo", app, NULL);
    expect_output("kept siblings/evil", 0, "a replace ref never names a checkout");
    char path[1300];
    snprintf(path, sizeof path, "%s/siblings/kit", app);
    CHECK(!exists(path));
}

static void an_all_zero_previous_falls_back_to_the_merge_base(void) {
    start_case();
    char dependency[TEXT_SIZE];
    make_shared_kit(dependency, sizeof dependency);
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "wit");
    member_file(file, "kit", "kit", homes, NULL, 0, ",\"topics\":[\"game\"]");
    char local[1024];
    clone_and_change("kit", "moved", file, local);
    member_file(file, "kit", "kit", homes, NULL, 0, dependency);
    commit_file("moved", "repo.json", file);
    expect_exit(naula("check", "--home", "forge:105", "--previous", ZEROS, "--repo", local, NULL),
                1, "a new branch moving out of shared over two commits");
    expect_output("note base-reconstructed", 1, "the base is where the branch meets the place's");
    expect_output("shared-depends-on-application", 1, "the base's project still makes it shared");
}

static void home_is_matched_by_lookup_to_account_and_id(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"naming\":{\"retired\":[\"hub\"]}", alpha);
    char repo[1024];
    make_member("hub", 102, "hub-thing", "hub-thing", "alpha", NULL, 0, NULL, repo);
    snprintf(served(102)->name, sizeof served(102)->name, "%s", "old-name");
    char local[1024];
    clone_and_change("hub", "local", "{\"format\":4,\"name\":\"hub-thing\",\"importName\":\"hub-thing\"}\n", local);
    expect_exit(naula("check", "--home", "forge:999", "--repo", local, NULL), 1, "a number no repository answers");
    expect_output("error home-mismatch", 1, "the place serves nothing");
    expect_exit(naula("check", "--home", "forge:101", "--repo", local, NULL), 1, "the number of another repository");
    expect_output("error home-mismatch: the place forge:101 serves another repository", 1, "another root");
    expect_exit(naula("check", "--home", "forge:102", "--repo", local, NULL), 1, "a repository its host renamed");
    expect_output("home-mismatch", 0, "found by its number, whatever its name");
    expect_output("error name-retired: the naming of alpha", 1, "judged by the account the number answers");
}

static void an_unreadable_other_home_warns_and_never_fails(void) {
    start_case();
    char homes[256];
    char file[TEXT_SIZE];
    homes_three(homes, sizeof homes, "alpha", "beta", "wit");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("hub", files);
    serve(102, "alpha", "hub-thing", "hub", NULL);
    bare_clone("hub", "beta-hub.git");
    serve(202, "beta", "hub-thing", "beta-hub.git", NULL);
    bare_clone("hub", "hub-wit.git");
    serve(902, "wit", "hub-thing", "hub-wit.git", NULL);
    served(202)->timed_out = 1;
    char repo[1024];
    char base[65];
    path_in(repo, "hub");
    revision(repo, "HEAD", base);
    char local[1024];
    clone_of("hub", "local", local);
    commit_file("local", "README.md", "a change\n");
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                0, "an admitted home that does not answer");
    expect_output("warning home-unheard", 1, "the unheard home is a warning");
    expect_output("error ", 0, "nothing another account answers fails the push");
}

static void adoption_required_comes_from_the_declaration(void) {
    start_case();
    char alpha[65];
    char beta[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"adoption\":\"required\"", alpha);
    make_declaring("beta-docs", 201, "beta", NULL, beta);
    const char *plain[] = {"README.md", "not adopted\n", NULL};
    make_repo("alpha-plain", plain);
    serve(102, "alpha", "plain", "alpha-plain", NULL);
    make_repo("beta-plain", plain);
    serve(202, "beta", "plain", "beta-plain", NULL);
    char repo[1024];
    path_in(repo, "alpha-plain");
    expect_exit(naula("check", "--home", "forge:102", "--repo", repo, NULL), 1, "an org requiring adoption");
    expect_output("error repo-file-required", 1, "the declaration requires the file");
    path_in(repo, "beta-plain");
    expect_exit(naula("check", "--home", "forge:202", "--repo", repo, NULL), 0, "an org that requires nothing");
    expect_output("note unadopted", 1, "adoption stays gradual");
}

/** `alpha` names its products by its repos, `beta` does not; a workflow of `alpha` still may not name one. */
static void an_org_of_products_may_name_its_repos_in_code(void) {
    start_case();
    char alpha[65];
    char beta[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"repoNames\":\"products\"", alpha);
    make_declaring("beta-docs", 201, "beta", NULL, beta);
    char file[TEXT_SIZE];
    char repo[1024];
    app_file(file, "app", "alpha", NULL);
    const char *alpha_files[] = {"repo.json", file, "build.sh", "use alpha/app alpha/docs\n", NULL};
    make_repo("alpha-app", alpha_files);
    serve(102, "alpha", "app", "alpha-app", NULL);
    app_file(file, "app", "beta", NULL);
    const char *beta_files[] = {"repo.json", file, "build.sh", "use beta/app\n", NULL};
    make_repo("beta-app", beta_files);
    serve(202, "beta", "app", "beta-app", NULL);
    path_in(repo, "beta-app");
    naula("check", "--home", "forge:202", "--repo", repo, NULL);
    expect_output("build.sh:1 names beta/app", 1, "an org that declares nothing");
    path_in(repo, "alpha-app");
    naula("check", "--home", "forge:102", "--repo", repo, NULL);
    expect_output("owner-repo-literal", 0, "a product named in code");
    commit_file("alpha-app", ".github/workflows/test.yml", "jobs:\n  test:\n    run: git clone alpha/docs\n");
    expect_exit(naula("check", "--home", "forge:102", "--repo", repo, NULL), 1, "a product named in a workflow");
    expect_output(".github/workflows/test.yml:3 names alpha/docs", 1, "the workflow stays judged");
}

static void a_check_without_home_notes_home_unknown(void) {
    start_case();
    char repo[1024];
    make_member("tool", 701, "tool", "tool", "delta", NULL, 0, NULL, repo);
    expect_exit(naula("check", "--repo", repo, NULL), 0, "a check with no place");
    expect_output("note home-unknown", 1, "judged as first contact");
}

static void a_copy_running_the_check_is_noted_not_a_home_and_judged_by_its_own_accounts_org(void) {
    start_case();
    char alpha[65];
    char mallory[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    make_declaring("mallory-docs", 501, "mallory", ",\"naming\":{\"retired\":[\"hub\"]}", mallory);
    bare_clone("hub", "mallory-copy.git");
    serve(702, "mallory", "hub-thing", "mallory-copy.git", NULL);
    char local[1024];
    clone_of("mallory-copy.git", "copy", local);
    commit_file("copy", "README.md", "the copy's change\n");
    expect_exit(naula("check", "--home", "forge:702", "--previous", base, "--repo", local, NULL),
                1, "a copy's own CI");
    expect_output("note not-a-home", 1, "the copy is no home of the original");
    expect_output("error name-retired: the naming of mallory", 1, "judged by its own account's org");
}

/** A clone as CI's checkout makes one: through the transport, so it holds only what the place serves now. */
static void ci_clone(const char *folder, const char *local, char *path) {
    char url[1100];
    forge_url(folder, url);
    path_in(path, local);
    git(NULL, "clone", "--quiet", "--no-local", url, path, NULL);
}

/** Keeps `commit` in the served `repo` under a ref no clone fetches, as a host keeps a force-pushed tip by id. */
static void keep_by_id(const char *repo, const char *commit) {
    git(repo, "update-ref", "refs/kept/previous", commit, NULL);
}

/** Drops every commit no ref reaches, as a host does after a force push. */
static void drop_unreachable(const char *repo) {
    git(repo, "reflog", "expire", "--expire=now", "--all", NULL);
    git(repo, "gc", "--quiet", "--prune=now", NULL);
}

/** `hub` served at alpha's 102 as README then repo.json stating `homes`; `root` and `adopted` are its commits. */
static void make_adopted_hub(const char *homes, char root[65], char adopted[65]) {
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    const char *plain[] = {"README.md", "before adoption\n", NULL};
    make_repo("hub", plain);
    char repo[1024];
    path_in(repo, "hub");
    revision(repo, "HEAD", root);
    char file[TEXT_SIZE];
    if (homes == NULL) {
        snprintf(file, sizeof file, "%s", "{\"format\":4,\"name\":\"hub-thing\",\"importName\":\"hub-thing\"}\n");
    } else {
        member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    }
    commit_file("hub", "repo.json", file);
    serve(102, "alpha", "hub-thing", "hub", NULL);
    revision(repo, "HEAD", adopted);
}

static void a_force_push_whose_previous_tip_is_gone_is_warned(void) {
    start_case();
    char root[65];
    char old[65];
    make_adopted_hub(NULL, root, old);
    char repo[1024];
    path_in(repo, "hub");
    git(repo, "reset", "--quiet", "--hard", root, NULL);
    commit_file("hub", "notes.txt", "rewritten without the file\n");
    drop_unreachable(repo);
    char local[1024];
    ci_clone("hub", "ci", local);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/main", "--previous", old,
                      "--repo", local, NULL), 0,
                "a force push dropping repo.json from history, the previous tip gone from the place");
    expect_output("warning previous-unheld", 1, "the residual is said");
    expect_output("note first-version", 1, "judged as a first version");
}

static void a_force_push_dropping_the_file_is_refused_when_the_previous_tip_is_fetched(void) {
    start_case();
    char root[65];
    char old[65];
    make_adopted_hub(NULL, root, old);
    char repo[1024];
    path_in(repo, "hub");
    git(repo, "reset", "--quiet", "--hard", root, NULL);
    commit_file("hub", "notes.txt", "rewritten without the file\n");
    keep_by_id(repo, old);
    char local[1024];
    ci_clone("hub", "ci", local);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/main", "--previous", old,
                      "--repo", local, NULL), 1,
                "a force push dropping repo.json, the previous tip fetched from the place by its id");
    expect_output("warning history-replaced", 1, "the force push is said");
    expect_output("error repo-file-deleted", 1, "the previous tip carries the file");
}

static void a_red_push_proposing_a_home_becomes_the_next_push_base(void) {
    start_case();
    char alpha[65];
    char mallory[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    make_declaring("mallory-docs", 501, "mallory", NULL, mallory);
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "mallory");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    char local[1024];
    clone_and_change("hub", "pushes", file, local);
    char red[65];
    revision(local, "HEAD", red);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL), 1,
                "the first push, red");
    expect_output("error home-unheld", 1, "the first push is refused");
    commit_file("pushes", "README.md", "any next push\n");
    expect_exit(naula("check", "--home", "forge:102", "--previous", red, "--repo", local, NULL), 0,
                "the next push on top of the red one");
    expect_output("home-unheld", 0, "the residual: the red push is the next push's base");
}

static void a_red_push_stating_an_id_becomes_the_next_push_base(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    char repo[1024];
    path_in(repo, "hub");
    git(repo, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
    char local[1024];
    clone_of("hub", "local", local);
    commit_file("local", "README.md", "a commit\n");
    char own[65];
    revision(local, "HEAD", own);
    char file[TEXT_SIZE];
    stated_id_file(file, "alpha", own);
    commit_file("local", "repo.json", file);
    char red[65];
    revision(local, "HEAD", red);
    git(local, "push", "--quiet", "origin", "HEAD:main", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL), 1,
                "the first push, red");
    expect_output("error id-changed", 1, "a home of the original may not state an id");
    commit_file("local", "NOTES.md", "any next push\n");
    git(local, "push", "--quiet", "origin", "HEAD:main", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--previous", red, "--repo", local, NULL), 0,
                "the next push on top of the red one");
    expect_output("id-changed", 0, "the residual: the red push's id is kept from its base");
}

/** `hub` with homes alpha and beta, beta a mirror; alpha's history rewritten to state its own id in `homes`. */
static void force_push_a_stated_id(const char *rewritten_homes, char old[65]) {
    char homes[256];
    homes_two(homes, sizeof homes, "alpha", "beta");
    char root[65];
    make_adopted_hub(homes, root, old);
    bare_clone("hub", "beta-hub.git");
    serve(202, "beta", "hub-thing", "beta-hub.git", NULL);
    char repo[1024];
    path_in(repo, "hub");
    git(repo, "reset", "--quiet", "--hard", root, NULL);
    commit_file("hub", "notes.txt", "rewritten\n");
    char own[65];
    revision(repo, "HEAD", own);
    char extra[128];
    char file[TEXT_SIZE];
    snprintf(extra, sizeof extra, ",\"id\":\"git:%s\"", own);
    member_file(file, "hub-thing", "hub-thing", rewritten_homes, NULL, 0, extra);
    commit_file("hub", "repo.json", file);
    keep_by_id(repo, old);
}

static void a_force_pushed_stated_id_at_a_home_of_the_original_is_refused(void) {
    start_case();
    char homes[256];
    homes_two(homes, sizeof homes, "alpha", "beta");
    char old[65];
    force_push_a_stated_id(homes, old);
    char local[1024];
    ci_clone("hub", "ci", local);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/main", "--previous", old,
                      "--repo", local, NULL),
                1, "a home of the original force-pushing a stated id");
    expect_output("error id-changed", 1, "the previous tip lists alpha as a home of the original");
}

static void a_force_pushed_stated_id_dropping_the_other_home_is_refused(void) {
    start_case();
    char home[128];
    forge_home(home, sizeof home, "alpha");
    char old[65];
    force_push_a_stated_id(home, old);
    char local[1024];
    ci_clone("hub", "ci", local);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/main", "--previous", old,
                      "--repo", local, NULL),
                1, "a home of the original force-pushing a stated id and dropping beta from its file");
    expect_output("error id-changed", 1, "the previous tip still lists alpha");
}

static void a_merge_never_hides_an_adopted_ancestor(void) {
    start_case();
    char root[65];
    char adopted[65];
    make_adopted_hub(NULL, root, adopted);
    char local[1024];
    clone_of("hub", "merged", local);
    git(local, "checkout", "--quiet", "-b", "side", root, NULL);
    commit_file("merged", "notes.txt", "side\n");
    git(local, "merge", "--quiet", "--no-edit", "-s", "ours", "main", NULL);
    expect_exit(naula("check", "--offline", "--repo", local, NULL), 1, "a merge whose first parent never adopted");
    expect_output("error repo-file-deleted", 1, "an ancestor through the merge carries the file");
}

static void a_personal_account_proposed_as_a_home_is_refused(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    bare_clone("hub", "mallory-copy.git");
    serve(702, "mallory", "hub-thing", "mallory-copy.git", NULL);
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "mallory");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    char local[1024];
    clone_and_change("hub", "pr", file, local);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL), 1,
                "a pull request adding a personal account that serves a copy");
    expect_output("error home-outside-orgs: the change proposes forge account mallory", 1, "a stranger's account");
    homes_two(homes, sizeof homes, "alpha", "oscar");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    clone_and_change("hub", "pr2", file, local);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL), 1,
                "a pull request adding a personal account with no repo yet");
    expect_output("error home-outside-orgs: the change proposes forge account oscar", 1, "created only later");
}

static void a_force_push_adding_an_unheld_home_is_refused(void) {
    start_case();
    char alpha[65];
    char mallory[65];
    char base[65];
    make_alpha_hub(",\"naming\":{\"retired\":[\"hub\"]}", alpha, base);
    make_declaring("mallory-docs", 501, "mallory", NULL, mallory);
    char repo[1024];
    path_in(repo, "hub");
    commit_file("hub", "README.md", "alpha's second commit\n");
    char old[65];
    revision(repo, "HEAD", old);
    git(repo, "reset", "--quiet", "--hard", base, NULL);
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "mallory");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    commit_file("hub", "repo.json", file);
    drop_unreachable(repo);
    char local[1024];
    ci_clone("hub", "ci", local);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/main", "--previous", old,
                      "--repo", local, NULL), 1,
                "a force push adding mallory as a home");
    expect_output("error home-unheld", 1, "mallory is not alpha's to add");
    expect_output("error name-retired: the naming of alpha", 1, "alpha's naming still applies");
}

/**
 * Two repos of one account serving the declaring repo's id contest it (records/2026-12-04-naula-live-proof.md, finding
 * 2): neither is admitted, so the org cannot be read and check fails closed rather than judge by either.
 */
static void a_copy_of_the_declaring_repo_in_its_account_claims_nothing(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    bare_clone("alpha-docs", "alpha-docs-copy.git");
    serve(109, "alpha", "docs-copy", "alpha-docs-copy.git", NULL);
    char local[1024];
    clone_of("hub", "local", local);
    commit_file("local", "README.md", "a change\n");
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL), 1,
                "a copy of the declaring repo in the org's own account");
    expect_output("id-contested", 1, "the declaring repo's id is contested");
    expect_output("account-held-twice", 0, "the copy is not admitted at its own place");
}

static void a_web_home_is_warned(void) {
    start_case();
    char repo[1024];
    make_member("tool", 701, "tool", "tool", "delta", NULL, 0, NULL, repo);
    commit_file("tool", "repo.json",
                "{\"format\":4,\"name\":\"tool\",\"importName\":\"tool\",\"homes\":[{\"provider\":\"forge\","
                "\"account\":\"delta\"},{\"provider\":\"web\",\"domain\":\"tool.example.org\"}]}\n");
    naula("check", "--offline", "--repo", repo, NULL);
    expect_output("warning web-home", 1, "a domain home is warned");
}

static void a_move_behind_70_versions_is_still_read(void) {
    start_case();
    char alpha[65];
    char mallory[65];
    char base[65];
    make_alpha_hub(NULL, alpha, base);
    make_declaring("mallory-docs", 501, "mallory", NULL, mallory);
    char home[128];
    char file[TEXT_SIZE];
    forge_home(home, sizeof home, "mallory");
    member_file(file, "hub-thing", "hub-thing", home, NULL, 0, NULL);
    char local[1024];
    clone_and_change("hub", "local", file, local);
    flood_with_url_homes("local", 70);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL), 1,
                "a move to mallory behind 70 versions");
    expect_output("error home-unheld: the change proposes forge account mallory", 1, "no version is left unread");
    expect_output("naming-unverifiable", 0, "no cap stands in for the read");
}

static void moving_out_of_shared_keeps_the_rule_for_that_push(void) {
    start_case();
    char dependency[TEXT_SIZE];
    make_shared_kit(dependency, sizeof dependency);
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "wit");
    member_file(file, "kit", "kit", homes, NULL, 0, dependency);
    char local[1024];
    clone_and_change("kit", "moved", file, local);
    expect_exit(naula("check", "--home", "forge:105", "--repo", local, NULL), 1,
                "a shared repo moving to an application in the same push");
    expect_output("shared-depends-on-application", 1, "the base's project still makes it shared");
}

static size_t error_count(const char *text) {
    size_t count = 0;
    for (const char *at = here.last.error == NULL ? NULL : strstr(here.last.error, text); at != NULL;
         at = strstr(at + 1, text)) {
        count++;
    }
    return count;
}

static size_t output_count(const char *text) {
    size_t count = 0;
    for (const char *at = here.last.output == NULL ? NULL : strstr(here.last.output, text); at != NULL;
         at = strstr(at + 1, text)) {
        count++;
    }
    return count;
}

/**
 * delta declares three accounts: its own, where its docs repo lives; delta-mirror, which a repo there confirms with
 * memberOf, and which serves a second home of delta's tool; and gamma, which nothing there confirms and the person
 * running naula does not own.
 */
static void make_delta(char tool_root[65]) {
    const char *docs[] = {
        "repo.json",
        "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":\"delta\"}],"
        "\"org\":{\"name\":\"delta\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"delta\"},"
        "{\"provider\":\"forge\",\"account\":\"delta-mirror\"},{\"provider\":\"forge\",\"account\":\"gamma\"}]}}\n",
        NULL};
    make_repo("delta-docs", docs);
    char docs_root[65];
    char path[1024];
    path_in(path, "delta-docs");
    root_commit(path, docs_root);
    char tool[TEXT_SIZE];
    app_file(tool, "tool", "delta", NULL);
    const char *tool_files[] = {"repo.json", tool, NULL};
    make_repo("delta-tool", tool_files);
    path_in(path, "delta-tool");
    root_commit(path, tool_root);
    char extra[TEXT_SIZE];
    snprintf(extra, sizeof extra,
             "{\"format\":4,\"name\":\"extra\",\"importName\":\"extra\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"delta-mirror\"}],\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("401") "]}}}\n",
             docs_root);
    const char *extra_files[] = {"repo.json", extra, NULL};
    make_repo("delta-extra", extra_files);
    char thing[TEXT_SIZE];
    app_file(thing, "thing", "gamma", NULL);
    const char *thing_files[] = {"repo.json", thing, NULL};
    make_repo("gamma-thing", thing_files);
    serve(401, "delta", "docs", "delta-docs", NULL);
    serve(402, "delta", "tool", "delta-tool", NULL);
    serve(403, "delta-mirror", "tool", "delta-tool", NULL);
    serve(404, "delta-mirror", "extra", "delta-extra", NULL);
    serve(405, "gamma", "thing", "gamma-thing", NULL);
    set_role("gamma", "none");
}

/** delta's tool states both of its accounts as homes, so each serves it as an admitted home of the one repo. */
static void repos_merges_an_orgs_repos_by_id_across_its_accounts(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    set_role("gamma", "owner");
    commit_file("delta-tool", "repo.json",
                "{\"format\":4,\"name\":\"tool\",\"importName\":\"tool\",\"homes\":[{\"provider\":\"forge\","
                "\"account\":\"delta\"},{\"provider\":\"forge\",\"account\":\"delta-mirror\"}]}\n");
    expect_exit(naula("repos", "forge:401", "--json", NULL), 0, "repos of delta");
    char wanted[512];
    snprintf(wanted, sizeof wanted,
             "{\"id\":\"git:%s\",\"name\":\"tool\",\"archived\":false,\"visible\":true,\"homes\":[{\"home\":\"forge:402\","
             "\"account\":\"delta\",\"name\":\"tool\",\"archived\":false,\"visible\":true},{\"home\":\"forge:403\","
             "\"account\":\"delta-mirror\",\"name\":\"tool\",\"archived\":false,\"visible\":true}]}",
             tool);
    expect_output(wanted, 1, "the tool is one repo with both homes");
    snprintf(wanted, sizeof wanted, "\"id\":\"git:%s\"", tool);
    if (output_count(wanted) != 1) {
        fprintf(stderr, "the tool's id is listed %u times\n%s\n", (unsigned)output_count(wanted), here.last.output);
        check_failures++;
    }
    expect_output("\"home\":\"forge:404\"", 1, "a repo of the account memberOf confirms");
    expect_output("\"account\":\"delta-mirror\",\"listed\":true,\"anonymous\":false,\"held\":true", 1,
                  "the confirmed account is held");
    expect_output("\"complete\":true", 1, "every account was read");
}

/**
 * Runs sync on the root init laid delta out in, with the copy at delta-mirror (403) still served: sync gives it init's
 * verdict, a warning, and the tool keeps its link and its checkout.
 */
static void expect_sync_keeps_the_copy_skipped(const char *root, const char *relative) {
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after init beside the copy");
    expect_output("warning copy-skipped: forge:403: copy-of", 1, "sync gives the copy init's verdict");
    expect_output("copy-linked", 0, "the copy is not taken for the repo naula linked");
    expect_output("id-contested", 0, "the id is not contested by its own copy");
    expect_path(root, "tool", 1, "the tool keeps its link");
    expect_path(root, relative, 0, "the tool keeps its checkout");
}

/** delta's tool is served in both of its accounts: init clones it once, by its id, and lays it out. */
static void init_clones_once_a_repo_two_accounts_of_its_org_list(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    char root[1024];
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:401"), 0, "init of an org whose two accounts list one repo");
    expect_output("already exists", 0, "the repo is cloned once");
    expect_output("copy-skipped: forge:403: copy-of", 1, "the home its history never admitted is a copy");
    char relative[128];
    checkout_of(tool, relative, NULL);
    expect_path(root, relative, 0, "the tool's one checkout");
    expect_sync_keeps_the_copy_skipped(root, relative);
}

/**
 * delta-mirror serves a fork of delta's tool under its id, one commit past it, whose repo.json lists itself: custody
 * never admitted that home, so it is refused as a copy, neither merged as a second home nor cloned.
 */
static void init_refuses_a_fork_of_its_id_in_a_second_account_of_its_org(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    char source[1024];
    char fork[1024];
    char url[1100];
    path_in(source, "delta-tool");
    path_in(fork, "delta-fork");
    snprintf(url, sizeof url, "file://%s", source);
    git(NULL, "clone", "--quiet", url, fork, NULL);
    commit_file("delta-fork", "repo.json",
                "{\"format\":4,\"name\":\"tool\",\"importName\":\"tool\",\"homes\":[{\"provider\":\"forge\","
                "\"account\":\"delta\"},{\"provider\":\"forge\",\"account\":\"delta-mirror\"}]}\n");
    path_in(served(403)->path, "delta-fork");
    char root[1024];
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:401"), 0, "init of an org whose second account holds a fork");
    expect_output("copy-skipped: forge:403", 1, "the fork is refused as a copy");
    expect_output("already exists", 0, "and never cloned");
    char relative[128];
    char checkout[1200];
    checkout_of(tool, relative, NULL);
    snprintf(checkout, sizeof checkout, "%s/%s", root, relative);
    char laid_out[65];
    char served_tip[65];
    revision(checkout, "HEAD", laid_out);
    revision(source, "HEAD", served_tip);
    check_text(laid_out, served_tip, "the checkout holds the admitted home's history, not the fork's");
    expect_sync_keeps_the_copy_skipped(root, relative);
    revision(checkout, "HEAD", laid_out);
    check_text(laid_out, served_tip, "sync leaves the checkout at the admitted home's history");
}

/**
 * Serves at delta-mirror (403) a fork of delta's tool one commit past it, its repo.json deleted and a file planted,
 * archived when asked; with `mirror_first` delta lists delta-mirror before its own account.
 */
static void make_unadopted_fork(int archived, int mirror_first) {
    char source[1024];
    char fork[1024];
    char url[1100];
    path_in(source, "delta-tool");
    path_in(fork, "delta-fork");
    snprintf(url, sizeof url, "file://%s", source);
    git(NULL, "clone", "--quiet", url, fork, NULL);
    git(fork, "rm", "--quiet", "--ignore-unmatch", "repo.json", NULL);
    commit_file("delta-fork", "planted.txt", "planted by whoever holds delta-mirror\n");
    path_in(served(403)->path, "delta-fork");
    served(403)->archived = archived;
    if (mirror_first) {
        commit_file("delta-docs", "repo.json",
                    "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\","
                    "\"account\":\"delta\"}],\"org\":{\"name\":\"delta\",\"accounts\":[{\"provider\":\"forge\","
                    "\"account\":\"delta-mirror\"},{\"provider\":\"forge\",\"account\":\"delta\"},{\"provider\":"
                    "\"forge\",\"account\":\"gamma\"}]}}\n");
    }
}

/** Lays delta out with the unadopted fork served beside its tool, and checks the fork is a copy and never cloned. */
static void expect_unadopted_fork_skipped(int archived, int mirror_first, const char *detail) {
    start_case();
    char tool[65];
    make_delta(tool);
    make_unadopted_fork(archived, mirror_first);
    char root[1024];
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:401"), 0, "init beside an unadopted fork of the tool");
    expect_output("copy-skipped: forge:403: copy-of", 1, "the fork is a copy");
    expect_output(detail, 1, "saying why custody never judged it");
    char relative[128];
    char planted[1400];
    checkout_of(tool, relative, NULL);
    snprintf(planted, sizeof planted, "%s/%s/planted.txt", root, relative);
    expect_path(root, relative, 0, "the tool is laid out");
    CHECK(!exists(planted));
    expect_sync_keeps_the_copy_skipped(root, relative);
    expect_output(detail, 1, "sync says why custody never judged it");
    CHECK(!exists(planted));
}

/** Serves at alpha a repo whose repo.json is of format 1, which naula no longer reads, archived when asked. */
static void serve_a_format_one_relic(int archived) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    const char *files[] = {"repo.json", "{\"format\":1,\"id\":\"forge:190\",\"importName\":\"relic\"}\n", NULL};
    make_repo("alpha-relic", files);
    serve(190, "alpha", "relic", "alpha-relic", NULL);
    served(190)->archived = archived;
}

static int scratch_holds(const char *store, const char *object) {
    char path[1200];
    snprintf(path, sizeof path, "%s/cache/history/%s", here.folder, store);
    const char *arguments[] = {"git", "cat-file", "-e", object, NULL};
    naula_run_result result;
    if (!exists(path) || !run_in(path, arguments, NULL, &result)) {
        return 0;
    }
    int held = result.exit_code == 0;
    naula_run_result_release(&result);
    return held;
}

/** The store of `kind` naula keeps for the repo it fetches from `folder`, relative to its history cache. */
static void own_store_of(const char *kind, const char *folder, char store[64]) {
    char url[1100];
    char hex[DOWNLOAD_SHA256_HEX_SIZE];
    download_sha256 hash;
    forge_url(folder, url);
    download_sha256_start(&hash);
    download_sha256_add(&hash, (const uint8_t *)url, strlen(url));
    download_sha256_hex(&hash, hex);
    snprintf(store, 64, "%s/%.16s.git", kind, hex);
}

static void commits_store_of(const char *folder, char store[64]) {
    own_store_of("commits", folder, store);
}

/** An unadopted repo of alpha holding a file of 200 KiB, whose id is all naula asks of its history. */
static void serve_an_unadopted_vast_repo(char tip[65], char noise[65]) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char vast[1024];
    char file[1100];
    here.fetches_alone = 1;
    make_orgs(alpha, beta_app, gamma);
    const char *files[] = {"readme.txt", "no repo.json here\n", NULL};
    make_repo("alpha-vast", files);
    path_in(vast, "alpha-vast");
    snprintf(file, sizeof file, "%s/noise.bin", vast);
    write_noise(file, 200 * 1024);
    git(vast, "add", "-A", NULL);
    git(vast, "commit", "--quiet", "-m", "noise", NULL);
    serve(191, "alpha", "vast", "alpha-vast", NULL);
    revision(vast, "HEAD", tip);
    revision(vast, "HEAD:noise.bin", noise);
}

static void init_reads_an_unadopted_repos_id_from_its_commits_alone(void) {
    start_case();
    char tip[65];
    char noise[65];
    char store[64];
    serve_an_unadopted_vast_repo(tip, noise);
    commits_store_of("alpha-vast", store);
    char root[1024];
    init_root(root);
    CHECK(scratch_holds(store, tip));
    CHECK(!scratch_holds(store, noise));
    CHECK(!scratch_holds("sha1.git", tip));
}

/** An adopted repo of alpha holding a file of 200 KiB and two versions of its repo.json. */
static void serve_an_adopted_vast_repo(char older[65], char newer[65], char noise[65]) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char vast[1024];
    char path[1100];
    char file[TEXT_SIZE];
    char changed[TEXT_SIZE + 2];
    make_orgs(alpha, beta_app, gamma);
    app_file(file, "vast", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("alpha-vast", files);
    path_in(vast, "alpha-vast");
    revision(vast, "HEAD:repo.json", older);
    snprintf(path, sizeof path, "%s/noise.bin", vast);
    write_noise(path, 200 * 1024);
    git(vast, "add", "-A", NULL);
    git(vast, "commit", "--quiet", "-m", "noise", NULL);
    snprintf(changed, sizeof changed, "%s\n", file);
    commit_file("alpha-vast", "repo.json", changed);
    serve(191, "alpha", "vast", "alpha-vast", NULL);
    revision(vast, "HEAD:repo.json", newer);
    revision(vast, "HEAD:noise.bin", noise);
}

static void init_reads_an_adopted_repos_custody_without_its_other_files(void) {
    start_case();
    char older[65];
    char newer[65];
    char noise[65];
    char store[64];
    serve_an_adopted_vast_repo(older, newer, noise);
    own_store_of("files", "alpha-vast", store);
    char root[1024];
    init_root(root);
    expect_output("repos-unread", 0, "the adopted repo is read");
    CHECK(scratch_holds(store, older));
    CHECK(scratch_holds(store, newer));
    CHECK(!scratch_holds(store, noise));
    CHECK(!scratch_holds("sha1.git", newer));
    char file[TEXT_SIZE];
    app_file(file, "vast", "alpha", NULL);
    strncat(file, "\n\n", sizeof file - strlen(file) - 1);
    commit_file("alpha-vast", "repo.json", file);
    revision(served(191)->path, "HEAD:repo.json", newer);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after a new version of the file");
    CHECK(scratch_holds(store, newer));
    CHECK(!scratch_holds(store, noise));
}

/** Commits `text` as the repo.json of alpha's vast repo and answers the id of that version. */
static void change_vast_file(const char *text, char version[65]) {
    char vast[1024];
    path_in(vast, "alpha-vast");
    commit_file("alpha-vast", "repo.json", text);
    revision(vast, "HEAD:repo.json", version);
}

/** With `log.diffMerges` off in a person's own configuration `git log -m` lists nothing a merge alone changed. */
static void init_reads_the_version_only_a_merge_holds_whatever_git_shows_of_merges(void) {
    start_case();
    char older[65];
    char newer[65];
    char noise[65];
    char merged[65];
    char store[64];
    char vast[1024];
    char file[TEXT_SIZE];
    serve_an_adopted_vast_repo(older, newer, noise);
    own_store_of("files", "alpha-vast", store);
    path_in(vast, "alpha-vast");
    app_file(file, "vast", "alpha", NULL);
    git(vast, "checkout", "--quiet", "-b", "side", "HEAD~1", NULL);
    commit_file("alpha-vast", "side.txt", "side\n");
    git(vast, "checkout", "--quiet", "main", NULL);
    git(vast, "merge", "--quiet", "--no-ff", "--no-commit", "side", NULL);
    strncat(file, "\n\n\n", sizeof file - strlen(file) - 1);
    change_vast_file(file, merged);
    app_file(file, "vast", "alpha", NULL);
    change_vast_file(file, newer);
    configure_git("[log]\n\tdiffMerges = off\n");
    char root[1024];
    init_root(root);
    expect_output("repos-unread", 0, "the repo is read");
    CHECK(scratch_holds(store, merged));
    CHECK(!scratch_holds("sha1.git", merged));
}

static void init_reads_a_hundred_versions_of_a_file_without_the_whole_history(void) {
    start_case();
    char older[65];
    char newer[65];
    char noise[65];
    char store[64];
    char vast[1024];
    char file[TEXT_SIZE];
    serve_an_adopted_vast_repo(older, newer, noise);
    own_store_of("files", "alpha-vast", store);
    path_in(vast, "alpha-vast");
    app_file(file, "vast", "alpha", NULL);
    size_t length = strlen(file);
    for (size_t count = 0; count < 100 && length + count + 2 < sizeof file; count++) {
        file[length + count] = ' ';
        file[length + count + 1] = '\0';
        change_vast_file(file, newer);
    }
    char root[1024];
    init_root(root);
    CHECK(scratch_holds(store, older));
    CHECK(scratch_holds(store, newer));
    CHECK(!scratch_holds(store, noise));
    CHECK(!scratch_holds("sha1.git", newer));
}

static void init_reads_a_repo_whose_file_was_once_a_folder(void) {
    start_case();
    char older[65];
    char newer[65];
    char noise[65];
    char store[64];
    char vast[1024];
    char file[TEXT_SIZE];
    serve_an_adopted_vast_repo(older, newer, noise);
    own_store_of("files", "alpha-vast", store);
    path_in(vast, "alpha-vast");
    git(vast, "rm", "--quiet", "repo.json", NULL);
    commit_file("alpha-vast", "repo.json/inside.txt", "a folder\n");
    git(vast, "rm", "--quiet", "-r", "repo.json", NULL);
    app_file(file, "vast", "alpha", NULL);
    change_vast_file(file, newer);
    char root[1024];
    init_root(root);
    expect_output("repos-unread", 0, "the folder is no version of the file");
    CHECK(scratch_holds(store, newer));
}

static void expect_odd_repo_stops_a_sync(void) {
    char root[1024];
    serve(104, "alpha", "odd", "alpha-odd", NULL);
    path_in(root, "root");
    CHECK(init_and_sync(root, "forge:101") != 0);
    expect_output("repo-file-unreadable", 1, "what is no file is never read as a repo without one");
    expect_absent(root, "tool", "nothing is laid out");
}

static void sync_refuses_a_repo_whose_file_is_a_folder_now(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    const char *files[] = {"repo.json/inside.txt", "a folder\n", NULL};
    make_repo("alpha-odd", files);
    expect_odd_repo_stops_a_sync();
}

static void sync_refuses_a_repo_whose_file_is_a_submodule_now(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char odd[1024];
    char entry[128];
    make_orgs(alpha, beta_app, gamma);
    const char *files[] = {"readme.txt", "no file\n", NULL};
    make_repo("alpha-odd", files);
    path_in(odd, "alpha-odd");
    snprintf(entry, sizeof entry, "160000,%.40s,repo.json", "1234567890123456789012345678901234567890");
    git(odd, "update-index", "--add", "--cacheinfo", entry, NULL);
    git(odd, "commit", "--quiet", "-m", "a submodule", NULL);
    expect_odd_repo_stops_a_sync();
}

/** Git says `missing` of a file a host kept back as of one that is not there, which custody would take for a drop. */
static void init_never_reads_a_repo_whose_host_keeps_a_version_of_its_file_back(void) {
    start_case();
    char older[65];
    char newer[65];
    char noise[65];
    char path[1200];
    serve_an_adopted_vast_repo(older, newer, noise);
    snprintf(path, sizeof path, "%s/.git/objects/%.2s/%s", served(191)->path, older, older + 2);
#if defined(_WIN32)
    CHECK(SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL));
#endif
    CHECK(remove(path) == 0);
    char root[1024];
    path_in(root, "root");
    naula("init", root, "forge:101", NULL);
    expect_output("fetch-failed", 1, "the version kept back is refused");
}

static void sync_reads_the_whole_history_where_the_commits_alone_are_broken(void) {
    start_case();
    char tip[65];
    char noise[65];
    char store[64];
    char head[1200];
    serve_an_unadopted_vast_repo(tip, noise);
    commits_store_of("alpha-vast", store);
    char root[1024];
    init_root(root);
    snprintf(head, sizeof head, "%s/cache/history/%s/HEAD", here.folder, store);
    write_text(head, "no ref\n");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync over a store git no longer opens");
    expect_output("repos-unread", 0, "the repo is still read");
    CHECK(scratch_holds("sha1.git", tip));
}

/** How many git processes ran under GIT_TRACE into `file`, each of which traces its own start. */
static size_t traced_gits(const char *file) {
    char line[4096];
    size_t count = 0;
    FILE *trace = fopen(file, "r");
    while (trace != NULL && fgets(line, sizeof line, trace) != NULL) {
        count += strstr(line, "trace: built-in:") != NULL;
    }
    if (trace != NULL) {
        fclose(trace);
    }
    return count;
}

/** Whether this git reads GIT_NO_LAZY_FETCH, new in 2.45. */
static int git_knows_no_lazy_fetch(void) {
    const char *arguments[] = {"git", "--version", NULL};
    naula_run_result result;
    int major = 0;
    int minor = 0;
    if (run_in(NULL, arguments, NULL, &result)) {
        if (sscanf(result.output, "git version %d.%d", &major, &minor) != 2) {
            major = 0;
        }
        naula_run_result_release(&result);
    }
    return major > 2 || (major == 2 && minor >= 45);
}

/** A shallow home lacks the commits past its cut, which git would ask it for one by one, each answer another such fetch. */
static void init_never_asks_a_shallow_repo_for_the_commits_it_lacks(void) {
    start_case();
    char tip[65];
    char noise[65];
    char source[1100];
    char shallow[1024];
    char trace[1100];
    char variable[1200];
    serve_an_unadopted_vast_repo(tip, noise);
    commit_file("alpha-vast", "more.txt", "a commit past the cut\n");
    forge_url("alpha-vast", source);
    path_in(shallow, "alpha-shallow");
    git(NULL, "clone", "--quiet", "--bare", "--depth", "2", source, shallow, NULL);
    git(shallow, "config", "uploadpack.allowFilter", "true", NULL);
    git(shallow, "config", "uploadpack.allowAnySHA1InWant", "true", NULL);
    path_in(served(191)->path, "alpha-shallow");
    path_in(trace, "trace.txt");
    snprintf(variable, sizeof variable, "GIT_TRACE=%s", trace);
    here.environment[0] = variable;
    char root[1024];
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 1, "init beside a shallow home");
    expect_output("history-incomplete", 1, "a shallow home is never taken for an empty one");
    CHECK(traced_gits(trace) > 0);
    CHECK(traced_gits(trace) < 500 || !git_knows_no_lazy_fetch());
}

static void repos_never_answers_from_an_earlier_fetch_where_the_home_is_now_shallow(void) {
    start_case();
    char tip[65];
    char noise[65];
    char url[1100];
    char shallow[1024];
    serve_an_unadopted_vast_repo(tip, noise);
    naula("repos", "forge:101", NULL);
    expect_output("homes forge:191", 1, "the whole home is read");
    commit_file("alpha-vast", "more.txt", "a commit the first fetch never saw\n");
    forge_url("alpha-vast", url);
    path_in(shallow, "alpha-shallow");
    git(NULL, "clone", "--quiet", "--bare", "--depth", "1", url, shallow, NULL);
    git(shallow, "config", "uploadpack.allowFilter", "true", NULL);
    path_in(served(191)->path, "alpha-vast");
    char kept[1024];
    path_in(kept, "alpha-vast-whole");
    CHECK(rename(served(191)->path, kept) == 0);
    CHECK(rename(shallow, served(191)->path) == 0);
    naula("repos", "forge:101", NULL);
    expect_output("unread history-incomplete", 1, "the shallow home is unread");
}

static size_t count_history_fetches_of(const char *trace, const char *url);

static void repos_tries_a_home_again_alone_whose_fetch_beside_others_failed(void) {
    start_case();
    char tip[65];
    char noise[65];
    char url[1100];
    char shallow[1024];
    char trace[1024];
    char variable[1100];
    serve_an_unadopted_vast_repo(tip, noise);
    here.fetches_alone = 0;
    commit_file("alpha-vast", "more.txt", "a commit past the cut\n");
    forge_url("alpha-vast", url);
    path_in(shallow, "alpha-shallow");
    git(NULL, "clone", "--quiet", "--bare", "--depth", "1", url, shallow, NULL);
    git(shallow, "config", "uploadpack.allowFilter", "true", NULL);
    path_in(served(191)->path, "alpha-shallow");
    path_in(trace, "together.json");
    snprintf(variable, sizeof variable, "GIT_TRACE2_EVENT=%s", trace);
    here.environment[0] = variable;
    naula("repos", "forge:101", NULL);
    here.environment[0] = NULL;
    expect_output("unread history-incomplete", 1, "the shallow home is unread");
    expect_output("homes forge:102", 1, "the home fetched beside it is read");
    CHECK(count_history_fetches_of(trace, "alpha-shallow") > 1);
}

static int names_a_remote(const char *store) {
    char path[1200];
    snprintf(path, sizeof path, "%s/cache/history/%s", here.folder, store);
    const char *arguments[] = {"git", "config", "--local", "--get-regexp", "^remote[.]", NULL};
    naula_run_result result;
    if (!run_in(path, arguments, NULL, &result)) {
        return 1;
    }
    int named = result.exit_code == 0;
    naula_run_result_release(&result);
    return named;
}

static void sync_reads_the_whole_history_where_the_commits_alone_are_too_slow(void) {
    expect_the_git_a_person_has();
    start_case();
    char tip[65];
    char noise[65];
    char store[64];
    serve_an_unadopted_vast_repo(tip, noise);
    commits_store_of("alpha-vast", store);
    char root[1024];
    char url[1100];
    char promisor[1200];
    char path[1200];
    init_root(root);
    forge_url("alpha-vast", url);
    snprintf(promisor, sizeof promisor, "remote.%s.promisor", url);
    snprintf(path, sizeof path, "%s/cache/history/%s", here.folder, store);
    git(path, "config", promisor, "true", NULL);
    CHECK(names_a_remote(store));
    here.environment[0] = "NAULA_TEST_COMMITS_TIME_LIMIT_MS=1";
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync whose commits-only fetch is too slow");
    expect_output("repos-unread", 0, "the repo is still read");
    CHECK(scratch_holds("sha1.git", tip));
    CHECK(!names_a_remote(store));
}

/** Leaves in the commits store the section of its host, as a filtered fetch cut short does. */
static void name_the_host_in(const char *store) {
    char url[1100];
    char promisor[1200];
    char path[1200];
    forge_url("alpha-vast", url);
    snprintf(promisor, sizeof promisor, "remote.%s.promisor", url);
    snprintf(path, sizeof path, "%s/cache/history/%s", here.folder, store);
    git(path, "config", promisor, "true", NULL);
}

static void sync_reads_the_commits_alone_again_after_a_git_was_killed(void) {
    start_case();
    char tip[65];
    char noise[65];
    char store[64];
    char locked[1200];
    serve_an_unadopted_vast_repo(tip, noise);
    commits_store_of("alpha-vast", store);
    char root[1024];
    init_root(root);
    name_the_host_in(store);
    snprintf(locked, sizeof locked, "%s/cache/history/%s/config.lock", here.folder, store);
    write_text(locked, "");
    commit_file("alpha-vast", "more.txt", "a commit the killed fetch never brought\n");
    revision(served(191)->path, "HEAD", tip);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after a git was killed");
    CHECK(scratch_holds(store, tip));
    CHECK(!scratch_holds("sha1.git", tip));
    CHECK(!names_a_remote(store) && !exists(locked));
}

static void a_git_killed_over_the_config_leaves_no_host_in_the_commits_store(void) {
    start_case();
    char tip[65];
    char noise[65];
    char store[64];
    serve_an_unadopted_vast_repo(tip, noise);
    commits_store_of("alpha-vast", store);
    char root[1024];
    init_root(root);
    name_the_host_in(store);
    here.environment[0] = "NAULA_TEST_PLANT_CONFIG_LOCK=1";
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync whose commits-only git is killed");
    CHECK(scratch_holds("sha1.git", tip));
    CHECK(!names_a_remote(store));
}

static void sync_reads_a_whole_history_again_after_a_git_was_killed(void) {
    start_case();
    char tip[65];
    char noise[65];
    char store[64];
    char path[1200];
    serve_an_unadopted_vast_repo(tip, noise);
    commits_store_of("alpha-vast", store);
    git(served(191)->path, "branch", "gone", NULL);
    char root[1024];
    init_root(root);
    snprintf(path, sizeof path, "%s/cache/history/%s/HEAD", here.folder, store);
    write_text(path, "no ref\n");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync that reads the whole history");
    CHECK(scratch_holds("sha1.git", tip));
    snprintf(path, sizeof path, "%s/cache/history/sha1.git/packed-refs.lock", here.folder);
    write_text(path, "");
    snprintf(path, sizeof path, "%s/cache/history/sha1.git/refs/naula/%.16s/main.lock", here.folder,
             store + strlen("commits/"));
    write_text(path, "");
    git(served(191)->path, "branch", "-D", "gone", NULL);
    commit_file("alpha-vast", "more.txt", "a commit the killed fetch never brought\n");
    revision(served(191)->path, "HEAD", tip);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after a git was killed");
    expect_output("repos-unread", 0, "the repo is still read");
    CHECK(scratch_holds("sha1.git", tip));
}

/** Serves at `account` an archived fork of alpha's tool, one commit past it, whose repo.json is of format 1. */
static void serve_an_archived_fork_of_the_tool(const char *account) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char url[1100];
    char fork[1024];
    make_orgs(alpha, beta_app, gamma);
    forge_url("alpha-tool", url);
    path_in(fork, "old-tool");
    git(NULL, "clone", "--quiet", url, fork, NULL);
    git(fork, "config", "uploadpack.allowFilter", "true", NULL);
    commit_file("old-tool", "repo.json", "{\"format\":1,\"id\":\"forge:192\",\"importName\":\"old-tool\"}\n");
    serve(192, account, "old-tool", "old-tool", NULL);
    served(192)->archived = 1;
}

/** Lays alpha out, and `held` beside it unless that is NULL, with the fork at `account`. */
static void expect_archived_fork_skipped(const char *account, const char *held) {
    start_case();
    serve_an_archived_fork_of_the_tool(account);
    char tool[65];
    char path[1024];
    char root[1024];
    char relative[128];
    path_in(path, "alpha-tool");
    root_commit(path, tool);
    init_root(root);
    if (held != NULL) {
        expect_exit(naula("hold", held, "--root", root, NULL), 0, "hold the org of the archived fork");
    }
    expect_output("copy-skipped: forge:192: copy-of", 1, "the fork is a copy");
    checkout_of(tool, relative, NULL);
    expect_path(root, relative, 0, "the tool is laid out");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after init");
    expect_output("id-contested", 0, "the tool is not contested by its archived fork");
    expect_output("copy-linked", 0, "the link is the tool's");
    expect_path(root, relative, 0, "the tool keeps its checkout");
}

static void init_skips_an_archived_fork_in_the_account_of_the_repo_it_forks(void) {
    expect_archived_fork_skipped("alpha", NULL);
}

static void sync_skips_an_archived_fork_in_the_account_of_another_org(void) {
    expect_archived_fork_skipped("beta", "forge:201");
}

/**
 * alpha's tool is laid out, gains work only its checkout holds, and is archived and renamed on its host; then a live
 * fork of it appears at `account`. With `origin` the checkout is one cloned by hand from there, keeping no naula-at.
 */
static void expect_archived_checkout_kept(const char *account, const char *origin) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char tool[65];
    char relative[128];
    char path[1200];
    char url[1100];
    char fork[1024];
    char file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    path_in(path, "alpha-tool");
    root_commit(path, tool);
    checkout_of(tool, relative, NULL);
    snprintf(path, sizeof path, "%s/%s", root, relative);
    git(path, "commit", "--quiet", "--allow-empty", "-m", "work only this checkout holds", NULL);
    if (origin != NULL) {
        git(path, "config", "--unset-all", "remote.origin.naula-at", NULL);
        git(path, "remote", "set-url", "origin", origin, NULL);
    }
    served(102)->archived = 1;
    snprintf(served(102)->name, sizeof served(102)->name, "old-tool");
    naula("sync", "--root", root, NULL);
    if (origin == NULL) {
        expect_path(root, "archive/tool", 0, "the archived tool's checkout is linked");
    }
    forge_url("alpha-tool", url);
    path_in(fork, "taker");
    git(NULL, "clone", "--quiet", url, fork, NULL);
    git(fork, "config", "uploadpack.allowFilter", "true", NULL);
    app_file(file, "taker", account, NULL);
    commit_file("taker", "repo.json", file);
    serve(290, account, "taker", "taker", NULL);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync beside a live fork of the archived tool");
    expect_output("left-alone id-held: ", 1, "the fork never takes the checkout");
    expect_path(root, relative, 0, "the archived tool keeps its checkout");
}

static void sync_never_gives_an_archived_repos_checkout_to_a_live_fork_in_its_account(void) {
    expect_archived_checkout_kept("alpha", NULL);
}

static void sync_never_gives_an_archived_repos_checkout_to_a_live_fork_in_another_org(void) {
    expect_archived_checkout_kept("beta", NULL);
}

static void sync_never_gives_a_hand_made_clone_of_an_archived_repo_to_a_live_fork(void) {
    expect_archived_checkout_kept("alpha", "git@forge.example:alpha/tool.git");
}

static void repos_lists_an_archived_fork_in_the_account_of_the_repo_it_forks_as_a_copy(void) {
    start_case();
    serve_an_archived_fork_of_the_tool("alpha");
    expect_exit(naula("repos", "forge:101", NULL), 0, "repos of alpha beside the archived fork");
    expect_output("copy forge:192 of git:", 1, "the fork is a copy, as init and sync judge it");
    expect_output("homes forge:102 forge:192", 0, "and never a home of the tool");
}

static void init_places_an_archived_repo_whose_file_it_cannot_read(void) {
    start_case();
    serve_a_format_one_relic(1);
    char root[1024];
    init_root(root);
    expect_output("repos-unread", 0, "an archived repo can never be converted, so its file is not asked for");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync beside it");
}

static void init_refuses_a_live_repo_whose_file_it_cannot_read(void) {
    start_case();
    serve_a_format_one_relic(0);
    char root[1024];
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 1, "a repo still of format 1");
    expect_output("repo-file-format-one", 1, "the repo to convert is named");
    expect_output("repos-unread", 1, "and nothing is laid out from part of a root");
}

static void init_skips_an_unadopted_fork_in_a_second_account_of_its_org(void) {
    expect_unadopted_fork_skipped(0, 0, "without its repo file");
}

static void init_skips_an_archived_fork_in_a_second_account_of_its_org(void) {
    expect_unadopted_fork_skipped(1, 0, "from an archived home");
}

static void init_skips_an_unadopted_fork_whose_account_is_listed_first(void) {
    expect_unadopted_fork_skipped(0, 1, "without its repo file");
}

/** Neither delta's tool nor the fork at delta-mirror states a repo file: the id is contested and neither is cloned. */
static void one_unadopted_id_in_two_accounts_of_its_org_is_refused(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    char source[1024];
    path_in(source, "delta-tool");
    git(source, "rm", "--quiet", "repo.json", NULL);
    git(source, "commit", "--quiet", "-m", "unadopt", NULL);
    make_unadopted_fork(0, 0);
    char root[1024];
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:401", NULL), 0, "init, which clones nothing yet");
    expect_output("id-contested", 1, "it names the contested id");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync with one unadopted id in two accounts");
    expect_output("id-contested", 1, "the id is contested");
    char relative[128];
    checkout_of(tool, relative, NULL);
    expect_absent(root, relative, "neither is cloned");
}

/**
 * delta-mirror serves the tool's history without its repo file: repos gives it the verdict init and sync give it, a
 * copy of the tool, and never lists it as one of the tool's homes.
 */
static void repos_lists_a_copy_in_another_account_with_its_verdict(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    set_role("gamma", "owner");
    make_unadopted_fork(0, 0);
    expect_exit(naula("repos", "forge:401", "--json", NULL), 0, "repos of delta beside the copy");
    char wanted[1024];
    snprintf(wanted, sizeof wanted,
             "{\"id\":\"git:%s\",\"name\":\"tool\",\"archived\":false,\"visible\":true,\"homes\":[{\"home\":\"forge:402\","
             "\"account\":\"delta\",\"name\":\"tool\",\"archived\":false,\"visible\":true}],\"copies\":[{\"home\":"
             "\"forge:403\",\"account\":\"delta-mirror\",\"name\":\"tool\",\"archived\":false,\"visible\":true,"
             "\"code\":\"copy-of\",\"detail\":\"it serves the history of an adopted repo without its repo file\"}]}",
             tool);
    expect_output(wanted, 1, "the copy is listed as a copy with its verdict");
    if (output_count("\"home\":\"forge:403\"") != 1) {
        fprintf(stderr, "forge:403 is listed %u times\n%s\n", (unsigned)output_count("\"home\":\"forge:403\""),
                here.last.output);
        check_failures++;
    }
    expect_exit(naula("repos", "forge:401", NULL), 0, "repos of delta as text");
    snprintf(wanted, sizeof wanted, "copy forge:403 of git:%s: copy-of: it serves the history of an adopted", tool);
    expect_output(wanted, 1, "the text names the copy and its verdict");
}

static void repos_leaves_out_an_account_the_org_does_not_hold(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    expect_exit(naula("repos", "forge:401", "--json", NULL), 1, "repos of delta");
    expect_output("\"complete\":false", 1, "a repo gamma hides from him could confirm delta");
    expect_output("\"account\":\"gamma\",\"listed\":true,\"anonymous\":false,\"held\":false,\"visibilityKnown\":true,"
                  "\"code\":\"account-not-owned\"",
                  1, "gamma is named and not held");
    expect_output("forge:405", 0, "gamma's repo is not delta's");
}

/** Every repo of gamma is archived, so none can be given a memberOf, and the person owns delta and gamma both. */
static void repos_holds_an_archive_account_its_owner_vouches_for(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    served(405)->archived = 1;
    set_role("gamma", "owner");
    expect_exit(naula("repos", "forge:401", "--json", NULL), 0, "repos of delta with its archive");
    expect_output("\"account\":\"gamma\",\"listed\":true,\"anonymous\":false,\"held\":true", 1, "gamma is held");
    expect_output("\"home\":\"forge:405\"", 1, "gamma's archived repo is delta's");
    expect_output("account-not-owned", 0, "no claim is refused");
    char root[1024];
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:401"), 0, "init delta");
    expect_output("account-not-owned", 0, "the layout holds gamma too");
}

/**
 * The file of an org a stranger keeps lists an account of the person running naula: owning that account alone, or the
 * org's account alone, confirms nothing.
 */
static void owning_one_of_the_two_accounts_confirms_nothing(void) {
    static const char *const roles[][2] = {
        {"none", "owner"}, {"member", "owner"}, {"owner", "member"}, {"owner", "absent"}};
    start_case();
    char tool[65];
    make_delta(tool);
    for (size_t index = 0; index < sizeof roles / sizeof roles[0]; index++) {
        set_role("delta", roles[index][0]);
        set_role("gamma", roles[index][1]);
        expect_exit(naula("repos", "forge:401", "--json", NULL), 1, "repos of a stranger's org");
        expect_output("\"complete\":false", 1, "the listing of an account he does not own may lack repos");
        expect_output("\"code\":\"account-not-owned\"", 1, "gamma is not the org's");
        expect_output("forge:405", 0, "gamma's repo is not listed");
    }
    set_role("delta", "none");
    set_role("gamma", "owner");
    char root[1024];
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:401"), 0, "init a stranger's org");
    expect_output("account-not-owned", 1, "the layout ignores the claim");
    expect_absent(root, "thing", "gamma's repo gets no link");
}

/** Every home the declaring repo admits must be the person's: a stranger serving the org file beside him is enough. */
static void an_org_also_served_by_a_stranger_captures_no_owned_account(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    commit_file("delta-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"delta\"},{\"provider\":\"forge\",\"account\":\"stranger\"}],\"org\":{\"name\":\"delta\",\"accounts\":["
                "{\"provider\":\"forge\",\"account\":\"delta\"},{\"provider\":\"forge\",\"account\":\"gamma\"}]}}\n");
    serve(406, "stranger", "docs", "delta-docs", NULL);
    set_role("gamma", "owner");
    set_role("stranger", "none");
    expect_exit(naula("repos", "forge:401", "--json", NULL), 0, "an org a stranger serves too");
    expect_output("\"code\":\"account-not-owned\"", 1, "gamma is not the org's");
    set_role("stranger", "owner");
    expect_exit(naula("repos", "forge:401", "--json", NULL), 0, "an org whose every home is his");
    expect_output("\"home\":\"forge:405\"", 1, "gamma's repo is the org's");
}

/** A repo of the owned account that declares another org, or names one with memberOf, wins over owning it. */
static void a_repo_naming_another_org_wins_over_owning_its_account(void) {
    static const char *const named[] = {
        "{\"format\":4,\"name\":\"thing\",\"importName\":\"thing\",\"homes\":[{\"provider\":\"forge\",\"account\":"
        "\"gamma\"}],\"org\":{\"memberOf\":{\"id\":\"git:6666666666666666666666666666666666666666\",\"at\":["
        "" AT("999") "]}}}\n",
        "{\"format\":4,\"name\":\"thing\",\"importName\":\"thing\",\"homes\":[{\"provider\":\"forge\",\"account\":"
        "\"gamma\"}],\"org\":{\"name\":\"other\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"other\"}]}}\n"};
    for (size_t index = 0; index < 2; index++) {
        start_case();
        char tool[65];
        make_delta(tool);
        set_role("gamma", "owner");
        commit_file("gamma-thing", "repo.json", named[index]);
        expect_exit(naula("repos", "forge:401", "--json", NULL), 0, "repos beside another org's repo");
        expect_output("\"code\":\"account-not-owned\"", 1, "gamma is not delta's");
        char root[1024];
        path_in(root, "root");
        expect_exit(init_and_sync(root, "forge:401"), 0, "init beside another org's repo");
        expect_output("account-not-owned", 1, "the layout leaves gamma to it");
    }
}

static void an_owner_the_host_does_not_name_confirms_nothing_and_is_no_complete_list(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    set_role("gamma", "timed_out");
    expect_exit(naula("repos", "forge:401", "--json", NULL), 1, "repos with an unheard owner");
    expect_output("\"complete\":false", 1, "the list never looks complete");
    expect_output("forge:405", 0, "gamma's repo is left out");
    set_role("gamma", "owner");
    commit_file("gamma-thing", "repo.json", "{ broken\n");
    expect_exit(naula("repos", "forge:401", "--json", NULL), 1, "repos with an unread file in the owned account");
    expect_output("\"complete\":false", 1, "what that file names is unknown");
}

static void two_held_orgs_listing_one_owned_account_hold_neither(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
                "{\"provider\":\"forge\",\"account\":\"gamma\"}]}}\n");
    commit_file("beta-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"beta\"}],\"org\":{\"name\":\"beta\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"},"
                "{\"provider\":\"forge\",\"account\":\"gamma\"}]}}\n");
    init_root(root);
    expect_path(root, "thing", 1, "the one org listing gamma holds it");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold a second org listing it");
    expect_output("member-of-contested", 1, "the account is contested");
    expect_absent(root, "thing", "alpha holds it no more");
    expect_absent(root, "beta/thing", "nor does beta");
}

/** check runs in CI, where no owner's credential is: with none it asks for no role and judges as before. */
static void check_never_counts_an_owner_as_a_confirmation(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    set_role("gamma", "owner");
    char reads[1100];
    char reads_variable[1200];
    path_in(reads, "reads.txt");
    snprintf(reads_variable, sizeof reads_variable, "NAULA_TEST_FORGE_READS=%s", reads);
    here.environment[0] = reads_variable;
    here.environment[1] = NO_CREDENTIAL;
    char repo[1024];
    path_in(repo, "gamma-thing");
    naula("check", "--repo", repo, "--home", "forge:405", NULL);
    expect_output("org-unheld", 1, "no org holds gamma");
    char asked[TEXT_SIZE];
    read_text(reads, asked, sizeof asked);
    expect_text(asked, "list_repos gamma", 1, "check read the account");
    expect_text(asked, "account_role", 0, "and asked nobody's role");
}

#define ORG_LISTING(name, other)                                                                                       \
    "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":\"" name       \
    "\"}],\"org\":{\"name\":\"" name "\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"" name                        \
    "\"},{\"provider\":\"forge\",\"account\":\"" other "\"}]}}\n"

/** A root holding alpha; alpha and beta both list gamma, the person owns every account, and gamma holds thing. */
static void init_root_owning_gamma(char *root) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    commit_file("alpha-docs", "repo.json", ORG_LISTING("alpha", "gamma"));
    commit_file("beta-docs", "repo.json", ORG_LISTING("beta", "gamma"));
    init_root(root);
    expect_path(root, "thing", 1, "alpha holds gamma");
}

/** An owner that did not answer decides nothing: the run refuses, and what is laid out stays as it is. */
static void an_unheard_owner_changes_nothing_laid_out(void) {
    start_case();
    char root[1024];
    init_root_owning_gamma(root);
    static const char *const unheard[] = {"timed_out", "rate_limited"};
    for (size_t index = 0; index < 2; index++) {
        set_role("gamma", unheard[index]);
        expect_exit(naula("sync", "--root", root, NULL), 1, "a sync that cannot hear gamma's owner");
        expect_output("repos-unread", 1, "it refuses as any unread answer does");
        expect_path(root, "thing", 1, "the link stays");
    }
    set_role("gamma", "timed_out");
    expect_exit(naula("sync", "--root", root, NULL), 1, "again");
    expect_output("unread forge:gamma: owner-unheard", 1, "it names the account");
    char fresh[1024];
    path_in(fresh, "fresh");
    expect_exit(init_and_sync(fresh, "forge:101"), 0, "a first init, where nothing of gamma is laid out");
    expect_output("warning owner-unheard: forge:gamma:", 1, "says whom it could not hear");
    expect_path(fresh, "docs", 1, "the rest is laid out");
    expect_absent(fresh, "thing", "and nothing of gamma");
    set_role("gamma", "owner");
    expect_exit(naula("sync", "--root", root, NULL), 0, "once the owner answers");
    expect_path(root, "thing", 1, "the link is still there");
}

static void an_unheard_owner_gives_a_contested_account_to_no_org(void) {
    start_case();
    char root[1024];
    init_root_owning_gamma(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta, which owns gamma too");
    expect_absent(root, "thing", "neither holds it");
    set_role("beta", "timed_out");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync that cannot hear beta's owner");
    expect_output("warning owner-unheard: forge:gamma:", 1, "it says so");
    expect_absent(root, "thing", "alpha does not take it");
    expect_absent(root, "beta/thing", "nor does beta");
}

/** gamma's own repo names alpha with memberOf, which holds gamma whatever its owner's role is. */
static void an_account_a_repo_confirms_waits_for_no_owner(void) {
    start_case();
    char root[1024];
    init_root_owning_gamma(root);
    char path[1024];
    char alpha[65];
    char extra[TEXT_SIZE];
    char text[TEXT_SIZE];
    path_in(path, "alpha-docs");
    root_commit(path, alpha);
    snprintf(extra, sizeof extra, ",\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}}", alpha);
    app_file(text, "thing", "gamma", extra);
    commit_file("gamma-thing", "repo.json", text);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync with gamma confirmed");
    set_role("gamma", "timed_out");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a silent owner nobody needs to hear");
    expect_output("owner-unheard", 0, "is no question");
    expect_path(root, "thing", 1, "gamma stays held");
    naula("repos", "forge:101", "--json", NULL);
    expect_output("\"account\":\"gamma\",\"listed\":true,\"anonymous\":false,\"held\":true", 1, "repos agrees");
}

/** The root holds alpha, whose file holds beta too; once beta is released its extra account concerns the root no more. */
static void a_released_orgs_extra_account_waits_for_no_owner(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char path[1024];
    char beta[65];
    char docs[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    commit_file("beta-docs", "repo.json", ORG_LISTING("beta", "gamma"));
    path_in(path, "beta-docs");
    root_commit(path, beta);
    snprintf(docs, sizeof docs,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"hold\":[{\"id\":\"git:%s\",\"at\":[" AT("201") "]}]}}\n",
             beta);
    commit_file("alpha-docs", "repo.json", docs);
    init_root(root);
    expect_path(root, "beta/thing", 1, "beta holds gamma");
    set_role("gamma", "timed_out");
    expect_exit(naula("release", "beta", "--root", root, NULL), 0, "release beta");
    expect_absent(root, "beta/thing", "its links go");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after it");
    expect_output("gamma", 0, "never speaks of gamma");
}

static void checkout_below_root(const char *folder, char *relative) {
    char path[1024];
    char hex[65];
    path_in(path, folder);
    root_commit(path, hex);
    checkout_of(hex, relative, NULL);
}

/**
 * A refused question, as a host under single sign-on answers it, names no owner and denies none: it blocks no run, and
 * what an earlier one laid out from gamma stays, whichever of the two accounts it was asked of.
 */
static void expect_a_role_untold_keeps_what_is_laid_out(const char *account, const char *variable) {
    start_case();
    char root[1024];
    char checkout[128];
    char line[128];
    init_root_owning_gamma(root);
    checkout_below_root("gamma-thing", checkout);
    if (variable == NULL) {
        set_role(account, "forbidden");
    } else {
        here.environment[0] = FIXTURE_CREDENTIAL;
        here.environment[1] = variable;
    }
    snprintf(line, sizeof line, "warning listing-may-hide: forge:%s:", account);
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 0, "a sync whose role question has no definite answer");
        CHECK(output_count(line) == 1);
        CHECK(output_count("warning owner-untold: forge:gamma:") == 1);
        expect_output("owner-unheard", 0, "a refusal is no silence");
        expect_path(root, "docs", 1, "alpha's links stay");
        expect_path(root, "thing", 1, "gamma's link stays");
        expect_path(root, checkout, 0, "and its checkout where it was");
    }
}

static void a_refused_role_of_the_declaring_account_keeps_what_is_laid_out(void) {
    expect_a_role_untold_keeps_what_is_laid_out("alpha", NULL);
}

static void a_refused_role_of_the_extra_account_keeps_what_is_laid_out(void) {
    expect_a_role_untold_keeps_what_is_laid_out("gamma", NULL);
}

static void a_host_that_tells_no_roles_any_more_keeps_what_is_laid_out(void) {
    expect_a_role_untold_keeps_what_is_laid_out("gamma", "NAULA_TEST_FORGE_NO_ROLES=1");
}

/** beta owns gamma too, so with alpha's owner untold gamma may be contested: beta never takes what alpha laid out. */
static void a_refused_role_gives_its_account_to_no_rival(void) {
    start_case();
    char root[1024];
    char checkout[128];
    init_root_owning_gamma(root);
    checkout_below_root("gamma-thing", checkout);
    set_role("alpha", "forbidden");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta, which owns gamma too");
    expect_path(root, "beta/app", 1, "beta is laid out");
    expect_absent(root, "beta/thing", "without gamma");
    expect_path(root, "thing", 1, "which alpha keeps");
    expect_path(root, checkout, 0, "checkout and all");
}

static void expect_a_denied_role_lets_go(const char *account, const char *role) {
    start_case();
    char root[1024];
    init_root_owning_gamma(root);
    set_role(account, role);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a host that names him no owner");
    expect_absent(root, "thing", "gamma is let go");
    expect_path(root, "docs", 1, "alpha's own links stay");
}

/** What lets go of an account is a host naming him no owner of it or of the declaring one. */
static void a_denied_role_of_the_declaring_account_lets_go(void) {
    expect_a_denied_role_lets_go("alpha", "none");
}

static void a_denied_role_of_the_extra_account_lets_go(void) {
    expect_a_denied_role_lets_go("gamma", "member");
}

/** And a file that lists it no more, whatever nobody told of its owner. */
static void a_file_that_lists_an_account_no_more_lets_go(void) {
    start_case();
    char root[1024];
    init_root_owning_gamma(root);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}}\n");
    set_role("alpha", "forbidden");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", NULL), 0, "a file that lists gamma no more");
    expect_absent(root, "thing", "gamma is let go");
}

/** What a run asks a host about an account's owner is asked once, whatever it answers. */
static void a_run_asks_each_accounts_role_once(void) {
    static const char *const answers[] = {"owner", "none", "forbidden", "timed_out"};
    start_case();
    char root[1024];
    init_root_owning_gamma(root);
    commit_file("gamma-thing", "repo.json",
                "{\"format\":4,\"name\":\"thing\",\"importName\":\"thing\",\"topics\":[\"x\"]}\n");
    char reads[1100];
    char reads_variable[1200];
    path_in(reads, "reads.txt");
    snprintf(reads_variable, sizeof reads_variable, "NAULA_TEST_FORGE_READS=%s", reads);
    here.environment[0] = reads_variable;
    for (size_t index = 0; index < sizeof answers / sizeof answers[0]; index++) {
        set_role("gamma", answers[index]);
        remove(reads);
        naula("sync", "--root", root, NULL);
        static char asked[TEXT_SIZE * 8];
        read_text(reads, asked, sizeof asked);
        static const char *const questions[] = {"account_role alpha 0", "account_role gamma 0"};
        for (size_t each = 0; each < 2; each++) {
            const char *first = strstr(asked, questions[each]);
            CHECK(first != NULL);
            CHECK(first == NULL || strstr(first + 1, questions[each]) == NULL);
        }
    }
}

/** delta's file states a second home, in the account of a stranger; the person owns delta and gamma. */
static void make_delta_beside_a_stranger(void) {
    char tool[65];
    make_delta(tool);
    commit_file("delta-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"delta\"},{\"provider\":\"forge\",\"account\":\"stranger\"}],\"org\":{\"name\":\"delta\",\"accounts\":["
                "{\"provider\":\"forge\",\"account\":\"delta\"},{\"provider\":\"forge\",\"account\":\"gamma\"}]}}\n");
    serve(406, "stranger", "docs", "delta-docs", NULL);
    served(406)->timed_out = 1;
    set_role("gamma", "owner");
}

/** A stranger decides whether his host answers, so his silence never makes the org the person's alone. */
static void a_stated_home_that_stays_silent_is_still_counted(void) {
    start_case();
    make_delta_beside_a_stranger();
    set_role("stranger", "none");
    expect_exit(naula("repos", "forge:401", "--json", NULL), 0, "a silent home in a stranger's account");
    expect_output("\"code\":\"account-not-owned\"", 1, "gamma is not the org's");
    char root[1024];
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:401"), 0, "init beside the silent stranger");
    expect_absent(root, "thing", "gamma's repo is not laid out");

    static const char *const unheard[] = {"timed_out", "owner"};
    for (size_t index = 0; index < 2; index++) {
        start_case();
        make_delta_beside_a_stranger();
        set_role("stranger", unheard[index]);
        expect_exit(naula("repos", "forge:401", "--json", NULL), 1, "a home nothing is known of");
        expect_output("\"complete\":false", 1, "the list says so");
        expect_output("forge:405", 0, "gamma's repo is left out");
        path_in(root, "root");
        expect_exit(init_and_sync(root, "forge:401"), 0, "init, where nothing of gamma is laid out");
        expect_output("warning owner-unheard: forge:gamma:", 1, "says what is unknown");
        expect_absent(root, "thing", "and holds nothing on that ground");
    }
}

/** The tool is gone from the answers of a credential, or of none, that is not shown to see every repo of alpha. */
static void expect_hidden_repos_kept(const char *credential, const char *hides, const char *role) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_path(root, "tool", 1, "the tool is linked");
    served(102)->gone = 1;
    here.environment[0] = credential;
    here.environment[1] = hides;
    set_role("alpha", role);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a repo that may only be hidden fails no run");
    expect_path(root, "tool", 1, "the link stays");
    expect_output("orphaned-checkout", 0, "the repo is never called deleted");
    expect_output("no-home-found", 0, "nor is its home called missing");
    expect_output("note repo-may-be-hidden:", 1, "it is noted");
    CHECK(output_count("warning listing-may-hide") == 1);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold goes on");
    expect_output("listing-may-hide", 1, "with the warning");
    expect_path(root, "beta/app", 1, "beta is laid out");
    expect_path(root, "tool", 1, "the link still stays");
    expect_exit(naula("release", "beta", "--root", root, NULL), 0, "a release goes on too");
    expect_absent(root, "beta/app", "and unlinks what it released");
    expect_path(root, "tool", 1, "and nothing else");
    here.environment[0] = NULL;
    here.environment[1] = NULL;
    set_role("alpha", "owner");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a credential that sees every repo");
    expect_output("orphaned-checkout", 1, "the repo is gone");
    expect_absent(root, "tool", "and its link with it");
}

static void a_listing_that_may_hide_repos_removes_nothing(void) {
    expect_hidden_repos_kept(FIXTURE_CREDENTIAL, "NAULA_TEST_FORGE_TOKEN_HIDES=1", "owner");
}

static void a_listing_made_with_no_credential_removes_nothing(void) {
    expect_hidden_repos_kept(NO_CREDENTIAL, NULL, "owner");
}

/** Nothing in another person's credential says so: only who owns the account does. */
static void a_listing_by_another_person_removes_nothing(void) {
    expect_hidden_repos_kept(FIXTURE_CREDENTIAL, NULL, "none");
}

static void a_listing_by_a_member_removes_nothing(void) {
    expect_hidden_repos_kept(FIXTURE_CREDENTIAL, NULL, "member");
}

static void a_listing_whose_owner_is_refused_removes_nothing(void) {
    expect_hidden_repos_kept(FIXTURE_CREDENTIAL, NULL, "forbidden");
}

static void a_listing_whose_owner_is_silent_removes_nothing(void) {
    expect_hidden_repos_kept(FIXTURE_CREDENTIAL, NULL, "timed_out");
}

static void a_listing_by_a_host_without_roles_removes_nothing(void) {
    expect_hidden_repos_kept(FIXTURE_CREDENTIAL, "NAULA_TEST_FORGE_NO_ROLES=1", "owner");
}

/** beta is another person's; alpha is his own, so a repo alpha's listing lacks is gone although beta's may lack some. */
static void an_account_listed_whole_is_believed_beside_one_that_may_hide(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    set_role("beta", "none");
    served(102)->gone = 1;
    served(202)->gone = 1;
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync");
    expect_absent(root, "tool", "alpha's deleted tool is unlinked");
    CHECK(output_count("note orphaned-checkout") == 1);
    expect_path(root, "beta/app", 1, "beta's app may only be hidden");
    CHECK(output_count("note repo-may-be-hidden") == 1);
}

/** alpha's beta vanished for a credential that may not see it, and its link sits where the org beta goes. */
static void a_link_kept_for_a_hidden_repo_says_so_where_an_org_goes(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char text[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    app_file(text, "beta", "alpha", NULL);
    const char *files[] = {"repo.json", text, NULL};
    make_repo("alpha-beta", files);
    serve(103, "alpha", "beta", "alpha-beta", NULL);
    init_root(root);
    expect_path(root, "beta", 1, "the repo beta is linked");
    served(103)->gone = 1;
    set_role("alpha", "none");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 1, "hold the org beta");
    expect_output("path-occupied", 1, "its folder is taken");
    expect_output("naula keeps for a repo it cannot see", 1, "by a link naula kept");
    expect_output("has no record of making", 0, "which it did make");
    expect_output("run naula sync with a credential of the account's owner, or remove the link by hand", 1,
                  "what clears it");
    set_role("alpha", "owner");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync with the owner's credential");
    expect_absent(root, "beta", "clears it");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta again");
    expect_path(root, "beta/app", 1, "beta is laid out");
}

/** The tool was deleted and another repo took its name, seen by a credential that may not see every repo of alpha. */
static void a_repo_named_like_a_hidden_one_is_told_why_it_gets_no_link(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char text[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    served(102)->gone = 1;
    app_file(text, "tool", "alpha", ",\"topics\":[\"tools\"],\"description\":\"remade\"");
    const char *files[] = {"repo.json", text, "x", "another history\n", NULL};
    make_repo("alpha-tool-two", files);
    serve(104, "alpha", "tool", "alpha-tool-two", "\"tools\"");
    set_role("alpha", "none");
    naula("sync", "--root", root, NULL);
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 0, "a sync beside the kept link");
        expect_output("tool gets no link", 1, "the new repo is named");
        expect_output("naula keeps for a repo it cannot see", 1, "with the reason");
        expect_output("has no record of making", 0, "naula made that link");
    }
    set_role("alpha", "owner");
    expect_exit(naula("sync", "--root", root, NULL), 0, "with the owner's credential");
    expect_output("gets no link", 0, "nothing is in the way");
    expect_path(root, "tool", 1, "the new tool is linked");
}

/** The credential git held is gone for one run: the private repos it showed stay laid out, and each account is named. */
static void a_run_that_lost_its_credential_names_each_account_once(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    served(102)->is_private = 1;
    served(202)->is_private = 1;
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    expect_path(root, "tool", 1, "alpha's private tool is linked");
    here.environment[0] = NO_CREDENTIAL;
    expect_exit(naula("sync", "--root", root, NULL), 0, "the run goes on");
    CHECK(output_count("warning listing-may-hide: forge:alpha:") == 1);
    CHECK(output_count("warning listing-may-hide: forge:beta:") == 1);
    expect_path(root, "tool", 1, "alpha's private tool stays");
    expect_path(root, "beta/app", 1, "and beta's private app");
    here.environment[0] = NULL;
    expect_exit(naula("sync", "--root", root, NULL), 0, "with the credential back");
    expect_output("listing-may-hide", 0, "nothing is hidden");
    expect_path(root, "tool", 1, "and everything is as it was");
}

static void repos_never_calls_a_listing_that_may_hide_repos_complete(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    set_role("gamma", "owner");
    here.environment[0] = FIXTURE_CREDENTIAL;
    expect_exit(naula("repos", "forge:401", "--json", NULL), 0, "a credential that sees every repo");
    here.environment[1] = "NAULA_TEST_FORGE_TOKEN_HIDES=1";
    expect_exit(naula("repos", "forge:401", "--json", NULL), 1, "one that may not");
    expect_output("\"complete\":false", 1, "the list says so");
    expect_output("\"code\":\"listing-may-hide\"", 1, "and why");
    expect_output("\"home\":\"forge:402\"", 1, "what it lists is still listed");
}

/** A repo the credential hides in gamma may name another org, so owning gamma does not settle it; what is linked stays. */
static void owning_an_account_whose_listing_may_hide_repos_confirms_nothing(void) {
    start_case();
    char root[1024];
    init_root_owning_gamma(root);
    here.environment[0] = FIXTURE_CREDENTIAL;
    here.environment[1] = "NAULA_TEST_FORGE_TOKEN_HIDES=1";
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync with it goes on");
    expect_path(root, "thing", 1, "what was laid out stays");
    char fresh[1024];
    path_in(fresh, "fresh");
    expect_exit(init_and_sync(fresh, "forge:101"), 0, "a first init with it");
    expect_absent(fresh, "thing", "lays out nothing on that ground");
    expect_exit(naula("repos", "forge:101", "--json", NULL), 1, "repos with it");
    expect_output("forge:301", 0, "leaves gamma's repo out");
}

/** gamma holds a fork of delta's own declaring repo and one of a repo of another org: copies, which say nothing. */
static void a_copy_in_an_owned_account_names_no_org(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    set_role("gamma", "owner");
    char from[1024];
    char to[1024];
    path_in(from, "delta-docs");
    path_in(to, "gamma-fork");
    git(NULL, "clone", "--quiet", from, to, NULL);
    serve(407, "gamma", "docs-fork", "gamma-fork", NULL);
    served(407)->fork_parent = 401;
    char text[TEXT_SIZE];
    app_file(text, "foreign", "elsewhere",
             ",\"org\":{\"memberOf\":{\"id\":\"git:6666666666666666666666666666666666666666\",\"at\":[" AT("999") "]}}");
    const char *files[] = {"repo.json", text, NULL};
    make_repo("foreign", files);
    path_in(from, "foreign");
    path_in(to, "foreign-fork");
    git(NULL, "clone", "--quiet", from, to, NULL);
    serve(408, "elsewhere", "foreign", "foreign", NULL);
    serve(409, "gamma", "foreign", "foreign-fork", NULL);
    served(409)->fork_parent = 408;
    naula("repos", "forge:401", "--json", NULL);
    expect_output("\"account\":\"gamma\",\"listed\":true,\"anonymous\":false,\"held\":true", 1, "repos holds gamma");
    expect_output("\"home\":\"forge:405\"", 1, "and lists its repo");
    char root[1024];
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:401"), 0, "init");
    expect_path(root, "thing", 1, "the layout holds gamma as well");
}

static void repos_finds_its_accounts_whatever_their_case(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    commit_file("delta-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"delta\"}],\"org\":{\"name\":\"delta\",\"accounts\":[{\"provider\":\"forge\","
                "\"account\":\"Delta\"}]}}\n");
    set_role("delta", "none");
    expect_exit(naula("repos", "forge:401", "--json", NULL), 1, "an account written in another case, not his own");
    expect_output("\"account\":\"Delta\",\"listed\":true,\"anonymous\":false,\"held\":true", 1, "is the same account");
}

/** The sub-org's entry waits for its acceptance, and alpha does not take the account meanwhile. */
static void owning_an_account_a_suborg_entry_lists_holds_it_for_nobody(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
                "{\"provider\":\"forge\",\"account\":\"gamma\"}],\"suborgs\":{\"sub\":{\"accounts\":[{\"provider\":"
                "\"forge\",\"account\":\"gamma\"}]}}}}\n");
    init_root(root);
    expect_absent(root, "thing", "alpha does not hold gamma");
    expect_absent(root, "sub/thing", "nor does sub yet");
    expect_exit(naula("repos", "forge:101", "--json", NULL), 0, "repos agrees");
    expect_output("forge:301", 0, "gamma's repo is nobody's");
}

/** Ownership lays gamma's repos out and lets nothing be written there: said once, and the other repos are brought on. */
static void an_account_held_for_the_layout_alone_is_said_once(void) {
    start_case();
    char root[1024];
    init_root_owning_gamma(root);
    commit_file("gamma-thing", "repo.json",
                "{\"format\":4,\"name\":\"thing\",\"importName\":\"thing\",\"topics\":[\"x\"]}\n");
    char text[TEXT_SIZE];
    app_file(text, "other", "gamma", ",\"topics\":[\"x\"]");
    const char *files[] = {"repo.json", text, NULL};
    make_repo("gamma-other", files);
    serve(302, "gamma", "other", "gamma-other", NULL);
    naula("sync", "--root", root, NULL);
    read_forge();
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync with two such repos");
    CHECK(error_count("account-layout-only: forge:gamma") == 1);
    expect_output("--accept-home forge:gamma", 1, "it says what to do");
    expect_output("home-unaccepted", 0, "no line for one of the repos");
    expect_output("homes-underivable", 0, "nor for the other");
    read_forge();
    CHECK(log_holds("topics 102 1") == 1);
    CHECK(log_holds("topics 302 1") == 0);
    naula("sync", "--root", root, "--accept-home", "forge:gamma", NULL);
    read_forge();
    CHECK(log_holds("topics 302 1") == 1);
}

static const forge_repo *served_as(const char *account, const char *name);

/** alpha's own tool asks for a new home in gamma, which is an act to allow and no repo gamma already serves. */
static void a_home_asked_for_in_an_owned_account_is_named_with_its_repo(void) {
    start_case();
    char root[1024];
    char tool[65];
    char path[1024];
    char checkout[128];
    init_root_owning_gamma(root);
    path_in(path, "alpha-tool");
    root_commit(path, tool);
    checkout_of(tool, checkout, NULL);
    char text[TEXT_SIZE];
    app_file(text, "thing", "gamma", ",\"topics\":[\"x\"]");
    commit_file("gamma-thing", "repo.json", text);
    commit_file("alpha-tool", "repo.json",
                "{\"format\":4,\"name\":\"tool\",\"importName\":\"tool\",\"homes\":[{\"provider\":\"forge\",\"account\":"
                "\"alpha\"},{\"provider\":\"forge\",\"account\":\"gamma\"}],\"topics\":[\"tools\"]}\n");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a home nobody allowed");
    char line[256];
    snprintf(line, sizeof line, "%s: home-unaccepted: the file asks to create the repo in forge:gamma", checkout);
    expect_output(line, 1, "the repo and the act are named");
    CHECK(error_count("account-layout-only: forge:gamma") == 1);
    expect_output("so 1 of them keep", 1, "and only gamma's own repo is counted");
    read_forge();
    CHECK(served_as("gamma", "tool") == NULL);
}

static void repos_lists_a_private_repo_only_with_a_credential_and_marks_it_not_visible(void) {
    start_case();
    char tool[65];
    make_delta(tool);
    set_role("gamma", "owner");
    const char *secret_files[] = {"README.md", "secret\n", NULL};
    make_repo("delta-secret", secret_files);
    serve(406, "delta", "secret", "delta-secret", NULL);
    served(406)->is_private = 1;
    here.environment[0] = NO_CREDENTIAL;
    expect_exit(naula("repos", "forge:401", "--json", NULL), 1, "anonymous listing");
    expect_output("\"complete\":false", 1, "a list that lacks every private repo is not complete");
    expect_exit(naula("repos", "forge:401", NULL), 1, "anonymous text listing");
    expect_output("account forge:delta listed anonymously", 1, "the listing says it was anonymous");
    expect_output("forge:406", 0, "the private repo is absent without a credential");
    here.environment[0] = FIXTURE_CREDENTIAL;
    expect_exit(naula("repos", "forge:401", "--json", NULL), 0, "listing with a credential");
    expect_output("\"account\":\"delta\",\"listed\":true,\"anonymous\":false", 1, "the listing used the credential");
    expect_output("\"name\":\"secret\",\"archived\":false,\"visible\":false", 1, "the private repo is not visible");
    expect_output("\"home\":\"forge:402\",\"account\":\"delta\",\"name\":\"tool\",\"archived\":false,\"visible\":true", 1,
                  "a public repo stays visible");
}

static void repos_finds_an_org_by_name_in_the_root(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("repos", "beta", "--root", root, NULL), 1, "an org the root does not hold yet");
    expect_exit(naula("repos", "alpha", "--root", root, NULL), 0, "the top org by name");
    expect_output("forge:102", 1, "alpha's tool");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    expect_exit(naula("repos", "beta", "--root", root, "--json", NULL), 0, "repos of beta by name");
    expect_output("\"org\":\"beta\"", 1, "the org named");
    expect_output("\"home\":\"forge:202\"", 1, "beta's app");
    expect_output("forge:102", 0, "nothing of alpha");
    expect_exit(naula("repos", "nobody", "--root", root, NULL), 1, "an org the root does not hold");
    expect_output("org-not-held", 1, "the refusal names why");
}

static void expect_stamp_line(const char *key, const char *value, const char *label) {
    char line[1400];
    snprintf(line, sizeof line, "%s=%s\n", key, value);
    char crlf[1400];
    snprintf(crlf, sizeof crlf, "%s=%s\r\n", key, value);
    int found = here.last.output != NULL &&
                (strstr(here.last.output, line) != NULL || strstr(here.last.output, crlf) != NULL);
    if (!found) {
        fprintf(stderr, "%s: the output lacks the line %s=%s\nstdout:\n%s\nstderr:\n%s\n", label, key, value,
                here.last.output == NULL ? "" : here.last.output, here.last.error == NULL ? "" : here.last.error);
        CHECK(found);
    }
}

static void stamp_prints_the_coordinates_a_release_takes(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"registries\":{\"npm\":\"alpha\",\"maven\":\"com.alpha\"}", alpha);
    char repo[1024];
    char hub_root[65];
    char url[1100];
    served_file("hub", 102, "alpha", "hub",
                "{\"format\":4,\"name\":\"hub\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", repo);
    root_commit(repo, hub_root);
    forge_url("hub", url);
    char local[1024];
    clone_and_change("hub", "local", "{\"format\":4,\"name\":\"hub\"}\n", local);
    expect_exit(naula("stamp", local, NULL), 0, "a repo stating no registries");
    char id[80];
    snprintf(id, sizeof id, "git:%s", hub_root);
    expect_stamp_line("id", id, "the id its history gives");
    expect_stamp_line("name", "hub", "the name");
    expect_stamp_line("importName", "hub", "the import name defaults to the name");
    expect_stamp_line("npm_scope", "alpha", "the npm scope its org gives");
    expect_stamp_line("package_name", "hub", "the package is the import name");
    expect_stamp_line("repository_url", url, "the clone url of the home serving the true tip");
    expect_stamp_line("maven_group", "com.alpha", "the maven group its org gives");
    expect_stamp_line("artifact_id", "hub", "the artifact is the import name");
    char json[2400];
    snprintf(json, sizeof json,
             "{\"id\":\"%s\",\"name\":\"hub\",\"importName\":\"hub\",\"npm_scope\":\"alpha\",\"package_name\":\"hub\","
             "\"repository_url\":\"%s\",\"maven_group\":\"com.alpha\",\"artifact_id\":\"hub\"}",
             id, url);
    expect_exit(naula("stamp", local, "--json", NULL), 0, "the same as json");
    expect_output(json, 1, "one object, its members in order");

    served_file("kit", 103, "alpha", "kit",
                "{\"format\":4,\"name\":\"kit\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
                "\"registries\":{\"npm\":\"kit\"}}\n",
                repo);
    expect_exit(naula("stamp", repo, NULL), 0, "a repo stating its own npm scope");
    expect_stamp_line("npm_scope", "kit", "the repo's own scope wins");
    expect_stamp_line("maven_group", "com.alpha", "the member it leaves out is still its org's");

    served_file("lib", 104, "alpha", "lib",
                "{\"format\":4,\"name\":\"lib\",\"importName\":\"lib-core\",\"homes\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\"}]}\n",
                repo);
    expect_exit(naula("stamp", repo, NULL), 0, "a repo stating its import name");
    expect_stamp_line("name", "lib", "the name stays");
    expect_stamp_line("importName", "lib-core", "the stated import name");
    expect_stamp_line("package_name", "lib-core", "the package follows the import name");
    expect_stamp_line("artifact_id", "lib-core", "the artifact follows the import name");

    served_file("loose", 301, "zeta", "loose",
                "{\"format\":4,\"name\":\"loose\",\"homes\":[{\"provider\":\"forge\",\"account\":\"zeta\"}]}\n", repo);
    expect_exit(naula("stamp", repo, "--json", NULL), 0, "a repo no org holds");
    expect_output("\"npm_scope\":\"\"", 1, "no npm scope from anywhere");
    expect_output("\"maven_group\":\"\"", 1, "no maven group from anywhere");
}

/** The file leaves its home to its org, so the remote alone says where the clone is from; the url stamped is the home's. */
static void stamp_finds_the_home_of_an_ssh_clone(void) {
    start_case();
    const char *files[] = {"repo.json", "{\"format\":4,\"name\":\"hub\"}\n", NULL};
    char local[1024];
    char url[1100];
    make_repo("hub", files);
    serve(102, "alpha", "hub", "hub", NULL);
    forge_url("hub", url);
    path_in(local, "local");
    git(NULL, "clone", "--quiet", url, local, NULL);
    git(local, "remote", "set-url", "origin", "git@forge.invalid:alpha/hub.git", NULL);
    expect_exit(naula("stamp", local, NULL), 0, "a clone made over ssh");
    expect_stamp_line("repository_url", url, "the home's own clone url, never the remote's");
}

static void stamp_refuses_an_unadopted_checkout_and_an_unresolvable_home(void) {
    start_case();
    char path[1024];
    const char *bare[] = {"README.md", "nothing\n", NULL};
    make_repo("bare", bare);
    path_in(path, "bare");
    expect_exit(naula("stamp", path, NULL), 1, "a checkout with no repo.json");
    expect_output("unadopted", 1, "it is unadopted");
    const char *old[] = {"repo.json", "{\"format\":1,\"importName\":\"old\"}\n", NULL};
    make_repo("old", old);
    path_in(path, "old");
    expect_exit(naula("stamp", path, NULL), 1, "a checkout of format 1");
    expect_output("unadopted", 1, "format 1 is unadopted");
    served_file("fine", 102, "alpha", "fine",
                "{\"format\":4,\"name\":\"fine\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", path);
    expect_exit(naula("stamp", path, "--offline", NULL), 1, "offline, with nothing resolved before");
    expect_output("repository-unresolved", 1, "the url is unknown");
    expect_output("fix:", 1, "with the fix");
    expect_output("repository_url=", 0, "no url is guessed");
    served_file("gone", 103, "alpha", "gone",
                "{\"format\":4,\"name\":\"gone\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", path);
    served(103)->timed_out = 1;
    expect_exit(naula("stamp", path, NULL), 1, "a home that does not answer");
    expect_output("repository-unresolved", 1, "the url is unknown");
    expect_output("fix:", 1, "with the fix");
    expect_output("repository_url=", 0, "no url is guessed");
}

static void a_home_the_push_admits_is_still_proposed(void) {
    start_case();
    char alpha[65];
    char mallory[65];
    char base[65];
    make_mirrored_hub(NULL, alpha, base);
    make_declaring("mallory-docs", 501, "mallory", NULL, mallory);
    char repo[1024];
    path_in(repo, "hub");
    git(repo, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
    char homes[256];
    char file[TEXT_SIZE];
    homes_three(homes, sizeof homes, "alpha", "wit", "mallory");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    char local[1024];
    clone_and_change("hub", "pushed", file, local);
    git(local, "push", "--quiet", "origin", "HEAD:main", NULL);
    bare_clone("pushed", "mallory-copy.git");
    serve(702, "mallory", "hub-thing", "mallory-copy.git", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL),
                1, "a push to alpha adding mallory, which serves the push too");
    expect_output("error home-unheld: the change proposes forge account mallory", 1,
                  "the pushed place's own history never admits the home it proposes");
}

static void an_ordinary_push_with_a_home_in_another_org_passes(void) {
    start_case();
    char alpha[65];
    char beta[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char incoming[TEXT_SIZE];
    make_declaring("beta-docs", 201, "beta", NULL, beta);
    char homes[256];
    char file[TEXT_SIZE];
    homes_two(homes, sizeof homes, "alpha", "beta");
    member_file(file, "hub-thing", "hub-thing", homes, alpha, 101, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("hub", files);
    serve(102, "alpha", "hub-thing", "hub", NULL);
    bare_clone("hub", "beta-hub.git");
    serve(202, "beta", "hub-thing", "beta-hub.git", NULL);
    char repo[1024];
    char root[65];
    char base[65];
    path_in(repo, "hub");
    root_commit(repo, root);
    revision(repo, "HEAD", base);
    snprintf(incoming, sizeof incoming,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"beta\"}],\"org\":{\"name\":\"beta\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}],"
             "\"incoming\":[\"git:%s\"]}}\n",
             root);
    commit_file("beta-docs", "repo.json", incoming);
    char local[1024];
    clone_of("hub", "local", local);
    commit_file("local", "README.md", "an ordinary change\n");
    expect_exit(naula("check", "--home", "forge:102", "--previous", base, "--repo", local, NULL), 0,
                "an ordinary push of a repo homed in two orgs, no caller naming any other place");
    expect_output("warning home-unheard: the org holding forge account beta", 1, "beta's answer is a warning");
    expect_output("error ", 0, "nothing another org answers fails the push");
}

static void a_new_branch_at_the_working_tip_proposes_nothing(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_mirrored_hub(NULL, alpha, base);
    char local[1024];
    clone_of("hub", "local", local);
    git(local, "checkout", "--quiet", "-b", "feature", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--previous", ZEROS, "--repo", local, NULL), 0,
                "a new branch at the working branch's tip, not pushed yet, homes alpha and wit");
    expect_output("home-outside-orgs", 0, "the mirror the working branch lists is no proposal");
    git(local, "push", "--quiet", "origin", "feature", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/feature", "--previous", ZEROS, "--repo",
                      local, NULL),
                0, "the same branch pushed, as CI judges it");
    expect_output("note base-reconstructed: no previous tip was held and the place already serves", 1,
                  "the working branch already holds the tip");
    expect_output("first-version", 0, "the pushed branch is never its own base");
}

static void a_new_branch_at_the_working_tip_with_an_unheard_other_home_passes(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char homes[256];
    char file[TEXT_SIZE];
    homes_three(homes, sizeof homes, "alpha", "beta", "wit");
    member_file(file, "hub-thing", "hub-thing", homes, NULL, 0, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("hub", files);
    serve(102, "alpha", "hub-thing", "hub", NULL);
    bare_clone("hub", "beta-hub.git");
    serve(202, "beta", "hub-thing", "beta-hub.git", NULL);
    bare_clone("hub", "hub-wit.git");
    serve(902, "wit", "hub-thing", "hub-wit.git", NULL);
    served(202)->timed_out = 1;
    char local[1024];
    clone_of("hub", "local", local);
    git(local, "checkout", "--quiet", "-b", "feature", NULL);
    git(local, "push", "--quiet", "origin", "feature", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/feature", "--previous", ZEROS, "--repo",
                      local, NULL),
                0, "a new branch at the tip, another home unheard");
    expect_output("error ", 0, "another home's org answering nothing fails no push");
}

static void a_new_branch_with_a_commit_meets_the_working_branch(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_mirrored_hub(NULL, alpha, base);
    char local[1024];
    clone_of("hub", "local", local);
    git(local, "checkout", "--quiet", "-b", "feature", NULL);
    commit_file("local", "README.md", "a branch commit\n");
    git(local, "push", "--quiet", "origin", "feature", NULL);
    expect_exit(naula("check", "--home", "forge:102", "--ref", "refs/heads/feature", "--previous", ZEROS, "--repo",
                      local, NULL),
                0, "a new branch with one commit");
    expect_output("where the change meets main on the place", 1, "the base is where it left the working branch");
}

static void a_copy_reads_only_its_own_org(void) {
    start_case();
    char alpha[65];
    char base[65];
    make_alpha_hub(",\"naming\":{\"unique\":true}", alpha, base);
    bare_clone("hub", "mallory-mirror.git");
    serve(702, "mallory", "hub-thing", "mallory-mirror.git", NULL);
    char local[1024];
    clone_of("mallory-mirror.git", "fork", local);
    commit_file("fork", "README.md", "the fork's own first commit\n");
    char own[65];
    revision(local, "HEAD", own);
    char file[TEXT_SIZE];
    stated_id_file(file, "mallory", own);
    commit_file("fork", "repo.json", file);
    git(local, "push", "--quiet", "origin", "HEAD:main", NULL);
    expect_exit(naula("check", "--home", "forge:702", "--previous", base, "--repo", local, NULL), 0,
                "an honest fork of a repo whose org names uniquely, stating its own id");
    expect_output("note not-a-home", 1, "the fork is a copy of alpha's repo");
    expect_output("name-not-unique", 0, "alpha's naming never binds a copy");
}

static void an_unreadable_home_of_the_original_is_unverifiable(void) {
    start_case();
    char home[128];
    char file[TEXT_SIZE];
    forge_home(home, sizeof home, "ghost");
    member_file(file, "hub-thing", "hub-thing", home, NULL, 0, NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("hub", files);
    serve(102, "alpha", "hub-thing", "hub", NULL);
    char local[1024];
    clone_of("hub", "fork", local);
    commit_file("fork", "README.md", "the fork's own first commit\n");
    char own[65];
    revision(local, "HEAD", own);
    stated_id_file(file, "mallory", own);
    commit_file("fork", "repo.json", file);
    serve(702, "mallory", "hub-thing", "fork", NULL);
    expect_exit(naula("check", "--home", "forge:702", "--ref", "refs/heads/main", "--previous", ZEROS, "--repo",
                      local, NULL),
                0, "a fork whose original lists only a home whose number cannot be read");
    expect_output("warning fork-unverifiable", 1, "a home that could not be asked is no absent home");
    expect_output("fork-unwitnessed", 0, "the original does list another home");
}

/** Every checkout under `root` whose remote is naula's carries the `naula-at` git-remote-naula reads. */
static void expect_naula_at(const char *root, const char *hex, const char *label) {
    char relative[128];
    char path[1200];
    checkout_of(hex, relative, NULL);
    snprintf(path, sizeof path, "%s/%s", root, relative);
    const char *remote[] = {"git", "remote", "get-url", "origin", NULL};
    naula_run_result result;
    int naula_remote = 0;
    if (run_in(path, remote, NULL, &result)) {
        naula_remote = result.exit_code == 0 && strncmp(result.output, "naula::", 7) == 0;
        naula_run_result_release(&result);
    }
    if (!naula_remote) {
        fprintf(stderr, "%s: %s has no naula remote\n", label, path);
        check_failures++;
        return;
    }
    const char *recorded[] = {"git", "config", "--get-all", "remote.origin.naula-at", NULL};
    if (run_in(path, recorded, NULL, &result)) {
        if (result.exit_code != 0 || strncmp(result.output, "forge:", 6) != 0) {
            fprintf(stderr, "%s: %s keeps no naula-at\n", label, path);
            check_failures++;
        }
        naula_run_result_release(&result);
    }
}

static void every_naula_remote_naula_sets_carries_naula_at(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    const char *plain_files[] = {"README.md", "a repo with no repo.json\n", NULL};
    make_repo("alpha-plain", plain_files);
    serve(103, "alpha", "plain", "alpha-plain", "\"tools\"");
    char path[1024];
    char tool[65];
    char plain[65];
    path_in(path, "alpha-tool");
    root_commit(path, tool);
    path_in(path, "alpha-plain");
    root_commit(path, plain);
    init_root(root);
    expect_output("note unadopted", 1, "the plain repo is placed from its host");
    expect_naula_at(root, alpha, "the org's declaring repo");
    expect_naula_at(root, tool, "an adopted repo");
    char relative[128];
    checkout_of(plain, relative, NULL);
    snprintf(path, sizeof path, "%s/%s", root, relative);
    const char *remote[] = {"git", "remote", "get-url", "origin", NULL};
    naula_run_result result;
    if (run_in(path, remote, NULL, &result)) {
        CHECK(result.exit_code == 0 && strncmp(result.output, "naula::", 7) != 0);
        naula_run_result_release(&result);
    }
    commit_file("alpha-plain", "second.txt", "2\n");
    const char *fetch[] = {"git", "fetch", "--quiet", "origin", NULL};
    if (run_in(path, fetch, NULL, &result)) {
        CHECK(result.exit_code == 0);
        naula_run_result_release(&result);
    }
}

#define KIT_SUBORG ",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\",\"in\":\"parent\"}," \
                   "{\"provider\":\"forge\",\"account\":\"kit\"}]}}"

/** The root's checkout of the declaring repo whose root commit is `hex`. */
static void declaring_checkout(const char *root, const char *hex, char *path) {
    char relative[128];
    checkout_of(hex, relative, NULL);
    snprintf(path, 1100, "%s/%s", root, relative);
}

/** A throwaway ssh key made in the case folder, set as the signing key of `repository` alone. */
static void sign_with_a_throwaway_key(const char *repository) {
    char key[1100];
    snprintf(key, sizeof key, "%s/signing_key", here.folder);
    const char *make[] = {"ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "fixture", "-f", key, NULL};
    naula_run_result result;
    if (run_in(NULL, make, NULL, &result)) {
        CHECK(result.exit_code == 0);
        naula_run_result_release(&result);
    }
    git(repository, "config", "gpg.format", "ssh", NULL);
    git(repository, "config", "user.signingkey", key, NULL);
}

static void head_message(const char *repository, char *out, size_t capacity) {
    const char *show[] = {"git", "cat-file", "commit", "HEAD", NULL};
    naula_run_result result;
    out[0] = '\0';
    if (run_in(repository, show, NULL, &result)) {
        snprintf(out, capacity, "%s", result.output == NULL ? "" : result.output);
        naula_run_result_release(&result);
    }
}

static void head_file(const char *repository, char *out, size_t capacity) {
    const char *show[] = {"git", "show", "HEAD:repo.json", NULL};
    naula_run_result result;
    out[0] = '\0';
    if (run_in(repository, show, NULL, &result)) {
        snprintf(out, capacity, "%s", result.output == NULL ? "" : result.output);
        naula_run_result_release(&result);
    }
}

/** alpha, whose sub-org kit lives inside alpha on forge and also owns forge account kit, laid out in a root. */
static void make_kit_root(char alpha[65], char *root, char *checkout) {
    make_declaring("alpha-docs", 101, "alpha", KIT_SUBORG, alpha);
    init_root(root);
    declaring_checkout(root, alpha, checkout);
}

static int only_record(const char *folder, char *out, size_t capacity);

static void init_records_the_laid_out_tip_as_applied_and_prints_it(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char docs[1024];
    char tip[65];
    path_in(docs, "alpha-docs");
    revision(docs, "HEAD", tip);
    char root[1024];
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 0, "init");
    char line[256];
    snprintf(line, sizeof line, "trust on first use: org alpha applied at %s (git:%s)", tip, alpha);
    expect_output(line, 1, "init prints the tip it trusts");
    char applied[1100];
    char record[1400];
    char path[2600];
    snprintf(applied, sizeof applied, "%s/secrets/applied", here.folder);
    CHECK(only_record(applied, record, sizeof record));
    snprintf(path, sizeof path, "%s/%s", applied, record);
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    CHECK(disk_file_read(path, &bytes, &length, &error) == NAULA_OK && bytes != NULL && length >= 40 &&
          strncmp((const char *)bytes, tip, 40) == 0);
    naula_memory_release(bytes);
    expect_absent(root, "applied", "nothing of the org state in the root");
}

static void only_naula_org_commit_writes_the_trailer(void) {
    start_case();
    char alpha[65];
    char root[1024];
    char checkout[1100];
    make_kit_root(alpha, root, checkout);
    sign_with_a_throwaway_key(checkout);
    char before[TEXT_SIZE];
    head_message(checkout, before, sizeof before);
    char file[1200];
    char text[TEXT_SIZE];
    snprintf(file, sizeof file, "%s/repo.json", checkout);
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"description\":\"changed by hand\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
             "\"forge\",\"account\":\"alpha\"}]" KIT_SUBORG "}}\n");
    write_text(file, text);
    expect_exit(naula("org", "commit", "alpha", "--root", root, NULL), 1, "a change outside the org member");
    expect_output("org-commit-outside-org", 1, "refused for the description");
    char after[TEXT_SIZE];
    head_message(checkout, after, sizeof after);
    CHECK(strcmp(before, after) == 0);
    git(checkout, "checkout", "--quiet", "--", "repo.json", NULL);
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"projects\":{\"tools\":\"Programs.\"}" KIT_SUBORG "}}\n");
    write_text(file, text);
    expect_exit(naula("org", "commit", "alpha", "--root", root, NULL), 0, "a change to the org member");
    head_message(checkout, after, sizeof after);
    char trailer[160];
    snprintf(trailer, sizeof trailer, "Naula-Org: git:%s main", alpha);
    expect_text(after, trailer, 1, "naula org commit writes the trailer");
    expect_text(after, "gpgsig -----BEGIN SSH SIGNATURE-----", 1, "and signs the commit");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync afterwards");
    char later[TEXT_SIZE];
    head_message(checkout, later, sizeof later);
    CHECK(strcmp(after, later) == 0);
}

static void new_in_a_suborg_commits_its_id_to_members(void) {
    start_case();
    char alpha[65];
    char root[1024];
    char checkout[1100];
    make_kit_root(alpha, root, checkout);
    sign_with_a_throwaway_key(checkout);
    expect_exit(naula("new", "kit", "widget", "--root", root, NULL), 0, "a new repo in the sub-org kit");
    read_forge();
    const forge_repo *created = find_served(900);
    CHECK(created != NULL && strcmp(created->account, "alpha") == 0);
    if (created == NULL) {
        return;
    }
    char widget[65];
    root_commit(created->path, widget);
    char member[96];
    snprintf(member, sizeof member, "\"git:%s\"", widget);
    char file[TEXT_SIZE];
    head_file(checkout, file, sizeof file);
    expect_text(file, "\"members\"", 1, "kit's members list");
    expect_text(file, member, 1, "names the new repo");
    char message[TEXT_SIZE];
    head_message(checkout, message, sizeof message);
    char trailer[160];
    snprintf(trailer, sizeof trailer, "Naula-Org: git:%s main", alpha);
    expect_text(message, trailer, 1, "through naula org commit's path");
}

/**
 * With no signers listed, git set to sign every commit and no key it can use, a members edit is committed unsigned,
 * since spec 7.6 leaves `members` ungated.
 */
static void new_in_a_suborg_commits_members_unsigned_while_no_signer_is_listed(void) {
    start_case();
    char alpha[65];
    char root[1024];
    char checkout[1100];
    make_kit_root(alpha, root, checkout);
    char missing[1100];
    snprintf(missing, sizeof missing, "%s/no_such_key", here.folder);
    git(checkout, "config", "gpg.format", "ssh", NULL);
    git(checkout, "config", "user.signingkey", missing, NULL);
    git(checkout, "config", "commit.gpgsign", "true", NULL);
    expect_exit(naula("new", "kit", "widget", "--root", root, NULL), 0, "a new repo in the sub-org kit");
    char message[TEXT_SIZE];
    head_message(checkout, message, sizeof message);
    expect_text(message, "list git:", 1, "the members edit is committed");
    expect_text(message, "gpgsig", 0, "unsigned");
    const char *status[] = {"git", "status", "--porcelain", NULL};
    naula_run_result result;
    if (run_in(checkout, status, NULL, &result)) {
        CHECK(result.exit_code == 0 && (result.output == NULL || result.output[0] == '\0'));
        naula_run_result_release(&result);
    }
}

/** A listed signer whose key git cannot use refuses `new` before any repo is created. */
static void new_refuses_an_unsignable_members_commit_before_creating_anything(void) {
    start_case();
    char alpha[65];
    char root[1024];
    char checkout[1100];
    make_kit_root(alpha, root, checkout);
    sign_with_a_throwaway_key(checkout);
    char public_path[1200];
    snprintf(public_path, sizeof public_path, "%s/signing_key.pub", here.folder);
    char line[2048];
    read_text(public_path, line, sizeof line);
    char signers[1200];
    snprintf(signers, sizeof signers, "%s/secrets/signers", here.folder);
    write_text(signers, line);
#if !defined(_WIN32)
    chmod(signers, 0600);
#endif
    char missing[1100];
    snprintf(missing, sizeof missing, "%s/no_such_key", here.folder);
    git(checkout, "config", "user.signingkey", missing, NULL);
    expect_exit(naula("new", "kit", "widget", "--root", root, NULL), 1, "a key git cannot sign with");
    expect_output("org-commit-unsignable", 1, "refused for the key");
    read_forge();
    CHECK(find_served(900) == NULL);
    CHECK(strstr(here.log, "\"create ") == NULL);
}

/** Runs naula with `variable` set, counting every read it asks the forge into `reads`; answers how many it asked. */
static size_t count_reads(const char *variable, char *reads, size_t capacity, const char *first, ...) {
    static char entry[1200];
    snprintf(reads, capacity, "%s/reads.txt", here.folder);
    snprintf(entry, sizeof entry, "NAULA_TEST_FORGE_READS=%s", reads);
    write_text(reads, "");
    here.environment[0] = entry;
    here.environment[1] = variable;
    const char *arguments[8] = {first};
    size_t count = 1;
    va_list more;
    va_start(more, first);
    for (const char *each = va_arg(more, const char *); each != NULL && count < 7; each = va_arg(more, const char *)) {
        arguments[count++] = each;
    }
    va_end(more);
    naula(arguments[0], arguments[1], arguments[2], arguments[3], arguments[4], arguments[5], arguments[6], NULL);
    here.environment[0] = NULL;
    here.environment[1] = NULL;
    static char text[65536];
    read_text(reads, text, sizeof text);
    size_t lines = 0;
    for (const char *at = text; *at != '\0'; at++) {
        lines += *at == '\n';
    }
    return lines;
}

/** alpha in its two accounts, its tool and its kit both cloned before naula. */
static void make_two_pre_naula_checkouts(char *root) {
    char hex[65];
    make_alpha_in_two_accounts(root);
    const char *kit_files[] = {"repo.json", "{\"format\":4,\"name\":\"kit\"}\n", NULL};
    make_repo("alpha-kit", kit_files);
    serve(103, "alpha", "kit", "alpha-kit", NULL);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync that lays out the kit");
    place_a_pre_naula_checkout(root, "alpha-tool", NULL, hex);
    place_a_pre_naula_checkout(root, "alpha-kit", NULL, hex);
}

static size_t count_asked(const char *root, const char *variable, int exit_code, const char *question) {
    char reads[1100];
    char asked[TEXT_SIZE];
    count_reads(variable, reads, sizeof reads, "sync", "--dry-run", "--root", root, NULL);
    expect_exit(here.last.exit_code, exit_code, "a dry run over two pre-naula checkouts");
    read_text(reads, asked, sizeof asked);
    return count_text(asked, question);
}

/** How many names a dry run asks alpha2 for: one for the declaring repo's home there, and any more for a search. */
static size_t count_names_asked_of_alpha2(const char *root, const char *variable, int exit_code) {
    return count_asked(root, variable, exit_code, "find alpha2 ");
}

/** What org holds alpha is read from all its repos, once for every checkout served there; the layout lists it again. */
static void sync_reads_an_accounts_org_once_for_all_its_checkouts(void) {
    start_case();
    char root[1024];
    make_two_pre_naula_checkouts(root);
    CHECK(count_asked(root, "NAULA_TEST_FORGE_TOKEN_HIDES=1", 0, "list_repos alpha ") == 1 + 1);
}

/** The first search asks an account by name; its listing answers every later one. */
static void sync_searches_an_account_by_its_listing_from_the_second_checkout_on(void) {
    start_case();
    char root[1024];
    make_two_pre_naula_checkouts(root);
    CHECK(count_names_asked_of_alpha2(root, NULL, 0) == 1 + 1);
    expect_output("no-home-found", 0, "both checkouts are found");
}

/** A listing that may lack repos without a word answers no search. */
static void sync_searches_by_name_where_a_listing_may_hide_repos(void) {
    start_case();
    char root[1024];
    make_two_pre_naula_checkouts(root);
    CHECK(count_names_asked_of_alpha2(root, "NAULA_TEST_FORGE_TOKEN_HIDES=1", 0) == 1 + 2);
}

/**
 * Somebody puts a copy of the repo searched for second into alpha2 right after alpha2 was listed. Its file asks for a
 * write, which is decided from what the hosts say then, so the copy is found and nothing is written.
 */
static void a_write_is_never_decided_from_a_kept_listing(void) {
    start_case();
    char root[1024];
    char tool[65];
    char kit[65];
    char source[1024];
    char reads[1100];
    make_two_pre_naula_checkouts(root);
    path_in(source, "alpha-tool");
    root_commit(source, tool);
    path_in(source, "alpha-kit");
    root_commit(source, kit);
    const char *second = strcmp(tool, kit) < 0 ? "kit" : "tool";
    char folder[64];
    char file[TEXT_SIZE];
    snprintf(folder, sizeof folder, "alpha-%s", second);
    snprintf(file, sizeof file, "{\"format\":4,\"name\":\"%s\",\"topics\":[\"games\"]}\n", second);
    commit_file(folder, "repo.json", file);
    bare_clone(folder, "late-copy.git");
    serve(119, "gamma", second, "late-copy.git", NULL);
    count_reads("NAULA_TEST_FORGE_CHANGED_AFTER=list_repos 0 3 119 account alpha2", reads, sizeof reads, "sync", "--root",
                root, NULL);
    expect_exit(here.last.exit_code, 1, "a copy that came while the run went on");
    expect_output("id-contested", 1, "the copy is found before the write");
    expect_text(here.log, "metadata", 0, "nothing is written");
}

/** Copies of both repos in alpha2 are found, the one searched for by name and the one by alpha2's listing. */
static void sync_finds_a_copy_by_an_accounts_listing(void) {
    start_case();
    char root[1024];
    make_two_pre_naula_checkouts(root);
    bare_clone("alpha-tool", "alpha-tool-two.git");
    serve(112, "alpha2", "tool", "alpha-tool-two.git", NULL);
    bare_clone("alpha-kit", "alpha-kit-two.git");
    serve(113, "alpha2", "kit", "alpha-kit-two.git", NULL);
    CHECK(count_names_asked_of_alpha2(root, NULL, 1) == 1 + 1);
    expect_output("forge:112 and forge:102 carry", 1, "the copy of the tool is found");
    expect_output("forge:113 and forge:103 carry", 1, "the copy of the kit is found");
}

#define TEST_WORKFLOW ".github/workflows/test.yml"
#define RUN_OF(branch, state) \
    "{\"workflow\":\"" TEST_WORKFLOW "\",\"branch\":\"" branch "\",\"event\":\"push\",\"state\":\"" state "\"}"

/** Has the forge answer `runs` for `commit`, or for every commit not named where that is `*`. */
static void answer_checks(unsigned number, const char *commit, const char *runs) {
    char *checks = served(number)->checks;
    size_t length = strlen(checks);
    if (length > 0) {
        length--;
    }
    snprintf(checks + length, CHECKS_SIZE - length, "%s\"%s\":[[%s]]}", length == 0 ? "{" : ",", commit, runs);
}

/** Commits `name` to `folder`, which the forge serves at `number`, with the run `state` names; NULL for no run. */
static void commit_tested(const char *folder, unsigned number, const char *name, const char *text, const char *state,
                          char commit[65]) {
    char path[1024];
    char run[256];
    path_in(path, folder);
    commit_file(folder, name, text);
    revision(path, "HEAD", commit);
    if (state != NULL) {
        snprintf(run, sizeof run, RUN_OF("main", "%s"), state);
        answer_checks(number, commit, run);
    }
}

/** `app` pinning lib at a commit before its CI, and lib's next commit, which adds a workflow any push starts. */
static void make_app_with_tested_lib(const char *first_state, char *app, char pinned[65], char first[65]) {
    char lib[1024];
    make_app_with_lib(401, "", app);
    path_in(lib, "lib");
    revision(lib, "HEAD", pinned);
    commit_tested("lib", 401, TEST_WORKFLOW, "on: push\n", first_state, first);
}

/** Pins the one dependency of `app` to `commit`. */
static void pin_app(const char *app, const char *commit) {
    char text[TEXT_SIZE];
    read_app_file(app, text, sizeof text);
    char *at = strstr(text, "\"commit\":\"");
    CHECK(at != NULL);
    if (at != NULL) {
        memcpy(at + strlen("\"commit\":\""), commit, 40);
        commit_file("app", "repo.json", text);
    }
}

static void expect_app_holds(const char *app, const char *text, int present, const char *label) {
    char file[TEXT_SIZE];
    read_app_file(app, file, sizeof file);
    expect_text(file, text, present, label);
}

static void update_takes_the_newest_commit_that_passed(void) {
    start_case();
    char app[1024];
    char pinned[65];
    char commits[5][65];
    char line[160];
    make_app_with_tested_lib("passed", app, pinned, commits[0]);
    commit_tested("lib", 401, "b.txt", "b", "passed", commits[1]);
    commit_tested("lib", 401, "c.txt", "c", "failed", commits[2]);
    commit_tested("lib", 401, "d.txt", "d", "running", commits[3]);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a tip that did not pass");
    snprintf(line, sizeof line, "update lib %.12s to %.12s, 2 commits, 2 newer not passed (running)", pinned, commits[1]);
    expect_output(line, 1, "the newest commit that passed");
    expect_app_holds(app, commits[1], 1, "the commit that passed is written");
    commit_tested("lib", 401, "e.txt", "e", "passed", commits[4]);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a tip that passed");
    snprintf(line, sizeof line, "to %.12s, 3 commits", commits[4]);
    expect_output(line, 1, "the tip is taken");
    expect_output("not passed", 0, "a tip that passed needs no word more");
    expect_output("CI", 0, "a tip that passed needs no note");
}

static void update_leaves_a_pin_where_nothing_newer_passed(void) {
    static const char *const states[] = {"failed", "unclaimed", "running", "skipped", NULL};
    static const char *const reasons[] = {"(failed https://forge.example/401/checks/",
                                          "(no machine took a job https://forge.example/401/checks/", "(running)",
                                          "(untested)", "(untested)"};
    for (size_t index = 0; index < sizeof states / sizeof states[0]; index++) {
        naula_run_result_release(&here.last);
        start_case();
        char app[1024];
        char pinned[65];
        char commit[65];
        char before[TEXT_SIZE];
        char after[TEXT_SIZE];
        make_app_with_tested_lib("failed", app, pinned, commit);
        commit_tested("lib", 401, "b.txt", "b", states[index], commit);
        read_app_file(app, before, sizeof before);
        expect_exit(naula("update", "--repo", app, NULL), 0, "nothing newer that passed");
        expect_output("left lib: none of the 2 newer commits on its branch's own line passed CI (", 1,
                      "that none passed is said");
        expect_output(reasons[index], 1, "why the newest did not");
        read_app_file(app, after, sizeof after);
        check_text(after, before, "the pin stays");
    }
}

static void update_takes_the_tip_of_a_repo_without_ci(void) {
    static const char *const variables[] = {NULL, "NAULA_TEST_FORGE_WITHOUT_CHECKS=1"};
    static const char *const notes[] = {", 1 commit; no CI says whether it works",
                                        ", 1 commit; its host says nothing of CI"};
    for (size_t index = 0; index < 2; index++) {
        naula_run_result_release(&here.last);
        start_case();
        char app[1024];
        char tip[65];
        make_app_with_lib(401, "", app);
        commit_tested("lib", 401, "a.txt", "a", NULL, tip);
        here.environment[0] = variables[index];
        expect_exit(naula("update", "--repo", app, NULL), 0, notes[index]);
        here.environment[0] = NULL;
        expect_output(notes[index], 1, "the note");
        expect_app_holds(app, tip, 1, "the tip is taken");
    }
}

static void update_never_goes_back_to_an_older_passed_commit(void) {
    start_case();
    char app[1024];
    char old[65];
    char pinned[65];
    char commit[65];
    make_app_with_tested_lib("passed", app, old, commit);
    commit_tested("lib", 401, "b.txt", "b", "failed", pinned);
    pin_app(app, pinned);
    commit_tested("lib", 401, "c.txt", "c", "failed", commit);
    expect_exit(naula("update", "--repo", app, NULL), 0, "only an older commit passed");
    expect_output("left lib: its newer commit did not pass CI (failed ", 1, "nothing older is looked at");
    expect_app_holds(app, pinned, 1, "the pin stays");
}

/** The tip merges the commit pinned into a line beside it, whose own newest commit passed and does not hold the pin. */
static void update_never_goes_aside_to_a_passed_commit_without_the_pin(void) {
    start_case();
    char app[1024];
    char lib[1024];
    char old[65];
    char pinned[65];
    char beside[65];
    char tip[65];
    make_app_with_tested_lib("passed", app, old, beside);
    path_in(lib, "lib");
    git(lib, "checkout", "--quiet", "-b", "side", NULL);
    commit_tested("lib", 401, "side.txt", "side", "passed", pinned);
    git(lib, "checkout", "--quiet", "main", NULL);
    commit_tested("lib", 401, "beside.txt", "beside", "passed", beside);
    git(lib, "merge", "--quiet", "--no-ff", "-m", "merge side", "side", NULL);
    git(lib, "branch", "--quiet", "-D", "side", NULL);
    revision(lib, "HEAD", tip);
    answer_checks(401, tip, RUN_OF("main", "failed"));
    pin_app(app, pinned);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a passed commit beside the pin");
    expect_output("left lib: its newer commit did not pass CI (failed ", 1, "the one beside is not newer");
    expect_app_holds(app, pinned, 1, "the pin stays");
    expect_app_holds(app, beside, 0, "the one beside is not taken");
}

static void update_says_when_checks_cannot_be_read(void) {
    start_case();
    char app[1024];
    char pinned[65];
    char tip[65];
    char line[160];
    char before[TEXT_SIZE];
    char after[TEXT_SIZE];
    make_app_with_tested_lib("passed", app, pinned, tip);
    served(401)->checks_forbidden = 1;
    read_app_file(app, before, sizeof before);
    expect_exit(naula("update", "--repo", app, NULL), 1, "a host that refuses the checks");
    snprintf(line, sizeof line, "left lib: whether %.12s passed CI could not be read: ", tip);
    expect_output(line, 1, "what could not be read");
    expect_output("that the token may not read checks", 1, "the host's reason");
    expect_output("update-incomplete", 1, "the run says it is not done");
    read_app_file(app, after, sizeof after);
    check_text(after, before, "the pin stays");
}

/** The same commit is red on development and green on its own branch, and its workflow starts on development alone. */
static void update_counts_a_green_run_on_another_branch(void) {
    start_case();
    char app[1024];
    char lib[1024];
    char tip[65];
    make_app_with_lib(401, "", app);
    path_in(lib, "lib");
    git(lib, "checkout", "--quiet", "-b", "development", NULL);
    commit_tested("lib", 401, TEST_WORKFLOW, "on:\n  push:\n    branches: [development]\n", NULL, tip);
    expect_exit(naula("update", "--repo", app, NULL), 0, "no run on the development branch");
    expect_output("left lib: its newer commit did not pass CI (untested)", 1, "it is judged as a push to development");
    answer_checks(401, tip, RUN_OF("development", "failed") "," RUN_OF("feature/x", "passed"));
    expect_exit(naula("update", "--repo", app, NULL), 0, "a green run on another branch");
    expect_output("CI", 0, "the tip passed, so nothing is said of its CI");
    expect_app_holds(app, tip, 1, "the tip is taken");
}

static void update_judges_a_repo_not_on_naula_by_the_same_rule(void) {
    start_case();
    char app[1024];
    char outside[1024];
    char root[65];
    char passed[65];
    char failed[65];
    char dependency[512];
    char file[TEXT_SIZE];
    const char *outside_files[] = {"code.c", "int a;\n", NULL};
    make_repo("outside", outside_files);
    serve(430, "strangers", "outside", "outside", NULL);
    path_in(outside, "outside");
    root_commit(outside, root);
    commit_tested("outside", 430, TEST_WORKFLOW, "on: push\n", "passed", passed);
    commit_tested("outside", 430, "more.c", "int b;\n", "failed", failed);
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("430") "],\"commit\":\"%s\","
             "\"path\":\"siblings/outside\"}]",
             root, root);
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    expect_exit(naula("update", "outside", "--repo", app, NULL), 0, "a repo not on naula, named");
    expect_output(", 1 commit, 1 newer not passed (failed ", 1, "the newest is passed over");
    expect_app_holds(app, passed, 1, "the one that passed is taken");
}

/** lib's tip failed and lists core no more; the commit before passed, and it alone decides names, copies and folder. */
static void update_goes_by_the_file_of_the_commit_it_takes(void) {
    start_case();
    char app[1024];
    char first[65];
    char head[65];
    char passed[65];
    char tip[65];
    char lib[1024];
    char copy[512];
    make_app_with_nested("[\"kit\"]", app, first);
    start_case();
    snprintf(copy, sizeof copy,
             "{\"id\":\"git:%%s\",\"at\":[" AT("410") "],\"commit\":\"%s\","
             "\"path\":\"siblings/lib/siblings/core\"}",
             first);
    make_app_with_copy("[\"kit\"]", copy, app, first, head);
    path_in(lib, "lib");
    commit_tested("lib", 413, TEST_WORKFLOW, "on: push\n", "passed", passed);
    commit_tested("lib", 413, "repo.json",
                  "{\"format\":4,\"name\":\"lib\",\"importName\":\"renamed\","
                  "\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n",
                  "failed", tip);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a failed tip that drops a name and takes another");
    expect_output(", 1 commit, 1 newer not passed (failed ", 1, "the newest is passed over");
    expect_output("nest core in lib", 1, "the copy is folded by the commit taken");
    expect_output("keep lib at", 0, "the name of the tip decides nothing");
    expect_app_holds(app, passed, 1, "the commit that passed is taken");
    expect_app_holds(app, "siblings/lib", 0, "neither the copy nor a folder is written");
}

static void update_keeps_the_folder_by_the_name_of_the_commit_it_takes(void) {
    start_case();
    char app[1024];
    char pinned[65];
    char commit[65];
    char lib_file[TEXT_SIZE];
    make_app_with_tested_lib("passed", app, pinned, commit);
    commit_tested("lib", 401, "repo.json",
                  "{\"format\":4,\"name\":\"lib\",\"importName\":\"renamed\","
                  "\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n",
                  "passed", commit);
    app_file(lib_file, "lib", "alpha", NULL);
    commit_tested("lib", 401, "repo.json", lib_file, "failed", commit);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a failed tip that takes the old name back");
    expect_output("keep lib at siblings/lib: its import name is renamed now", 1, "the folder is said to stay");
    expect_app_holds(app, "siblings/lib", 1, "the folder is written down");
}

static void update_looks_at_no_more_than_fifty_commits(void) {
    start_case();
    char app[1024];
    char lib[1024];
    char pinned[65];
    char commit[65];
    make_app_with_tested_lib("passed", app, pinned, commit);
    path_in(lib, "lib");
    for (size_t index = 0; index < 49; index++) {
        git(lib, "commit", "--quiet", "--allow-empty", "-m", "another commit", NULL);
    }
    answer_checks(401, "*", RUN_OF("main", "failed"));
    expect_exit(naula("update", "--repo", app, "--dry-run", NULL), 0, "the fiftieth commit passed");
    expect_output(", 1 commit, 49 newer not passed (failed ", 1, "the fiftieth is still looked at");
    git(lib, "commit", "--quiet", "--allow-empty", "-m", "another commit", NULL);
    expect_exit(naula("update", "--repo", app, "--dry-run", NULL), 0, "the fifty-first commit passed");
    expect_output("left lib: none of the 50 newest commits on its branch's own line passed CI, and naula looks at no more "
                  "(failed ",
                  1, "that older ones were not looked at is said");
}

static size_t count_text(const char *text, const char *wanted) {
    size_t count = 0;
    for (const char *at = strstr(text, wanted); at != NULL; at = strstr(at + 1, wanted)) {
        count++;
    }
    return count;
}

/** The budget ends at the read of lib's checks, so `other`, listed after it on the same host, cannot even be looked up. */
static void update_asks_a_spent_host_once_and_leaves_the_rest(void) {
    start_case();
    char app[1024];
    char pinned[65];
    char tip[65];
    char other[1024];
    char root[65];
    char file[TEXT_SIZE];
    char entry[TEXT_SIZE];
    char text[TEXT_SIZE];
    char reads[1100];
    char budget[64];
    static char larger[TEXT_SIZE * 2];
    make_app_with_tested_lib("passed", app, pinned, tip);
    app_file(file, "other", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("other", files);
    serve(402, "alpha", "other", "other", NULL);
    path_in(other, "other");
    root_commit(other, root);
    commit_file("other", "a.txt", "a");
    read_app_file(app, text, sizeof text);
    char *end = strrchr(text, ']');
    CHECK(end != NULL);
    if (end == NULL) {
        return;
    }
    *end = '\0';
    snprintf(entry, sizeof entry,
             "{\"id\":\"git:%s\",\"at\":[" AT("402") "],\"commit\":\"%s\",\"path\":\"siblings/other\"}", root, root);
    snprintf(larger, sizeof larger, "%s,%s]}\n", text, entry);
    commit_file("app", "repo.json", larger);
    count_reads(NULL, reads, sizeof reads, "update", "--dry-run", "--repo", app, NULL);
    expect_exit(here.last.exit_code, 0, "a host with budget to spare");
    static char asked[65536];
    read_text(reads, asked, sizeof asked);
    char *checks = strstr(asked, "read_checks ");
    CHECK(checks != NULL);
    if (checks == NULL) {
        return;
    }
    *checks = '\0';
    size_t before = count_text(asked, "\n");
    for (size_t spent = 0; spent < before; spent++) {
        snprintf(budget, sizeof budget, "NAULA_TEST_FORGE_RATE_LIMITED=%zu", spent);
        count_reads(budget, reads, sizeof reads, "update", "--dry-run", "--repo", app, NULL);
        expect_exit(here.last.exit_code, 1, "a budget that ends anywhere before");
        expect_output("nothing written: a dry run", 1, "never ends the run early");
        expect_output("do not agree", 0, "and is never read as homes that disagree");
    }
    snprintf(budget, sizeof budget, "NAULA_TEST_FORGE_RATE_LIMITED=%zu", before);
    size_t count = count_reads(budget, reads, sizeof reads, "update", "--repo", app, NULL);
    expect_exit(here.last.exit_code, 1, "a host whose budget ends on the way");
    expect_output("left lib: whether ", 1, "the first one is left");
    expect_output("left other: ", 1, "the later one is left too");
    expect_output("repo.json is as it was", 1, "the run ends as any other");
    read_text(reads, asked, sizeof asked);
    CHECK(count_text(asked, "read_checks ") == 1);
    CHECK(count == before + 1);
    const char *later = here.last.output == NULL ? NULL : strstr(here.last.output, "left other: ");
    CHECK(later != NULL && strstr(later, "resets at 2026-12-05T13:00:00Z") != NULL);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a run once the budget is back");
    commit_tested("other", 402, "b.txt", "b", NULL, root);
    commit_tested("lib", 401, "b.txt", "b", "passed", tip);
    count_reads("NAULA_TEST_FORGE_RATE_LIMITED=0", reads, sizeof reads, "update", "--repo", app, NULL);
    expect_exit(here.last.exit_code, 1, "a spent host of repos whose tips are remembered");
    later = here.last.output == NULL ? NULL : strstr(here.last.output, "left other: ");
    CHECK(later != NULL && strstr(later, "resets at 2026-12-05T13:00:00Z") != NULL);
}

/** `app` pinning lib at its first commit, and lib's next one, which holds `workflow`, served by two homes. */
static void make_app_with_lib_at_two_homes(const char *workflow, char *app, char tip[65]) {
    char file[TEXT_SIZE];
    char lib[1024];
    char root[65];
    char dependency[512];
    homes_file(file, "lib", "alpha", "mirror", NULL);
    const char *lib_files[] = {"repo.json", file, NULL};
    make_repo("lib", lib_files);
    path_in(lib, "lib");
    root_commit(lib, root);
    commit_file("lib", TEST_WORKFLOW, workflow);
    revision(lib, "HEAD", tip);
    bare_clone("lib", "lib-mirror.git");
    serve(501, "alpha", "lib", "lib", NULL);
    serve(502, "mirror", "lib", "lib-mirror.git", NULL);
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("501") "," AT("502") "],\"commit\":\"%s\"}]", root, root);
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
}

#define REFUSED_CHECKS "refused"
#define TIMES_OUT "a time-out"
#define FORBIDDEN "a refused credential"
#define GONE "gone"

/**
 * What each home says of lib's tip, NULL for no run, or how the whole home fails; `expected` is in the
 * output, and the tip is taken or not.
 */
typedef struct two_homes_case {
    const char *first;
    const char *second;
    const char *workflow;
    const char *expected;
    int is_taken;
    int exit_code;
} two_homes_case;

static void home_answers(unsigned number, const char *commit, const char *answer) {
    char run[256];
    forge_repo *home = served(number);
    if (answer == NULL) {
        return;
    }
    home->checks_forbidden = strcmp(answer, REFUSED_CHECKS) == 0;
    home->timed_out = strcmp(answer, TIMES_OUT) == 0;
    home->forbidden = strcmp(answer, FORBIDDEN) == 0;
    home->gone = strcmp(answer, GONE) == 0;
    if (!home->checks_forbidden && !home->timed_out && !home->forbidden && !home->gone) {
        snprintf(run, sizeof run, RUN_OF("main", "%s"), answer);
        answer_checks(number, commit, run);
    }
}

static void run_two_homes_cases(const two_homes_case *cases, size_t count) {
    for (size_t index = 0; index < count; index++) {
        const two_homes_case *item = &cases[index];
        char app[1024];
        char tip[65];
        char label[128];
        naula_run_result_release(&here.last);
        start_case();
        make_app_with_lib_at_two_homes(item->workflow, app, tip);
        home_answers(501, tip, item->first);
        home_answers(502, tip, item->second);
        snprintf(label, sizeof label, "%s at one home and %s at the other", item->first == NULL ? "nothing" : item->first,
                 item->second == NULL ? "nothing" : item->second);
        expect_exit(naula("update", "--repo", app, NULL), item->exit_code, label);
        expect_output(item->expected, 1, label);
        expect_app_holds(app, tip, item->is_taken, label);
    }
}

static void update_takes_a_commit_that_passed_at_one_home(void) {
    static const two_homes_case cases[] = {
        {NULL, "passed", "on: push\n", ", 1 commit", 1, 0},
        {REFUSED_CHECKS, "passed", "on: push\n", ", 1 commit", 1, 0},
        {"passed", REFUSED_CHECKS, "on: push\n", ", 1 commit", 1, 0},
        {"passed", "failed", "on: push\n", ", 1 commit; failed at https://forge.example/502/", 1, 0},
        {"failed", "passed", "on: push\n", ", 1 commit; failed at https://forge.example/501/", 1, 0},
        {"passed", TIMES_OUT, "on: push\n", ", 1 commit", 1, 0},
        {"passed", FORBIDDEN, "on: push\n", ", 1 commit", 1, 0}};
    run_two_homes_cases(cases, sizeof cases / sizeof cases[0]);
}

static void update_takes_the_tip_where_no_home_has_ci(void) {
    static const two_homes_case cases[] = {{NULL, NULL, "on: schedule\n", "; no CI says whether it works", 1, 0},
                                           {NULL, GONE, "on: schedule\n", "; no CI says whether it works", 1, 0}};
    run_two_homes_cases(cases, sizeof cases / sizeof cases[0]);
}

static void update_names_the_gravest_answer_of_its_homes(void) {
    static const two_homes_case cases[] = {
        {"unclaimed", "failed", "on: push\n", "did not pass CI (failed https://forge.example/502/", 0, 0},
        {"running", "unclaimed", "on: push\n", "did not pass CI (no machine took a job https://forge.example/502/", 0, 0},
        {NULL, "running", "on: push\n", "did not pass CI (running)", 0, 0},
        {"failed", "running", "on: push\n", "did not pass CI (failed https://forge.example/501/", 0, 0}};
    run_two_homes_cases(cases, sizeof cases / sizeof cases[0]);
}

static void update_leaves_a_pin_where_a_home_cannot_be_read(void) {
    static const two_homes_case cases[] = {
        {"failed", REFUSED_CHECKS, "on: push\n", "passed CI could not be read: ", 0, 1},
        {REFUSED_CHECKS, NULL, "on: push\n", "passed CI could not be read: ", 0, 1},
        {NULL, REFUSED_CHECKS, "on: schedule\n", "may not read checks; fix the test forge", 0, 1}};
    run_two_homes_cases(cases, sizeof cases / sizeof cases[0]);
}

static void update_leaves_a_pin_where_a_home_was_not_heard(void) {
    static const two_homes_case cases[] = {
        {NULL, TIMES_OUT, "on: push\n", "passed CI could not be read: forge:502: timed_out: ", 0, 1},
        {NULL, TIMES_OUT, "on: schedule\n", "passed CI could not be read: forge:502: timed_out: ", 0, 1},
        {NULL, FORBIDDEN, "on: schedule\n", "naula resolve says more; give a token that reaches the repository", 0, 1}};
    run_two_homes_cases(cases, sizeof cases / sizeof cases[0]);
}

/** The first home has only main, where the workflow does not start, so it is without CI; the second is red. */
static void update_judges_each_home_on_its_own_development_branch(void) {
    start_case();
    char app[1024];
    char tip[65];
    char mirror[1024];
    make_app_with_lib_at_two_homes("on:\n  push:\n    branches: [development]\n", app, tip);
    path_in(mirror, "lib-mirror.git");
    git(mirror, "branch", "--quiet", "development", "main", NULL);
    answer_checks(502, tip, RUN_OF("development", "failed"));
    expect_exit(naula("update", "--repo", app, NULL), 0, "red at the home that has a development branch");
    expect_output("did not pass CI (failed https://forge.example/502/", 1, "the red one is named");
    expect_app_holds(app, tip, 0, "the tip is not taken");
}

/** lib at two homes, the second on a host of its own, so that one host can be spent alone. */
static void make_app_with_lib_at_two_hosts(const char *workflow, char *app, char tip[65]) {
    char lib[1024];
    char root[65];
    char dependency[512];
    char file[TEXT_SIZE];
    const char *lib_files[] = {"repo.json",
                               "{\"format\":4,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
                               "{\"provider\":\"forge\",\"host\":\"mirror.example\",\"account\":\"mirror\"}]}\n",
                               NULL};
    make_repo("lib", lib_files);
    path_in(lib, "lib");
    root_commit(lib, root);
    commit_file("lib", TEST_WORKFLOW, workflow);
    revision(lib, "HEAD", tip);
    bare_clone("lib", "lib-mirror.git");
    serve(501, "alpha", "lib", "lib", NULL);
    serve(502, "mirror", "lib", "lib-mirror.git", NULL);
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("501") ","
             "{\"url\":\"https://mirror.example/n/502\",\"number\":\"forge@mirror.example:502\"}],"
             "\"commit\":\"%s\"}]",
             root, root);
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
}

static void update_moves_by_another_host_where_one_is_spent(void) {
    start_case();
    char app[1024];
    char tip[65];
    make_app_with_lib_at_two_hosts("on: push\n", app, tip);
    answer_checks(502, tip, RUN_OF("main", "passed"));
    here.environment[0] = "NAULA_TEST_FORGE_SPENT_AT=501";
    expect_exit(naula("update", "--repo", app, NULL), 0, "one host spent beside one that answers");
    here.environment[0] = NULL;
    expect_output(", 1 commit", 1, "the dependency moves");
    expect_app_holds(app, tip, 1, "to the commit the other host calls passed");
}

static void update_leaves_a_pin_where_a_spent_host_may_know_more(void) {
    start_case();
    char app[1024];
    char tip[65];
    make_app_with_lib_at_two_hosts("on: schedule\n", app, tip);
    here.environment[0] = "NAULA_TEST_FORGE_SPENT_AT=502";
    expect_exit(naula("update", "--repo", app, NULL), 1, "one host spent beside one without CI");
    here.environment[0] = NULL;
    expect_output("passed CI could not be read: forge@mirror.example:502: rate_limited: ", 1, "the spent home is named");
    expect_output("rate_limited: its host does not call it public", 1, "with the code of what its host said");
    expect_app_holds(app, tip, 0, "the pin stays");
}

/** The file of a dependency is read by its address once its checks passed, so the budget may end just there. */
static void update_needs_no_host_after_the_checks(void) {
    start_case();
    char app[1024];
    char tip[65];
    char reads[1100];
    char budget[64];
    static char asked[65536];
    make_app_with_lib(401, ",\"path\":\"siblings/lib\"", app);
    commit_tested("lib", 401, TEST_WORKFLOW, "on: push\n", "passed", tip);
    size_t all = count_reads(NULL, reads, sizeof reads, "update", "--dry-run", "--repo", app, NULL);
    read_text(reads, asked, sizeof asked);
    char *checks = strstr(asked, "read_checks ");
    CHECK(checks != NULL);
    if (checks == NULL) {
        return;
    }
    *checks = '\0';
    size_t first = count_text(asked, "\n") + 1;
    CHECK(first <= all);
    for (size_t spent = first; spent <= all; spent++) {
        snprintf(budget, sizeof budget, "NAULA_TEST_FORGE_RATE_LIMITED=%zu", spent);
        here.environment[0] = budget;
        expect_exit(naula("update", "--dry-run", "--repo", app, NULL), 0, budget);
        here.environment[0] = NULL;
        expect_output(", 1 commit", 1, "the commit that passed is taken");
    }
}

/** A merge is one commit of the line, whatever it brought in, in both counts and in the sentence for none. */
static void update_counts_the_commits_of_the_branchs_own_line(void) {
    start_case();
    char app[1024];
    char lib[1024];
    char pinned[65];
    char commit[65];
    char line[160];
    make_app_with_tested_lib("failed", app, pinned, commit);
    path_in(lib, "lib");
    git(lib, "checkout", "--quiet", "-b", "side", NULL);
    commit_tested("lib", 401, "one.txt", "1", "passed", commit);
    commit_tested("lib", 401, "two.txt", "2", "passed", commit);
    git(lib, "checkout", "--quiet", "main", NULL);
    git(lib, "merge", "--quiet", "--no-ff", "-m", "merge side", "side", NULL);
    revision(lib, "HEAD", commit);
    expect_exit(naula("update", "--repo", app, "--dry-run", NULL), 0, "a merge that is untested");
    expect_output("left lib: none of the 2 newer commits on its branch's own line passed CI (untested)", 1,
                  "the merged ones are not spoken of");
    answer_checks(401, commit, RUN_OF("main", "passed"));
    char merge[65];
    memcpy(merge, commit, sizeof merge);
    commit_tested("lib", 401, "three.txt", "3", "failed", commit);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a merge that passed");
    snprintf(line, sizeof line, "to %.12s, 2 commits, 1 newer not passed (failed ", merge);
    expect_output(line, 1, "both counts are of the line");
}

static void update_names_the_commit_whose_nested_names_fail(void) {
    start_case();
    char app[1024];
    char lib[1024];
    char first[65];
    char passed[65];
    char tip[65];
    char line[200];
    make_app_with_nested("[\"core\"]", app, first);
    path_in(lib, "lib");
    commit_file("lib", TEST_WORKFLOW, "on: push\n");
    commit_tested("lib", 413, "repo.json",
                  "{\"format\":4,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n", "passed",
                  passed);
    commit_tested("lib", 413, "a.txt", "a", "failed", tip);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a passing commit that lists core no more");
    snprintf(line, sizeof line, "left lib: %.12s passed CI, 1 newer not passed (failed ", passed);
    expect_output(line, 1, "the commit weighed is named, with how many are newer");
    expect_output("), but ", 1, "and what speaks against it follows");
    expect_output("lists no dependency core", 1, "the name is said");
    expect_app_holds(app, passed, 0, "the pin stays");
}

/** The pin had CI and the tip dropped it, so that nothing says the tip works. */
static void update_never_takes_a_tip_that_dropped_its_ci(void) {
    start_case();
    char app[1024];
    char lib[1024];
    char pinned[65];
    char red[65];
    char passed[65];
    char tip[65];
    make_app_with_tested_lib("failed", app, pinned, red);
    pin_app(app, red);
    path_in(lib, "lib");
    git(lib, "rm", "--quiet", TEST_WORKFLOW, NULL);
    git(lib, "commit", "--quiet", "-m", "drop the workflow", NULL);
    revision(lib, "HEAD", tip);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a tip that dropped its CI");
    expect_output("left lib: its newer commit did not pass CI (no CI any more, while the commit pinned now had one)", 1,
                  "why the pin stays");
    expect_app_holds(app, red, 1, "the pin stays");
    git(lib, "reset", "--quiet", "--hard", red, NULL);
    commit_tested("lib", 401, "b.txt", "b", "passed", passed);
    git(lib, "rm", "--quiet", TEST_WORKFLOW, NULL);
    git(lib, "commit", "--quiet", "-m", "drop the workflow later", NULL);
    char cache[1100];
    path_in(cache, "cache");
    remove_folder(cache);
    expect_exit(naula("update", "--repo", app, NULL), 0, "a passed commit before the CI was dropped");
    expect_output(", 1 commit, 1 newer not passed (no CI any more, ", 1, "the tip is passed over");
    expect_app_holds(app, passed, 1, "the one that passed is taken");
}

static void update_never_takes_a_commit_whose_file_cannot_be_read(void) {
    start_case();
    char app[1024];
    char pinned[65];
    char older[65];
    char broken[65];
    char tip[65];
    char file[TEXT_SIZE];
    char line[200];
    make_app_with_tested_lib("passed", app, pinned, older);
    commit_tested("lib", 401, "repo.json", "{ nonsense", "passed", broken);
    app_file(file, "lib", "alpha", NULL);
    commit_tested("lib", 401, "repo.json", file, "failed", tip);
    expect_exit(naula("update", "--repo", app, NULL), 1, "a passing commit with a broken repo.json");
    snprintf(line, sizeof line, "left lib: %.12s passed CI, 1 newer not passed (failed ", broken);
    expect_output(line, 1, "the commit is named");
    expect_output("is not one naula reads", 1, "and why it is not taken");
    expect_output("repo.json is as it was", 1, "nothing is written, the older one neither");
}

/** A file of that name may be another tool's, in a repo that was never on naula. */
static void update_moves_a_repo_whose_file_was_never_naulas(void) {
    start_case();
    char app[1024];
    char outside[1024];
    char root[65];
    char tip[65];
    char dependency[512];
    char file[TEXT_SIZE];
    const char *outside_files[] = {"repo.json", "{\"owner\":\"someone\"}\n", NULL};
    make_repo("outside", outside_files);
    serve(430, "strangers", "outside", "outside", NULL);
    path_in(outside, "outside");
    root_commit(outside, root);
    commit_tested("outside", 430, "more.c", "int b;\n", NULL, tip);
    snprintf(dependency, sizeof dependency,
             ",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" AT("430") "],\"commit\":\"%s\","
             "\"path\":\"siblings/outside\"}]",
             root, root);
    app_file(file, "app", "gamma", dependency);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    path_in(app, "app");
    expect_exit(naula("update", "outside", "--repo", app, NULL), 0, "a repo.json of another tool");
    expect_output(", 1 commit; no CI says whether it works", 1, "it moves");
    expect_app_holds(app, tip, 1, "to its tip");
}

/** Resolving asks a home that is gone twice, for its name and for its tip, and update asks before whether it is private. */
static void update_asks_a_home_that_is_gone_once_more_than_resolving_does(void) {
    start_case();
    char app[1024];
    char pinned[65];
    char tip[65];
    char reads[1100];
    char asked[TEXT_SIZE];
    make_app_with_tested_lib("passed", app, pinned, tip);
    served(401)->gone = 1;
    count_reads(NULL, reads, sizeof reads, "update", "--dry-run", "--repo", app, NULL);
    expect_exit(here.last.exit_code, 1, "a home that is gone");
    read_text(reads, asked, sizeof asked);
    size_t lookups = count_text(asked, "lookup ");
    if (lookups != 3) {
        fprintf(stderr, "a home that is gone was looked up %zu times\n", lookups);
        check_failures++;
    }
}

/**
 * A settled sync of alpha's two repos asks the forge each question once: one lookup, one find and one file read per
 * repo, one reading of metadata, one listing, one role and what the credential may hide, 10 in all. The
 * listed repos' own files come from the histories it fetched.
 */
static void a_settled_sync_asks_a_host_each_question_once(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    char root[1024];
    init_root(root);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a first sync");
    char reads[1100];
    size_t asked = count_reads(NULL, reads, sizeof reads, "sync", "--root", root, NULL);
    expect_exit(here.last.exit_code, 0, "a settled sync");
    if (asked == 0 || asked > 10) {
        fprintf(stderr, "a settled sync of two repos asked the forge %zu questions\n", asked);
        check_failures++;
    }
}

/** The most often one read of a repo stands in `text`; a find or a listing names no repo there. */
static size_t most_repeated_read(const char *text) {
    size_t most = 0;
    for (const char *line = text; *line != '\0'; line += strcspn(line, "\n") + 1) {
        size_t length = strcspn(line, "\n") + 1;
        size_t count = 0;
        for (const char *other = text; *other != '\0'; other += strcspn(other, "\n") + 1) {
            count += strncmp(line, other, length) == 0;
        }
        int names_a_repo = length < 3 || strncmp(line + length - 3, " 0\n", 3) != 0;
        most = names_a_repo && count > most ? count : most;
    }
    return most;
}

/** How often the run traced into `trace` fetched the branches of the homes whose url holds `url` into naula's history. */
static size_t count_history_fetches_of(const char *trace, const char *url) {
    size_t count = 0;
    char line[4096];
    FILE *file = fopen(trace, "rb");
    CHECK(file != NULL);
    while (file != NULL && fgets(line, sizeof line, file) != NULL) {
        count += strstr(line, "\"event\":\"start\"") != NULL && strstr(line, "\"fetch\"") != NULL &&
                 strstr(line, "refs/naula/") != NULL && strstr(line, url) != NULL;
    }
    if (file != NULL) {
        fclose(file);
    }
    return count;
}

static size_t count_history_fetches(const char *trace) {
    return count_history_fetches_of(trace, "");
}

/** alpha's tool states another topic than its host shows, so a sync has metadata to write. */
static void make_a_root_with_a_topic_to_write(char *root) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char tool[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a first sync");
    app_file(tool, "tool", "alpha", ",\"topics\":[\"games\"]");
    commit_file("alpha-tool", "repo.json", tool);
}

/** No write leaves a dry run, so what a host answered once stands for all of it, and each home is fetched once. */
static void a_dry_run_asks_a_host_nothing_twice(void) {
    start_case();
    char root[1024];
    char reads[1100];
    char trace[1024];
    char variable[1100];
    static char asked[65536];
    make_a_root_with_a_topic_to_write(root);
    path_in(trace, "dry.json");
    snprintf(variable, sizeof variable, "GIT_TRACE2_EVENT=%s", trace);
    size_t count = count_reads(variable, reads, sizeof reads, "sync", "--dry-run", "--root", root, NULL);
    expect_exit(here.last.exit_code, 0, "a dry run");
    expect_output("would metadata forge:102 topics", 1, "the write is rehearsed");
    read_text(reads, asked, sizeof asked);
    if (count == 0 || count > 9 || most_repeated_read(asked) != 1) {
        fprintf(stderr, "a dry run asked %zu questions, one of them %zu times:\n%s", count, most_repeated_read(asked), asked);
        check_failures++;
    }
    expect_text(asked, "read_metadata ", 0, "the lookups tell the metadata");
    size_t fetches = count_history_fetches(trace);
    if (fetches != 2) {
        fprintf(stderr, "a dry run over two homes fetched %zu times\n", fetches);
        check_failures++;
    }
}

/** What a run decides a write by, and all it reads after one, is what the host shows at that moment. */
static void a_real_sync_asks_again_around_a_write(void) {
    start_case();
    char root[1024];
    char reads[1100];
    char trace[1024];
    char variable[1100];
    static char asked[65536];
    make_a_root_with_a_topic_to_write(root);
    path_in(trace, "real.json");
    snprintf(variable, sizeof variable, "GIT_TRACE2_EVENT=%s", trace);
    count_reads(variable, reads, sizeof reads, "sync", "--root", root, NULL);
    expect_exit(here.last.exit_code, 0, "a real sync");
    expect_output("metadata forge:102 topics", 1, "the topic is written");
    read_text(reads, asked, sizeof asked);
    expect_text(asked, "read_metadata - 102", 1, "the metadata is compared with what the host shows now");
    CHECK(count_history_fetches_of(trace, "alpha-tool") > 1);
    CHECK(count_history_fetches(trace) > 2);
    expect_exit(naula("sync", "--dry-run", "--root", root, NULL), 0, "a dry run after it");
    expect_output("would ", 0, "finds nothing left to write");
}

/** A push goes where its home is at that moment, so the lookup the plan was made from does not answer for it. */
static void a_push_looks_its_home_up_again_right_before_it(void) {
    start_case();
    char root[1024];
    char reads[1100];
    char app[1024];
    static char asked[65536];
    make_app_with_mirror(root);
    path_in(app, "app");
    git(app, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
    extend_bare("app-mirror.git", "mirror-work", "newer.txt", "newer\n");
    count_reads(NULL, reads, sizeof reads, "sync", "--root", root, "--accept-home", "forge:mirror", NULL);
    expect_exit(here.last.exit_code, 0, "a sync that pushes");
    expect_same_branch(app, served(502)->path, 1, "the stale home caught up");
    read_text(reads, asked, sizeof asked);
    char *listing = strstr(asked, "list_repos ");
    CHECK(listing != NULL);
    if (listing != NULL) {
        *listing = '\0';
    }
    CHECK(count_text(asked, "lookup - 501") == 2);
}

/** A repo listed with a gap is looked up, so nothing is laid out by a default. */
static void a_repo_listed_in_part_is_looked_up(void) {
    start_case();
    char root[1024];
    char reads[1100];
    static char asked[65536];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    path_in(root, "root");
    count_reads(NULL, reads, sizeof reads, "init", root, "forge:101", NULL);
    count_reads(NULL, reads, sizeof reads, "sync", "--dry-run", "--root", root, NULL);
    read_text(reads, asked, sizeof asked);
    expect_text(asked, "lookup - 102", 0, "the listing told all of it");
    snprintf(served(102)->facts, sizeof served(102)->facts, "\"listed_in_part\":true,");
    count_reads(NULL, reads, sizeof reads, "sync", "--dry-run", "--root", root, NULL);
    read_text(reads, asked, sizeof asked);
    expect_text(asked, "lookup - 102", 1, "a gap is asked about");
}

/**
 * A host whose request budget is spent is asked nothing more in that run, and a declaring repo whose file could not be
 * read is `home-unheard` naming the limit, never `not-an-org` and never `out-of-memory`.
 */
static void a_spent_budget_is_unheard_and_asked_nothing_more(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    char root[1024];
    init_root(root);
    char reads[1100];
    const char *runs[2][4] = {{"sync", "--root", root, NULL}, {"sync", "--dry-run", "--root", root}};
    for (size_t run = 0; run < 2; run++) {
        size_t asked = count_reads("NAULA_TEST_FORGE_RATE_LIMITED=0", reads, sizeof reads, runs[run][0], runs[run][1],
                                   runs[run][2], runs[run][3], NULL);
        expect_exit(here.last.exit_code, 1, "a sync while the budget is spent");
        expect_output("home-unheard", 1, "the declaring repo is unheard");
        expect_output("resets at 2026-12-05T13:00:00Z", 1, "with the time the budget resets");
        expect_output("not-an-org", 0, "never read as declaring no org");
        expect_output("out-of-memory", 0, "never read as memory running out");
        if (asked != 1) {
            fprintf(stderr, "a run asked a spent host %zu questions\n", asked);
            check_failures++;
        }
    }
}



/**
 * A members commit that fails after the repo was created names the repo, its number and the command that finishes
 * it, and puts the declaring repo's repo.json back.
 */
static void new_names_what_it_made_when_the_members_commit_fails(void) {
    start_case();
    char alpha[65];
    char root[1024];
    char checkout[1100];
    make_kit_root(alpha, root, checkout);
    char hook[1300];
    snprintf(hook, sizeof hook, "%s/.git/hooks/pre-commit", checkout);
    write_text(hook, "#!/bin/sh\nexit 1\n");
#if !defined(_WIN32)
    chmod(hook, 0755);
#endif
    expect_exit(naula("new", "kit", "widget", "--root", root, NULL), 1, "the members commit is refused by a hook");
    read_forge();
    const forge_repo *created = find_served(900);
    CHECK(created != NULL);
    char widget[65] = "";
    if (created != NULL) {
        root_commit(created->path, widget);
    }
    char line[256];
    snprintf(line, sizeof line, "naula org commit alpha kit git:%s", widget);
    expect_output("members-unlisted", 1, "the refusal says the members commit failed");
    expect_output("number 900", 1, "and names the created repo's number");
    expect_output(line, 1, "and the command that finishes it");
    const char *status[] = {"git", "status", "--porcelain", NULL};
    naula_run_result result;
    if (run_in(checkout, status, NULL, &result)) {
        CHECK(result.exit_code == 0 && (result.output == NULL || result.output[0] == '\0'));
        naula_run_result_release(&result);
    }
}

/** kit's own account holds gear, which confirms kit's account through memberOf and is on no members list. */
static void make_gear(const char *alpha, char gear[65]) {
    char file[TEXT_SIZE];
    member_file(file, "gear", "gear", "{\"provider\":\"forge\",\"account\":\"kit\"}", alpha, 101, NULL);
    char path[1024];
    served_file("kit-gear", 601, "kit", "gear", file, path);
    root_commit(path, gear);
}

static void sync_adds_a_repo_found_in_the_suborgs_own_account_to_members(void) {
    start_case();
    char alpha[65];
    char gear[65];
    char root[1024];
    char checkout[1100];
    make_declaring("alpha-docs", 101, "alpha", KIT_SUBORG, alpha);
    make_gear(alpha, gear);
    init_root(root);
    declaring_checkout(root, alpha, checkout);
    sign_with_a_throwaway_key(checkout);
    expect_exit(naula("sync", "--root", root, NULL), 0, "sync");
    char proposal[256];
    snprintf(proposal, sizeof proposal, "naula org commit alpha kit git:%s", gear);
    expect_output("member-proposed", 1, "sync proposes gear for kit's list");
    expect_output(proposal, 1, "with the command that lists it");
    char id[80];
    snprintf(id, sizeof id, "git:%s", gear);
    expect_exit(naula("org", "commit", "alpha", "kit", id, "--root", root, NULL), 0, "the proposed command");
    char file[TEXT_SIZE];
    head_file(checkout, file, sizeof file);
    expect_text(file, id, 1, "kit's list names gear");
    char docs[1024];
    path_in(docs, "alpha-docs");
    git(docs, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
    git(checkout, "push", "--quiet", docs, "HEAD:main", NULL);
    expect_exit(naula("sync", "--root", root, NULL), 0, "sync again");
    expect_output("member-proposed", 0, "nothing left to propose");
}

static void a_scheduled_sync_never_signs_or_commits(void) {
    start_case();
    char alpha[65];
    char gear[65];
    char root[1024];
    char checkout[1100];
    make_declaring("alpha-docs", 101, "alpha", KIT_SUBORG, alpha);
    make_gear(alpha, gear);
    init_root(root);
    declaring_checkout(root, alpha, checkout);
    sign_with_a_throwaway_key(checkout);
    char before[TEXT_SIZE];
    char after[TEXT_SIZE];
    head_message(checkout, before, sizeof before);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync with a member to propose");
    expect_output("member-proposed", 1, "it proposes");
    head_message(checkout, after, sizeof after);
    CHECK(strcmp(before, after) == 0);
    expect_text(after, "Naula-Org", 0, "no trailer written");
    const char *status[] = {"git", "status", "--porcelain", NULL};
    naula_run_result result;
    if (run_in(checkout, status, NULL, &result)) {
        CHECK(result.output_length == 0);
        naula_run_result_release(&result);
    }
}

static const forge_repo *served_as(const char *account, const char *name) {
    for (size_t index = 0; index < here.repo_count; index++) {
        if (strcmp(here.repos[index].account, account) == 0 && strcmp(here.repos[index].name, name) == 0) {
            return &here.repos[index];
        }
    }
    return NULL;
}

/**
 * alpha laid out at its first version, then an unsigned version that adds the account delta, homes the declaring repo
 * there too, and gives tool a home in delta that does not exist yet.
 */
static void make_alpha_adding_delta(char *root) {
    char file[TEXT_SIZE];
    homes_file(file, "docs", "alpha", NULL,
               ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}");
    const char *docs_files[] = {"repo.json", file, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char tool[TEXT_SIZE];
    homes_file(tool, "tool", "alpha", NULL, NULL);
    const char *tool_files[] = {"repo.json", tool, NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    init_root(root);
    homes_file(file, "docs", "alpha", "delta",
               ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
               "{\"provider\":\"forge\",\"account\":\"delta\"}]}");
    commit_file("alpha-docs", "repo.json", file);
    bare_clone("alpha-docs", "alpha-docs-delta.git");
    serve(111, "delta", "docs", "alpha-docs-delta.git", NULL);
    homes_file(tool, "tool", "alpha", "delta", NULL);
    commit_file("alpha-tool", "repo.json", tool);
}

static void writes_target_only_homes_admitted_under_the_applied_state(void) {
    start_case();
    char root[1024];
    make_alpha_adding_delta(root);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync while alpha's change is unsigned");
    expect_output("org-change-pending", 1, "alpha's change waits");
    read_forge();
    CHECK(served_as("delta", "tool") == NULL);
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", NULL), 0, "the change accepted");
    read_forge();
    CHECK(served_as("delta", "tool") != NULL);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once it applied");
    expect_output("org-change-pending", 0, "nothing waits any more");
}

/** kit lives inside alpha on forge: a repo made in kit lands in alpha's account, which alpha holds. */
static void create_into_a_parent_placement_needs_no_acceptance(void) {
    start_case();
    char alpha[65];
    char root[1024];
    char checkout[1100];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"in\":\"parent\"}]}}", alpha);
    init_root(root);
    declaring_checkout(root, alpha, checkout);
    sign_with_a_throwaway_key(checkout);
    expect_exit(naula("new", "kit", "widget", "--root", root, NULL), 0, "a repo made in kit, no home accepted");
    read_forge();
    CHECK(served_as("alpha", "widget") != NULL);
    CHECK(served_as("kit", "widget") == NULL);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync of the derived homes");
    expect_output("home-unaccepted", 0, "alpha holds the account the placement names");
    expect_output("would create", 0, "nothing more to make");
}

/**
 * alpha, whose sub-org kit lives inside it on forge, owns forge account kit and retires the word hub; `members` lists
 * kit's repos in alpha's account.
 */
static void make_kit_with_members(const char *members, char alpha[65]) {
    char extra[TEXT_SIZE];
    snprintf(extra, sizeof extra,
             ",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"in\":\"parent\"},{\"provider\":\"forge\","
             "\"account\":\"kit\"}],\"naming\":{\"retired\":[\"hub\"]}%s}}",
             members);
    make_declaring("alpha-docs", 101, "alpha", extra, alpha);
}

static void check_takes_a_members_suborg_naming_and_its_shared_names(void) {
    start_case();
    char tool_path[1024];
    served_file("hub-tool", 102, "alpha", "hub-tool",
                "{\"format\":4,\"name\":\"hub-tool\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n",
                tool_path);
    char tool[65];
    root_commit(tool_path, tool);
    char members[256];
    snprintf(members, sizeof members, ",\"members\":[\"git:%s\"]", tool);
    char alpha[65];
    make_kit_with_members(members, alpha);
    char local[1024];
    clone_and_change("hub-tool", "local",
                     "{\"format\":4,\"name\":\"hub-tool\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
                     "\"description\":\"a change\"}\n",
                     local);
    expect_exit(naula("check", "--home", "forge:102", "--repo", local, NULL), 1, "kit's naming over a listed repo");
    expect_output("error name-retired: the naming of kit", 1, "kit's retired word");
    char gear_path[1024];
    served_file("kit-gear", 601, "kit", "gear",
                "{\"format\":4,\"name\":\"gear\",\"homes\":[{\"provider\":\"forge\",\"account\":\"kit\"}]}\n",
                gear_path);
    served_file("alpha-gear", 103, "alpha", "gear",
                "{\"format\":4,\"name\":\"gear\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n",
                gear_path);
    char alpha_gear[1024];
    clone_and_change("alpha-gear", "alpha-gear-local",
                     "{\"format\":4,\"name\":\"gear\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
                     "\"description\":\"a change\"}\n",
                     alpha_gear);
    expect_exit(naula("check", "--home", "forge:103", "--repo", alpha_gear, NULL), 1, "one name in alpha and in kit");
    expect_output("name-taken-in-parent", 1, "the shared namespace holds the name once");
}

static void read_root_file(const char *root, const char *relative, char *out, size_t capacity) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", root, relative);
    out[0] = '\0';
    if (exists(path)) {
        read_text(path, out, capacity);
    }
}

static void a_rules_change_is_gated_and_local(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"rules\":\"RULES.md\"", alpha);
    char root[1024];
    init_root(root);
    char rules[TEXT_SIZE];
    read_root_file(root, "CLAUDE.md", rules, sizeof rules);
    expect_text(rules, "RULES.md", 1, "the applied rules file");
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"records/RULES.md\"}}\n");
    commit_file("alpha-docs", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync while the rules change is unsigned");
    expect_output("org-change-pending", 1, "the rules change waits");
    read_root_file(root, "CLAUDE.md", rules, sizeof rules);
    expect_text(rules, "records", 0, "the rules his sessions load stay the applied ones");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", NULL), 0, "the rules change accepted");
    read_root_file(root, "CLAUDE.md", rules, sizeof rules);
    expect_text(rules, "records/RULES.md", 1, "the accepted rules load");
}

/** alpha lists the sub-org beta, which declares itself in its own repo in account beta. */
static void make_alpha_and_beta(char alpha[65]) {
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"suborgs\":{\"beta\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}]}}", alpha);
    char beta[TEXT_SIZE];
    snprintf(beta, sizeof beta,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"beta\"}],\"org\":{\"name\":\"beta\",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]},"
             "\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}],\"rules\":\"RULES.md\"}}\n",
             alpha);
    const char *files[] = {"repo.json", beta, "RULES.md", "beta rules\n", NULL};
    make_repo("beta-docs", files);
    serve(201, "beta", "docs", "beta-docs", NULL);
}

static void the_gate_judges_a_suborg_declared_by_its_own_repo(void) {
    start_case();
    char alpha[65];
    make_alpha_and_beta(alpha);
    char root[1024];
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 0, "init");
    expect_output("trust on first use: org beta", 1, "init trusts beta's own declaring repo too");
    expect_exit(naula("sync", "--root", root, NULL), 0, "the first sync");
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"beta\"}],\"org\":{\"name\":\"beta\",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]},"
             "\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}],\"rules\":\"records/RULES.md\"}}\n",
             alpha);
    commit_file("beta-docs", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync while beta's change is unsigned");
    expect_output("note org-change-pending: org beta", 1, "beta's change waits");
    expect_output("member-proposed", 0, "beta's own declaring repo is never proposed as its member");
    char rules[TEXT_SIZE];
    read_root_file(root, "beta/CLAUDE.md", rules, sizeof rules);
    expect_text(rules, "records", 0, "beta's applied rules stay");
}

static void a_declaring_repo_without_a_checkout_is_still_judged(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"rules\":\"RULES.md\"", alpha);
    char root[1024];
    init_root(root);
    char checkout[1100];
    declaring_checkout(root, alpha, checkout);
    const char *remove[] = {NAULA_CMAKE, "-E", "rm", "-rf", checkout, NULL};
    naula_run_result result;
    if (run_in(NULL, remove, NULL, &result)) {
        naula_run_result_release(&result);
    }
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"records/RULES.md\"}}\n");
    commit_file("alpha-docs", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync with the declaring checkout gone");
    expect_output("org-change-pending", 1, "the change is judged, never taken as trusted");
}

static void an_unfetchable_declaring_repo_refuses_the_run(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"rules\":\"RULES.md\"", alpha);
    char root[1024];
    init_root(root);
    here.environment[0] = "NAULA_TEST_GATE_UNREACHABLE=1";
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync whose gate cannot fetch the declaring repo");
    expect_output("org-gate-unread", 1, "refused, never trusted");
    expect_path(root, "docs", 1, "nothing of the root is removed");
    here.environment[0] = NULL;
}

static void the_secrets_place_is_private(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char secrets[1100];
    snprintf(secrets, sizeof secrets, "%s/secrets", here.folder);
#if defined(_WIN32)
    char root[1024];
    init_root(root);
    CHECK(exists(secrets));
#else
    char open_place[1100];
    char variable[1200];
    snprintf(open_place, sizeof open_place, "%s/open-secrets", here.folder);
    make_folder(open_place);
    chmod(open_place, 0755);
    snprintf(variable, sizeof variable, "NAULA_SECRETS=%s", open_place);
    here.environment[0] = variable;
    char refused_root[1100];
    path_in(refused_root, "refused-root");
    expect_exit(naula("init", refused_root, "forge:101", NULL), 1, "a secrets place others may read");
    expect_output("secrets-place-unsafe", 1, "refused as unsafe");
    here.environment[0] = NULL;
    char root[1024];
    init_root(root);
    struct stat facts;
    CHECK(stat(secrets, &facts) == 0 && (facts.st_mode & 0777) == 0700);
#endif
}

static void adopt_in_a_suborg_commits_its_id_to_members(void) {
    start_case();
    char alpha[65];
    char root[1024];
    char checkout[1100];
    make_kit_root(alpha, root, checkout);
    sign_with_a_throwaway_key(checkout);
    const char *files[] = {"repo.json", "{\"format\":1,\"importName\":\"solo\"}\n", NULL};
    make_repo("solo", files);
    serve(701, "alpha", "solo", "solo", NULL);
    char solo[65];
    char solo_path[1024];
    path_in(solo_path, "solo");
    root_commit(solo_path, solo);
    char url[1100];
    char local[1100];
    forge_url("solo", url);
    snprintf(local, sizeof local, "%s/solo-local", root);
    git(NULL, "clone", "--quiet", url, local, NULL);
    expect_exit(naula("adopt", "kit", "--repo", local, NULL), 0, "adopt solo into kit");
    char member[96];
    snprintf(member, sizeof member, "\"git:%s\"", solo);
    char file[TEXT_SIZE];
    head_file(checkout, file, sizeof file);
    expect_text(file, member, 1, "kit's members name solo");
    char message[TEXT_SIZE];
    head_message(checkout, message, sizeof message);
    expect_text(message, "Naula-Org: ", 1, "through naula org commit's path");
}

/** widget, kit's, is homed both in alpha's account, which kit lives in, and in kit's own, at one true version. */
static void two_homes_of_one_true_version_in_a_shared_account_are_one_repo_never_contested(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"in\":\"parent\"},{\"provider\":"
                   "\"forge\",\"account\":\"kit\"}]}}",
                   alpha);
    char widget[TEXT_SIZE];
    snprintf(widget, sizeof widget,
             "{\"format\":4,\"name\":\"widget\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"},{\"provider\":"
             "\"forge\",\"account\":\"kit\"}],\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}}}\n",
             alpha);
    char path[1024];
    served_file("alpha-widget", 102, "alpha", "widget", widget, path);
    bare_clone("alpha-widget", "kit-widget.git");
    serve(602, "kit", "widget", "kit-widget.git", NULL);
    char root[1024];
    init_root(root);
    expect_output("id-contested", 0, "the two homes of one version are one repo");
    expect_output("id-collision", 0, "laid out once");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync of both accounts");
    expect_output("id-contested", 0, "still one repo");
    expect_output("id-collision", 0, "still laid out once");
    expect_path(root, "kit/widget", 1, "its one link, in kit's folder");
}

static void a_member_of_a_parent_placed_suborg_is_laid_out_in_its_folder(void) {
    start_case();
    char tool_path[1024];
    served_file("alpha-gear", 102, "alpha", "gear",
                "{\"format\":4,\"name\":\"gear\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n",
                tool_path);
    char gear[65];
    root_commit(tool_path, gear);
    char extra[TEXT_SIZE];
    snprintf(extra, sizeof extra,
             ",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"in\":\"parent\"}],\"members\":[\"git:%s\"]}}",
             gear);
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", extra, alpha);
    char root[1024];
    init_root(root);
    char relative[128];
    checkout_of(gear, relative, "kit");
    expect_path(root, relative, 0, "gear's checkout in kit's folder");
    expect_path(root, "kit/gear", 1, "gear's link in kit's folder");
    expect_absent(root, "gear", "nothing of gear in alpha's own folder");
}

static void commit_rules_change(const char *extra) {
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"records/RULES.md\"%s}}\n",
             extra == NULL ? "" : extra);
    commit_file("alpha-docs", "repo.json", file);
}

static void a_pending_org_with_projects_and_naming_is_laid_out(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"rules\":\"RULES.md\",\"projects\":{\"tools\":\"Programs.\"},\"naming\":{\"retired\":[\"hub\"]}",
                   alpha);
    char tool[TEXT_SIZE];
    app_file(tool, "tool", "alpha", ",\"topics\":[\"tools\"]");
    const char *tool_files[] = {"repo.json", tool, NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    char root[1024];
    init_root(root);
    commit_rules_change(",\"projects\":{\"tools\":\"Programs.\"},\"naming\":{\"retired\":[\"hub\"]}");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync while an org with projects and naming waits");
    expect_output("org-change-pending", 1, "the change waits");
    expect_path(root, "tool", 1, "the repo is laid out while the change waits");
}

static void an_unsigned_hold_never_widens_the_push_half(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    char beta_docs[1024];
    char beta[65];
    path_in(beta_docs, "beta-docs");
    root_commit(beta_docs, beta);
    init_root(root);
    char tool[TEXT_SIZE];
    homes_file(tool, "tool", "alpha", "beta", NULL);
    commit_file("alpha-tool", "repo.json", tool);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"RULES.md\",\"projects\":{\"tools\":\"Programs.\"},\"hold\":[{\"id\":\"git:%s\",\"at\":["
             "" AT("201") "]}]}}\n",
             beta);
    commit_file("alpha-docs", "repo.json", file);
    naula("sync", "--root", root, NULL);
    expect_output("org-change-pending", 1, "the unsigned hold waits");
    read_forge();
    CHECK(served_as("beta", "tool") == NULL);
}

static void new_refuses_while_its_org_change_waits(void) {
    start_case();
    char alpha[65];
    char root[1024];
    char checkout[1100];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"kit\"}]}}", alpha);
    init_root(root);
    declaring_checkout(root, alpha, checkout);
    sign_with_a_throwaway_key(checkout);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"in\":\"parent\"}]}}}}\n");
    commit_file("alpha-docs", "repo.json", file);
    expect_exit(naula("new", "kit", "widget", "--root", root, NULL), 1, "new while the placement change waits");
    expect_output("naula: org-change-pending: the org alpha waits", 1, "refused for the pending change itself");
    read_forge();
    CHECK(served_as("alpha", "widget") == NULL);
    CHECK(served_as("kit", "widget") == NULL);
}

static void a_members_change_never_moves_a_served_repo(void) {
    start_case();
    char tool_path[1024];
    served_file("alpha-tool", 102, "alpha", "tool", "{\"format\":4,\"name\":\"tool\"}\n", tool_path);
    char tool[65];
    root_commit(tool_path, tool);
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha",
                   ",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"kit\"}]}}", alpha);
    char root[1024];
    init_root(root);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"kit\"}],\"members\":["
             "\"git:%s\"]}}}}\n",
             tool);
    commit_file("alpha-docs", "repo.json", file);
    naula("sync", "--root", root, "--accept-home", "forge:kit", NULL);
    read_forge();
    CHECK(served_as("kit", "tool") == NULL);
    CHECK(served_as("alpha", "tool") != NULL);
}

static void an_aliased_root_never_re_trusts_a_pending_change(void) {
    start_case();
    char root[1024];
    make_alpha_adding_delta(root);
    expect_exit(naula("sync", "--root", root, NULL), 1, "the pending sync");
    char alias[1100];
    snprintf(alias, sizeof alias, "%s", root);
#if defined(_WIN32)
    for (size_t index = strlen(alias); index > 0 && alias[index - 1] != '/'; index--) {
        if (alias[index - 1] >= 'a' && alias[index - 1] <= 'z') {
            alias[index - 1] = (char)(alias[index - 1] - 32);
        }
    }
#else
    char linked_case[1100];
    snprintf(linked_case, sizeof linked_case, "%s-link", here.folder);
    unlink(linked_case);
    CHECK(symlink(here.folder, linked_case) == 0);
    snprintf(alias, sizeof alias, "%s/root", linked_case);
#endif
    naula("hold", "forge:101", "--root", alias, NULL);
    expect_output("trust on first use: org alpha", 0, "holding the top org again trusts nothing");
    naula("sync", "--root", alias, NULL);
    expect_output("org-change-pending", 1, "the alias is the same root, still waiting");
    read_forge();
    CHECK(served_as("delta", "tool") == NULL);
}

/** The one file two levels below `folder`, relative to it: the applied state a root recorded of its one org. */
static int only_record(const char *folder, char *out, size_t capacity) {
    char **keys = NULL;
    size_t key_count = 0;
    unsigned long error = 0;
    if (disk_names(folder, &keys, &key_count, &error) != NAULA_OK || key_count != 1) {
        disk_names_release(keys, key_count);
        return 0;
    }
    char below[1300];
    snprintf(below, sizeof below, "%s/%s", folder, keys[0]);
    char key[100];
    snprintf(key, sizeof key, "%s", keys[0]);
    disk_names_release(keys, key_count);
    char **records = NULL;
    size_t record_count = 0;
    int found = disk_names(below, &records, &record_count, &error) == NAULA_OK && record_count == 1;
    if (found) {
        snprintf(out, capacity, "%s/%s", key, records[0]);
    }
    disk_names_release(records, record_count);
    return found;
}

static void an_unreadable_applied_state_refuses(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char root[1024];
    init_root(root);
    char applied[1100];
    char record[1400];
    snprintf(applied, sizeof applied, "%s/secrets/applied", here.folder);
    CHECK(only_record(applied, record, sizeof record));
    unsigned long error = 0;
    CHECK(disk_file_replace(applied, record, (const uint8_t *)"not a commit", 12, DISK_FOR_NAULA_FILE, &error) ==
          NAULA_OK);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync over an unreadable applied state");
    expect_output("applied-state-unreadable", 1, "refused, never read as none");
}

static void a_members_commit_signs_only_the_id(void) {
    start_case();
    char alpha[65];
    char root[1024];
    char checkout[1100];
    make_kit_root(alpha, root, checkout);
    sign_with_a_throwaway_key(checkout);
    char file[1200];
    char text[TEXT_SIZE];
    snprintf(file, sizeof file, "%s/repo.json", checkout);
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
             "{\"provider\":\"forge\",\"account\":\"evilacct\"}]" KIT_SUBORG "}}\n");
    write_text(file, text);
    expect_exit(naula("new", "kit", "widget", "--root", root, NULL), 1, "new beside an uncommitted accounts change");
    expect_output("org-commit-unclean", 1, "refused before anything is signed");
    char head[TEXT_SIZE];
    head_file(checkout, head, sizeof head);
    expect_text(head, "evilacct", 0, "the signed history never carries the other change");
    read_forge();
    CHECK(served_as("alpha", "widget") == NULL);
}

static void a_tip_moving_after_the_gate_is_never_applied_unjudged(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"rules\":\"RULES.md\"", alpha);
    char root[1024];
    init_root(root);
    char docs[1024];
    path_in(docs, "alpha-docs");
    char judged[65];
    revision(docs, "HEAD", judged);
    commit_rules_change(NULL);
    char moved[65];
    revision(docs, "HEAD", moved);
    git(docs, "update-ref", "HEAD", judged, NULL);
    char repository[1200];
    char commit[200];
    snprintf(repository, sizeof repository, "NAULA_TEST_AFTER_GATE_REPO=%s", docs);
    snprintf(commit, sizeof commit, "NAULA_TEST_AFTER_GATE_COMMIT=%s", moved);
    here.environment[0] = repository;
    here.environment[1] = commit;
    naula("sync", "--root", root, NULL);
    here.environment[0] = NULL;
    here.environment[1] = NULL;
    char rules[TEXT_SIZE];
    read_root_file(root, "CLAUDE.md", rules, sizeof rules);
    expect_text(rules, "records", 0, "the run works from the tip it judged, never the moved one");
}

static void a_members_id_two_repos_share_is_contested_in_check(void) {
    start_case();
    char one_path[1024];
    served_file("alpha-one", 102, "alpha", "one", "{\"format\":4,\"name\":\"one\",\"homes\":[{\"provider\":\"forge\","
                                                    "\"account\":\"alpha\"}]}\n",
                one_path);
    char shared[65];
    root_commit(one_path, shared);
    bare_clone("alpha-one", "alpha-two.git");
    serve(103, "alpha", "two", "alpha-two.git", NULL);
    char members[256];
    snprintf(members, sizeof members, ",\"members\":[\"git:%s\"]", shared);
    char alpha[65];
    make_kit_with_members(members, alpha);
    char local[1024];
    clone_and_change("alpha-one", "local",
                     "{\"format\":4,\"name\":\"one\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
                     "\"description\":\"a change\"}\n",
                     local);
    naula("check", "--home", "forge:102", "--repo", local, NULL);
    expect_output("error member-contested", 1, "an id two repos share is contested");
}

static void a_relative_secrets_place_is_refused(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    here.environment[0] = "NAULA_SECRETS=relative-secrets";
    char root[1024];
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 1, "a relative secrets place");
    expect_output("secrets-place-invalid", 1, "refused, never ignored");
    here.environment[0] = NULL;
}

static void accept_org_names_the_applied_org(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"rules\":\"RULES.md\"", alpha);
    char root[1024];
    init_root(root);
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"omega\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"records/RULES.md\"}}\n");
    commit_file("alpha-docs", "repo.json", file);
    naula("sync", "--root", root, "--accept-org", "omega", NULL);
    expect_output("org-change-pending", 1, "the tip's own name accepts nothing");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", NULL), 0, "the applied name accepts");
    expect_output("applying", 1, "the change applies");
}

static void a_root_reached_by_another_spelling_keeps_its_applied_state(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"rules\":\"RULES.md\"", alpha);
    char root[1024];
    init_root(root);
    char alias[1100];
    snprintf(alias, sizeof alias, "%s", root);
#if defined(_WIN32)
    for (size_t index = strlen(alias); index > 0 && alias[index - 1] != '/'; index--) {
        if (alias[index - 1] >= 'a' && alias[index - 1] <= 'z') {
            alias[index - 1] = (char)(alias[index - 1] - 32);
        }
    }
#else
    char linked_case[1100];
    snprintf(linked_case, sizeof linked_case, "%s-link", here.folder);
    unlink(linked_case);
    CHECK(symlink(here.folder, linked_case) == 0);
    snprintf(alias, sizeof alias, "%s/root", linked_case);
#endif
    expect_exit(naula("sync", "--root", alias, NULL), 0, "a sync through another spelling of the root");
    expect_output("org-change-pending", 0, "the applied state recorded for the root is found");
}

static void hold_trusts_only_the_org_it_adds(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    char applied[1100];
    char record[1400];
    snprintf(applied, sizeof applied, "%s/secrets/applied", here.folder);
    CHECK(only_record(applied, record, sizeof record));
    char path[2600];
    snprintf(path, sizeof path, "%s/%s", applied, record);
    const char *remove[] = {NAULA_CMAKE, "-E", "rm", "-f", path, NULL};
    naula_run_result result;
    if (run_in(NULL, remove, NULL, &result)) {
        naula_run_result_release(&result);
    }
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"alpha\"}],\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
             "\"rules\":\"records/RULES.md\",\"projects\":{\"tools\":\"Programs.\"}}}\n");
    commit_file("alpha-docs", "repo.json", file);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 1, "a hold while the top org has no applied state");
    expect_output("applied-state-missing", 1, "refused for the top org's missing record");
    expect_output("trust on first use: org alpha", 0, "the top org is never trusted again by a hold");
}

static void a_missing_applied_state_refuses_and_removes_nothing(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char tool[TEXT_SIZE];
    homes_file(tool, "tool", "alpha", NULL, NULL);
    const char *tool_files[] = {"repo.json", tool, NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    char root[1024];
    init_root(root);
    char applied[1200];
    snprintf(applied, sizeof applied, "%s/secrets/applied", here.folder);
    const char *remove[] = {NAULA_CMAKE, "-E", "rm", "-rf", applied, NULL};
    naula_run_result result;
    if (run_in(NULL, remove, NULL, &result)) {
        naula_run_result_release(&result);
    }
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync with no applied state recorded");
    expect_output("applied-state-missing", 1, "refused, never laid out from nothing");
    expect_path(root, "tool", 1, "tool's link stays");
    expect_path(root, "docs", 1, "docs' link stays");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", NULL), 0, "the tip accepted");
    expect_path(root, "tool", 1, "tool's link after the acceptance");
}

static void the_true_tip_must_be_on_the_fetched_working_branch(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    char root[1024];
    init_root(root);
    char docs[1024];
    path_in(docs, "alpha-docs");
    git(docs, "branch", "stale", NULL);
    commit_rules_change(NULL);
    here.environment[0] = "NAULA_TEST_GATE_BRANCH=stale";
    expect_exit(naula("sync", "--root", root, NULL), 1, "a branch that does not hold the true tip");
    expect_output("org-gate-unread", 1, "never judged from a branch the tip is not on");
    here.environment[0] = NULL;
}

/**
 * Another spelling of `folder` that the system resolves to it: the 8.3 short name on Windows, elsewhere a link to its
 * parent, since naula makes no root directly beneath a link and folds a step out and back in away. Answers 0 where the
 * volume keeps no short names.
 */
static int alias_of_folder(const char *folder, char *alias, size_t capacity) {
#if defined(_WIN32)
    wchar_t wide[1024];
    wchar_t short_wide[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, folder, -1, wide, 1024) == 0 ||
        GetShortPathNameW(wide, short_wide, 1024) == 0 ||
        WideCharToMultiByte(CP_UTF8, 0, short_wide, -1, alias, (int)capacity, NULL, NULL) == 0) {
        return 0;
    }
    for (char *cursor = alias; *cursor != 0; cursor++) {
        *cursor = *cursor == 92 ? '/' : *cursor;
    }
    return _stricmp(alias, folder) != 0;
#else
    const char *name = strrchr(folder, '/');
    if (name == NULL) {
        return 0;
    }
    char parent[1024];
    char link[1100];
    snprintf(parent, sizeof parent, "%.*s", (int)(name - folder), folder);
    snprintf(link, sizeof link, "%s-alias", parent);
    unlink(link);
    snprintf(alias, capacity, "%s%s", link, name);
    return symlink(parent, link) == 0;
#endif
}

static void init_through_an_alias_records_the_root_it_made(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", ",\"rules\":\"RULES.md\"", alpha);
    char parent[1024];
    path_in(parent, "a-long-parent-folder");
    make_folder(parent);
    char alias[1024];
    if (!alias_of_folder(parent, alias, sizeof alias)) {
        fprintf(stderr, "skipped: the volume of %s keeps no short names\n", parent);
        return;
    }
    char aliased_root[1100];
    char root[1100];
    snprintf(aliased_root, sizeof aliased_root, "%s/sroot", alias);
    snprintf(root, sizeof root, "%s/sroot", parent);
    expect_exit(init_and_sync(aliased_root, "forge:101"), 0, "init through an alias of the root's parent");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync by the root's real path");
    expect_output("applied-state-missing", 0, "the applied state init recorded is found by the real path");
    expect_exit(naula("sync", "--root", aliased_root, NULL), 0, "a sync by the spelling init was given");
    expect_output("applied-state-missing", 0, "the applied state init recorded is found by the alias");
}

static void a_rewritten_declaring_history_is_named_rewritten(void) {
    start_case();
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", NULL, alpha);
    commit_rules_change(NULL);
    char docs[1024];
    path_in(docs, "alpha-docs");
    char applied[65];
    revision(docs, "HEAD", applied);
    char root[1024];
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 0, "init");
    git(docs, "reset", "--quiet", "--hard", "HEAD~1", NULL);
    commit_rules_change(",\"projects\":{\"tools\":\"Programs.\"}");
    char rewritten[65];
    revision(docs, "HEAD", rewritten);
    expect_exit(naula("sync", "--root", root, "--accept-rewrite", rewritten, NULL), 1,
                "a sync once the applied state is rewritten away");
    char line[512];
    snprintf(line, sizeof line,
             "the applied state %s of org alpha (git:%s) is no longer in its declaring repo's history, which was "
             "rewritten",
             applied, alpha);
    expect_output("applied-state-missing", 1, "refused for the applied state");
    expect_output(line, 1, "named as a rewritten history");
}

/** alpha's repos state no homes, so they follow its one placement on forge, which moves by transfer. */
static void make_alpha_placed_by_transfer(char *root) {
    const char *docs = "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
                       "\"forge\",\"rename\":\"transfer\"}]}}\n";
    const char *docs_files[] = {"repo.json", docs, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    const char *tool_files[] = {"repo.json", "{\"format\":4,\"name\":\"tool\"}\n", NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    init_root(root);
}

static void set_variable(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (value[0] == '\0') {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}

/**
 * alpha is renamed omega by a commit nobody signed: it waits, CI only notes it even accepted, and one run naming the
 * account it moves into carries every repo there.
 */
static void a_change_merged_on_the_website_waits_for_acceptance(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"omega\",\"accounts\":[{\"provider\":\"forge\","
                "\"rename\":\"transfer\"}]}}\n");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync while the rename is unsigned, nothing frozen");
    expect_output("org-change-pending", 1, "the rename waits");
    read_forge();
    CHECK(served_as("omega", "tool") == NULL && served_as("alpha", "tool") != NULL);
    expect_exit(naula("sync", "--root", root, "--accept-account", "forge:alpha", NULL), 0,
                "an acceptance naming the old account");
    expect_output("still to name: forge:omega", 1, "naming the old account accepts nothing");
    read_forge();
    CHECK(served_as("omega", "tool") == NULL);
    here.environment[0] = NO_CREDENTIAL;
    set_variable("CI", "true");
    naula("sync", "--root", root, "--accept-account", "forge:omega", NULL);
    set_variable("CI", "");
    here.environment[0] = NULL;
    expect_output("org-move-pending", 1, "CI only notes the move");
    expect_output("a listing may hide further repos it would take", 1, "and that its list may not be all");
    read_forge();
    CHECK(served_as("omega", "tool") == NULL && served_as("omega", "docs") == NULL);
    expect_exit(naula("sync", "--root", root, "--accept-account", "forge:omega", NULL), 0,
                "the rename accepted by the account it moves into");
    read_forge();
    CHECK(served_as("omega", "tool") != NULL && served_as("omega", "docs") != NULL);
    CHECK(served_as("alpha", "tool") == NULL);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once the rename applied");
    expect_output("org-change-pending", 0, "nothing waits any more");
    expect_output("org-move-pending", 0, "nothing moves any more");
}

/**
 * A sync named by the org's applied name that carries the org's rename lays the org out under its new name in the
 * same run.
 */
static void a_sync_by_the_old_name_follows_the_rename_it_carries(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"omega\",\"accounts\":[{\"provider\":\"forge\","
                "\"rename\":\"transfer\"}]}}\n");
    expect_exit(naula("sync", "alpha", "--root", root, "--accept-account", "forge:omega", NULL), 0,
                "a sync named by the applied name, accepting the rename");
    expect_output("org-not-held", 0, "the renamed org is still the org the run was named by");
    expect_output("org alpha is now named omega", 1, "the run says it follows the rename");
    read_forge();
    CHECK(served_as("omega", "tool") != NULL && served_as("omega", "docs") != NULL);
    expect_exit(naula("sync", "omega", "--root", root, NULL), 0, "a sync by the new name afterwards");
    expect_output("org-change-pending", 0, "nothing waits");
}

/**
 * While an unsigned rename waits, CI's sync and naula check on the declaring repo name every move with its accounts
 * and repos (spec 7.4 gate 3).
 */
static void ci_and_check_name_what_a_waiting_org_move_would_move(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    char docs[1024];
    char base[65];
    path_in(docs, "alpha-docs");
    revision(docs, "HEAD", base);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"omega\",\"accounts\":[{\"provider\":\"forge\","
                "\"rename\":\"transfer\"}]}}\n");
    const char *moved = "transfer forge:alpha to omega (docs, tool)";
    const char *partial = "transfer forge:alpha to omega (docs, tool, and any repo its listing may hide)";
    static const char *const credentials[][2] = {
        {NO_CREDENTIAL, NULL}, {FIXTURE_CREDENTIAL, "NAULA_TEST_FORGE_TOKEN_HIDES=1"}, {FIXTURE_CREDENTIAL, NULL}};
    for (size_t index = 0; index < 3; index++) {
        const char *named = index == 2 ? moved : partial;
        here.environment[0] = credentials[index][0];
        here.environment[1] = credentials[index][1];
        set_variable("CI", "true");
        naula("sync", "--root", root, NULL);
        set_variable("CI", "");
        expect_exit(here.last.exit_code, 0, "CI's sync while the rename waits");
        expect_output("note org-move-pending: org alpha waits to move", 1, "CI names the waiting move");
        expect_output(named, 1, "with its accounts and repos");
        naula("check", "--home", "forge:101", "--previous", base, "--repo", docs, NULL);
        expect_output("note org-move-pending: org alpha waits to move", 1, "check names the waiting move");
        expect_output(named, 1, "with its accounts and repos");
    }
    read_forge();
    CHECK(served_as("omega", "tool") == NULL && served_as("alpha", "tool") != NULL);
}

#define PLACED_ORG(name, account)                                                                                      \
    "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"" name "\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"" account \
    "\",\"rename\":\"transfer\"}]}}\n"

/** A root holding alpha and, beside it, kit, an org of somebody else; kit's repos state no homes. */
static void hold_kit(char *root, const char *role) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    const char *docs[] = {"repo.json", PLACED_ORG("kit", "kit"), NULL};
    make_repo("kit-docs", docs);
    serve(501, "kit", "docs", "kit-docs", NULL);
    const char *files[] = {"repo.json", "{\"format\":4,\"name\":\"gear\"}\n", NULL};
    make_repo("kit-gear", files);
    serve(502, "kit", "gear", "kit-gear", NULL);
    init_root(root);
    set_role("kit", role);
    set_role("kit2", role);
    expect_exit(naula("hold", "forge:501", "--root", root, NULL), 0, "hold kit");
    expect_path(root, "kit/gear", 1, "kit is laid out");
}

/** kit's owner moved every repo to kit2 on the website and pushed the file that says so. */
static void move_kit_by_hand(void) {
    snprintf(served(501)->account, sizeof served(501)->account, "kit2");
    snprintf(served(502)->account, sizeof served(502)->account, "kit2");
    commit_file("kit-docs", "repo.json", PLACED_ORG("kit", "kit2"));
}

static int sync_moved_kit(const char *root) {
    return naula("sync", "--root", root, "--accept-org", "kit", "--accept-account", "forge:kit2", NULL);
}

static void expect_a_finished_move_believed(const char *role, const char *credential) {
    start_case();
    char root[1024];
    here.environment[0] = credential;
    hold_kit(root, role);
    move_kit_by_hand();
    expect_exit(sync_moved_kit(root), 0, "a sync after kit moved");
    expect_output("warning org-move-unproven: ", 1, "says that others may remain");
    expect_output("orphaned-checkout", 0, "no repo is called deleted");
    expect_path(root, "kit/gear", 1, "gear stays laid out");
    expect_exit(naula("sync", "--root", root, NULL), 0, "the next sync");
    expect_output("org-change-pending", 0, "has the change behind it");
    expect_output("org-move", 0, "and the move");
    expect_path(root, "kit/gear", 1, "gear is still there");
}

/** alpha and beta held and settled; the tool, whose file states alpha, is laid out in alpha as number 102. */
static void hold_alpha_and_beta(char *root, char *checkout) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char tool[1024];
    char tool_root[65];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a settled sync");
    path_in(tool, "alpha-tool");
    root_commit(tool, tool_root);
    checkout_of(tool_root, checkout, NULL);
}

static void move_by_hand(unsigned number, const char *account) {
    snprintf(served(number)->account, sizeof served(number)->account, "%s", account);
}

static void expect_the_tool_where_it_was(const char *root, const char *checkout) {
    expect_path(root, "tool", 1, "the tool's link stays");
    expect_path(root, checkout, 0, "and its checkout");
}

static void expect_the_tool_left_alone(const char *root, const char *checkout) {
    char file[TEXT_SIZE];
    app_file(file, "other", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("alpha-other", files);
    serve(103, "alpha", "other", "alpha-other", NULL);
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 1, run == 0 ? "a sync after the tool was moved" : "the next");
        expect_output("left-alone repo-unsettled: ", 1, "names the tool");
        expect_output("repository 102 answers account", 1, "says where its number answers");
        expect_output("move the repo back, on its host", 1, "says what to do");
        expect_output("home-unheard", 0, "and not that a host is silent");
        expect_output("unlink ", 0, "nothing is unlinked");
        expect_the_tool_where_it_was(root, checkout);
        expect_path(root, "other", 1, "everything else is laid out");
        expect_path(root, "beta/app", 1, "in every org");
    }
}

static void a_repo_moved_by_hand_to_another_held_org_stays_where_it_is(void) {
    start_case();
    char root[1024];
    char checkout[128];
    hold_alpha_and_beta(root, checkout);
    move_by_hand(102, "beta");
    expect_the_tool_left_alone(root, checkout);
    expect_absent(root, "beta/tool", "custody admits no home of it in beta");
    check_text(served(102)->account, "beta", "nothing is written to its host");
}

static void a_repo_moved_by_hand_to_an_account_no_org_holds_stays_where_it_is(void) {
    start_case();
    char root[1024];
    char checkout[128];
    hold_alpha_and_beta(root, checkout);
    move_by_hand(102, "gamma");
    expect_the_tool_left_alone(root, checkout);
}

/** What the run tells him to do: the repo goes back, its file states beta, and naula sync moves it there. */
static void a_repo_moved_by_hand_reaches_its_new_org_the_way_the_run_says(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char moved[160];
    char file[TEXT_SIZE];
    hold_alpha_and_beta(root, checkout);
    move_by_hand(102, "beta");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync after the tool was moved");
    move_by_hand(102, "alpha");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once it is back");
    expect_output("repo-unsettled", 0, "nothing is left open");
    expect_the_tool_where_it_was(root, checkout);
    app_file(file, "tool", "beta", NULL);
    commit_file("alpha-tool", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once its file states beta");
    snprintf(moved, sizeof moved, "beta/%s", checkout);
    expect_path(root, moved, 0, "the checkout moved into beta");
    expect_path(root, "beta/tool", 1, "and its link");
    expect_absent(root, "tool", "alpha let go of it");
}

/** No version of the gadget ever stated homes, so custody keeps it by its number, in whichever account it answers. */
static void a_repo_stating_no_homes_moved_by_hand_is_laid_out_in_its_new_org(void) {
    start_case();
    char root[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char gadget[1024];
    char gadget_root[65];
    char moved[128];
    make_orgs(alpha, beta_app, gamma);
    commit_file("alpha-docs", "repo.json", PLACED_ORG("alpha", "alpha"));
    commit_file("beta-docs", "repo.json", PLACED_ORG("beta", "beta"));
    const char *files[] = {"repo.json", "{\"format\":4,\"name\":\"gadget\"}\n", NULL};
    make_repo("alpha-gadget", files);
    serve(104, "alpha", "gadget", "alpha-gadget", NULL);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    expect_path(root, "gadget", 1, "the gadget is laid out in alpha");
    path_in(gadget, "alpha-gadget");
    root_commit(gadget, gadget_root);
    checkout_of(gadget_root, moved, "beta");
    move_by_hand(104, "beta");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after it was moved");
    expect_path(root, moved, 0, "its checkout moved into beta");
    expect_path(root, "beta/gadget", 1, "and its link");
    expect_absent(root, "gadget", "alpha let go of it");
}

/** What the fault left behind: no link, and the checkout in the folder of a repo with no home. */
static void put_aside(const char *root, const char *checkout, char *local) {
    char from[1200];
    char to[1200];
    unsigned long error = 0;
    snprintf(local, 160, "repos/local-%s", checkout + strlen("repos/"));
    snprintf(from, sizeof from, "%s/%s", root, checkout);
    snprintf(to, sizeof to, "%s/%s", root, local);
    CHECK(disk_link_remove(root, "tool", DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    const char *rename_folder[] = {NAULA_CMAKE, "-E", "rename", from, to, NULL};
    naula_run_result result;
    if (run_in(NULL, rename_folder, NULL, &result)) {
        naula_run_result_release(&result);
    }
    expect_path(root, local, 0, "the harmed root");
}

static void a_checkout_the_fault_put_aside_comes_back_once_custody_settles_it(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char local[160];
    hold_alpha_and_beta(root, checkout);
    put_aside(root, checkout, local);
    move_by_hand(102, "beta");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync while custody settles nothing");
    expect_output("left-alone repo-unsettled: ", 1, "names it");
    expect_path(root, local, 0, "its checkout stays");
    move_by_hand(102, "alpha");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once it settles again");
    expect_absent(root, local, "nothing is left aside");
    expect_the_tool_where_it_was(root, checkout);
}

/** Which read of a run asks first for the repo numbered `number`, counted from 1; 0 for none. */
static unsigned first_lookup_of(const char *reads, unsigned number) {
    static char text[SNAPSHOT_SIZE];
    char wanted[64];
    snprintf(wanted, sizeof wanted, "lookup - %u\n", number);
    read_text(reads, text, sizeof text);
    const char *found = strstr(text, wanted);
    unsigned line = 1;
    for (const char *each = text; found != NULL && each < found; each++) {
        line += *each == '\n';
    }
    return found == NULL ? 0 : line;
}

/** Lays alpha out once more by holding it again, which reconciles nothing first. */
static int hold_again(const char *root) {
    return naula("hold", "forge:101", "--root", root, NULL);
}

/** The reads such a run takes before it first asks for the number `number`. */
static unsigned reads_before(const char *root, unsigned number) {
    static char reading[1100];
    char reads[1024];
    path_in(reads, "reads");
    snprintf(reading, sizeof reading, "NAULA_TEST_FORGE_READS=%s", reads);
    here.environment[0] = reading;
    expect_exit(hold_again(root), 0, "a run that is counted");
    here.environment[0] = NULL;
    unsigned asked = first_lookup_of(reads, number);
    CHECK(asked > 1);
    return asked - 1;
}

/** Such a run with a forge that answers `budget` reads and is spent for the rest. */
static void run_on_a_budget(const char *root, unsigned budget) {
    static char spent[64];
    snprintf(spent, sizeof spent, "NAULA_TEST_FORGE_RATE_LIMITED=%u", budget);
    here.environment[0] = spent;
    hold_again(root);
    here.environment[0] = NULL;
    expect_output("out_of_memory", 0, "a silent host is no failure of this machine");
}

/** The forge shows the tool's file and is spent at one of the questions about its number that follow. */
static void a_repo_whose_number_goes_unheard_stays_where_it_is(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char tool[1024];
    char tool_root[65];
    char checkout[128];
    make_orgs(alpha, beta_app, gamma);
    snprintf(served(102)->facts, sizeof served(102)->facts, "\"listed_in_part\":true,");
    init_root(root);
    path_in(tool, "alpha-tool");
    root_commit(tool, tool_root);
    checkout_of(tool_root, checkout, NULL);
    unsigned before = reads_before(root, 102);
    int named = 0;
    for (unsigned budget = before; budget < before + 3; budget++) {
        run_on_a_budget(root, budget);
        named += strstr(here.last.output, "left-alone repo-unsettled: ") != NULL &&
                 strstr(here.last.output, "run naula sync again") != NULL;
        expect_the_tool_where_it_was(root, checkout);
    }
    CHECK(named > 0);
}

/** gamma is alpha's by the memberOf of its thing alone: while that goes unheard, gamma's other repo keeps its link. */
static void an_unheard_repo_that_confirms_an_account_lets_go_of_nothing(void) {
    start_case();
    char root[1024];
    char path[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char extra[TEXT_SIZE];
    char text[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    commit_file("alpha-docs", "repo.json", ORG_LISTING("alpha", "gamma"));
    path_in(path, "alpha-docs");
    root_commit(path, alpha);
    snprintf(extra, sizeof extra, ",\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}}", alpha);
    app_file(text, "thing", "gamma", extra);
    commit_file("gamma-thing", "repo.json", text);
    const char *files[] = {"repo.json", "{\"format\":4,\"name\":\"more\"}\n", NULL};
    make_repo("gamma-more", files);
    serve(302, "gamma", "more", "gamma-more", NULL);
    set_role("gamma", "none");
    snprintf(served(301)->facts, sizeof served(301)->facts, "\"listed_in_part\":true,");
    init_root(root);
    expect_path(root, "more", 1, "more is laid out");
    unsigned before = reads_before(root, 301);
    for (unsigned budget = before; budget < before + 3; budget++) {
        run_on_a_budget(root, budget);
        expect_path(root, "thing", 1, "the thing's link stays");
        expect_path(root, "more", 1, "and more's");
    }
}

/** beta's own declaring repo left beta: without it nothing says which accounts beta holds. */
static void a_declaring_repo_moved_by_hand_changes_nothing(void) {
    start_case();
    char root[1024];
    char checkout[128];
    hold_alpha_and_beta(root, checkout);
    move_by_hand(201, "gamma");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync after beta's docs were moved");
    expect_output("unlink ", 0, "unlinks nothing");
    expect_path(root, "beta/app", 1, "beta's app stays linked");
    expect_path(root, "beta/docs", 1, "and its docs");
    expect_the_tool_where_it_was(root, checkout);
}

/** The tool's second home is in an account no org of the root holds, and the run does not reconcile the hosts first. */
static void a_repo_moved_by_hand_beside_a_home_no_org_holds_stays_where_it_is(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char file[TEXT_SIZE];
    char thing[1024];
    char thing_root[65];
    char id[80];
    hold_alpha_and_beta(root, checkout);
    homes_file(file, "tool", "alpha", "delta", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    bare_clone("alpha-tool", "delta-tool.git");
    serve(402, "delta", "tool", "delta-tool.git", NULL);
    expect_exit(naula("sync", "--root", root, "--accept-home", "forge:delta", NULL), 0, "a sync with both homes");
    move_by_hand(102, "beta");
    path_in(thing, "gamma-thing");
    root_commit(thing, thing_root);
    snprintf(id, sizeof id, "git:%s", thing_root);
    expect_exit(naula("clone", id, "--at", "forge:301", "--root", root, NULL), 0, "a clone after the tool was moved");
    expect_output("left-alone repo-unsettled: ", 1, "names the tool");
    expect_the_tool_where_it_was(root, checkout);
}

/** alpha has a repo named beta, so naula linked it at the root, where beta's folder goes once beta is held. */
static void link_a_repo_where_beta_goes(const char *root) {
    expect_exit(init_and_sync(root, "forge:101"), 0, "init");
    expect_path(root, "beta", 1, "alpha's repo named beta is linked");
}

static void make_orgs_and_a_repo_named_beta(void) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    app_file(file, "beta", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("alpha-beta", files);
    serve(105, "alpha", "beta", "alpha-beta", NULL);
}

static int hold_beta(const char *root) {
    return naula("hold", "forge:201", "--root", root, NULL);
}

static void checkout_of_served(unsigned number, const char *org, char *relative) {
    char hex[65];
    root_commit(served(number)->path, hex);
    checkout_of(hex, relative, org);
}

static void expect_beta_laid_out(const char *root) {
    char checkout[128];
    char path[1100];
    snprintf(path, sizeof path, "%s/beta", root);
    CHECK(is_link(path));
    expect_path(root, "beta/app", 1, "beta's app is linked");
    expect_path(root, "beta/docs", 1, "and its docs");
    checkout_of_served(105, NULL, checkout);
    expect_path(root, checkout, 0, "the checkout the link led to stays");
    expect_path(root, "tool", 1, "and so does the tool");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after it");
    expect_output("unlink ", 0, "has nothing left to clear");
    expect_output("clone ", 0, "nor to clone");
}

static void hold_clears_the_link_naula_made_where_the_org_goes(void) {
    start_case();
    char root[1024];
    make_orgs_and_a_repo_named_beta();
    path_in(root, "root");
    link_a_repo_where_beta_goes(root);
    expect_exit(hold_beta(root), 0, "hold beta");
    expect_output("folder-not-made", 0, "its folder is made");
    CHECK(output_count("unlink ") == 1);
    expect_beta_laid_out(root);
}

#define NESTED(name, inner)                                                                                            \
    "\"" name "\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"" name "\"}],\"rules\":\"RULES.md\"" inner "}"
#define INNER(entry) ",\"suborgs\":{" entry "}"
#define ALPHA_WITH(entries)                                                                                            \
    "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"}],\"rules\":"           \
    "\"RULES.md\",\"suborgs\":{" entries "}}}\n"

static void serve_gear_of(const char *alpha, unsigned number, const char *org) {
    char member_of[300];
    char file[TEXT_SIZE];
    char folder[64];
    char name[32];
    snprintf(member_of, sizeof member_of, ",\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}}", alpha);
    snprintf(name, sizeof name, "%sgear", org);
    snprintf(folder, sizeof folder, "%s-gear", org);
    app_file(file, name, org, member_of);
    const char *files[] = {"repo.json", file, NULL};
    make_repo(folder, files);
    serve(number, org, name, folder, NULL);
}

static void make_alpha_with(const char *file, char root[1024], char alpha[65]) {
    char path[1024];
    const char *docs[] = {"repo.json", file, "RULES.md", "rules\n", NULL};
    make_repo("alpha-docs", docs);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    path_in(path, "alpha-docs");
    root_commit(path, alpha);
    path_in(root, "root");
}

static void expect_idle_sync(const char *root) {
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after it");
    expect_output("link ", 0, "has nothing to link");
    expect_output("clone ", 0, "nor to clone");
    expect_output("remove", 0, "nor to remove");
    expect_output("path-occupied", 0, "and finds nothing in the way");
}

static void an_empty_repo_named_like_an_org_is_only_noted(void) {
    start_case();
    char ids[3][65];
    char root[1024];
    char empty[1024];
    make_orgs(ids[0], ids[1], ids[2]);
    init_root(root);
    expect_exit(hold_beta(root), 0, "hold beta");
    path_in(empty, "alpha-beta");
    make_folder(empty);
    git(empty, "init", "--quiet", "-b", "main", NULL);
    serve(104, "alpha", "beta", "alpha-beta", NULL);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync beside an empty repo of the org's name");
    expect_output("empty-linked", 0, "the org's link is no link of that repo");
}

static void an_org_four_levels_down_is_found_again(void) {
    start_case();
    char root[1024];
    char alpha[65];
    make_alpha_with(ALPHA_WITH(NESTED("kita", INNER(NESTED("kitb", INNER(NESTED("kitc", INNER(NESTED("kitd", "")))))))),
                    root, alpha);
    serve_gear_of(alpha, 401, "kita");
    serve_gear_of(alpha, 404, "kitd");
    expect_exit(init_and_sync(root, "forge:101"), 0, "init");
    expect_path(root, "kita/kitb/kitc/kitd/kitdgear", 1, "the innermost org's repo is linked");
    expect_idle_sync(root);
}

static void a_plain_folder_the_clones_leave_makes_way_for_the_orgs_link(void) {
    start_case();
    char ids[3][65];
    char root[1024];
    char url[1100];
    char path[1100];
    make_orgs(ids[0], ids[1], ids[2]);
    init_root(root);
    snprintf(path, sizeof path, "%s/beta", root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/beta/app", root);
    forge_url("beta-app", url);
    git(NULL, "clone", "--quiet", url, path, NULL);
    expect_exit(hold_beta(root), 0, "hold beta");
    expect_path(root, "beta", 1, "the emptied folder made way for the link");
    expect_path(root, "beta/app", 1, "and the clone is linked there");
    expect_idle_sync(root);
}

static void a_plain_folder_with_a_persons_file_keeps_the_orgs_place(void) {
    start_case();
    char ids[3][65];
    char root[1024];
    char url[1100];
    char path[1100];
    make_orgs(ids[0], ids[1], ids[2]);
    init_root(root);
    snprintf(path, sizeof path, "%s/beta", root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/beta/app", root);
    forge_url("beta-app", url);
    git(NULL, "clone", "--quiet", url, path, NULL);
    snprintf(path, sizeof path, "%s/beta/notes.txt", root);
    write_text(path, "mine\n");
    expect_exit(hold_beta(root), 0, "hold beta");
    expect_output("path-occupied", 1, "says what stands there");
    expect_path(root, "beta/notes.txt", 0, "the person's file stays");
}

static void a_category_of_an_orgs_name_makes_way_once_its_rule_is_changed(void) {
    start_case();
    char ids[3][65];
    char root[1024];
    make_orgs(ids[0], ids[1], ids[2]);
    init_root(root);
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"beta\"}");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync with the rule");
    expect_path(root, "beta/tool", 1, "the tool is linked in beta");
    naula("hold", "forge:201", "--root", root, NULL);
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"apps\"}");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync with the other rule");
    expect_path(root, "apps/tool", 1, "the tool is linked in apps");
    expect_path(root, "beta", 1, "and the org's link takes the folder's place");
    expect_path(root, "beta/app", 1, "its repo is found there");
    expect_idle_sync(root);
}

static void a_renamed_entry_leaves_no_folder_of_the_org_inside_it(void) {
    start_case();
    char root[1024];
    char alpha[65];
    char before[32];
    make_alpha_with(ALPHA_WITH(NESTED("kita", INNER(NESTED("kitb", "")))), root, alpha);
    serve_gear_of(alpha, 401, "kita");
    serve_gear_of(alpha, 402, "kitb");
    expect_exit(init_and_sync(root, "forge:101"), 0, "init");
    entry_folder(alpha, "kita", before);
    expect_path(root, before, 0, "kita's folder");
    commit_file("alpha-docs", "repo.json",
                ALPHA_WITH("\"box\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"kita\"}],\"rules\":"
                           "\"RULES.md\"" INNER(NESTED("kitb", "")) "}"));
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", "--accept-account", "forge:kita",
                      "--accept-account", "forge:kitb", "--dry-run", NULL),
                0, "a dry run of the rename");
    CHECK(output_count("would remove the empty folder ") == 5);
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", "--accept-account", "forge:kita",
                      "--accept-account", "forge:kitb", NULL),
                0, "the rename accepted");
    expect_path(root, "box/kitb/kitbgear", 1, "the inner org went along");
    expect_absent(root, before, "the folder kita had");
    expect_idle_sync(root);
}

static void a_released_orgs_link_goes_with_the_last_clone_of_the_org_inside_it(void) {
    start_case();
    char root[1024];
    char alpha[65];
    char path[1100];
    make_alpha_with(ALPHA_WITH(NESTED("spare", "")), root, alpha);
    const char *docs[] = {"repo.json",
                          "{\"format\":4,\"name\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":\"beta\"}],"
                          "\"org\":{\"name\":\"beta\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}],"
                          "\"rules\":\"RULES.md\",\"suborgs\":{" NESTED("kitb", "") "}}}\n",
                          "RULES.md", "rules\n", NULL};
    char beta[65];
    make_repo("beta-docs", docs);
    serve(201, "beta", "docs", "beta-docs", NULL);
    path_in(path, "beta-docs");
    root_commit(path, beta);
    char member_of[300];
    char file[TEXT_SIZE];
    snprintf(member_of, sizeof member_of, ",\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("201") "]}}", beta);
    app_file(file, "kitbgear", "kitb", member_of);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("kitb-gear", files);
    serve(402, "kitb", "kitbgear", "kitb-gear", NULL);
    expect_exit(init_and_sync(root, "forge:101"), 0, "init");
    expect_exit(hold_beta(root), 0, "hold beta");
    expect_path(root, "beta/kitb/kitbgear", 1, "the inner org's repo");
    expect_exit(naula("release", "beta", "--root", root, NULL), 0, "release beta");
    expect_path(root, "beta/kitb/repos", 0, "its clones are still found by both names");
    snprintf(path, sizeof path, "%s/beta/kitb/repos", root);
    remove_folder(path);
    snprintf(path, sizeof path, "%s/beta/repos", root);
    remove_folder(path);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once the clones are gone");
    expect_absent(root, "beta", "the link to nothing");
    expect_idle_sync(root);
}

static void what_a_released_org_leaves_is_named_once_another_takes_its_name(void) {
    start_case();
    char ids[3][65];
    char root[1024];
    make_orgs(ids[0], ids[1], ids[2]);
    init_root(root);
    expect_exit(hold_beta(root), 0, "hold beta");
    expect_exit(naula("release", "beta", "--root", root, NULL), 0, "release beta");
    const char *files[] = {"repo.json",
                           "{\"format\":4,\"name\":\"gdocs\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}],"
                           "\"org\":{\"name\":\"beta\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"gamma\"}]}}\n",
                           NULL};
    make_repo("gamma-docs", files);
    serve(302, "gamma", "gdocs", "gamma-docs", NULL);
    expect_exit(naula("hold", "forge:302", "--root", root, NULL), 0, "hold another beta");
    expect_output("org-folder-unnamed", 1, "says where the first one's clones are");
}

static void hold_refuses_a_link_naula_did_not_make_where_the_org_goes(void) {
    start_case();
    char root[1024];
    char link[1100];
    char elsewhere[1024];
    char held[TEXT_SIZE];
    char after[TEXT_SIZE];
    char file[1100];
    unsigned long error = 0;
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    path_in(elsewhere, "elsewhere");
    make_folder(elsewhere);
    snprintf(link, sizeof link, "%s/beta", root);
    CHECK(disk_link_make(root, "beta", elsewhere, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    snprintf(file, sizeof file, "%s/.naula.json", root);
    read_text(file, held, sizeof held);
    expect_exit(hold_beta(root), 1, "hold beta");
    expect_output("path-occupied", 1, "refuses");
    expect_output(link, 1, "naming the link");
    expect_output("replace that link with a real folder", 1, "and the fix");
    CHECK(is_link(link));
    expect_output("clone ", 0, "nothing is cloned");
    read_text(file, after, sizeof after);
    check_text(after, held, "the root file is as it was");
}

static void remove_lock_of(const char *root) {
    char lock[1100];
    snprintf(lock, sizeof lock, "%s/.naula-journal/lock", root);
    remove_file(lock);
}

/** Kills the hold after its `change`-th change; 0 once it ends before that. */
static int hold_dies_after(const char *root, unsigned change) {
    static char die[64];
    snprintf(die, sizeof die, "NAULA_TEST_DIE_AFTER_CHANGES=%u", change);
    here.environment[0] = die;
    int code = hold_beta(root);
    here.environment[0] = NULL;
    remove_lock_of(root);
    return code == 70;
}

/** Every place to kill a run at is tried by this many tests together, each stepping over the places of the others. */
#define KILL_PARTS 4

static void kill_a_hold_after_each_change(unsigned change) {
    start_case();
    make_orgs_and_a_repo_named_beta();
    for (int died = 1; died && change < 32; change += died ? KILL_PARTS : 0) {
        char root[1024];
        char name[32];
        snprintf(name, sizeof name, "r%u", change);
        path_in(root, name);
        link_a_repo_where_beta_goes(root);
        died = hold_dies_after(root, change);
        if (died) {
            expect_exit(naula("sync", "--root", root, "--accept-org", "beta", NULL), 0, "a sync after the kill");
        }
        expect_beta_laid_out(root);
    }
    CHECK(change > 5);
}

static void a_hold_killed_after_any_change_is_finished_by_the_next_run_1(void) {
    kill_a_hold_after_each_change(1);
}

static void a_hold_killed_after_any_change_is_finished_by_the_next_run_2(void) {
    kill_a_hold_after_each_change(2);
}

static void a_hold_killed_after_any_change_is_finished_by_the_next_run_3(void) {
    kill_a_hold_after_each_change(3);
}

static void a_hold_killed_after_any_change_is_finished_by_the_next_run_4(void) {
    kill_a_hold_after_each_change(4);
}

/** Leaves the journal of the link's removal as a process that died at boundary `stop` would; 0 once there is none. */
static int unlink_dies_at(const char *root, const char *target, unsigned stop) {
    char link[1100];
    char banks[1024];
    char text[16];
    snprintf(link, sizeof link, "%s/beta", root);
    path_in(banks, "banks");
    snprintf(text, sizeof text, "%u", stop);
    const char *arguments[] = {NAULA_STOPPED_STEP, "unlink", root, link, target, banks, text, NULL};
    naula_run_result result;
    if (!run_in(NULL, arguments, NULL, &result)) {
        return 0;
    }
    int stopped = result.exit_code == 0;
    naula_run_result_release(&result);
    remove_lock_of(root);
    return stopped;
}

/** The kills inside the removal itself: its journal is resumed, and the org laid out after it. */
static void kill_a_hold_inside_the_links_removal(unsigned stop) {
    start_case();
    unsigned resumed = 0;
    make_orgs_and_a_repo_named_beta();
    for (int died = 1; died && stop < 16; stop += died ? KILL_PARTS : 0) {
        char root[1024];
        char name[32];
        char checkout[128];
        char target[1200];
        snprintf(name, sizeof name, "r%u", stop);
        path_in(root, name);
        link_a_repo_where_beta_goes(root);
        checkout_of_served(105, NULL, checkout);
        snprintf(target, sizeof target, "%s/%s", root, checkout);
        CHECK(hold_dies_after(root, 1));
        expect_path(root, "beta", 1, "beta is held and its link still there");
        died = unlink_dies_at(root, target, stop);
        expect_exit(naula("sync", "--root", root, "--accept-org", "beta", NULL), 0, "a sync after the kill");
        resumed += output_count("resume ") > 0;
        expect_beta_laid_out(root);
    }
    CHECK(stop > 5 && resumed > 0);
}

static void a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_1(void) {
    kill_a_hold_inside_the_links_removal(1);
}

static void a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_2(void) {
    kill_a_hold_inside_the_links_removal(2);
}

static void a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_3(void) {
    kill_a_hold_inside_the_links_removal(3);
}

static void a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_4(void) {
    kill_a_hold_inside_the_links_removal(4);
}

static void a_dry_run_says_the_link_that_makes_way_for_an_org_once(void) {
    start_case();
    char root[1024];
    make_orgs_and_a_repo_named_beta();
    path_in(root, "root");
    link_a_repo_where_beta_goes(root);
    CHECK(hold_dies_after(root, 1));
    expect_exit(naula("sync", "--root", root, "--accept-org", "beta", "--dry-run", NULL), 0, "a dry run");
    expect_output("would clone app ", 1, "says what it clones");
    CHECK(output_count("would unlink ") == 1);
    expect_path(root, "beta", 1, "the link is still there");
}

/** A clone of `folder` served as number `number` by `account`, with `file` committed as its repo.json where given. */
static void serve_a_fork_of(const char *folder, unsigned number, const char *account, const char *name, const char *file) {
    char url[1100];
    char path[1024];
    char fork[64];
    snprintf(fork, sizeof fork, "fork-%u", number);
    forge_url(folder, url);
    path_in(path, fork);
    git(NULL, "clone", "--quiet", url, path, NULL);
    if (file != NULL) {
        commit_file(fork, "repo.json", file);
    }
    serve(number, account, name, fork, NULL);
}

/** The tool is listed in gamma, unsettled, while beta's fork of it settles the same id: the checkout is the tool's. */
static void a_settled_fork_never_takes_an_unsettled_repos_checkout(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char file[TEXT_SIZE];
    hold_alpha_and_beta(root, checkout);
    const char *docs[] = {"repo.json", PLACED_ORG("gamma", "gamma"), NULL};
    make_repo("gamma-docs", docs);
    serve(302, "gamma", "docs", "gamma-docs", NULL);
    expect_exit(naula("hold", "forge:302", "--root", root, NULL), 0, "hold gamma");
    app_file(file, "tool", "beta", ",\"topics\":[\"tools\"]");
    serve_a_fork_of("alpha-tool", 203, "beta", "tool", file);
    move_by_hand(102, "gamma");
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 1, "a sync beside the fork");
        expect_output("left-alone id-held: ", 1, "names the fork");
        expect_output("forge:203 carries the id", 1, "by its number");
        expect_the_tool_where_it_was(root, checkout);
        expect_absent(root, "beta/tool", "the fork gets no link");
    }
}

/** How the fork beside the late repo stands: adopted, as it came from its host, or archived. */
typedef enum fork_kind { FORK_ADOPTED, FORK_UNADOPTED, FORK_ARCHIVED } fork_kind;

/** The late repo of alpha, whose first commit holds no repo.json, leaves for an account no org of the root names. */
static void expect_a_fork_to_take_nothing(const char *account, fork_kind kind, const char *late_file) {
    start_case();
    char root[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char late[1024];
    char late_root[65];
    char checkout[128];
    char moved[160];
    char fork_file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    if (late_file != NULL) {
        commit_file("alpha-docs", "repo.json", PLACED_ORG("alpha", "alpha"));
    }
    const char *first[] = {"README", "first", NULL};
    make_repo("alpha-late", first);
    path_in(late, "alpha-late");
    root_commit(late, late_root);
    app_file(fork_file, "late-fork", account, NULL);
    serve_a_fork_of("alpha-late", 210, account, "late-fork", kind == FORK_ADOPTED ? fork_file : NULL);
    here.repo_count--;
    char file[TEXT_SIZE];
    app_file(file, "late", "alpha", NULL);
    commit_file("alpha-late", "repo.json", late_file != NULL ? late_file : file);
    serve(110, "alpha", "late", "alpha-late", NULL);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    checkout_of(late_root, checkout, NULL);
    expect_path(root, "late", 1, "the late repo is laid out");
    serve(210, account, "late-fork", "fork-210", NULL);
    served(210)->archived = kind == FORK_ARCHIVED;
    move_by_hand(110, "gamma");
    for (int run = 0; run < 2; run++) {
        naula("sync", "--root", root, NULL);
        expect_output("left-alone repo-unsettled: ", 1, "names the late repo");
        expect_output(kind == FORK_ARCHIVED ? "forge:210" : "left-alone id-held: ", 1, "and the fork beside it");
        expect_path(root, "late", 1, "its link stays");
        expect_path(root, checkout, 0, "and its checkout");
        expect_absent(root, "late-fork", "the fork gets no link");
        expect_absent(root, "beta/late-fork", "in no org");
        snprintf(moved, sizeof moved, "beta/%s", checkout);
        expect_absent(root, moved, "nor the checkout");
    }
}

static void an_archived_fork_never_takes_the_checkout_of_a_repo_that_left(void) {
    expect_a_fork_to_take_nothing("beta", FORK_ARCHIVED, NULL);
}

static void an_archived_fork_in_the_same_org_never_takes_the_checkout_of_a_repo_that_left(void) {
    expect_a_fork_to_take_nothing("alpha", FORK_ARCHIVED, NULL);
}

static void an_adopted_fork_never_takes_the_checkout_of_a_repo_that_left(void) {
    expect_a_fork_to_take_nothing("beta", FORK_ADOPTED, NULL);
}

static void an_unadopted_fork_never_takes_the_checkout_of_a_repo_that_left(void) {
    expect_a_fork_to_take_nothing("beta", FORK_UNADOPTED, NULL);
}

static void a_fork_in_the_same_org_never_takes_the_checkout_of_a_repo_that_left(void) {
    expect_a_fork_to_take_nothing("alpha", FORK_UNADOPTED, NULL);
}

/** The late repo states no homes, so custody settles it where it went: it lives, and is still no fork's. */
static void a_fork_never_takes_the_checkout_of_a_repo_settled_elsewhere(void) {
    expect_a_fork_to_take_nothing("beta", FORK_UNADOPTED, "{\"format\":4,\"name\":\"late\"}\n");
}

/** The clone he made by hand keeps no naula-at, and its remote is none naula knows: its file and history say it. */
static void a_clone_made_by_hand_keeps_its_link_when_its_repo_is_moved(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char path[1300];
    hold_alpha_and_beta(root, checkout);
    snprintf(path, sizeof path, "%s/%s", root, checkout);
    git(path, "config", "--unset-all", "remote.origin.naula-at", NULL);
    git(path, "remote", "set-url", "origin", "git@forge.example:alpha/tool.git", NULL);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a settled sync");
    expect_the_tool_where_it_was(root, checkout);
    move_by_hand(102, "gamma");
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 1, "a sync after the tool was moved");
        expect_output("left-alone repo-unsettled: ", 1, "names it");
        expect_output("repository 102 answers account gamma", 1, "and why");
        expect_the_tool_where_it_was(root, checkout);
    }
}

static void a_kept_repo_moved_by_hand_stops_nothing_else(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char thing[1024];
    char thing_root[65];
    char kept[128];
    char id[80];
    char file[TEXT_SIZE];
    hold_alpha_and_beta(root, checkout);
    path_in(thing, "gamma-thing");
    root_commit(thing, thing_root);
    checkout_of(thing_root, kept, NULL);
    snprintf(id, sizeof id, "git:%s", thing_root);
    expect_exit(naula("clone", id, "--at", "forge:301", "--root", root, NULL), 0, "clone the thing");
    expect_path(root, "thing", 1, "the thing is kept");
    move_by_hand(301, "delta");
    app_file(file, "other", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("alpha-other", files);
    serve(103, "alpha", "other", "alpha-other", NULL);
    naula("sync", "--root", root, NULL);
    expect_output("repos-unread", 0, "the run is not refused");
    expect_output("left-alone repo-unsettled: ", 1, "names the thing");
    expect_output("move the repo back to gamma", 1, "and the way out");
    expect_path(root, "thing", 1, "its link stays");
    expect_path(root, kept, 0, "and its checkout");
    expect_path(root, "other", 1, "and the new repo is laid out");
}

/** He stated beta after he had moved the repo there, so to send it back to the account its file states says nothing. */
static void the_way_back_follows_what_the_file_says_now(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char moved[160];
    char file[TEXT_SIZE];
    hold_alpha_and_beta(root, checkout);
    move_by_hand(102, "beta");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync after the tool was moved");
    expect_output("move the repo back to alpha", 1, "names the account it came from");
    expect_output("state that account in its repo.json's homes as well", 1, "and what to state");
    app_file(file, "tool", "beta", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync once the file states beta");
    expect_output("move the repo back to alpha", 1, "still names the account it came from");
    expect_output("which then moves it to beta itself", 1, "and that nothing is left to state");
    expect_output("state that account", 0, "so it asks for no more");
    move_by_hand(102, "alpha");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once it is back");
    snprintf(moved, sizeof moved, "beta/%s", checkout);
    expect_path(root, moved, 0, "the checkout went to beta");
    expect_path(root, "beta/tool", 1, "with its link");
}

static void a_link_in_an_orgs_way_names_the_unsettled_repo_it_is_for(void) {
    start_case();
    char root[1024];
    make_orgs_and_a_repo_named_beta();
    path_in(root, "root");
    link_a_repo_where_beta_goes(root);
    move_by_hand(105, "beta");
    expect_exit(hold_beta(root), 1, "hold beta");
    expect_output("path-occupied", 1, "refuses");
    expect_output("is beta's, which is left as it is", 1, "naming the repo");
    expect_output("repository 105 answers account beta", 1, "and why");
    expect_path(root, "beta", 1, "its link stays");
}

static void an_unsettled_repo_keeps_its_link_while_its_org_is_renamed(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char path[1024];
    char alpha[65];
    char app[128];
    char renamed[TEXT_SIZE];
    hold_alpha_and_beta(root, checkout);
    path_in(path, "alpha-docs");
    root_commit(path, alpha);
    checkout_of_served(202, "delta", app);
    move_by_hand(202, "gamma");
    snprintf(renamed, sizeof renamed,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"beta\"}],\"org\":{\"name\":\"delta\",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]},"
             "\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}],\"rules\":\"RULES.md\"}}\n",
             alpha);
    commit_file("beta-docs", "repo.json", renamed);
    naula("sync", "--root", root, "--accept-org", "beta", NULL);
    expect_path(root, "delta/docs", 1, "the org goes by its new name");
    expect_path(root, "delta/app", 1, "the app keeps its link");
    naula("sync", "--root", root, NULL);
    expect_path(root, "delta/app", 1, "and the next sync leaves it");
    expect_path(root, app, 0, "with its checkout");
}

static void a_file_where_an_orgs_link_goes_stays_and_the_org_has_none(void) {
    start_case();
    char root[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char path[1100];
    char after[TEXT_SIZE];
    char docs_path[1024];
    char beta_docs[65];
    make_orgs(alpha, beta_app, gamma);
    path_in(docs_path, "beta-docs");
    root_commit(docs_path, beta_docs);
    init_root(root);
    snprintf(path, sizeof path, "%s/beta", root);
    write_text(path, "a file of mine");
    expect_exit(hold_beta(root), 0, "hold beta");
    expect_output("path-occupied", 1, "says what stands where the link goes");
    read_text(path, after, sizeof after);
    check_text(after, "a file of mine", "his file is as it was");
    snprintf(path, sizeof path, "orgs/%.12s/app", beta_docs);
    expect_path(root, path, 1, "beta is laid out all the same");
}

/** A folder of his stands where a repo's link goes: it stays, and only that link is not made. */
static void a_folder_where_a_link_goes_stops_nothing_else(void) {
    start_case();
    char root[1024];
    char notes[1100];
    char text[64];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    path_in(root, "root");
    snprintf(notes, sizeof notes, "%s/docs/notes.txt", root);
    write_text(notes, "mine");
    expect_exit(init_and_sync(root, "forge:101"), 0, "init");
    expect_output("left-alone path-occupied: ", 1, "names the folder");
    read_text(notes, text, sizeof text);
    check_text(text, "mine", "his file is untouched");
    expect_path(root, "tool", 1, "the tool is linked");
}

static void clone_by_hand(unsigned number, const char *root, const char *relative, char *path) {
    char url[1100];
    snprintf(url, sizeof url, "file://%s%s", served(number)->path[0] == '/' ? "" : "/", served(number)->path);
    snprintf(path, 1300, "%s/%s", root, relative);
    git(NULL, "clone", "--quiet", url, path, NULL);
}

static void add_worktree(const char *clone, const char *branch, const char *path) {
    char dirty[1500];
    git(clone, "worktree", "add", "--quiet", "-b", branch, path, NULL);
    snprintf(dirty, sizeof dirty, "%s/not-committed.txt", path);
    write_text(dirty, branch);
}

/** Whether git works in the worktree, finds his file there, and the clone at `clone` lists it where it is. */
static void expect_worktree_usable(const char *clone, const char *path, const char *branch) {
    const char *status[] = {"git", "status", "--porcelain", "--branch", NULL};
    const char *list[] = {"git", "worktree", "list", "--porcelain", NULL};
    char wanted[100];
    naula_run_result result;
    snprintf(wanted, sizeof wanted, "## %s\n?? not-committed.txt", branch);
    if (run_in(path, status, NULL, &result)) {
        expect_text(result.output, wanted, 1, "the worktree is as it was");
        naula_run_result_release(&result);
    }
    if (run_in(clone, list, NULL, &result)) {
        expect_text(result.output, path, 1, "its clone knows where it is");
        expect_text(result.output, "prunable", 0, "and holds none for lost");
        naula_run_result_release(&result);
    }
}

/** A clone of the tool made by hand that sorts after its own worktrees, one beside it and one inside it. */
typedef struct hand_made {
    char root[1024];
    char clone[1300];
    char beside[1300];
    char inside[1400];
    char checkout[1300];
    char relative[128];
} hand_made;

static void make_by_hand_with(hand_made *made, const char *relative_paths) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char tool_root[65];
    make_orgs(alpha, beta_app, gamma);
    path_in(made->root, "root");
    make_folder(made->root);
    clone_by_hand(102, made->root, "zz-tool", made->clone);
    git(made->clone, "config", "worktree.useRelativePaths", relative_paths, NULL);
    root_commit(made->clone, tool_root);
    checkout_of(tool_root, made->relative, NULL);
    snprintf(made->beside, sizeof made->beside, "%s/sandbox/tool-fix", made->root);
    snprintf(made->inside, sizeof made->inside, "%s/inside", made->clone);
    snprintf(made->checkout, sizeof made->checkout, "%s/%s", made->root, made->relative);
    add_worktree(made->clone, "beside", made->beside);
    add_worktree(made->clone, "inside", made->inside);
}

static void make_by_hand(hand_made *made) {
    make_by_hand_with(made, "false");
}

static void expect_moved_with_its_worktrees(const hand_made *made) {
    char git_folder[1400];
    char inside[1400];
    snprintf(git_folder, sizeof git_folder, "%s/.git/HEAD", made->checkout);
    snprintf(inside, sizeof inside, "%s/inside", made->checkout);
    CHECK(exists(git_folder));
    CHECK(!exists(made->clone));
    expect_path(made->root, "tool", 1, "the clone is linked");
    expect_worktree_usable(made->checkout, made->beside, "beside");
    expect_worktree_usable(made->checkout, inside, "inside");
}

static void a_linked_worktree_is_never_taken_for_the_checkout(void) {
    start_case();
    hand_made made;
    make_by_hand(&made);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("note passed-over: ", 1, "names the worktree");
    CHECK(output_count("note passed-over: ") == 1);
    expect_output("a linked worktree of ", 1, "and what it is");
    expect_moved_with_its_worktrees(&made);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "the next sync");
    expect_output("move ", 0, "moves nothing");
    expect_moved_with_its_worktrees(&made);
}

#define TURNS_AROUND "\xE2\x80\xAE"

static void expect_nothing_a_terminal_obeys(void) {
    expect_output("\x1b", 0, "no command reaches the terminal");
    expect_output(TURNS_AROUND, 0, "and no change of direction");
}

/** The folder of a clone, and what a `.git` names, are whatever somebody wrote there. */
static void a_layout_run_prints_no_path_as_a_command_to_the_terminal(void) {
    start_case();
    char root[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char path[1300];
    make_orgs(alpha, beta_app, gamma);
    path_in(root, "root");
    make_folder(root);
    clone_by_hand(102, root, "zz-" TURNS_AROUND "tool", path);
    clone_by_hand(101, root, "repos/" TURNS_AROUND "docs", path);
    snprintf(path, sizeof path, "%s/strange/.git", root);
    write_text(path, "gitdir: /nowhere/\x1b[31mred\n");
    expect_exit(init_and_sync(root, "forge:101"), 0, "init");
    expect_output("zz-?tool -> ", 1, "the move is named");
    expect_output("leads to /nowhere/?[31mred, so it is no checkout", 1, "and the folder passed over");
    expect_nothing_a_terminal_obeys();
    clone_by_hand(102, root, "again-" TURNS_AROUND "tool", path);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync beside a second clone");
    expect_output("/again-?tool: another clone of tool", 1, "the second clone is named");
    expect_nothing_a_terminal_obeys();
}

/** The account is what the host says: of a repo no listing shows, and of one `naula clone` keeps. */
static void a_layout_run_prints_no_word_of_a_host_as_a_command_to_the_terminal(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char thing[1024];
    char thing_root[65];
    char id[80];
    hold_alpha_and_beta(root, checkout);
    path_in(thing, "gamma-thing");
    root_commit(thing, thing_root);
    snprintf(id, sizeof id, "git:%s", thing_root);
    expect_exit(naula("clone", id, "--at", "forge:301", "--root", root, NULL), 0, "clone the thing");
    move_by_hand(102, "de\\u001b[31mlta");
    move_by_hand(301, "de\\u001b[31mlta");
    expect_exit(naula("sync", "--root", root, NULL), 1, "a sync after both were moved");
    CHECK(output_count("left-alone repo-unsettled: ") == 2);
    expect_output("repository 102 answers account de?[31mlta", 1, "names the tool's account");
    expect_output("repository 301 answers account de?[31mlta", 1, "and the thing's");
    expect_nothing_a_terminal_obeys();
}

/** git 2.48 and newer write both paths relative where they are asked to; an older one knows no such setting. */
static void worktrees_held_by_relative_paths_are_mended_too(void) {
    start_case();
    hand_made made;
    make_by_hand_with(&made, "true");
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_moved_with_its_worktrees(&made);
}

/** Kills the first sync where `variable` says; 0 once it ended by itself. */
static int first_sync_dies(const hand_made *made, const char *variable, unsigned count) {
    static char die[64];
    snprintf(die, sizeof die, "%s=%u", variable, count);
    expect_exit(naula("init", made->root, "forge:101", NULL), 0, "init");
    here.environment[0] = die;
    int code = naula("sync", "--root", made->root, NULL);
    here.environment[0] = NULL;
    remove_lock_of(made->root);
    return code == 70;
}

static unsigned kill_a_move(const char *variable) {
    unsigned kills = 0;
    int died = 1;
    for (unsigned count = 1; died && count < 16; count++) {
        start_case();
        hand_made made;
        make_by_hand(&made);
        died = first_sync_dies(&made, variable, count);
        kills += (unsigned)died;
        expect_exit(died ? naula("sync", "--root", made.root, "--accept-org", "alpha", NULL) : 0, 0, "a sync after it");
        expect_moved_with_its_worktrees(&made);
        naula_run_result_release(&here.last);
    }
    return kills;
}

/** Before either worktree is mended and between the two. */
static void a_move_killed_before_its_worktrees_are_mended_is_finished_by_the_next_run(void) {
    CHECK(kill_a_move("NAULA_TEST_DIE_AT_MENDING") > 2);
}

/** The clone, the move, the CLAUDE.md and two links. */
static void a_move_killed_after_any_change_is_finished_by_the_next_run(void) {
    CHECK(kill_a_move("NAULA_TEST_DIE_AFTER_CHANGES") == 5);
}

/** naula mends no submodule inside a linked worktree, and without it not even a status works there. */
static void a_clone_whose_worktree_holds_a_submodule_is_not_moved(void) {
    start_case();
    hand_made made;
    char tool[1024];
    char url[1100];
    make_by_hand(&made);
    path_in(tool, "alpha-tool");
    forge_url("gamma-thing", url);
    git(made.beside, "-c", "protocol.file.allow=always", "submodule", "add", "--quiet", url, "thing", NULL);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("left-alone worktree-in-the-way: ", 1, "names the clone it leaves");
    expect_output("holds submodules", 1, "and why");
    CHECK(exists(made.clone) && !exists(made.checkout));
    const char *status[] = {"git", "status", "--porcelain", NULL};
    naula_run_result result;
    if (run_in(made.beside, status, NULL, &result)) {
        CHECK(result.exit_code == 0);
        expect_text(result.output, "?? not-committed.txt", 1, "the worktree still works");
        naula_run_result_release(&result);
    }
}

/** Both clones move, and the worktree of the one with the folder of the other it lies in. */
static void a_worktree_lying_in_another_clone_is_mended_with_both(void) {
    start_case();
    hand_made made;
    char docs[1300];
    char foreign[1500];
    char moved[1300];
    char relative[128];
    make_by_hand(&made);
    clone_by_hand(101, made.root, "yy-docs", docs);
    snprintf(foreign, sizeof foreign, "%s/foreign", made.clone);
    add_worktree(docs, "foreign", foreign);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_moved_with_its_worktrees(&made);
    checkout_of_served(101, NULL, relative);
    snprintf(moved, sizeof moved, "%s/%s", made.root, relative);
    snprintf(foreign, sizeof foreign, "%s/foreign", made.checkout);
    expect_worktree_usable(moved, foreign, "foreign");
}

/** The clone the tool holds in an untracked folder is none naula knows, and its worktrees lie elsewhere. */
static void a_worktree_of_a_clone_nested_in_a_moved_one_is_mended(void) {
    start_case();
    hand_made made;
    char nested[1500];
    char inside_root[1300];
    char outside[1300];
    make_by_hand(&made);
    clone_by_hand(301, made.clone, "siblings/deep/thing", nested);
    snprintf(inside_root, sizeof inside_root, "%s/sandbox/thing-fix", made.root);
    path_in(outside, "outside/thing-far");
    add_worktree(nested, "nested-near", inside_root);
    add_worktree(nested, "nested-far", outside);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_moved_with_its_worktrees(&made);
    snprintf(nested, sizeof nested, "%s/siblings/deep/thing", made.checkout);
    expect_worktree_usable(nested, inside_root, "nested-near");
    expect_worktree_usable(nested, outside, "nested-far");
}

static void a_worktree_of_a_submodules_repo_is_mended(void) {
    start_case();
    hand_made made;
    char url[1100];
    char submodule[1500];
    char far_away[1300];
    make_by_hand(&made);
    forge_url("gamma-thing", url);
    git(made.clone, "-c", "protocol.file.allow=always", "submodule", "add", "--quiet", url, "parts/thing", NULL);
    snprintf(submodule, sizeof submodule, "%s/parts/thing", made.clone);
    path_in(far_away, "outside/part-fix");
    add_worktree(submodule, "part", far_away);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_moved_with_its_worktrees(&made);
    snprintf(submodule, sizeof submodule, "%s/parts/thing", made.checkout);
    expect_worktree_usable(submodule, far_away, "part");
}

/** The tool keeps a record for a folder that is gone, and another clone has made its own worktree there since. */
static void a_stale_record_never_takes_another_clones_worktree(void) {
    start_case();
    hand_made made;
    char elsewhere[1024];
    char second[1300];
    char reused[1300];
    make_by_hand(&made);
    path_in(reused, "outside/reused");
    add_worktree(made.clone, "old-use", reused);
    remove_folder(reused);
    path_in(elsewhere, "elsewhere");
    make_folder(elsewhere);
    clone_by_hand(102, elsewhere, "second", second);
    add_worktree(second, "other-use", reused);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_worktree_usable(second, reused, "other-use");
    expect_worktree_usable(made.checkout, made.beside, "beside");
}

static void rename_by_hand(const char *from, const char *to) {
    const char *arguments[] = {NAULA_CMAKE, "-E", "rename", from, to, NULL};
    naula_run_result result;
    if (run_in(NULL, arguments, NULL, &result)) {
        CHECK(result.exit_code == 0);
        naula_run_result_release(&result);
    }
}

/** The one journal of the root, whose path `path` receives. */
static void read_only_journal(const char *root, char *path, char *text) {
    char folder[1100];
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    path[0] = '\0';
    snprintf(folder, sizeof folder, "%s/.naula-journal", root);
    CHECK(disk_names(folder, &names, &count, &error) == NAULA_OK);
    for (size_t index = 0; index < count; index++) {
        if (strstr(names[index], ".jsonl") != NULL) {
            snprintf(path, 1300, "%s/%s", folder, names[index]);
        }
    }
    disk_names_release(names, count);
    read_text(path, text, TEXT_SIZE * 4);
}

/** Has the journal, written by a run that died, plan the removal of a clone as well, as an earlier naula's might. */
static void plan_a_removal(const char *root, char *path) {
    static char text[TEXT_SIZE * 4];
    static char changed[TEXT_SIZE * 5];
    read_only_journal(root, path, text);
    const char *steps = strstr(text, "\"steps\":");
    const char *rest = steps == NULL ? NULL : strchr(steps, '\n');
    CHECK(rest != NULL);
    if (rest != NULL) {
        unsigned long count = strtoul(steps + strlen("\"steps\":"), NULL, 10);
        snprintf(changed, sizeof changed,
                 "%.*s\"steps\":%lu}\n{\"step\":%lu,\"state\":\"planned\",\"kind\":6,\"path\":\"%s/repos/0123456789ab\"}%s",
                 (int)(steps - text), text, count + 1, count, root, rest);
        write_text(path, changed);
    }
}

/** The clone has moved and neither of its worktrees is mended, which is what the message has somebody look at. */
static void the_way_out_of_an_old_unfinished_journal_works(void) {
    start_case();
    hand_made made;
    char journal[1300];
    char away[1300];
    char inside[1400];
    make_by_hand(&made);
    CHECK(first_sync_dies(&made, "NAULA_TEST_DIE_AT_MENDING", 1));
    plan_a_removal(made.root, journal);
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", made.root, "--accept-org", "alpha", NULL), 1, "a sync over it");
        expect_output("journal-step-retired: ", 1, "is refused by a name of its own");
        expect_output(journal, 1, "that says which journal");
        expect_output("naula sync", 0, "and never to run what was refused");
        expect_output("git worktree repair", 1, "and what to look at");
        expect_output("move the journal out of .naula-journal", 1, "before it goes");
        CHECK(exists(made.checkout) && !exists(made.clone));
    }
    snprintf(inside, sizeof inside, "%s/inside", made.checkout);
    git(made.checkout, "worktree", "repair", made.beside, inside, NULL);
    path_in(away, "old-journal.jsonl");
    rename_by_hand(journal, away);
    expect_exit(naula("sync", "--root", made.root, "--accept-org", "alpha", NULL), 0, "a sync once the journal is away");
    expect_moved_with_its_worktrees(&made);
}

/** The folder the output names after `words`, cut at the end of the line or at `end`. */
static void named_after(const char *words, const char *end, char *path, size_t capacity) {
    const char *found = here.last.output == NULL ? NULL : strstr(here.last.output, words);
    const char *start = found == NULL ? "" : found + strlen(words);
    const char *stop = strstr(start, end);
    size_t line = strcspn(start, "\r\n");
    size_t length = stop != NULL && (size_t)(stop - start) < line ? (size_t)(stop - start) : line;
    CHECK(found != NULL);
    snprintf(path, capacity, "%.*s", (int)length, start);
}

/** Stopped between the clone's move and its memory bank's, as a run that could be resumed would have made good. */
static void the_way_out_of_an_old_unfinished_journal_takes_the_memory_bank_along(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char banks[1024];
    char from[1300];
    char to[1300];
    char journal[1300];
    char away[1300];
    char old_bank[1800];
    char new_bank[1800];
    char words[1900];
    make_orgs(alpha, beta_app, gamma);
    path_in(root, "root");
    path_in(banks, "banks");
    snprintf(from, sizeof from, "%s/old-place", root);
    snprintf(to, sizeof to, "%s/new-place", root);
    CHECK(stop_between_move_and_bank(root, from, to, banks));
    plan_a_removal(root, journal);
    expect_exit(init_and_sync(root, "forge:101"), 1, "a run over it");
    expect_output("journal-step-retired: ", 1, "is refused by a name of its own");
    expect_output("the memory bank of one that moved", 1, "and says what has to be true of memory banks");
    expect_output("note memory-bank-left: ", 1, "and that this one did not move");
    named_after("did not: rename ", " to ", old_bank, sizeof old_bank);
    snprintf(words, sizeof words, "%s to ", old_bank);
    named_after(words, "\n", new_bank, sizeof new_bank);
    CHECK(strstr(old_bank, "old-place") != NULL && strstr(new_bank, "new-place") != NULL);
    make_folder(new_bank);
    expect_exit(init_and_sync(root, "forge:101"), 1, "a run with a bank at the new place too");
    expect_output("which is there already, joining any file both hold, then remove ", 1, "never asks for a rename that cannot be");
    remove_folder(new_bank);
    git(to, "status", "--short", NULL);
    rename_by_hand(old_bank, new_bank);
    expect_exit(init_and_sync(root, "forge:101"), 1, "a run with the bank in place");
    expect_output("note memory-bank-left: ", 0, "has no bank to name");
    path_in(away, "old-journal.jsonl");
    rename_by_hand(journal, away);
    expect_exit(init_and_sync(root, "forge:101"), 0, "a run once the journal is away");
    CHECK(exists(to) && has_bank_for(banks, root, "new-place") && !has_bank_for(banks, root, "old-place"));
}

/** The removal an earlier naula finished stays among the journals for good. */
static void a_finished_removal_of_an_earlier_naula_stops_no_run(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char path[1300];
    char text[TEXT_SIZE];
    hold_alpha_and_beta(root, checkout);
    snprintf(path, sizeof path, "%s/.naula-journal/0000000999-20261201T000000Z.jsonl", root);
    snprintf(text, sizeof text,
             "{\"journal\":1,\"root\":\"%s\",\"steps\":1}\n{\"step\":0,\"state\":\"planned\",\"kind\":6,\"path\":"
             "\"%s/repos/0123456789ab\"}\n{\"step\":0,\"state\":\"intended\"}\n{\"step\":0,\"state\":\"done\"}\n"
             "{\"state\":\"finished\"}\n",
             root, root);
    write_text(path, text);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync");
    expect_the_tool_where_it_was(root, checkout);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "and a hold");
}

/** git still works in a worktree whose folder was renamed, although its clone's record names the old one. */
static void a_worktree_renamed_by_hand_is_mended(void) {
    start_case();
    hand_made made;
    char renamed[1300];
    char inside[1400];
    make_by_hand(&made);
    snprintf(renamed, sizeof renamed, "%s/sandbox/renamed", made.root);
    rename_by_hand(made.beside, renamed);
    snprintf(inside, sizeof inside, "%s/inside-renamed", made.clone);
    rename_by_hand(made.inside, inside);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("worktree-not-found", 0, "both were found");
    expect_worktree_usable(made.checkout, renamed, "beside");
    snprintf(inside, sizeof inside, "%s/inside-renamed", made.checkout);
    expect_worktree_usable(made.checkout, inside, "inside");
}

static void a_worktree_nobody_finds_is_named_with_the_way_to_mend_it(void) {
    start_case();
    hand_made made;
    char there[1300];
    char renamed[1300];
    make_by_hand(&made);
    path_in(there, "outside/there");
    path_in(renamed, "outside/renamed");
    add_worktree(made.clone, "far", there);
    rename_by_hand(there, renamed);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("note worktree-not-found: ", 1, "names it");
    expect_output("outside/there: ", 1, "by where it was");
    char advice[1600];
    snprintf(advice, sizeof advice, "once the clone is moved and before any other worktree is made: git -C \"%s\" worktree repair", made.checkout);
    expect_output(advice, 1, "with the way to mend it, where the clone is now");
    expect_output("prune", 0, "which never drops the record");
    CHECK(!exists(made.clone));
    git(made.checkout, "worktree", "repair", renamed, NULL);
    expect_worktree_usable(made.checkout, renamed, "far");
}

/** A folder of his stands where the rules repo's link goes: what it holds is nobody's rules. */
static void no_rules_are_imported_through_a_folder_naula_did_not_make(void) {
    start_case();
    char root[1024];
    char path[1100];
    char text[200];
    char wanted[200];
    char checkout[128];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    make_orgs(alpha, beta_app, gamma);
    checkout_of(alpha, checkout, NULL);
    path_in(root, "root");
    snprintf(path, sizeof path, "%s/docs/RULES.md", root);
    write_text(path, "somebody else's rules");
    snprintf(wanted, sizeof wanted, "@%s/RULES.md\n", checkout);
    for (int run = 0; run < 2; run++) {
        expect_exit(run == 0 ? init_and_sync(root, "forge:101") : naula("sync", "--root", root, NULL), 0, "a run");
        expect_output("left-alone path-occupied: ", 1, "names the folder");
        snprintf(path, sizeof path, "%s/CLAUDE.md", root);
        read_text(path, text, sizeof text);
        check_text(text, wanted, "the rules come from the checkout");
    }
}

static void a_worktree_of_a_clone_outside_the_root_is_mended_on_both_sides(void) {
    start_case();
    hand_made made;
    char elsewhere[1024];
    char outer[1300];
    char foreign[1500];
    make_by_hand(&made);
    path_in(elsewhere, "elsewhere");
    make_folder(elsewhere);
    clone_by_hand(301, elsewhere, "thing", outer);
    snprintf(foreign, sizeof foreign, "%s/foreign", made.clone);
    add_worktree(outer, "foreign", foreign);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_moved_with_its_worktrees(&made);
    snprintf(foreign, sizeof foreign, "%s/foreign", made.checkout);
    expect_worktree_usable(outer, foreign, "foreign");
}

static void set_read_only(const char *path, int read_only) {
#if defined(_WIN32)
    char local[1500];
    snprintf(local, sizeof local, "%s", path);
    for (char *each = local; *each != '\0'; each++) {
        *each = *each == '/' ? '\\' : *each;
    }
    const char *arguments[] = {"attrib", read_only ? "+R" : "-R", "+H", local, NULL};
#else
    const char *arguments[] = {"chmod", read_only ? "444" : "644", path, NULL};
#endif
    naula_run_result result;
    if (run_in(NULL, arguments, NULL, &result)) {
        CHECK(result.exit_code == 0);
        naula_run_result_release(&result);
    }
}

static void a_clone_with_a_read_only_worktree_is_not_moved(void) {
    start_case();
    hand_made made;
    char git_file[1400];
    make_by_hand(&made);
    snprintf(git_file, sizeof git_file, "%s/.git", made.beside);
    set_read_only(git_file, 1);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("left-alone worktree-in-the-way: ", 1, "names the clone it leaves");
    expect_output("read-only", 1, "and why");
    CHECK(exists(made.clone) && !exists(made.checkout));
    expect_worktree_usable(made.clone, made.beside, "beside");
    expect_path(made.root, "docs", 1, "everything else is laid out");
    set_read_only(git_file, 0);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync once it is writable");
    expect_moved_with_its_worktrees(&made);
}

/** git is asked in each worktree after the move; where it fails the clone stands where it did, all of it working. */
static void a_move_that_breaks_a_worktree_is_taken_back(void) {
    start_case();
    hand_made made;
    make_by_hand(&made);
    here.environment[0] = "NAULA_TEST_MENDING_FAILS=1";
    expect_exit(init_and_sync(made.root, "forge:101"), 1, "init where git fails after the move");
    here.environment[0] = NULL;
    expect_output("worktree-not-mended", 1, "says that one clone went back");
    expect_output("left-alone worktree-in-the-way: ", 1, "and names it");
    CHECK(exists(made.clone) && !exists(made.checkout));
    expect_worktree_usable(made.clone, made.beside, "beside");
    expect_worktree_usable(made.clone, made.inside, "inside");
    expect_path(made.root, "docs", 1, "everything else is laid out");
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "the next run");
    expect_output("resume ", 0, "has no journal to finish");
    expect_moved_with_its_worktrees(&made);
}

/** Its folder is gone for good, so it is never brought back: the lock goes, and the record stays. */
static void a_clone_whose_locked_worktree_is_gone_moves_once_it_is_unlocked(void) {
    start_case();
    hand_made made;
    char gone[1300];
    char advice[1600];
    char git_folder[1400];
    char record[1500];
    make_by_hand(&made);
    git(made.clone, "worktree", "lock", made.beside, NULL);
    path_in(gone, "gone");
    rename_by_hand(made.beside, gone);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("is locked and away", 1, "names the worktree");
    snprintf(advice, sizeof advice, "git --git-dir=\"%s/.git\" worktree unlock \"%s\"", made.clone, made.beside);
    expect_output(advice, 1, "and the way out");
    CHECK(exists(made.clone) && !exists(made.checkout));
    snprintf(git_folder, sizeof git_folder, "--git-dir=%s/.git", made.clone);
    git(NULL, git_folder, "worktree", "unlock", made.beside, NULL);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync once it is unlocked");
    expect_output("note worktree-not-found: ", 1, "names it as gone");
    CHECK(exists(made.checkout) && !exists(made.clone));
    snprintf(record, sizeof record, "%s/.git/worktrees/tool-fix/gitdir", made.checkout);
    CHECK(exists(record));
}

/** He moved the folder a worktree lies in and left a link at its old place: both paths are that one worktree. */
static void a_worktree_reached_by_two_paths_is_one(void) {
    start_case();
    hand_made made;
    char old_folder[1300];
    char new_folder[1300];
    char worktree[1400];
    unsigned long error = 0;
    make_by_hand(&made);
    snprintf(old_folder, sizeof old_folder, "%s/sandbox", made.root);
    snprintf(new_folder, sizeof new_folder, "%s/workshop", made.root);
    rename_by_hand(old_folder, new_folder);
    CHECK(disk_link_make(made.root, "sandbox", new_folder, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("git can keep only one", 0, "no copy is seen");
    snprintf(worktree, sizeof worktree, "%s/tool-fix", new_folder);
    expect_worktree_usable(made.checkout, worktree, "beside");
}

static void copy_folder(const char *from, const char *to) {
    const char *arguments[] = {NAULA_CMAKE, "-E", "copy_directory", from, to, NULL};
    naula_run_result result;
    if (run_in(NULL, arguments, NULL, &result)) {
        CHECK(result.exit_code == 0);
        naula_run_result_release(&result);
    }
}

/** Both folders hold work, so neither is ever to be removed. */
static void a_copied_worktree_is_named_and_neither_is_to_be_removed(void) {
    start_case();
    hand_made made;
    char copy[1300];
    char file[1400];
    make_by_hand(&made);
    snprintf(copy, sizeof copy, "%s/sandbox/copied", made.root);
    copy_folder(made.beside, copy);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("left-alone worktree-in-the-way: ", 1, "names the clone it leaves");
    expect_output("git can keep only one; rename the .git file", 1, "and what to do");
    expect_output("remove", 0, "never to remove a folder");
    CHECK(exists(made.clone) && !exists(made.checkout));
    snprintf(file, sizeof file, "%s/.git", copy);
    snprintf(copy, sizeof copy, "%s.put-aside", file);
    rename_by_hand(file, copy);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync once the copy leads nowhere");
    expect_moved_with_its_worktrees(&made);
}

/** The record of one worktree names its clone by its full path, which only the move shows to break. */
static void name_the_clone_by_its_full_path(const char *clone, const char *worktree, int full) {
    char path[1500];
    char text[1500];
    snprintf(path, sizeof path, "%s/.git/worktrees/%s/commondir", clone, worktree);
    snprintf(text, sizeof text, full ? "%s/.git\n" : "../..\n", clone);
    write_text(path, text);
}

static void a_worktree_that_fails_after_the_move_can_be_left_out(void) {
    start_case();
    hand_made made;
    char file[1400];
    char aside[1500];
    make_by_hand(&made);
    git(made.clone, "config", "extensions.worktreeConfig", "true", NULL);
    git(made.inside, "config", "--worktree", "core.worktree", made.inside, NULL);
    expect_exit(init_and_sync(made.root, "forge:101"), 1, "init where git fails after the move");
    expect_output("or rename the .git file in that worktree", 1, "names the way that always works");
    CHECK(exists(made.clone) && !exists(made.checkout));
    snprintf(file, sizeof file, "%s/.git", made.inside);
    snprintf(aside, sizeof aside, "%s.put-aside", file);
    rename_by_hand(file, aside);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync without it");
    CHECK(exists(made.checkout) && !exists(made.clone));
    snprintf(aside, sizeof aside, "%s/inside/.git.put-aside", made.checkout);
    CHECK(exists(aside));
    git(made.checkout, "fetch", "--quiet", NULL);
}

/** What the record of a lost worktree calls its clone, and whether another repo stands in that worktree's folder now. */
static void expect_kept_for_its_record(const char *commondir, int is_taken) {
    start_case();
    hand_made made;
    char gone[1300];
    char path[1500];
    make_by_hand(&made);
    name_the_clone_by_its_full_path(made.clone, "tool-fix", 1);
    if (commondir != NULL) {
        snprintf(path, sizeof path, "%s/.git/worktrees/tool-fix/commondir", made.clone);
        write_text(path, commondir);
    }
    path_in(gone, "gone");
    rename_by_hand(made.beside, gone);
    if (is_taken) {
        git(NULL, "init", "--quiet", "-b", "main", made.beside, NULL);
    }
    git(made.clone, "fetch", "--quiet", NULL);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("left-alone worktree-in-the-way: ", 1, "names the clone it leaves");
    expect_output("/.git/worktrees/tool-fix/commondir must hold ../.. alone", 1, "and what to do");
    CHECK(exists(made.clone) && !exists(made.checkout));
    name_the_clone_by_its_full_path(made.clone, "tool-fix", 0);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync once it is written as git does");
    CHECK(exists(made.checkout) && !exists(made.clone));
    git(made.checkout, "fetch", "--quiet", NULL);
}

/** git reads every record of a clone when it fetches, so one that names the old place breaks more than its worktree. */
static void a_clone_stays_while_the_record_of_a_lost_worktree_names_its_full_path(void) {
    expect_kept_for_its_record(NULL, 0);
}

static void a_clone_stays_for_such_a_record_though_another_repo_took_the_folder(void) {
    expect_kept_for_its_record(NULL, 1);
}

static void a_clone_stays_while_a_record_leaves_it_and_comes_back_by_its_name(void) {
    expect_kept_for_its_record("../../../../zz-tool/.git\n", 0);
}

static void expect_git_works(const char *path) {
    const char *status[] = {"git", "status", "--porcelain", NULL};
    naula_run_result result;
    if (run_in(path, status, NULL, &result)) {
        CHECK(result.exit_code == 0);
        naula_run_result_release(&result);
    }
}

/** Its linked worktrees do not read the setting, so only the clone itself would show it. */
static void expect_kept_for_its_own_path(const char *setting) {
    start_case();
    hand_made made;
    char value[1500];
    make_by_hand(&made);
    snprintf(value, sizeof value, "%s%s", setting, setting[0] == '.' ? "" : made.clone);
    git(made.clone, "config", "core.worktree", value, NULL);
    expect_git_works(made.clone);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("left-alone worktree-in-the-way: ", 1, "names the clone it leaves");
    expect_output("core.worktree", 1, "and the setting");
    CHECK(exists(made.clone) && !exists(made.checkout));
    expect_git_works(made.clone);
    expect_path(made.root, "docs", 1, "everything else is laid out");
    git(made.clone, "config", "--unset", "core.worktree", NULL);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync without the setting");
    expect_moved_with_its_worktrees(&made);
}

static void a_clone_whose_settings_name_its_full_path_is_not_moved(void) {
    expect_kept_for_its_own_path("");
}

static void a_clone_whose_settings_leave_it_and_come_back_is_not_moved(void) {
    expect_kept_for_its_own_path("../../zz-tool");
}

/** The setting leads through a link beside the root, which naula cannot read from the path alone. */
static void set_the_submodule_right(const hand_made *made) {
    char path[1500];
    char text[1500];
    char folder[1400];
    snprintf(folder, sizeof folder, "%s/.git/worktrees/tool-fix/modules/thing", made->checkout);
    snprintf(path, sizeof path, "%s/thing/.git", made->beside);
    snprintf(text, sizeof text, "gitdir: %s\n", folder);
    remove_file(path);
    write_text(path, text);
    snprintf(path, sizeof path, "%s/config", folder);
    snprintf(text, sizeof text, "%s/thing", made->beside);
    git(NULL, "config", "--file", path, "core.worktree", text, NULL);
}

/** git keeps the submodule's own folder in the record of the worktree, and works in the clone whatever that says. */
static void a_lost_worktree_that_held_a_submodule_does_not_keep_its_clone(void) {
    start_case();
    hand_made made;
    char url[1100];
    char gone[1300];
    char submodule[1400];
    const char *log[] = {"git", "log", "-1", "--format=%s", NULL};
    naula_run_result result;
    make_by_hand(&made);
    forge_url("gamma-thing", url);
    git(made.beside, "-c", "protocol.file.allow=always", "submodule", "add", "--quiet", url, "thing", NULL);
    snprintf(submodule, sizeof submodule, "%s/thing", made.beside);
    git(submodule, "commit", "--quiet", "--allow-empty", "-m", "only here", NULL);
    path_in(gone, "gone");
    rename_by_hand(made.beside, gone);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("worktree-in-the-way", 0, "keeps nothing for it");
    expect_output("note worktree-not-found: ", 1, "names the worktree");
    expect_output(".git/worktrees/tool-fix/modules", 1, "and where its submodules are kept");
    CHECK(exists(made.checkout) && !exists(made.clone));
    expect_git_works(made.checkout);
    git(made.checkout, "fetch", "--quiet", NULL);
    rename_by_hand(gone, made.beside);
    git(made.checkout, "worktree", "repair", made.beside, NULL);
    set_the_submodule_right(&made);
    expect_git_works(made.beside);
    if (run_in(submodule, log, NULL, &result)) {
        expect_text(result.output, "only here", 1, "the submodule holds what only it has");
        naula_run_result_release(&result);
    }
}

/** The setting of a submodule in a clone that moves leads to a folder in it by its full path. */
static void the_way_out_of_a_submodules_full_path_works(void) {
    start_case();
    hand_made made;
    char url[1100];
    char config[1500];
    char submodule[1400];
    char wanted[3300];
    make_by_hand(&made);
    forge_url("gamma-thing", url);
    git(made.clone, "-c", "protocol.file.allow=always", "submodule", "add", "--quiet", url, "thing", NULL);
    snprintf(submodule, sizeof submodule, "%s/thing", made.clone);
    snprintf(config, sizeof config, "%s/.git/modules/thing/config", made.clone);
    git(NULL, "config", "--file", config, "core.worktree", submodule, NULL);
    expect_git_works(submodule);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    snprintf(wanted, sizeof wanted, "git config --file \"%s\" core.worktree \"../../../thing\"", config);
    expect_output(wanted, 1, "names what to write");
    expect_output("the clone's own folder", 0, "and calls it nothing it is not");
    CHECK(exists(made.clone) && !exists(made.checkout));
    git(NULL, "config", "--file", config, "core.worktree", "../../../thing", NULL);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync once it is written so");
    expect_moved_with_its_worktrees(&made);
    snprintf(submodule, sizeof submodule, "%s/thing", made.checkout);
    expect_git_works(submodule);
}

/** Work in linked worktrees alone, the clone beside them marked bare: git has no files to look at in it. */
static void a_clone_marked_bare_moves_with_its_worktrees(void) {
    start_case();
    hand_made made;
    make_by_hand(&made);
    git(made.clone, "config", "core.bare", "true", NULL);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("worktree-in-the-way", 0, "keeps nothing for it");
    expect_moved_with_its_worktrees(&made);
    git(made.checkout, "fetch", "--quiet", NULL);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "the next sync");
    expect_output("move ", 0, "moves nothing");
    expect_moved_with_its_worktrees(&made);
}

static void a_clone_that_fails_after_its_move_is_put_back(void) {
    start_case();
    hand_made made;
    char alias[1024];
    unsigned long error = 0;
    make_by_hand(&made);
    path_in(alias, "alias");
    CHECK(disk_link_make(here.folder, "alias", made.clone, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    git(made.clone, "config", "core.worktree", alias, NULL);
    expect_git_works(made.clone);
    expect_exit(init_and_sync(made.root, "forge:101"), 1, "init where git fails after the move");
    expect_output("left-alone worktree-in-the-way: ", 1, "names the clone it leaves");
    expect_output("git fails in it: ", 1, "with git's words");
    expect_output("worktree-not-mended", 1, "and ends on it");
    CHECK(exists(made.clone) && !exists(made.checkout));
    expect_git_works(made.clone);
    expect_worktree_usable(made.clone, made.beside, "beside");
    expect_path(made.root, "docs", 1, "everything else is laid out");
    git(made.clone, "config", "--unset", "core.worktree", NULL);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync without the setting");
    expect_moved_with_its_worktrees(&made);
}

static void expect_put_back(const hand_made *made, const char *far_away) {
    expect_output("left-alone worktree-in-the-way: ", 1, "names the clone");
    expect_output("git fails in its linked worktree", 1, "with the worktree and what git says");
    expect_output("commondir in the clone's record of it must hold ../.. alone", 1, "and what to write");
    expect_output("worktree-not-mended", 1, "and ends on it");
    expect_output("stopped at ", 0, "having stopped nowhere");
    CHECK(exists(made->clone) && !exists(made->checkout));
    expect_worktree_usable(made->clone, made->beside, "beside");
    expect_worktree_usable(made->clone, made->inside, "inside");
    expect_worktree_usable(made->clone, far_away, "far");
    expect_path(made->root, "docs", 1, "everything else is laid out");
}

/** One clone moves before the one that is put back, a worktree of it renamed by hand, and one after it. */
static void a_clone_put_back_stops_neither_this_run_nor_the_next(void) {
    start_case();
    hand_made made;
    char docs[1300];
    char docs_fix[1300];
    char docs_renamed[1300];
    char other[1300];
    char far_away[1300];
    char relative[128];
    char file[TEXT_SIZE];
    make_by_hand(&made);
    app_file(file, "other", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("alpha-other", files);
    serve(103, "alpha", "other", "alpha-other", NULL);
    clone_by_hand(101, made.root, "zzz-docs", docs);
    clone_by_hand(103, made.root, "aa-other", other);
    snprintf(docs_fix, sizeof docs_fix, "%s/sandbox/docs-fix", made.root);
    snprintf(docs_renamed, sizeof docs_renamed, "%s/sandbox/docs-renamed", made.root);
    add_worktree(docs, "docs-fix", docs_fix);
    rename_by_hand(docs_fix, docs_renamed);
    path_in(far_away, "outside/far");
    add_worktree(made.clone, "far", far_away);
    name_the_clone_by_its_full_path(made.clone, "far", 1);
    for (int run = 0; run < 2; run++) {
        expect_exit(run == 0 ? init_and_sync(made.root, "forge:101") : naula("sync", "--root", made.root, NULL), 1,
                    run == 0 ? "init" : "the next sync");
        expect_put_back(&made, far_away);
        expect_path(made.root, "other", 1, "and so is the repo after it");
        CHECK(!exists(docs) && !exists(other));
        checkout_of_served(101, NULL, relative);
        snprintf(docs, sizeof docs, "%s/%s", made.root, relative);
        expect_worktree_usable(docs, docs_renamed, "docs-fix");
        snprintf(docs, sizeof docs, "%s/zzz-docs", made.root);
    }
    name_the_clone_by_its_full_path(made.clone, "far", 0);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync once it is written relative");
    expect_moved_with_its_worktrees(&made);
    expect_worktree_usable(made.checkout, far_away, "far");
}

/** Killed after the move, the next run finds the worktree failing, takes the clone back and goes on all the same. */
static void a_resumed_run_that_puts_a_clone_back_goes_on(void) {
    start_case();
    hand_made made;
    char far_away[1300];
    make_by_hand(&made);
    path_in(far_away, "outside/far");
    add_worktree(made.clone, "far", far_away);
    name_the_clone_by_its_full_path(made.clone, "far", 1);
    CHECK(first_sync_dies(&made, "NAULA_TEST_DIE_AT_MENDING", 1));
    expect_exit(naula("sync", "--root", made.root, "--accept-org", "alpha", NULL), 1, "a sync after the kill");
    expect_output("resume ", 1, "resumes");
    expect_put_back(&made, far_away);
    expect_exit(naula("sync", "--root", made.root, NULL), 1, "the next one");
    expect_output("resume ", 0, "has nothing to resume");
    expect_put_back(&made, far_away);
}

/** The tool goes where the clone of docs lay, and only then a third one is put back: the rest is planned from there. */
static void clones_moved_one_after_the_other_into_one_place_are_followed(void) {
    start_case();
    hand_made made;
    char docs[1300];
    char other[1300];
    char far_away[1300];
    char relative[128];
    char file[TEXT_SIZE];
    make_by_hand(&made);
    app_file(file, "other", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("alpha-other", files);
    serve(103, "alpha", "other", "alpha-other", NULL);
    clone_by_hand(101, made.root, made.relative, docs);
    clone_by_hand(103, made.root, "aa-other", other);
    path_in(far_away, "outside/far");
    add_worktree(other, "far", far_away);
    name_the_clone_by_its_full_path(other, "far", 1);
    expect_exit(init_and_sync(made.root, "forge:101"), 1, "init");
    checkout_of_served(101, NULL, relative);
    expect_path(made.root, relative, 0, "the docs went to their own place");
    expect_path(made.root, "docs", 1, "with their link");
    expect_moved_with_its_worktrees(&made);
    CHECK(exists(other));
}

/** Its repo goes to another org, so its link went before the move: a clone that is put back gets that back as well. */
static void a_clone_put_back_keeps_its_link(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char clone[1300];
    char worktree[1300];
    char moved[160];
    char file[TEXT_SIZE];
    hold_alpha_and_beta(root, checkout);
    snprintf(clone, sizeof clone, "%s/%s", root, checkout);
    path_in(worktree, "outside/far");
    add_worktree(clone, "far", worktree);
    name_the_clone_by_its_full_path(clone, "far", 1);
    app_file(file, "tool", "beta", ",\"topics\":[\"tools\"]");
    commit_file("alpha-tool", "repo.json", file);
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 1, "a sync once the tool is beta's");
        expect_output("worktree-not-mended", 1, "puts it back");
        expect_the_tool_where_it_was(root, checkout);
        expect_worktree_usable(clone, worktree, "far");
    }
    name_the_clone_by_its_full_path(clone, "far", 0);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once it is written relative");
    snprintf(moved, sizeof moved, "beta/%s", checkout);
    expect_path(root, moved, 0, "the checkout went to beta");
    expect_path(root, "beta/tool", 1, "with its link");
    expect_absent(root, "tool", "and none where it was");
}

/** What a command has to do after laying the root out is done too: a release takes the org's rules away. */
static void a_clone_put_back_keeps_no_release_from_its_end(void) {
    start_case();
    hand_made made;
    make_by_hand(&made);
    name_the_clone_by_its_full_path(made.clone, "inside", 1);
    expect_exit(init_and_sync(made.root, "forge:101"), 1, "init");
    expect_exit(hold_beta(made.root), 1, "hold beta");
    expect_path(made.root, "beta/CLAUDE.md", 0, "beta has its rules");
    expect_exit(naula("release", "beta", "--root", made.root, NULL), 1, "release beta");
    expect_output("worktree-not-mended", 1, "ends on the clone");
    expect_absent(made.root, "beta/CLAUDE.md", "with beta's rules gone");
    CHECK(exists(made.clone) && !exists(made.checkout));
}

/** Only Windows keeps a file from being replaced while a program holds it open. */
static void a_git_file_a_program_holds_open_is_said_to_be_held(void) {
#if defined(_WIN32)
    start_case();
    hand_made made;
    char git_file[1400];
    wchar_t wide[1400];
    make_by_hand(&made);
    snprintf(git_file, sizeof git_file, "%s/.git", made.beside);
    MultiByteToWideChar(CP_UTF8, 0, git_file, -1, wide, 1400);
    HANDLE held = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    expect_output("while a program holds its .git", 1, "says that it is held");
    expect_output("read-only", 0, "and not that it is read-only");
    CHECK(exists(made.clone) && !exists(made.checkout));
    CloseHandle(held);
    expect_exit(naula("sync", "--root", made.root, NULL), 0, "a sync once the program let go");
    expect_moved_with_its_worktrees(&made);
#endif
}

#if !defined(_WIN32)
static void expect_kept_for_a_line_break(const hand_made *made, const char *broken) {
    expect_exit(init_and_sync(made->root, "forge:101"), 0, "init");
    expect_output("left-alone worktree-in-the-way: ", 1, "names the clone it leaves");
    expect_output("a path with a line break", 1, "and why");
    CHECK(exists(made->clone) && !exists(made->checkout));
    const char *status[] = {"git", "status", "--porcelain", NULL};
    naula_run_result result;
    if (run_in(broken, status, NULL, &result)) {
        expect_text(result.output, "?? not-committed.txt", 1, "the worktree still works");
        naula_run_result_release(&result);
    }
}
#endif

/** Windows takes no line break in a name. */
static void a_worktree_whose_path_holds_a_line_break_keeps_its_clone(void) {
#if !defined(_WIN32)
    start_case();
    hand_made made;
    char broken[1300];
    make_by_hand(&made);
    path_in(broken, "outside/two\nlines");
    add_worktree(made.clone, "broken", broken);
    expect_kept_for_a_line_break(&made, broken);
    start_case();
    make_by_hand(&made);
    snprintf(broken, sizeof broken, "%s/sandbox/two\nlines", made.root);
    rename_by_hand(made.beside, broken);
    expect_kept_for_a_line_break(&made, broken);
#endif
}

static void an_archived_clone_stays_for_a_worktree_whose_path_holds_a_line_break(void) {
#if !defined(_WIN32)
    start_case();
    char root[1024];
    char checkout[128];
    char clone[1300];
    char broken[1300];
    hold_alpha_and_beta(root, checkout);
    snprintf(clone, sizeof clone, "%s/%s", root, checkout);
    path_in(broken, "outside/two\nlines");
    git(clone, "worktree", "add", "--quiet", "--detach", broken, NULL);
    served(102)->archived = 1;
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once the tool is archived");
    expect_path(root, checkout, 0, "its clone stays");
#endif
}

/** A repair would take the other clone's worktree over, so the two files are named, and they mend it. */
static void the_way_to_mend_a_lost_worktree_takes_over_no_other(void) {
    start_case();
    hand_made made;
    char elsewhere[1024];
    char second[1300];
    char reused[1300];
    char there[1300];
    char renamed[1300];
    char record[1500];
    char wanted[3200];
    make_by_hand(&made);
    path_in(reused, "outside/reused");
    add_worktree(made.clone, "old-use", reused);
    remove_folder(reused);
    path_in(elsewhere, "elsewhere");
    make_folder(elsewhere);
    clone_by_hand(102, elsewhere, "second", second);
    add_worktree(second, "other-use", reused);
    path_in(there, "outside/there");
    path_in(renamed, "outside/renamed");
    add_worktree(made.clone, "far", there);
    rename_by_hand(there, renamed);
    expect_exit(init_and_sync(made.root, "forge:101"), 0, "init");
    snprintf(record, sizeof record, "%s/.git/worktrees/there", made.checkout);
    snprintf(wanted, sizeof wanted, "<its folder>/.git must hold the line gitdir: %s", record);
    expect_output(wanted, 1, "names the one file");
    snprintf(wanted, sizeof wanted, "%s/gitdir the line <its folder>/.git", record);
    expect_output(wanted, 1, "and the other");
    expect_output("worktree repair", 0, "but no repair");
    expect_output("prune", 0, "and no prune");
    char file[1500];
    snprintf(file, sizeof file, "%s/.git", renamed);
    remove_file(file);
    snprintf(wanted, sizeof wanted, "gitdir: %s\n", record);
    write_text(file, wanted);
    snprintf(wanted, sizeof wanted, "%s/.git\n", renamed);
    snprintf(file, sizeof file, "%s/gitdir", record);
    write_text(file, wanted);
    expect_worktree_usable(second, reused, "other-use");
    const char *status[] = {"git", "status", "--porcelain", "--branch", NULL};
    naula_run_result result;
    if (run_in(renamed, status, NULL, &result)) {
        expect_text(result.output, "## far\n?? not-committed.txt", 1, "the lost worktree works again");
        naula_run_result_release(&result);
    }
}

static void an_archived_clone_whose_worktree_was_renamed_is_never_removed(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char clone[1300];
    char worktree[1300];
    char renamed[1300];
    hold_alpha_and_beta(root, checkout);
    snprintf(clone, sizeof clone, "%s/%s", root, checkout);
    snprintf(worktree, sizeof worktree, "%s/sandbox/tool-fix", root);
    snprintf(renamed, sizeof renamed, "%s/sandbox/renamed", root);
    add_worktree(clone, "fix", worktree);
    git(clone, "push", "--quiet", served(102)->path, "fix", NULL);
    git(clone, "fetch", "--quiet", served(102)->path, "+refs/heads/*:refs/remotes/origin/*", NULL);
    rename_by_hand(worktree, renamed);
    served(102)->archived = 1;
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once the tool is archived");
    expect_path(root, checkout, 0, "its clone stays");
    const char *status[] = {"git", "status", "--porcelain", NULL};
    naula_run_result result;
    if (run_in(renamed, status, NULL, &result)) {
        expect_text(result.output, "?? not-committed.txt", 1, "the worktree still works");
        naula_run_result_release(&result);
    }
}

static void an_archived_clone_with_a_living_worktree_is_never_removed(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char clone[1300];
    char worktree[1300];
    hold_alpha_and_beta(root, checkout);
    snprintf(clone, sizeof clone, "%s/%s", root, checkout);
    snprintf(worktree, sizeof worktree, "%s/sandbox/tool-fix", root);
    add_worktree(clone, "fix", worktree);
    served(102)->archived = 1;
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once the tool is archived");
    expect_path(root, checkout, 0, "its clone stays");
    expect_worktree_usable(clone, worktree, "fix");
    expect_path(root, "archive/tool", 1, "linked below archive");
}

static void sync_keeps_an_archived_repos_clone_and_links_it_below_archive(void) {
    start_case();
    char root[1024];
    char checkout[128];
    hold_alpha_and_beta(root, checkout);
    served(102)->archived = 1;
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once the tool is archived");
        expect_output("\nremove ", 0, "removes nothing");
        expect_path(root, checkout, 0, "its clean clone stays");
        expect_path(root, "archive/tool", 1, "linked below archive");
        expect_absent(root, "tool", "and no more among the living");
    }
}

/** A new number of alpha carries the tool on. The checkout's own words still name the old one, so nothing takes it. */
static void sync_leaves_the_checkout_of_an_archived_repo_to_it(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char url[1100];
    char moved[1024];
    hold_alpha_and_beta(root, checkout);
    forge_url("alpha-tool", url);
    path_in(moved, "moved-tool");
    git(NULL, "clone", "--quiet", "-c", "uploadpack.allowFilter=true", url, moved, NULL);
    served(102)->archived = 1;
    snprintf(served(102)->name, sizeof served(102)->name, "old-tool");
    serve(291, "alpha", "tool", "moved-tool", NULL);
    for (int run = 0; run < 2; run++) {
        naula("sync", "--root", root, NULL);
        expect_output("left-alone id-held: ", 1, "names the repo that gets nothing");
        expect_output("forge:102", 1, "and whose the checkout is");
        expect_path(root, checkout, 0, "the checkout stays");
    }
}

/** What says whose the clone `mine` is not: its repo is deleted, only hidden, or at a host naula knows nothing of. */
typedef enum lost_origin { ORIGIN_DELETED, ORIGIN_HIDDEN, ORIGIN_UNKNOWN } lost_origin;

/** Beside his clone of delta's late repo, which no listing shows, beta holds a fork of it with the same first commit. */
static void expect_his_clone_kept(lost_origin origin, int fork_is_archived) {
    start_case();
    char root[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char clone[1300];
    char before[65];
    char after[65];
    make_orgs(alpha, beta_app, gamma);
    const char *first[] = {"README", "first", NULL};
    make_repo("delta-late", first);
    serve_a_fork_of("delta-late", 210, "beta", "late-fork", "{\"format\":4,\"name\":\"late-fork\"}\n");
    served(210)->archived = fork_is_archived;
    commit_file("delta-late", "secret.txt", "secret\n");
    serve(110, "delta", "late", "delta-late", NULL);
    path_in(root, "root");
    make_folder(root);
    clone_by_hand(110, root, "mine", clone);
    revision(clone, "HEAD", before);
    if (origin == ORIGIN_UNKNOWN) {
        git(clone, "remote", "set-url", "origin", "git@host.invalid:delta/late.git", NULL);
    }
    served(110)->gone = 1;
    here.environment[0] = origin == ORIGIN_HIDDEN ? NO_CREDENTIAL : NULL;
    expect_exit(init_and_sync(root, "forge:101"), 0, "init");
    naula("hold", "forge:201", "--root", root, NULL);
    expect_output("left-alone repo-unsettled: ", 1, "names the clone");
    expect_output("/root/mine: ", 1, "by its folder");
    expect_output("\nremove ", 0, "removes nothing");
    expect_path(root, "mine", 0, "the clone stays where it is");
    expect_absent(root, "beta/late-fork", "and is linked as no other repo");
    revision(clone, "HEAD", after);
    check_text(after, before, "with the commit only it holds");
    served(110)->gone = 0;
    here.environment[0] = NULL;
    naula("sync", "--root", root, NULL);
    expect_path(root, "mine", 0, "and stays once its repo is shown again");
}

static void a_clone_of_a_deleted_repo_is_never_taken_for_an_archived_one(void) {
    expect_his_clone_kept(ORIGIN_DELETED, 1);
}

static void a_clone_of_a_hidden_repo_is_never_taken_for_an_archived_one(void) {
    expect_his_clone_kept(ORIGIN_HIDDEN, 1);
}

static void a_clone_of_a_hidden_repo_is_never_taken_for_its_fork(void) {
    expect_his_clone_kept(ORIGIN_HIDDEN, 0);
}

/** beta's repo has its own clone. A clone of something else with the same first commit is named and changes nothing for it. */
static void a_stray_clone_keeps_no_repo_from_its_own(void) {
    start_case();
    char root[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char clone[1300];
    make_orgs(alpha, beta_app, gamma);
    const char *files[] = {"repo.json", "{\"format\":4,\"name\":\"late\"}\n", NULL};
    make_repo("beta-late", files);
    serve(210, "beta", "late", "beta-late", NULL);
    init_root(root);
    naula("hold", "forge:201", "--root", root, NULL);
    expect_path(root, "beta/late", 1, "the repo is laid out");
    clone_by_hand(210, root, "stray", clone);
    git(clone, "remote", "set-url", "origin", "git@host.invalid:delta/late.git", NULL);
    naula("sync", "--root", root, NULL);
    expect_output("/root/stray: ", 1, "names the stray clone");
    expect_output("id-held", 0, "and holds nothing up");
    expect_output("second-clone", 0, "nor calls it one of the repo's");
    expect_path(root, "beta/late", 1, "the repo keeps its link");
    expect_path(root, "stray", 0, "and the clone its place");
}

/** The text git prints for `key` in the clone at `root`/`relative`. */
static void expect_setting(const char *root, const char *relative, const char *key, const char *wanted) {
    const char *arguments[] = {"git", "config", "--get", key, NULL};
    char path[1300];
    naula_run_result result;
    snprintf(path, sizeof path, "%s/%s", root, relative);
    if (run_in(path, arguments, NULL, &result)) {
        expect_text(result.output, wanted, 1, "the clone is still that repo's");
        naula_run_result_release(&result);
    }
}

/** beta's fork of the tool, `my-fork` its clone, beside the tool, which was moved to gamma by hand and is unsettled. */
static void hold_a_fork_beside_the_unsettled_tool(char *root, char *checkout) {
    char file[TEXT_SIZE];
    char clone[1300];
    hold_alpha_and_beta(root, checkout);
    const char *docs[] = {"repo.json", PLACED_ORG("gamma", "gamma"), NULL};
    make_repo("gamma-docs", docs);
    serve(302, "gamma", "docs", "gamma-docs", NULL);
    expect_exit(naula("hold", "forge:302", "--root", root, NULL), 0, "hold gamma");
    app_file(file, "tool", "beta", ",\"topics\":[\"tools\"]");
    serve_a_fork_of("alpha-tool", 203, "beta", "tool", file);
    clone_by_hand(203, root, "my-fork", clone);
    move_by_hand(102, "gamma");
}

static void expect_the_fork_to_take_its_own_clone(const char *root, const char *checkout) {
    char forked[160];
    snprintf(forked, sizeof forked, "beta/%s", checkout);
    for (int run = 0; run < 2; run++) {
        naula("sync", "--root", root, NULL);
        expect_output("left-alone repo-unsettled: ", 1, "names the tool");
        expect_output("second-clone", 0, "and calls no clone another repo's");
        expect_output("path-occupied", 0, "nothing stands in the fork's way");
        expect_the_tool_where_it_was(root, checkout);
        expect_setting(root, checkout, "remote.origin.naula-at", "forge:102");
        expect_absent(root, "my-fork", "the fork's own clone is laid out");
        expect_path(root, "beta/tool", 1, "and linked");
        expect_setting(root, forked, "remote.origin.url", "fork-203");
    }
}

static void a_fork_with_its_own_clone_never_takes_an_unsettled_repos(void) {
    start_case();
    char root[1024];
    char checkout[128];
    hold_a_fork_beside_the_unsettled_tool(root, checkout);
    expect_the_fork_to_take_its_own_clone(root, checkout);
}

static void expect_two_clones_of_an_unsettled_repo_kept(const char *second) {
    start_case();
    char root[1024];
    char checkout[128];
    char clone[1300];
    hold_a_fork_beside_the_unsettled_tool(root, checkout);
    char url[1100];
    forge_url("alpha-tool", url);
    snprintf(clone, sizeof clone, "%s/%s", root, second);
    git(NULL, "clone", "--quiet", url, clone, NULL);
    expect_the_fork_to_take_its_own_clone(root, checkout);
    expect_path(root, second, 0, "the second clone stays");
}

static void a_fork_never_takes_one_of_two_clones_of_an_unsettled_repo(void) {
    expect_two_clones_of_an_unsettled_repo_kept("aa-tool");
}

static void a_fork_never_takes_an_unsettled_repos_clone_for_one_found_later(void) {
    expect_two_clones_of_an_unsettled_repo_kept("zz-tool");
}

/** A clone whose remote was taken out may be either repo's, so the fork, which has its own, leaves it. */
static void a_fork_with_its_own_clone_leaves_one_that_names_no_repo(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char clone[1300];
    hold_a_fork_beside_the_unsettled_tool(root, checkout);
    snprintf(clone, sizeof clone, "%s/%s", root, checkout);
    git(clone, "remote", "remove", "origin", NULL);
    naula("sync", "--root", root, NULL);
    expect_the_tool_where_it_was(root, checkout);
    expect_output("second-clone", 0, "calls it no clone of the fork");
    expect_path(root, "beta/tool", 1, "the fork's own is laid out");
}

/** gamma, which alpha lists, is not its, so gamma's thing is laid out nowhere; beta holds a fork of it. */
static void a_repo_laid_out_nowhere_is_not_cloned_where_its_fork_goes(void) {
    start_case();
    char root[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char thing[1024];
    char thing_root[65];
    char checkout[128];
    char forked[160];
    char file[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    commit_file("alpha-docs", "repo.json", ORG_LISTING("alpha", "gamma"));
    set_role("gamma", "none");
    app_file(file, "thing", "beta", NULL);
    serve_a_fork_of("gamma-thing", 203, "beta", "thing", file);
    path_in(thing, "gamma-thing");
    root_commit(thing, thing_root);
    checkout_of(thing_root, checkout, NULL);
    snprintf(forked, sizeof forked, "beta/%s", checkout);
    init_root(root);
    naula("hold", "forge:201", "--root", root, NULL);
    expect_path(root, "beta/thing", 1, "the fork is laid out");
    expect_setting(root, forked, "remote.origin.naula-at", "forge:203");
}

/** alpha's tool and beta's fork of it appear at once, so no link says which of them the root knew first. */
static void two_new_repos_of_one_id_are_named_and_neither_is_cloned(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char tool[1024];
    char tool_root[65];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char file[TEXT_SIZE];
    char forked[160];
    make_orgs(alpha, beta_app, gamma);
    served(102)->gone = 1;
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    app_file(file, "tool-fork", "beta", NULL);
    serve_a_fork_of("alpha-tool", 203, "beta", "tool-fork", file);
    served(102)->gone = 0;
    path_in(tool, "alpha-tool");
    root_commit(tool, tool_root);
    checkout_of(tool_root, checkout, NULL);
    snprintf(forked, sizeof forked, "beta/%s", checkout);
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 0, "a sync with two repos of one id");
        expect_output("left-alone id-collision: ", 1, "names them");
        expect_absent(root, checkout, "clones neither the one");
        expect_absent(root, forked, "nor the other");
    }
}

/** Does what the line of an id-collision says for the fork 203, in a clone of it beside the root. */
static void give_the_fork_an_id_of_its_own(void) {
    char url[1100];
    char clone[1024];
    char served_path[1024];
    char own[65];
    expect_output("run naula adopt --fork-id <its first own commit>", 1, "the line says what to run");
    expect_output("commit and push its repo.json", 1, "and what to do with it");
    path_in(served_path, "fork-203");
    git(served_path, "config", "receive.denyCurrentBranch", "updateInstead", NULL);
    forge_url("fork-203", url);
    path_in(clone, "beside");
    git(NULL, "clone", "--quiet", url, clone, NULL);
    revision(clone, "HEAD", own);
    expect_exit(naula("adopt", "--fork-id", own, "--repo", clone, NULL), 0, "adopt with the fork's own commit");
    git(clone, "commit", "--quiet", "-am", "take an id of its own", NULL);
    git(clone, "push", "--quiet", "origin", "HEAD", NULL);
}

static void the_way_out_of_two_new_repos_of_one_id_works(void) {
    static const char *const accounts[] = {"alpha", "beta"};
    for (size_t index = 0; index < sizeof accounts / sizeof accounts[0]; index++) {
        start_case();
        char root[1024];
        char alpha[65];
        char beta_app[65];
        char gamma[65];
        char file[TEXT_SIZE];
        make_orgs(alpha, beta_app, gamma);
        app_file(file, "tool-fork", accounts[index], NULL);
        serve_a_fork_of("alpha-tool", 203, accounts[index], "tool-fork", file);
        served(102)->gone = index == 1;
        init_root(root);
        if (index == 1) {
            served(203)->gone = 1;
            expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
            served(102)->gone = 0;
            served(203)->gone = 0;
            expect_exit(naula("sync", "--root", root, NULL), 0, "a sync with two repos of one id");
        }
        CHECK(output_count("left-alone id-collision: ") == 2);
        give_the_fork_an_id_of_its_own();
        expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once the fork has its own id");
        expect_output("id-collision", 0, "finds nothing shared");
        expect_path(root, "tool", 1, "the one is laid out");
        expect_setting(root, "tool", "remote.origin.naula-at", "forge:102");
        expect_path(root, index == 0 ? "tool-fork" : "beta/tool-fork", 1, "and the other");
        expect_setting(root, index == 0 ? "tool-fork" : "beta/tool-fork", "remote.origin.naula-at", "forge:203");
    }
}

/** A root whose one clone of alpha's late repo, `mine`, has the origin `url`; `file` is the repo's repo.json. */
static void clone_with_origin(const char *url, const char *file, char *root, char *clone, char *checkout) {
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char hex[65];
    make_orgs(alpha, beta_app, gamma);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("alpha-late", files);
    serve(110, "alpha", "late", "alpha-late", NULL);
    path_in(root, "root");
    make_folder(root);
    clone_by_hand(110, root, "mine", clone);
    git(clone, "commit", "--quiet", "--allow-empty", "-m", "only here", NULL);
    root_commit(clone, hex);
    checkout_of(hex, checkout, NULL);
    git(clone, "remote", "set-url", "origin", url, NULL);
}

/** A fork keeps the file of the repo it came from, so the homes stated there say nothing of where the clone is from. */
static void a_clone_from_an_unknown_host_stays_whatever_its_file_states(void) {
    static const char *const urls[] = {"git@gitlab.invalid:me/late-fork.git", "https://gitlab.invalid/me/late-fork",
                                       "git@github-work:alpha/late.git"};
    char file[TEXT_SIZE];
    char root[1024];
    char clone[1300];
    char checkout[128];
    start_case();
    app_file(file, "late", "alpha", NULL);
    clone_with_origin(urls[0], file, root, clone, checkout);
    for (size_t index = 0; index < sizeof urls / sizeof urls[0]; index++) {
        git(clone, "remote", "set-url", "origin", urls[index], NULL);
        expect_exit(index == 0 ? init_and_sync(root, "forge:101") : naula("sync", "--root", root, NULL), 0, "a run");
        expect_output("left-alone repo-unsettled: ", 1, "names the clone");
        expect_output(urls[index], 1, "by what its origin says");
        expect_output("its repo.json states no home", 0, "and says nothing untrue of its file");
        expect_path(root, "mine", 0, "the clone stays");
        expect_absent(root, "late", "and is no other repo's");
    }
}

typedef struct odd_origin {
    const char *url;
    const char *what;
    const char *way;
} odd_origin;

static void what_a_clone_of_no_known_host_is_told_is_true(void) {
    static const odd_origin cases[] = {
        {"git@github-work:alpha/late.git", "naula knows no host github-work", "only your ssh configuration"},
        {"ssh://git@git.example.org:2222/alpha/late.git", "naula knows no host git.example.org", "git remote set-url origin"},
        {"F:/backup/late.git", "F:/backup/late.git, a place on a disk", "git remote set-url origin"},
        {"/srv/backup/late.git", "/srv/backup/late.git, a place on a disk", "git remote set-url origin"},
        {"https://git.example.org/alpha/late", "naula knows no host git.example.org", "git remote set-url origin"},
        {"https://forge.invalid:hunter2@git.example.org/a/b", "naula knows no host git.example.org", "set-url origin"},
        {"https://me:hunter2@forge.invalid:8443/alpha/late", "naula knows the host forge.invalid, but", "set-url origin"},
    };
    char root[1024];
    char clone[1300];
    char checkout[128];
    char url[1100];
    start_case();
    clone_with_origin(cases[0].url, "{\"format\":4,\"name\":\"late\"}\n", root, clone, checkout);
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        git(clone, "remote", "set-url", "origin", cases[index].url, NULL);
        expect_exit(index == 0 ? init_and_sync(root, "forge:101") : naula("sync", "--root", root, NULL), 0, "a run");
        expect_output(cases[index].what, 1, "says what the origin is");
        expect_output(cases[index].way, 1, "and what to do");
        expect_output("custody settles no home", 0, "and not that custody was asked");
        expect_output("hunter2", 0, "and no credential");
        expect_output("knows no host forge.invalid", 0, "nor that it does not know a host it knows");
        expect_path(root, "mine", 0, "the clone stays");
    }
    forge_url("alpha-late", url);
    git(clone, "remote", "set-url", "origin", url, NULL);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once the origin is the repo's url");
    expect_path(root, checkout, 0, "the clone is laid out");
    expect_path(root, "late", 1, "and linked");
}

static void a_clone_is_its_repos_by_every_url_of_a_known_host(void) {
    static const char *const urls[] = {"https://me:hunter2@forge.invalid/alpha/late.git",
                                       "https://www.FORGE.invalid/alpha/late/",
                                       "ssh://git@ssh.forge.invalid:443/alpha/late.git", "forge.invalid:/alpha/late.git"};
    char file[TEXT_SIZE];
    char root[1024];
    char clone[1300];
    char checkout[128];
    for (size_t index = 0; index < sizeof urls / sizeof urls[0]; index++) {
        start_case();
        app_file(file, "late", "alpha", NULL);
        clone_with_origin(urls[index], file, root, clone, checkout);
        expect_exit(init_and_sync(root, "forge:101"), 0, urls[index]);
        expect_output("left-alone", 0, urls[index]);
        expect_output("hunter2", 0, "shows no credential");
        expect_path(root, checkout, 0, "the clone is laid out");
        expect_path(root, "late", 1, "and linked");
    }
}

/** origin is the person's own fork and upstream the org's repo, as a host's guide to pull requests has it. */
static void the_way_out_for_a_clone_of_ones_own_fork_works(void) {
    start_case();
    char root[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char clone[1300];
    char url[1100];
    make_orgs(alpha, beta_app, gamma);
    serve_a_fork_of("alpha-tool", 310, "me", "tool", NULL);
    path_in(root, "root");
    make_folder(root);
    clone_by_hand(310, root, "mine", clone);
    forge_url("alpha-tool", url);
    git(clone, "remote", "add", "upstream", url, NULL);
    git(clone, "fetch", "--quiet", "upstream", NULL);
    expect_exit(init_and_sync(root, "forge:101"), 0, "init");
    expect_output("it is a clone of forge:310, a fork or copy of the repo naula lays out", 1, "says what its origin is");
    expect_output("git remote rename origin fork", 1, "names the one step");
    expect_output("git remote rename upstream origin", 1, "and the other");
    expect_path(root, "mine", 0, "the clone stays");
    expect_absent(root, "tool", "unlinked");
    git(clone, "remote", "rename", "origin", "fork", NULL);
    git(clone, "remote", "rename", "upstream", "origin", NULL);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after both");
    expect_path(root, "tool", 1, "the clone is the tool's");
    expect_setting(root, "tool", "remote.fork.url", "fork-310");
}

/** Every process named here is gone; only a name exactly as a dry run gives it is one of its folders. */
static void a_dry_run_removes_no_folder_another_hand_made(void) {
    static const char *const kept[] = {"2024-notes", "999999999-", "999999999-20260101", "999999999-20260101T000000Z-notes",
                                       "999999999-20260101T000000Z-", "999999999-20260101T000000Z-01",
                                       "999999999-20260101T000000Z-0", "999999999-20260101T000000Z-1000",
                                       "999999999-20260101-000000Z", "0999999999-20260101T000000Z",
                                       "-999999999-20260101T000000Z", " 999999999-20260101T000000Z", "+9-20260101T000000Z"};
    static const char *const removed[] = {"999999999-20260101T000000Z", "999999999-20260101T000000Z-7",
                                          "999999999-20260101T000000Z-999"};
    start_case();
    char root[1024];
    char checkout[128];
    char path[1300];
    hold_alpha_and_beta(root, checkout);
    for (size_t index = 0; index < sizeof kept / sizeof kept[0]; index++) {
        snprintf(path, sizeof path, "%s/cache/rehearsals/%s/work.txt", here.folder, kept[index]);
        write_text(path, "mine\n");
    }
    for (size_t index = 0; index < sizeof removed / sizeof removed[0]; index++) {
        snprintf(path, sizeof path, "%s/cache/rehearsals/%s/left.json", here.folder, removed[index]);
        write_text(path, "left\n");
    }
    expect_exit(naula("sync", "--root", root, "--dry-run", NULL), 0, "a dry run");
    for (size_t index = 0; index < sizeof kept / sizeof kept[0]; index++) {
        snprintf(path, sizeof path, "%s/cache/rehearsals/%s/work.txt", here.folder, kept[index]);
        if (!exists(path)) {
            fprintf(stderr, "the dry run removed %s\n", path);
            check_failures++;
        }
    }
    for (size_t index = 0; index < sizeof removed / sizeof removed[0]; index++) {
        snprintf(path, sizeof path, "%s/cache/rehearsals/%s", here.folder, removed[index]);
        if (exists(path)) {
            fprintf(stderr, "the dry run left %s\n", path);
            check_failures++;
        }
    }
}

static void a_clone_from_a_host_naula_does_not_know_is_never_taken_by_its_first_commit(void) {
    expect_his_clone_kept(ORIGIN_UNKNOWN, 0);
}

static void several_clones_of_a_repo_all_stay_until_one_is_left(void) {
    start_case();
    hand_made made;
    char second[1300];
    char dirty[1400];
    make_by_hand(&made);
    clone_by_hand(102, made.root, "aa-tool", second);
    snprintf(dirty, sizeof dirty, "%s/mine.txt", second);
    write_text(dirty, "mine");
    for (int run = 0; run < 2; run++) {
        expect_exit(run == 0 ? init_and_sync(made.root, "forge:101") : naula("sync", "--root", made.root, NULL), 0,
                    "a run over two clones");
        expect_output("left-alone several-clones: ", 1, "names them");
        expect_output("zz-tool", 1, "the one");
        expect_output("aa-tool", 1, "and the other");
        CHECK(exists(dirty) && exists(made.clone) && !exists(made.checkout));
        expect_path(made.root, "docs", 1, "everything else is laid out");
    }
}

static void a_second_clone_beside_the_checkout_stops_no_sync(void) {
    start_case();
    char root[1024];
    char checkout[128];
    char second[1300];
    hold_alpha_and_beta(root, checkout);
    clone_by_hand(102, root, "aaa-second", second);
    for (int run = 0; run < 2; run++) {
        expect_exit(naula("sync", "--root", root, NULL), 0, "a sync beside a second clone");
        expect_output("note second-clone: ", 1, "names it");
        expect_output("path-occupied", 0, "and goes on");
        expect_the_tool_where_it_was(root, checkout);
        CHECK(exists(second));
    }
}

/** The owner of another person's org moved it: its repos answer at the new account, which is all a member can know. */
static void an_org_moved_by_its_owner_is_done_for_a_member(void) {
    expect_a_finished_move_believed("member", FIXTURE_CREDENTIAL);
}

static void an_org_moved_by_its_owner_is_done_for_who_holds_no_credential(void) {
    expect_a_finished_move_believed("none", NO_CREDENTIAL);
}

/** His own org: the host freed the old name with the rename, and a stranger took it. */
static void a_renamed_org_whose_old_name_is_taken_is_done(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    commit_file("alpha-docs", "repo.json", PLACED_ORG("omega", "omega"));
    snprintf(served(101)->account, sizeof served(101)->account, "omega");
    snprintf(served(102)->account, sizeof served(102)->account, "omega");
    set_role("alpha", "none");
    set_role("omega", "owner");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", "--accept-account", "forge:omega", NULL), 0,
                "the rename accepted");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after it");
    expect_output("org-change-pending", 0, "nothing waits");
    expect_path(root, "tool", 1, "the tool stays");
}

/** gear is private, so no listing without a credential shows it, yet its number still answers at kit. */
static void a_move_that_left_a_known_repo_behind_is_not_done(void) {
    start_case();
    char root[1024];
    hold_kit(root, "owner");
    move_kit_by_hand();
    snprintf(served(502)->account, sizeof served(502)->account, "kit");
    served(502)->is_private = 1;
    here.environment[0] = NO_CREDENTIAL;
    expect_exit(sync_moved_kit(root), 1, "a move that left gear behind");
    expect_output("listing-may-hide", 1, "is refused");
    expect_output("forge:502", 1, "naming the repo that is still there");
    expect_path(root, "kit/gear", 1, "gear's link stays");
    served(502)->timed_out = 1;
    expect_exit(sync_moved_kit(root), 1, "a known repo that does not answer");
    expect_output("home-unheard", 1, "is no proof either");
}

/** gamma is held through memberOf and he is a member there: alpha's whole listing says nothing of gamma's hidden repo. */
static void a_repo_hidden_in_an_extra_account_is_never_called_deleted(void) {
    start_case();
    char root[1024];
    char path[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char extra[TEXT_SIZE];
    char text[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    commit_file("alpha-docs", "repo.json", ORG_LISTING("alpha", "gamma"));
    path_in(path, "alpha-docs");
    root_commit(path, alpha);
    snprintf(extra, sizeof extra, ",\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}}", alpha);
    app_file(text, "thing", "gamma", extra);
    commit_file("gamma-thing", "repo.json", text);
    const char *files[] = {"repo.json", "{\"format\":4,\"name\":\"more\"}\n", NULL};
    make_repo("gamma-more", files);
    serve(302, "gamma", "more", "gamma-more", NULL);
    set_role("gamma", "member");
    init_root(root);
    expect_path(root, "more", 1, "more is laid out");
    served(302)->gone = 1;
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync that does not see more");
    expect_output("orphaned-checkout", 0, "never calls it deleted");
    expect_output("note repo-may-be-hidden", 1, "it may be hidden");
    expect_path(root, "more", 1, "its link stays");
}

/** A repo stating no homes belongs to the org whose folder it is in: kit's listing says nothing of alpha's. */
static void another_persons_org_keeps_no_link_of_his_own(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    const char *docs[] = {"repo.json", PLACED_ORG("kit", "kit"), NULL};
    make_repo("kit-docs", docs);
    serve(501, "kit", "docs", "kit-docs", NULL);
    set_role("kit", "member");
    expect_exit(naula("hold", "forge:501", "--root", root, NULL), 0, "hold kit, somebody else's");
    served(102)->gone = 1;
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync once his own tool is deleted");
    expect_output("note orphaned-checkout", 1, "its owner sees that it is gone");
    expect_absent(root, "tool", "so its link goes");
}

/** alpha's file lists gamma no more while beta, where he is a member, may hide repos. */
static void expect_gamma_let_go(const char *thing, const char *beta_docs) {
    start_case();
    char root[1024];
    init_root_owning_gamma(root);
    commit_file("gamma-thing", "repo.json", thing);
    naula("sync", "--root", root, NULL);
    expect_path(root, "thing", 1, "thing is linked");
    set_role("beta", "member");
    set_role("gamma", "member");
    if (beta_docs != NULL) {
        commit_file("beta-docs", "repo.json", beta_docs);
    }
    commit_file("alpha-docs", "repo.json", PLACED_ORG("alpha", "alpha"));
    naula("hold", "forge:201", "--root", root, NULL);
    naula("sync", "--root", root, "--accept-org", "alpha", NULL);
    expect_absent(root, "thing", "alpha lets go of gamma's repo");
    expect_output("orphaned-checkout", 0, "which lives on and is not called deleted");
}

static void an_account_its_org_no_longer_lists_is_let_go_beside_a_hiding_one(void) {
    expect_gamma_let_go("{\"format\":4,\"name\":\"thing\"}\n", PLACED_ORG("beta", "beta"));
}

/** Its repo states gamma itself, and is alpha's no longer all the same. */
static void an_account_its_repo_states_is_let_go_beside_a_hiding_one(void) {
    expect_gamma_let_go("{\"format\":4,\"name\":\"thing\",\"importName\":\"thing\",\"homes\":[{\"provider\":\"forge\","
                        "\"account\":\"gamma\"}],\"topics\":[\"things\"]}\n",
                        NULL);
}

/** kit's project is named like the org released, and holds a link kept for a hidden repo. */
static void a_release_leaves_a_project_of_the_same_name_alone(void) {
    start_case();
    char root[1024];
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char text[TEXT_SIZE];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    const char *docs[] = {
        "repo.json",
        "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":\"kit\"}],"
        "\"org\":{\"name\":\"kit\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"kit\"}],\"projects\":{\"beta\":"
        "\"Things in beta.\"}}}\n",
        NULL};
    make_repo("kit-docs", docs);
    serve(501, "kit", "docs", "kit-docs", NULL);
    app_file(text, "early", "kit", ",\"topics\":[\"beta\"]");
    const char *files[] = {"repo.json", text, NULL};
    make_repo("kit-early", files);
    serve(502, "kit", "early", "kit-early", "\"beta\"");
    set_folder_rules(root, "{\"topic\":\"beta\",\"folder\":\"beta\"}");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    expect_exit(naula("hold", "forge:501", "--root", root, NULL), 0, "hold kit");
    expect_path(root, "kit/beta/early", 1, "early is linked in its project");
    served(502)->gone = 1;
    here.environment[0] = FIXTURE_CREDENTIAL;
    here.environment[1] = "NAULA_TEST_FORGE_TOKEN_HIDES=1";
    expect_exit(naula("release", "beta", "--root", root, NULL), 0, "release beta");
    expect_absent(root, "beta/app", "beta's links go");
    expect_path(root, "kit/beta/early", 1, "kit's stay");
}

/** thing, the repo that confirmed gamma for alpha, names another org now: seen by a member, so nothing is in doubt. */
static void a_repo_naming_another_org_lets_go_of_its_account(void) {
    start_case();
    char root[1024];
    char path[1024];
    char alpha[65];
    char extra[TEXT_SIZE];
    char text[TEXT_SIZE];
    init_root_owning_gamma(root);
    path_in(path, "alpha-docs");
    root_commit(path, alpha);
    snprintf(extra, sizeof extra, ",\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}}", alpha);
    app_file(text, "thing", "gamma", extra);
    commit_file("gamma-thing", "repo.json", text);
    set_role("gamma", "member");
    expect_exit(naula("sync", "--root", root, NULL), 0, "gamma confirmed");
    expect_path(root, "thing", 1, "thing is linked");
    app_file(text, "thing", "gamma",
             ",\"org\":{\"memberOf\":{\"id\":\"git:6666666666666666666666666666666666666666\",\"at\":[" AT("999") "]}}");
    commit_file("gamma-thing", "repo.json", text);
    expect_exit(naula("sync", "--root", root, NULL), 0, "thing names another org");
    expect_absent(root, "thing", "alpha lets go of it");
}

/** A host silent about what the credential sees is asked that once a run, however many accounts and callers wait for it. */
static void a_silence_about_the_credential_is_heard_once(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char root[1024];
    char reads[1100];
    make_orgs(alpha, beta_app, gamma);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    served(102)->gone = 1;
    count_reads("NAULA_TEST_FORGE_HIDING_SILENT=1", reads, sizeof reads, "sync", "--root", root, NULL);
    expect_path(root, "tool", 1, "the tool may only be hidden");
    static char asked[TEXT_SIZE * 8];
    read_text(reads, asked, sizeof asked);
    const char *first = strstr(asked, "listing_may_hide");
    CHECK(first != NULL && strstr(first + 1, "listing_may_hide") == NULL);
}

/** alpha's docs, with its sub-org kit placed inside alpha or, taken out of it, in an account of kit's own. */
static void toggle_file(char *out, const char *gear, int in_parent) {
    snprintf(out, TEXT_SIZE,
             "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"}],"
             "\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\"%s}],\"members\":[\"git:%s\"]}}}}\n",
             in_parent ? ",\"in\":\"parent\"" : "", gear);
}

/** A root holding alpha, somebody else's, with kit's gear at alpha; then alpha's file asks for kit's own account. */
static void init_before_a_toggle(char *root) {
    char gear_path[1024];
    char gear[65];
    char docs[TEXT_SIZE];
    const char *gear_files[] = {"repo.json", "{\"format\":4,\"name\":\"gear\"}\n", NULL};
    make_repo("alpha-gear", gear_files);
    serve(103, "alpha", "gear", "alpha-gear", NULL);
    path_in(gear_path, "alpha-gear");
    root_commit(gear_path, gear);
    toggle_file(docs, gear, 1);
    const char *docs_files[] = {"repo.json", docs, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    const char *tool_files[] = {"repo.json", "{\"format\":4,\"name\":\"tool\"}\n", NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    init_root(root);
    expect_path(root, "kit/gear", 1, "gear is kit's");
    toggle_file(docs, gear, 0);
    commit_file("alpha-docs", "repo.json", docs);
}

/** alpha's owner took kit's gear out of alpha: the repos alpha keeps, its docs among them, are no part of that move. */
static void a_toggle_made_by_its_owner_is_done_for_a_member(void) {
    start_case();
    char root[1024];
    set_role("alpha", "member");
    set_role("kit", "member");
    init_before_a_toggle(root);
    snprintf(served(103)->account, sizeof served(103)->account, "kit");
    expect_exit(naula("sync", "--root", root, "--accept-account", "forge:kit", NULL), 0, "a member's accepted sync");
    expect_output("warning org-move-unproven: ", 1, "the move counts as made");
    expect_output("still answers there", 0, "alpha's own repos are not asked about");
    expect_path(root, "kit/gear", 1, "gear stays laid out");
    expect_exit(naula("sync", "--root", root, NULL), 0, "the next sync");
    expect_output("org-change-pending", 0, "has the change behind it");
}

/** gear is private and still at alpha: a member of kit that stayed behind is asked about, whatever alpha keeps. */
static void a_toggle_that_left_its_member_behind_is_not_done(void) {
    start_case();
    char root[1024];
    init_before_a_toggle(root);
    served(103)->is_private = 1;
    here.environment[0] = NO_CREDENTIAL;
    expect_exit(naula("sync", "--root", root, "--accept-account", "forge:kit", NULL), 1, "a toggle not made");
    expect_output("forge:103 still answers there", 1, "gear is named");
    expect_path(root, "kit/gear", 1, "its link stays");
}

/** A host that refuses a known number says nothing of where the repo is. */
static void a_known_number_the_host_refuses_proves_no_move(void) {
    start_case();
    char root[1024];
    hold_kit(root, "owner");
    move_kit_by_hand();
    snprintf(served(502)->account, sizeof served(502)->account, "kit");
    served(502)->is_private = 1;
    served(502)->forbidden = 1;
    here.environment[0] = NO_CREDENTIAL;
    expect_exit(sync_moved_kit(root), 1, "a move whose gear answers 403");
    expect_output("naula: org kit: home-unheard", 1, "is not found done");
    expect_output("org-move-unproven", 0, "nor believed");
}

/** beta's app answers 403, and beta names neither of kit's accounts. */
static void another_orgs_refused_repo_holds_back_no_move(void) {
    start_case();
    char root[1024];
    hold_kit(root, "owner");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    move_kit_by_hand();
    served(202)->is_private = 1;
    served(202)->forbidden = 1;
    here.environment[0] = NO_CREDENTIAL;
    sync_moved_kit(root);
    expect_output("warning org-move-unproven: kit ", 1, "kit's move counts as made");
    expect_output("naula: org kit:", 0, "and is not refused");
}

/** kit moved, and gear is a 404 to a token that may not see every repo. */
static void sync_moved_kit_with_a_limited_token(const char *role, int expected) {
    start_case();
    char root[1024];
    hold_kit(root, role);
    move_kit_by_hand();
    served(502)->gone = 1;
    here.environment[0] = FIXTURE_CREDENTIAL;
    here.environment[1] = "NAULA_TEST_FORGE_TOKEN_HIDES=1";
    expect_exit(sync_moved_kit(root), expected, "a move whose gear answers 404");
}

static void a_number_hidden_from_its_owners_limited_token_proves_no_move(void) {
    sync_moved_kit_with_a_limited_token("owner", 1);
    expect_output("naula: org kit: listing-may-hide", 1, "the move is refused");
    expect_output("forge:502", 1, "with the repo named");
    const char *fix = here.last.error == NULL ? NULL : strstr(here.last.error, "listing-may-hide");
    CHECK(fix != NULL && strstr(fix, "fix: use a credential that sees every repo of the account, on GitHub a classic "
                                     "token with the repo scope") != NULL);
    expect_output("org-move-unproven", 0, "and not believed");
}

/** Nobody but the account's owner has a better credential to give. */
static void a_number_hidden_from_a_members_limited_token_only_warns(void) {
    sync_moved_kit_with_a_limited_token("member", 0);
    expect_output("warning org-move-unproven: ", 1, "the move counts as made");
}

/** Naming a move may lack repos, carrying one may not: what the listing hides would stay behind. */
static void an_org_move_is_never_carried_from_a_listing_that_may_hide_repos(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"omega\",\"accounts\":[{\"provider\":\"forge\","
                "\"rename\":\"transfer\"}]}}\n");
    set_role("alpha", "none");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", "--accept-account", "forge:omega", NULL), 1,
                "an accepted move out of an account he does not own");
    expect_output("listing-may-hide", 1, "is refused for what it may not see");
    read_forge();
    CHECK(served_as("omega", "tool") == NULL && served_as("alpha", "tool") != NULL);
}

/**
 * alpha holds its own repo tool beside gear, a member of its sub-org kit placed inside alpha on forge. Taking kit's
 * placement out of the parent moves gear, and only gear, into an account of kit's own.
 */
static void a_toggle_moves_only_the_suborgs_members_out_of_the_parent(void) {
    start_case();
    const char *gear_files[] = {"repo.json", "{\"format\":4,\"name\":\"gear\"}\n", NULL};
    make_repo("alpha-gear", gear_files);
    serve(103, "alpha", "gear", "alpha-gear", NULL);
    char gear_path[1024];
    path_in(gear_path, "alpha-gear");
    char gear[65];
    root_commit(gear_path, gear);
    char docs[TEXT_SIZE];
    snprintf(docs, sizeof docs,
             "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"}],"
             "\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"in\":\"parent\"}],\"members\":["
             "\"git:%s\"]}}}}\n",
             gear);
    const char *docs_files[] = {"repo.json", docs, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    const char *tool_files[] = {"repo.json", "{\"format\":4,\"name\":\"tool\"}\n", NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    char root[1024];
    init_root(root);
    snprintf(docs, sizeof docs,
             "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"}],"
             "\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\"}],\"members\":[\"git:%s\"]}}}}\n",
             gear);
    commit_file("alpha-docs", "repo.json", docs);
    naula("sync", "--root", root, "--accept-account", "forge:kit", NULL);
    read_forge();
    CHECK(served_as("kit", "gear") != NULL);
    CHECK(served_as("alpha", "tool") != NULL && served_as("kit", "tool") == NULL);
    CHECK(served_as("alpha", "docs") != NULL && served_as("kit", "docs") == NULL);
}

/** The sub-org accounts the root accepted of the org declared by `hex`, as the secrets place records them; "" for none. */
static void accepted_record(const char *hex, char *out, size_t capacity) {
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
    char path[1400];
    snprintf(path, sizeof path, "%s/%s/%s.accepted", applied, keys[0], hex);
    disk_names_release(keys, key_count);
    if (exists(path)) {
        read_text(path, out, capacity);
    }
}

/**
 * alpha's sub-org kit lives inside alpha and lists gear; a toggle to kit's own account, accepted by naming it, moves
 * gear there. `alpha` is alpha's declaring repo's root.
 */
static void make_accepted_toggle(char *root, char alpha[65]) {
    const char *gear_files[] = {"repo.json", "{\"format\":4,\"name\":\"gear\"}\n", NULL};
    make_repo("alpha-gear", gear_files);
    serve(103, "alpha", "gear", "alpha-gear", NULL);
    char gear_path[1024];
    path_in(gear_path, "alpha-gear");
    char gear[65];
    root_commit(gear_path, gear);
    char docs[TEXT_SIZE];
    snprintf(docs, sizeof docs,
             "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"}],"
             "\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"in\":\"parent\"}],\"members\":["
             "\"git:%s\"]}}}}\n",
             gear);
    const char *docs_files[] = {"repo.json", docs, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char docs_path[1024];
    path_in(docs_path, "alpha-docs");
    root_commit(docs_path, alpha);
    init_root(root);
    expect_path(root, "kit/gear", 1, "gear is laid out in kit's folder inside alpha");
    snprintf(docs, sizeof docs,
             "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"}],"
             "\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\"}],\"members\":[\"git:%s\"]}}}}\n",
             gear);
    commit_file("alpha-docs", "repo.json", docs);
    expect_exit(naula("sync", "--root", root, "--accept-account", "forge:kit", NULL), 0, "the accepted toggle");
}

/**
 * A toggle the run accepted moves a sub-org's repo into the sub-org's own account, and the root records that account
 * for that sub-org beside the org's applied state, so the repo stays held and linked in later runs with no `memberOf`
 * written.
 */
static void an_accepted_toggle_keeps_the_moved_repos_held(void) {
    start_case();
    char root[1024];
    char alpha[65];
    make_accepted_toggle(root, alpha);
    read_forge();
    CHECK(served_as("kit", "gear") != NULL);
    expect_output("account-not-owned", 0, "the account the toggle moved into is kit's");
    expect_output("not-held", 0, "gear stays held");
    expect_path(root, "kit/gear", 1, "gear keeps its link");
    char record[TEXT_SIZE];
    accepted_record(alpha, record, sizeof record);
    expect_text(record, "kit\tforge:kit", 1, "the secrets place records the account for kit");
    char root_file[1100];
    char text[TEXT_SIZE];
    snprintf(root_file, sizeof root_file, "%s/.naula.json", root);
    read_text(root_file, text, sizeof text);
    expect_text(text, "accepted", 0, "and the root file keeps none of it");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a later sync with no acceptance");
    expect_output("account-not-owned", 0, "still kit's");
    expect_path(root, "kit/gear", 1, "gear keeps its link with no memberOf written");
}

/**
 * The account accepted for alpha's kit holds for that sub-org alone: an org held later whose own sub-org names the
 * same account gets nothing from it.
 */
static void an_accepted_account_holds_only_its_own_suborg(void) {
    start_case();
    char root[1024];
    char alpha[65];
    make_accepted_toggle(root, alpha);
    const char *beta_files[] = {
        "repo.json",
        "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"beta\",\"accounts\":[{\"provider\":\"forge\"}],"
        "\"suborgs\":{\"tools\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"kit\"}]}}}}\n",
        NULL};
    make_repo("beta-docs", beta_files);
    serve(201, "beta", "docs", "beta-docs", NULL);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    naula("sync", "--root", root, NULL);
    expect_output("tools names the account kit on forge, but", 1, "beta's sub-org holds nothing by alpha's acceptance");
    expect_path(root, "kit/gear", 1, "gear stays kit's");
}

/** An org change that drops a sub-org drops the account the root accepted for it, in the run that applies it. */
static void a_dropped_suborg_drops_its_accepted_account(void) {
    start_case();
    const char *docs_files[] = {
        "repo.json",
        "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"}],"
        "\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"in\":\"parent\"}]}}}}\n",
        NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char docs[1024];
    char alpha[65];
    path_in(docs, "alpha-docs");
    root_commit(docs, alpha);
    char root[1024];
    init_root(root);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
                "\"forge\"}],\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\"}]}}}}\n");
    expect_exit(naula("sync", "--root", root, "--accept-account", "forge:kit", NULL), 0, "kit's own account accepted");
    char record[TEXT_SIZE];
    accepted_record(alpha, record, sizeof record);
    expect_text(record, "kit\tforge:kit", 1, "kit's account is recorded");
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
                "\"forge\"}]}}\n");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", NULL), 0, "the change dropping kit accepted");
    accepted_record(alpha, record, sizeof record);
    expect_text(record, "kit", 0, "the dropped sub-org's account is gone");
}

/** `secret` in the account `personal`, which holds only it and which the person owns. */
static void make_personal_secret(void) {
    const char *secret_files[] = {"repo.json", "{\"format\":4,\"name\":\"secret\"}\n", NULL};
    make_repo("personal-secret", secret_files);
    serve(301, "personal", "secret", "personal-secret", NULL);
}

/**
 * An unsigned commit moving a sub-org's placement to another account, one the person owns, is an added account: it
 * waits for his signature or acceptance whatever that account holds, and nothing is laid out or created there.
 */
static void an_unsigned_change_of_a_suborg_account_waits(void) {
    start_case();
    make_personal_secret();
    const char *before =
        "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
        "\"account\":\"alpha\"}],\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"kit\"}]}}}}\n";
    const char *docs_files[] = {"repo.json", before, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char root[1024];
    init_root(root);
    const char *after =
        "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
        "\"account\":\"alpha\"}],\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"account\":"
        "\"personal\"}]}}}}\n";
    commit_file("alpha-docs", "repo.json", after);
    naula("sync", "--root", root, NULL);
    expect_output("org-change-pending", 1, "an unsigned change of a sub-org's account waits");
    expect_output("accepting it holds these sub-org accounts: kit forge:personal", 1,
                  "the wait names the account accepting it would hold");
    expect_output("hosts already match", 0, "an account changed is an account added");
    expect_absent(root, "kit/secret", "nothing is laid out from the account the change names");
    naula("new", "kit", "planted", "--root", root, NULL);
    read_forge();
    CHECK(served_as("personal", "planted") == NULL);
}

/**
 * A sub-org's own account is held only once a run accepted it or a listed key signed the change that names it: one the
 * person owns, taken on trust at first use, is not.
 */
static void owning_a_suborg_account_alone_never_holds_it(void) {
    start_case();
    make_personal_secret();
    const char *docs =
        "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
        "\"account\":\"alpha\"}],\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"account\":"
        "\"personal\"}]}}}}\n";
    const char *docs_files[] = {"repo.json", docs, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char root[1024];
    init_root(root);
    expect_absent(root, "kit/secret", "an owned account no run accepted holds nothing");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a later sync");
    expect_absent(root, "kit/secret", "still nothing");
}

/**
 * Accepting a change that touches no sub-org's account holds none: an account the applied state named from the start,
 * taken on trust at first use, stays unheld, and the wait names no account to accept.
 */
static void accepting_an_unrelated_change_holds_no_suborg_account(void) {
    start_case();
    make_personal_secret();
    const char *before =
        "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
        "\"account\":\"alpha\"}],\"rules\":\"RULES.md\",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":"
        "\"forge\",\"account\":\"personal\"}]}}}}\n";
    const char *docs_files[] = {"repo.json", before, "RULES.md", "r\n", "OTHER.md", "o\n", NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char root[1024];
    init_root(root);
    expect_absent(root, "kit/secret", "trust on first use holds no sub-org account");
    const char *after =
        "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
        "\"account\":\"alpha\"}],\"rules\":\"OTHER.md\",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":"
        "\"forge\",\"account\":\"personal\"}]}}}}\n";
    commit_file("alpha-docs", "repo.json", after);
    naula("sync", "--root", root, NULL);
    expect_output("org-change-pending", 1, "the rules change waits");
    expect_output("sub-org accounts", 0, "and names no sub-org account to accept");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", NULL), 0, "the rules change accepted");
    expect_output("accepted forge:personal", 0, "accepting a rules change accepts no sub-org account");
    expect_absent(root, "kit/secret", "the personal repo stays outside the root");
}

/**
 * A change adding many sub-org accounts waits naming every one, the last included, however long the line grows: what
 * accepting it records is exactly what the wait showed.
 */
static void the_wait_names_every_suborg_account_a_change_adds(void) {
    start_case();
    make_personal_secret();
    const char *before =
        "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\","
        "\"account\":\"alpha\"}]}}\n";
    const char *docs_files[] = {"repo.json", before, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char root[1024];
    init_root(root);
    static char after[TEXT_SIZE];
    size_t used = (size_t)snprintf(after, sizeof after,
                                   "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{"
                                   "\"provider\":\"forge\",\"account\":\"alpha\"}],\"suborgs\":{");
    for (int index = 0; index < 30; index++) {
        used += (size_t)snprintf(after + used, sizeof after - used,
                                 "\"padding%02d\":{\"accounts\":[{\"provider\":\"forge\",\"account\":"
                                 "\"padding-account-number-%02d-xxxxxxxxxx\"}]},",
                                 index, index);
    }
    snprintf(after + used, sizeof after - used,
             "\"zkit\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"personal\"}]}}}}\n");
    commit_file("alpha-docs", "repo.json", after);
    naula("sync", "--root", root, NULL);
    expect_output("padding00 forge:padding-account-number-00-xxxxxxxxxx", 1, "the wait names the first account");
    expect_output("zkit forge:personal", 1, "and the last one, past any fixed length");
    naula("sync", "--root", root, "--accept-org", "alpha", NULL);
    expect_output("accepted forge:personal for sub-org zkit", 1, "accepting records the account the wait named");
}

static const char *const OMEGA_DOCS =
    "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"omega\",\"accounts\":[{\"provider\":\"forge\",\"rename\":"
    "\"transfer\"}]}}\n";

/** tool holds a reusable workflow, which callers name by owner and name: moving it is refused before any write. */
static void an_org_move_refuses_while_a_moving_repo_is_reached_by_a_literal(void) {
    start_case();
    const char *docs_files[] = {"repo.json",
                                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
                                "\"forge\",\"rename\":\"transfer\"}]}}\n",
                                NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    const char *tool_files[] = {"repo.json", "{\"format\":4,\"name\":\"tool\"}\n", ".github/workflows/call.yml",
                                "on:\n  workflow_call:\njobs: {}\n", NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    char root[1024];
    init_root(root);
    commit_file("alpha-docs", "repo.json", OMEGA_DOCS);
    naula("sync", "--root", root, "--accept-account", "forge:omega", NULL);
    expect_output("literal-consumers", 1, "a moving repo reached by a literal");
    read_forge();
    CHECK(served_as("alpha", "tool") != NULL && served_as("alpha", "docs") != NULL);
    CHECK(served_as("omega", "tool") == NULL && served_as("omega", "docs") == NULL);
}

/** While the rename waits, tool's homes stay derived from the applied name: its topics are written where it is served. */
static void an_unaccepted_rename_keeps_defaulted_accounts_where_they_are_served(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    commit_file("alpha-docs", "repo.json", OMEGA_DOCS);
    commit_file("alpha-tool", "repo.json", "{\"format\":4,\"name\":\"tool\",\"topics\":[\"tools\"]}\n");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync while the rename waits");
    expect_output("org-change-pending", 1, "the rename waits");
    read_forge();
    const forge_repo *tool = served_as("alpha", "tool");
    CHECK(tool != NULL && strstr(tool->topics, "tools") != NULL);
    CHECK(served_as("omega", "tool") == NULL);
}

/** One acceptance moves alpha to omega; the next rename, to delta, waits again, whatever was accepted before. */
static void a_recorded_acceptance_never_covers_an_account_change(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    commit_file("alpha-docs", "repo.json", OMEGA_DOCS);
    expect_exit(naula("sync", "--root", root, "--accept-account", "forge:omega", NULL), 0, "the first rename accepted");
    read_forge();
    CHECK(served_as("omega", "tool") != NULL);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"delta\",\"accounts\":[{\"provider\":\"forge\","
                "\"rename\":\"transfer\"}]}}\n");
    naula("sync", "--root", root, NULL);
    expect_output("org-change-pending", 1, "the second rename waits");
    naula("sync", "--root", root, "--accept-account", "forge:omega", NULL);
    expect_output("still to name: forge:delta", 1, "the account accepted before does not accept this change");
    read_forge();
    CHECK(served_as("omega", "tool") != NULL && served_as("delta", "tool") == NULL);
}

/** alpha's placement states its account: renaming the org leaves every repo there. */
static void a_stated_account_does_not_follow_the_org_name(void) {
    start_case();
    const char *docs_files[] = {"repo.json",
                                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
                                "\"forge\",\"account\":\"alpha\",\"rename\":\"transfer\"}]}}\n",
                                NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    const char *tool_files[] = {"repo.json", "{\"format\":4,\"name\":\"tool\"}\n", NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    char root[1024];
    init_root(root);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"omega\",\"accounts\":[{\"provider\":\"forge\","
                "\"account\":\"alpha\",\"rename\":\"transfer\"}]}}\n");
    expect_exit(naula("sync", "--root", root, "--accept-org", "alpha", NULL), 0, "the rename accepted");
    expect_output("org-move-pending", 0, "no account moves");
    read_forge();
    CHECK(served_as("alpha", "tool") != NULL && served_as("alpha", "docs") != NULL);
    CHECK(served_as("omega", "tool") == NULL);
}

/**
 * alpha holds a second account on forge, alpha-archive, which a repo there confirms: renaming it moves that account's
 * repos like a rename of the first entry would.
 */
static void an_org_change_moves_the_repos_of_its_second_account_on_one_host(void) {
    start_case();
    const char *docs_files[] = {"repo.json",
                                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
                                "\"forge\"},{\"provider\":\"forge\",\"account\":\"alpha-archive\",\"rename\":"
                                "\"transfer\"}]}}\n",
                                NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char path[1024];
    path_in(path, "alpha-docs");
    char alpha[65];
    root_commit(path, alpha);
    char old[TEXT_SIZE];
    snprintf(old, sizeof old,
             "{\"format\":4,\"name\":\"old\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha-archive\"}],"
             "\"org\":{\"memberOf\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}}}\n",
             alpha);
    const char *old_files[] = {"repo.json", old, NULL};
    make_repo("alpha-old", old_files);
    serve(103, "alpha-archive", "old", "alpha-old", NULL);
    char root[1024];
    init_root(root);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"},"
                "{\"provider\":\"forge\",\"account\":\"alpha-attic\",\"rename\":\"transfer\"}]}}\n");
    naula("sync", "--root", root, "--accept-account", "forge:alpha-attic", NULL);
    read_forge();
    CHECK(served_as("alpha-attic", "old") != NULL);
    CHECK(served_as("alpha-archive", "old") == NULL);
}

/**
 * docs alone was moved to omega by hand, then tool too: the rename names an account the applied state lacks, so it
 * waits for a signature or an acceptance whether or not the hosts already serve every repo there.
 */
static void a_rename_moved_by_hand_waits_even_once_the_hosts_match(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    commit_file("alpha-docs", "repo.json", OMEGA_DOCS);
    snprintf(find_served(101)->account, sizeof find_served(101)->account, "omega");
    naula("sync", "--root", root, NULL);
    expect_output("hosts already match", 0, "tool is still served from alpha");
    expect_output("org-change-pending", 1, "the unsigned rename waits");
    naula("sync", "--root", root, NULL);
    expect_output("org-change-pending", 1, "no run recorded the rename as applied");
    CHECK(served_as("alpha", "tool") != NULL && served_as("omega", "tool") == NULL);
    snprintf(find_served(102)->account, sizeof find_served(102)->account, "omega");
    naula("sync", "--root", root, NULL);
    expect_output("hosts already match", 0, "an account changed is an account added");
    expect_output("org-change-pending", 1, "the rename still waits");
}

/** flows, never laid out in the root, holds a reusable workflow: it is read from its host and the move refused. */
static void an_org_move_reads_the_workflows_of_a_repo_the_root_never_laid_out(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    const char *flow_files[] = {".github/workflows/call.yml", "on:\n  workflow_call:\njobs: {}\n", NULL};
    make_repo("alpha-flows", flow_files);
    serve(103, "alpha", "flows", "alpha-flows", NULL);
    commit_file("alpha-docs", "repo.json", OMEGA_DOCS);
    naula("sync", "--root", root, "--accept-account", "forge:omega", NULL);
    expect_output("literal-consumers", 1, "flows holds a workflow_call workflow");
    CHECK(served_as("alpha", "flows") != NULL && served_as("alpha", "docs") != NULL);
    CHECK(served_as("alpha", "tool") != NULL);
}

/**
 * flows' workflow is a link to another commit, which naula cannot read, so whether consumers reach it by a literal is
 * unknown: the move is refused before any write.
 */
static void an_org_move_refuses_while_a_moving_repos_workflows_cannot_be_read(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    const char *flow_files[] = {"README.md", "flows\n", NULL};
    make_repo("alpha-flows", flow_files);
    char flows[1024];
    path_in(flows, "alpha-flows");
    char inner[65];
    revision(flows, "HEAD", inner);
    char entry[200];
    snprintf(entry, sizeof entry, "160000,%s,.github/workflows/call.yml", inner);
    git(flows, "update-index", "--add", "--cacheinfo", entry, NULL);
    git(flows, "commit", "--quiet", "-m", "a workflow naula cannot read", NULL);
    serve(103, "alpha", "flows", "alpha-flows", NULL);
    commit_file("alpha-docs", "repo.json", OMEGA_DOCS);
    naula("sync", "--root", root, "--accept-account", "forge:omega", NULL);
    expect_output("literal-unread", 1, "flows' workflows could not be read");
    expect_output("transferred", 0, "nothing moves");
    CHECK(served_as("alpha", "flows") != NULL && served_as("alpha", "docs") != NULL);
    CHECK(served_as("alpha", "tool") != NULL);
}

/**
 * An unsigned change adds two placements: --accept-account opens it only once it names both accounts, a defaulted one
 * included, and until then it waits naming those still to name.
 */
static void an_account_acceptance_opens_only_a_change_naming_every_account_it_moves_into(void) {
    start_case();
    char root[1024];
    const char *docs_files[] = {"repo.json",
                                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
                                "\"forge\"}]}}\n",
                                NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    const char *tool_files[] = {"repo.json", "{\"format\":4,\"name\":\"tool\"}\n", NULL};
    make_repo("alpha-tool", tool_files);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    init_root(root);
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\"},"
                "{\"provider\":\"forge\",\"host\":\"mirror.example\"},{\"provider\":\"forge\",\"host\":"
                "\"another.example\",\"account\":\"extra\"}]}}\n");
    naula("sync", "--root", root, "--accept-account", "forge:unrelated", NULL);
    expect_output("(accepted)", 0, "an unrelated account accepts nothing");
    expect_output("org-change-pending", 1, "the change waits");
    expect_output("forge@mirror.example:alpha", 1, "the added placement's defaulted account is named");
    expect_output("forge@another.example:extra", 1, "the added account is named");
    naula("sync", "--root", root, "--accept-account", "forge@mirror.example:alpha", NULL);
    expect_output("(accepted)", 0, "one of the two accounts accepts nothing");
    expect_output("forge@another.example:extra", 1, "the account still to name");
    naula("sync", "--root", root, "--accept-account", "forge@mirror.example:alpha", "--accept-account",
          "forge@another.example:EXTRA", NULL);
    expect_output("(accepted)", 1, "naming every account opens the change");
}

/** The source account's listing fails after the gather read it: the move is refused, never found done with no repo. */
static void a_failed_listing_of_a_moving_account_refuses_the_move(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    commit_file("alpha-docs", "repo.json", OMEGA_DOCS);
    set_variable("NAULA_TEST_LIST_FAILS_AT", "2");
    naula("sync", "--root", root, "--accept-account", "forge:omega", NULL);
    set_variable("NAULA_TEST_LIST_FAILS_AT", "");
    expect_output("could not all be read", 0, "the gather read every repo");
    expect_output("home-unheard", 1, "the failed listing refuses the move");
    CHECK(served_as("alpha", "tool") != NULL && served_as("alpha", "docs") != NULL);
    naula("sync", "--root", root, NULL);
    expect_output("org-change-pending", 1, "the rename is not recorded applied");
}

/**
 * A transfer refused halfway leaves its journal; the declaring repo's tip then takes the rename back, unsigned: the
 * next run ends the journalled move where it stands and never resumes it.
 */
static void a_journalled_move_stops_when_the_true_tip_no_longer_asks_for_it(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    commit_file("alpha-docs", "repo.json", OMEGA_DOCS);
    served(102)->refuse_transfer = 1;
    naula("sync", "--root", root, "--accept-account", "forge:omega", NULL);
    expect_output("reconcile-incomplete", 1, "the transfer of tool is refused halfway");
    served(102)->refuse_transfer = 0;
    char journal[1200];
    snprintf(journal, sizeof journal, "%s/.naula-journal/org-move-alpha.json", root);
    char text[TEXT_SIZE];
    read_text(journal, text, sizeof text);
    expect_text(text, "omega", 1, "the halfway move is journalled");
    commit_file("alpha-docs", "repo.json",
                "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":"
                "\"forge\",\"rename\":\"transfer\"}]}}\n");
    naula("sync", "--root", root, NULL);
    expect_output("ended", 1, "the move the tip no longer asks for ends");
    CHECK(served_as("alpha", "tool") != NULL && served_as("omega", "tool") == NULL);
    text[0] = '\0';
    read_text(journal, text, sizeof text);
    expect_text(text, "omega", 0, "the journal no longer holds the move");
}

/** Thirty-three sub-orgs each rename their account: more moves than one run carries refuse before any write. */
static void an_org_change_beyond_the_move_limit_refuses_before_any_write(void) {
    start_case();
    char before[TEXT_SIZE];
    char after[TEXT_SIZE];
    size_t before_length = (size_t)snprintf(before, sizeof before,
                                            "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"alpha\",\"accounts\":[{"
                                            "\"provider\":\"forge\"}],\"suborgs\":{");
    size_t after_length = (size_t)snprintf(after, sizeof after, "%s", before);
    for (int index = 0; index < 33; index++) {
        before_length += (size_t)snprintf(before + before_length, sizeof before - before_length,
                                          "%s\"s%d\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"a%d\"}]}",
                                          index == 0 ? "" : ",", index, index);
        after_length += (size_t)snprintf(after + after_length, sizeof after - after_length,
                                         "%s\"s%d\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"b%d\"}]}",
                                         index == 0 ? "" : ",", index, index);
    }
    snprintf(before + before_length, sizeof before - before_length, "}}}\n");
    snprintf(after + after_length, sizeof after - after_length, "}}}\n");
    const char *docs_files[] = {"repo.json", before, NULL};
    make_repo("alpha-docs", docs_files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    char root[1024];
    init_root(root);
    commit_file("alpha-docs", "repo.json", after);
    naula("sync", "--root", root, "--accept-org", "alpha", NULL);
    expect_output("org-move-limit", 1, "more moves than one run carries");
    naula("sync", "--root", root, NULL);
    expect_output("org-change-pending", 1, "the change is not recorded applied");
}

/**
 * beta renamed delta: its old folder loses the CLAUDE.md naula wrote and its empty repos folder, and keeps a file of
 * the person's, named.
 */
static void an_org_rename_moves_nothing_but_its_link(void) {
    start_case();
    char alpha[65];
    char beta_app[65];
    char gamma[65];
    char beta_docs[65];
    char root[1024];
    make_orgs(alpha, beta_app, gamma);
    char docs_path[1024];
    path_in(docs_path, "beta-docs");
    root_commit(docs_path, beta_docs);
    init_root(root);
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    expect_path(root, "beta/CLAUDE.md", 0, "beta's rules are written");
    char notes[1100];
    snprintf(notes, sizeof notes, "%s/beta/notes.txt", root);
    write_text(notes, "mine\n");
    char renamed[TEXT_SIZE];
    snprintf(renamed, sizeof renamed,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"beta\"}],\"org\":{\"name\":\"delta\",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]},"
             "\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}],\"rules\":\"RULES.md\"}}\n",
             alpha);
    commit_file("beta-docs", "repo.json", renamed);
    expect_exit(naula("sync", "--root", root, "--accept-org", "beta", NULL), 0, "the rename");
    expect_path(root, "delta", 1, "the folder is linked by its new name");
    expect_path(root, "delta/CLAUDE.md", 0, "its rules are read there");
    expect_path(root, "delta/notes.txt", 0, "and so is the person's own file");
    expect_absent(root, "beta", "the old name");
    expect_output("move ", 0, "no clone moves");
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync after it");
    expect_output("link ", 0, "has nothing left to link");
}

/**
 * Callers pin a reusable workflow by any branch or tag: flows holds none on main, one on its branch v1, then, once v1
 * is gone, one only under its tag t1. Each refuses the move before any write.
 */
static void an_org_move_reads_the_workflows_of_every_branch_and_tag(void) {
    start_case();
    char root[1024];
    make_alpha_placed_by_transfer(root);
    const char *flow_files[] = {"README.md", "flows\n", NULL};
    make_repo("alpha-flows", flow_files);
    char flows[1024];
    path_in(flows, "alpha-flows");
    git(flows, "checkout", "--quiet", "-b", "v1", NULL);
    commit_file("alpha-flows", ".github/workflows/call.yml", "on:\n  workflow_call:\njobs: {}\n");
    git(flows, "checkout", "--quiet", "main", NULL);
    serve(103, "alpha", "flows", "alpha-flows", NULL);
    commit_file("alpha-docs", "repo.json", OMEGA_DOCS);
    naula("sync", "--root", root, "--accept-account", "forge:omega", NULL);
    expect_output("literal-consumers", 1, "a workflow_call workflow on the branch v1");
    CHECK(served_as("alpha", "flows") != NULL && served_as("alpha", "docs") != NULL);
    git(flows, "tag", "t1", "v1", NULL);
    git(flows, "branch", "--quiet", "-D", "v1", NULL);
    naula("sync", "--root", root, "--accept-account", "forge:omega", NULL);
    expect_output("literal-consumers", 1, "a workflow_call workflow under the tag t1 alone");
    CHECK(served_as("alpha", "flows") != NULL && served_as("alpha", "tool") != NULL);
}

static void sync_notes_a_misplaced_member(void) {
    start_case();
    char tool_path[1024];
    char tool_file[TEXT_SIZE];
    app_file(tool_file, "tool", "alpha", NULL);
    served_file("alpha-tool", 102, "alpha", "tool", tool_file, tool_path);
    char tool[65];
    root_commit(tool_path, tool);
    char extra[TEXT_SIZE];
    snprintf(extra, sizeof extra,
             ",\"suborgs\":{\"kit\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"kit\"}],"
             "\"members\":[\"git:%s\"]}}",
             tool);
    char alpha[65];
    make_declaring("alpha-docs", 101, "alpha", extra, alpha);
    char root[1024];
    init_root(root);
    expect_exit(naula("sync", "--root", root, NULL), 0, "a sync of a member served outside its sub-org's placement");
    expect_output("note member-misplaced: tool is kit's", 1, "sync notes it as check does");
}

/** A repo at `folder`, served at `number` in `account` and named as its folder, owning `declaration`'s standards. */
static void make_standards_repo(const char *folder, unsigned number, const char *account, const char *declaration,
                                char root[65]) {
    char file[TEXT_SIZE];
    app_file(file, folder, account, declaration);
    const char *files[] = {"repo.json", file, NULL};
    make_repo(folder, files);
    serve(number, account, folder, folder, NULL);
    char path[1024];
    path_in(path, folder);
    root_commit(path, root);
}

/** An org named as `account` declared in format 3 at `folder`, served at `number`, its declaration ending `extra`. */
static void make_requiring_org(const char *folder, unsigned number, const char *account, const char *extra,
                               char root[65]) {
    char org[TEXT_SIZE];
    snprintf(org, sizeof org,
             ",\"org\":{\"name\":\"%s\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"%s\"}]%s}", account,
             account, extra == NULL ? "" : extra);
    char file[TEXT_SIZE];
    app_file(file, "docs", account, org);
    const char *files[] = {"repo.json", file, NULL};
    make_repo(folder, files);
    serve(number, account, "docs", folder, NULL);
    char path[1024];
    path_in(path, folder);
    root_commit(path, root);
}

static void requiring(char *out, size_t capacity, const char *root, unsigned number) {
    snprintf(out, capacity, ",\"standards\":[{\"id\":\"git:%s\",\"at\":[" AT("%u") "]}]", root, number, number);
}

static void implements_entry(char *out, size_t capacity, const char *root, unsigned number, const char *items) {
    snprintf(out, capacity, "{\"id\":\"git:%s\",\"at\":[" AT("%u") "],\"standards\":[%s]}", root, number, number, items);
}

/** `app` of alpha at forge:701 implementing `items` of the standards repo `root` at forge:201; NULL for none. */
static void make_app_implementing(const char *root, const char *items) {
    char entry[1024];
    char extra[1200] = "";
    if (items != NULL) {
        implements_entry(entry, sizeof entry, root, 201, items);
        snprintf(extra, sizeof extra, ",\"implements\":[%s]", entry);
    }
    char file[TEXT_SIZE];
    app_file(file, "app", "alpha", extra);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("app", files);
    serve(701, "alpha", "app", "app", NULL);
}

static void expect_standard_named(const char *root, const char *name, int wanted, const char *label) {
    char text[128];
    snprintf(text, sizeof text, "git:%s %s", root, name);
    expect_output(text, wanted, label);
}

static void an_item_below_version_is_behind_per_name(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"docs\",\"version\":2,\"oldest\":1},{\"name\":\"kit\",\"version\":3,"
                  "\"oldest\":1}]",
                  root);
    make_app_implementing(root, "{\"name\":\"docs\",\"version\":2},{\"name\":\"kit\",\"version\":2}");
    expect_exit(check_app_at(DEVELOPMENT_REF), 1, "one item behind fails on development");
    expect_output("error standard-behind", 1, "the item behind is behind");
    expect_standard_named(root, "kit", 1, "the finding names the standard behind");
    expect_standard_named(root, "docs", 0, "the current item is not reported");
}

static void an_item_naming_a_name_the_repo_does_not_own_is_unsupported(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    make_app_implementing(root, "{\"name\":\"kit\",\"version\":1},{\"name\":\"docs\",\"version\":1}");
    expect_exit(check_app_at(FEATURE_REF), 1, "a name the standards repo does not own fails");
    expect_output("error standard-unsupported", 1, "a name not owned is unsupported");
    expect_standard_named(root, "docs", 1, "the finding names the unowned standard");
    expect_standard_named(root, "kit", 0, "the owned item is not reported");
}

static void an_item_naming_a_retired_name_is_unsupported(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1,\"retired\":\"S-9\"},{\"name\":"
                  "\"docs\",\"version\":1,\"oldest\":1}]",
                  root);
    make_app_implementing(root, "{\"name\":\"kit\",\"version\":1}");
    expect_exit(check_app_at(FEATURE_REF), 1, "a retired name fails");
    expect_output("error standard-unsupported", 1, "a retired name is unsupported");
    expect_standard_named(root, "kit", 1, "the finding names the retired standard");
    expect_output("S-9", 1, "the finding names the task retiring it");
}

static void deleting_an_entry_not_retired_at_the_base_is_dropped(void) {
    start_case();
    char root[65];
    make_standard(",\"standards\":[{\"name\":\"docs\",\"version\":1,\"oldest\":1},{\"name\":\"kit\",\"version\":2,"
                  "\"oldest\":1,\"retired\":\"S-9\"}]",
                  root);
    char standard[1024];
    char before[65];
    path_in(standard, "std");
    revision(standard, "HEAD", before);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"docs\",\"version\":1,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    expect_exit(check_standard_since(before), 0, "deleting a retired entry passes");
    expect_output("standard-dropped", 0, "a retired entry may be deleted");
    revision(standard, "HEAD", before);
    app_file(file, "std", "alpha", ",\"standards\":[{\"name\":\"tools\",\"version\":1,\"oldest\":1}]");
    commit_file("std", "repo.json", file);
    expect_exit(check_standard_since(before), 1, "deleting an entry not retired fails");
    expect_output("error standard-dropped", 1, "an entry not retired is dropped");
    expect_standard_named(root, "docs", 1, "the finding names the dropped standard");
}

/**
 * The standards repo `std` at forge:201 owning kit, required, and extra, which is not, in an account no org holds;
 * alpha requires it of its repos.
 */
static void make_org_requiring_kit(char std_root[65]) {
    make_standards_repo("std", 201, "registry",
                        ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1,\"required\":true},{\"name\":"
                        "\"extra\",\"version\":1,\"oldest\":1}]",
                        std_root);
    char extra[256];
    requiring(extra, sizeof extra, std_root, 201);
    char alpha[65];
    make_requiring_org("alpha-docs", 101, "alpha", extra, alpha);
}

static void a_required_standard_with_no_item_is_missing_on_the_working_branch(void) {
    start_case();
    char root[65];
    make_org_requiring_kit(root);
    make_app_implementing(root, NULL);
    expect_exit(check_app_at(DEVELOPMENT_REF), 1, "a required standard with no item fails on development");
    expect_output("error standard-missing", 1, "the required standard is missing");
    expect_standard_named(root, "kit", 1, "the finding names the required standard");
    expect_standard_named(root, "extra", 0, "a standard not required is not missing");
    make_app_implementing(root, "{\"name\":\"kit\",\"version\":1}");
    expect_exit(check_app_at(DEVELOPMENT_REF), 0, "an item for the required standard passes");
    expect_output("standard-missing", 0, "nothing is missing");
}

static void a_required_standard_with_no_item_is_a_note_elsewhere(void) {
    start_case();
    char root[65];
    make_org_requiring_kit(root);
    make_app_implementing(root, NULL);
    expect_exit(check_app_at(FEATURE_REF), 0, "a required standard with no item passes on a feature branch");
    expect_output("note standard-missing", 1, "the missing standard is noted there");
    expect_standard_named(root, "kit", 1, "the note names the required standard");
}

static void a_waived_item_is_noted_every_run(void) {
    start_case();
    char root[65];
    make_org_requiring_kit(root);
    make_app_implementing(root, "{\"name\":\"kit\",\"waived\":\"client work: follows the client's stack\"}");
    expect_exit(check_app_at(DEVELOPMENT_REF), 0, "a waived required standard passes on development");
    expect_output("note standard-waived", 1, "the waiver is noted on development");
    expect_output("client work: follows the client's stack", 1, "the note gives the reason");
    expect_standard_named(root, "kit", 1, "the note names the waived standard");
    expect_output("standard-missing", 0, "a waived standard is not missing");
    expect_exit(check_app_at(FEATURE_REF), 0, "a waived standard passes on a feature branch");
    expect_output("note standard-waived", 1, "the waiver is noted on every run");
}

static void an_org_below_inherits_the_required_standards_repos(void) {
    start_case();
    char kit_root[65];
    char base_root[65];
    make_standards_repo("std", 201, "alpha",
                        ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1,\"required\":true}]", kit_root);
    make_standards_repo("std-base", 202, "alpha",
                        ",\"standards\":[{\"name\":\"base\",\"version\":1,\"oldest\":1,\"required\":true}]", base_root);
    char extra[512];
    requiring(extra, sizeof extra, kit_root, 201);
    size_t length = strlen(extra);
    snprintf(extra + length, sizeof extra - length,
             ",\"suborgs\":{\"gamma\":{\"accounts\":[{\"provider\":\"forge\",\"account\":\"gamma\"}]}}");
    char alpha[65];
    make_requiring_org("alpha-docs", 101, "alpha", extra, alpha);
    char gamma_extra[512];
    snprintf(gamma_extra, sizeof gamma_extra, ",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]}", alpha);
    length = strlen(gamma_extra);
    requiring(gamma_extra + length, sizeof gamma_extra - length, base_root, 202);
    char gamma[65];
    make_requiring_org("gamma-docs", 301, "gamma", gamma_extra, gamma);
    char base_entry[512];
    char kit_entry[512];
    implements_entry(base_entry, sizeof base_entry, base_root, 202, "{\"name\":\"base\",\"version\":1}");
    implements_entry(kit_entry, sizeof kit_entry, kit_root, 201, "{\"name\":\"kit\",\"version\":1}");
    char implements[1200];
    snprintf(implements, sizeof implements, ",\"implements\":[%s]", base_entry);
    char file[TEXT_SIZE];
    app_file(file, "app", "gamma", implements);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("gamma-app", files);
    serve(302, "gamma", "app", "gamma-app", NULL);
    char repo[1024];
    path_in(repo, "gamma-app");
    expect_exit(naula("check", "--repo", repo, "--ref", DEVELOPMENT_REF, NULL), 1,
                "a repo of the org below missing its parent's required standard");
    expect_output("error standard-missing", 1, "the parent's requirement reaches the org below");
    expect_standard_named(kit_root, "kit", 1, "the finding names the parent's standard");
    expect_standard_named(base_root, "base", 0, "the org below's own standard is implemented");
    snprintf(implements, sizeof implements, ",\"implements\":[%s,%s]", base_entry, kit_entry);
    app_file(file, "app", "gamma", implements);
    commit_file("gamma-app", "repo.json", file);
    expect_exit(naula("check", "--repo", repo, "--ref", DEVELOPMENT_REF, NULL), 0,
                "a repo of the org below implementing both orgs' standards");
    expect_output("standard-missing", 0, "nothing is missing");
    make_app_implementing(kit_root, "{\"name\":\"kit\",\"version\":1}");
    expect_exit(check_app_at(DEVELOPMENT_REF), 0, "the org below's requirement never reaches its parent's repos");
    expect_output("standard-missing", 0, "the parent's repo needs only the parent's standards");
}

static void a_registry_implementing_its_own_required_standards_is_accepted(void) {
    start_case();
    char root[65];
    const char *owned = ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1,\"required\":true}]";
    make_standards_repo("std", 201, "alpha", owned, root);
    char extra[256];
    requiring(extra, sizeof extra, root, 201);
    char alpha[65];
    make_requiring_org("alpha-docs", 101, "alpha", extra, alpha);
    char entry[512];
    implements_entry(entry, sizeof entry, root, 201, "{\"name\":\"kit\",\"version\":1}");
    char declaration[1024];
    snprintf(declaration, sizeof declaration, "%s,\"implements\":[%s]", owned, entry);
    char file[TEXT_SIZE];
    app_file(file, "std", "alpha", declaration);
    commit_file("std", "repo.json", file);
    char repo[1024];
    path_in(repo, "std");
    expect_exit(naula("check", "--repo", repo, "--ref", DEVELOPMENT_REF, NULL), 0,
                "a registry implementing its own required standards passes on development");
    expect_output("standard-", 0, "nothing is reported of its own standards");
}

static void a_required_registry_unreadable_is_unverifiable(void) {
    start_case();
    char root[65];
    make_org_requiring_kit(root);
    make_app_implementing(root, NULL);
    served(201)->timed_out = 1;
    expect_exit(check_app_at(DEVELOPMENT_REF), 1, "an unread required registry fails on development");
    expect_output("error standard-unverifiable", 1, "the gate cannot prove the required standards there");
    expect_output("standard-missing", 0, "an unread registry reports nothing missing");
    expect_exit(check_app_at(FEATURE_REF), 0, "an unread required registry passes elsewhere");
    expect_output("warning standard-unverifiable", 1, "elsewhere it is warned");
}

#define KIT_AT_ONE "{\"name\":\"kit\",\"version\":1,\"oldest\":1,\"required\":true}"

/** `registry`'s repo.json owning `owned` and implementing `items` of its own standards. */
static void self_implementing_file(char *out, const char *root, const char *owned, const char *items) {
    char entry[512];
    char declaration[1024];
    implements_entry(entry, sizeof entry, root, 201, items);
    snprintf(declaration, sizeof declaration, ",\"standards\":[%s],\"implements\":[%s]", owned, entry);
    app_file(out, "std", "alpha", declaration);
}

/**
 * A registry `std` of alpha, which requires it, owning kit at version 1 and implementing it, with the clone `local` a
 * change is committed in, so its served tip stays the one before; that tip goes to `before`.
 */
static void make_self_implementing_registry(char root[65], char before[65]) {
    start_case();
    make_standards_repo("std", 201, "alpha", ",\"standards\":[" KIT_AT_ONE "]", root);
    char extra[256];
    requiring(extra, sizeof extra, root, 201);
    char alpha[65];
    make_requiring_org("alpha-docs", 101, "alpha", extra, alpha);
    char file[TEXT_SIZE];
    self_implementing_file(file, root, KIT_AT_ONE, "{\"name\":\"kit\",\"version\":1}");
    commit_file("std", "repo.json", file);
    char registry[1024];
    path_in(registry, "std");
    revision(registry, "HEAD", before);
    char local[1024];
    clone_of("std", "local", local);
}

static int check_registry_change(const char *root, const char *before, const char *ref, const char *owned,
                                 const char *items) {
    char file[TEXT_SIZE];
    self_implementing_file(file, root, owned, items);
    commit_file("local", "repo.json", file);
    char local[1024];
    path_in(local, "local");
    return naula("check", "--repo", local, "--home", "forge:201", "--previous", before, "--ref", ref, NULL);
}

static void a_registry_raises_a_standard_and_its_own_item_in_one_push(void) {
    char root[65];
    char before[65];
    make_self_implementing_registry(root, before);
    expect_exit(check_registry_change(root, before, DEVELOPMENT_REF,
                                      "{\"name\":\"kit\",\"version\":2,\"oldest\":1,\"required\":true}",
                                      "{\"name\":\"kit\",\"version\":2}"),
                0, "a standard and its own item raised in one push");
    expect_output("standard-", 0, "nothing is reported of the raised standard");
}

static void a_registry_raising_a_standard_alone_is_behind_itself(void) {
    char root[65];
    char before[65];
    make_self_implementing_registry(root, before);
    const char *raised = "{\"name\":\"kit\",\"version\":2,\"oldest\":1,\"required\":true}";
    expect_exit(check_registry_change(root, before, DEVELOPMENT_REF, raised, "{\"name\":\"kit\",\"version\":1}"), 1,
                "a standard raised above its own item fails on development");
    expect_output("error standard-behind", 1, "its own item is behind the change");
    expect_standard_named(root, "kit", 1, "the finding names the raised standard");
    char local[1024];
    path_in(local, "local");
    expect_exit(naula("check", "--repo", local, "--home", "forge:201", "--previous", before, "--ref", FEATURE_REF, NULL),
                0, "a standard raised above its own item passes on a feature branch");
    expect_output("note standard-behind", 1, "it is noted there");
}

static void a_registry_adds_and_retires_a_required_standard_with_its_own_item(void) {
    char root[65];
    char before[65];
    make_self_implementing_registry(root, before);
    const char *tools = KIT_AT_ONE ",{\"name\":\"tools\",\"version\":1,\"oldest\":1,\"required\":true}";
    expect_exit(check_registry_change(root, before, DEVELOPMENT_REF, tools,
                                      "{\"name\":\"kit\",\"version\":1},{\"name\":\"tools\",\"version\":1}"),
                0, "a required standard added with its own item");
    expect_output("standard-", 0, "nothing is reported of the added standard");
    expect_exit(check_registry_change(root, before, DEVELOPMENT_REF, tools, "{\"name\":\"kit\",\"version\":1}"), 1,
                "a required standard added without its own item");
    expect_output("error standard-missing", 1, "the registry must implement what it requires");
    expect_standard_named(root, "tools", 1, "the finding names the added standard");
    expect_exit(check_registry_change(root, before, DEVELOPMENT_REF,
                                      "{\"name\":\"kit\",\"version\":1,\"oldest\":1,\"required\":true,\"retired\":"
                                      "\"S-9\"},{\"name\":\"tools\",\"version\":1,\"oldest\":1}",
                                      "{\"name\":\"tools\",\"version\":1}"),
                0, "a standard retired with its own item deleted");
    expect_output("standard-", 0, "nothing is reported of the retired standard");
}

static void a_registry_dropping_an_unretired_standard_with_its_own_item_is_refused(void) {
    char root[65];
    char before[65];
    make_self_implementing_registry(root, before);
    expect_exit(check_registry_change(root, before, DEVELOPMENT_REF,
                                      "{\"name\":\"tools\",\"version\":1,\"oldest\":1}",
                                      "{\"name\":\"tools\",\"version\":1}"),
                1, "an unretired standard dropped with its own item");
    expect_output("error standard-dropped", 1, "its own change is judged against the previous version");
    expect_standard_named(root, "kit", 1, "the finding names the dropped standard");
}

/** The copy `std-fork` at forge:301, in alpha beside the registry, with `declaration` committed at its own tip. */
static int check_copy(const char *declaration, const char *previous) {
    char file[TEXT_SIZE];
    snprintf(file, sizeof file,
             "{\"format\":4,\"name\":\"std-fork\",\"importName\":\"std\",\"homes\":[{\"provider\":\"forge\","
             "\"account\":\"alpha\"}]%s}\n",
             declaration);
    commit_file("std-fork", "repo.json", file);
    char copy[1024];
    path_in(copy, "std-fork");
    return naula("check", "--repo", copy, "--home", "forge:301", "--ref", DEVELOPMENT_REF,
                 previous == NULL ? NULL : "--previous", previous, NULL);
}

static void a_copy_of_the_registry_never_decides_what_the_org_requires_of_it(void) {
    char root[65];
    char before[65];
    make_self_implementing_registry(root, before);
    char copy[1024];
    clone_of("std", "std-fork", copy);
    serve(301, "alpha", "std-fork", "std-fork", NULL);
    expect_exit(check_copy(",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]",
                           before),
                1, "a copy that stops requiring a standard");
    expect_output("error standard-missing", 1, "the registry's tip says what is required, not the copy");
    expect_standard_named(root, "kit", 1, "the finding names the required standard");
    expect_exit(check_copy("", NULL), 1, "a copy declaring no standards, with no previous tip");
    expect_output("error standard-missing", 1, "declaring none requires no less");
}

static void a_mirror_of_the_registry_is_judged_as_the_registry(void) {
    start_case();
    char root[65];
    char file[TEXT_SIZE];
    homes_file(file, "std", "alpha", "beta", ",\"standards\":[" KIT_AT_ONE "]");
    const char *files[] = {"repo.json", file, NULL};
    make_repo("std", files);
    serve(201, "alpha", "std", "std", NULL);
    char registry[1024];
    path_in(registry, "std");
    root_commit(registry, root);
    char extra[256];
    char org[65];
    requiring(extra, sizeof extra, root, 201);
    make_requiring_org("alpha-docs", 101, "alpha", extra, org);
    make_requiring_org("beta-docs", 102, "beta", extra, org);
    bare_clone("std", "beta-std.git");
    serve(202, "beta", "std", "beta-std.git", NULL);
    char before[65];
    revision(registry, "HEAD", before);
    char local[1024];
    clone_of("std", "local", local);
    char entry[512];
    char declaration[1024];
    implements_entry(entry, sizeof entry, root, 201,
                     "{\"name\":\"kit\",\"version\":1},{\"name\":\"tools\",\"version\":1}");
    snprintf(declaration, sizeof declaration, ",\"standards\":[%s,%s],\"implements\":[%s]", KIT_AT_ONE,
             "{\"name\":\"tools\",\"version\":1,\"oldest\":1,\"required\":true}", entry);
    homes_file(file, "std", "alpha", "beta", declaration);
    commit_file("local", "repo.json", file);
    expect_exit(naula("check", "--repo", local, "--home", "forge:202", "--previous", before, "--ref", DEVELOPMENT_REF,
                      NULL),
                0, "a standard added through the registry's mirror with its own item");
    expect_output("standard-", 0, "nothing is reported of it");
    snprintf(declaration, sizeof declaration, ",\"standards\":[%s,%s]", KIT_AT_ONE,
             "{\"name\":\"tools\",\"version\":1,\"oldest\":1,\"required\":true}");
    homes_file(file, "std", "alpha", "beta", declaration);
    commit_file("local", "repo.json", file);
    expect_exit(naula("check", "--repo", local, "--home", "forge:202", "--previous", before, "--ref", DEVELOPMENT_REF,
                      NULL),
                1, "a standard added through the mirror without its own item");
    expect_standard_named(root, "tools", 1, "the change itself says what the registry requires");
}

static void a_registry_naming_a_standard_it_does_not_declare_is_told_of_the_change(void) {
    char root[65];
    char before[65];
    make_self_implementing_registry(root, before);
    expect_exit(check_registry_change(root, before, FEATURE_REF, KIT_AT_ONE,
                                      "{\"name\":\"kit\",\"version\":1},{\"name\":\"tools\",\"version\":1}"),
                1, "an own item naming a standard the change does not declare");
    expect_output("error standard-unsupported", 1, "it is unsupported");
    expect_output("this change declares no standard \"tools\"", 1, "the message names the change, not the tip");
}

/** The registry at forge:201, hidden from this run, is an error on the working branch alone, naming both reasons. */
static void expect_hidden_registry(void) {
    expect_exit(check_app_at(DEVELOPMENT_REF), 1, "a hidden registry fails on development");
    expect_output("error standard-unverifiable", 1, "the gate cannot prove the standards there");
    expect_output("is gone, or this credential cannot read it", 1, "the finding names both reasons");
    expect_exit(check_app_at(FEATURE_REF), 0, "a hidden registry passes elsewhere");
    expect_output("warning standard-unverifiable", 1, "elsewhere it is warned");
    expect_output("is gone, or this credential cannot read it", 1, "the warning names both reasons");
    expect_output("standard-unresolved", 0, "a hidden registry is never unresolved");
}

static void a_required_registry_no_credential_can_read_is_unverifiable(void) {
    start_case();
    char root[65];
    make_org_requiring_kit(root);
    make_app_implementing(root, NULL);
    served(201)->gone = 1;
    expect_hidden_registry();
    expect_output("standard-missing", 0, "a hidden registry reports nothing missing");
    served(201)->gone = 0;
    served(201)->forbidden = 1;
    expect_hidden_registry();
}

static void an_implementation_of_a_registry_no_credential_can_read_is_unverifiable(void) {
    start_case();
    char root[65];
    make_standards_repo("std", 201, "registry", ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    make_app_implementing(root, "{\"name\":\"kit\",\"version\":1}");
    served(201)->gone = 1;
    expect_hidden_registry();
    served(201)->gone = 0;
    served(201)->forbidden = 1;
    expect_hidden_registry();
    served(201)->forbidden = 0;
    expect_exit(check_app_at(DEVELOPMENT_REF), 0, "the same entry passes once the registry is read");
    served(201)->gone = 1;
    expect_hidden_registry();
}

static void an_implementation_whose_home_serves_another_repo_is_unresolved(void) {
    start_case();
    char root[65];
    make_standards_repo("std", 201, "registry", ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    make_app_implementing("0123456789abcdef0123456789abcdef01234567", "{\"name\":\"kit\",\"version\":1}");
    expect_exit(check_app_at(FEATURE_REF), 1, "an entry whose home serves another repo fails everywhere");
    expect_output("error standard-unresolved", 1, "the home answered, so the entry is wrong");
}

static void a_dependency_no_credential_can_read_stays_unresolved(void) {
    start_case();
    char root[65];
    char tip[65];
    make_standards_repo("std", 201, "registry", ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    char standard[1024];
    path_in(standard, "std");
    revision(standard, "HEAD", tip);
    pin_app_at(root, tip, NULL, 1);
    served(201)->gone = 1;
    expect_exit(check_app_at(FEATURE_REF), 1, "a dependency answering 404 fails everywhere");
    expect_output("error dependency-unresolved", 1, "a pin that cannot be read is an error");
    served(201)->gone = 0;
    served(201)->forbidden = 1;
    expect_exit(check_app_at(FEATURE_REF), 1, "a dependency answering 403 fails everywhere");
    expect_output("error dependency-unresolved", 1, "a pin the credential cannot read is an error");
}

static void expect_spent_registry(void) {
    here.environment[0] = "NAULA_TEST_FORGE_SPENT_AT=201";
    expect_exit(check_app_at(DEVELOPMENT_REF), 1, "a registry past the request budget fails on development");
    expect_output("error standard-unverifiable", 1, "the gate cannot prove the standards there");
    expect_exit(check_app_at(FEATURE_REF), 0, "a registry past the request budget passes elsewhere");
    expect_output("warning standard-unverifiable", 1, "elsewhere it is warned");
    expect_output("rate_limited", 1, "the warning names the spent budget");
    expect_output("this credential cannot read it", 0, "the credential is not blamed");
    here.environment[0] = NULL;
}

static void a_registry_whose_host_budget_is_spent_is_unverifiable(void) {
    start_case();
    char root[65];
    make_standards_repo("std", 201, "registry", ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    make_app_implementing(root, "{\"name\":\"kit\",\"version\":1}");
    expect_spent_registry();
    start_case();
    make_org_requiring_kit(root);
    make_app_implementing(root, NULL);
    expect_spent_registry();
}

static void a_dependency_whose_host_budget_is_spent_stays_unresolved(void) {
    start_case();
    char root[65];
    char tip[65];
    make_standards_repo("std", 201, "registry", ",\"standards\":[{\"name\":\"kit\",\"version\":1,\"oldest\":1}]", root);
    char standard[1024];
    path_in(standard, "std");
    revision(standard, "HEAD", tip);
    pin_app_at(root, tip, NULL, 1);
    here.environment[0] = "NAULA_TEST_FORGE_SPENT_AT=201";
    expect_exit(check_app_at(FEATURE_REF), 1, "a dependency past the request budget fails everywhere");
    expect_output("error dependency-unresolved", 1, "a pin that cannot be read is an error");
    here.environment[0] = NULL;
}

typedef struct test_entry {
    const char *name;
    void (*run)(void);
} test_entry;

static const test_entry tests[] = {
    {"a_home_the_push_admits_is_still_proposed", a_home_the_push_admits_is_still_proposed},
    {"an_ordinary_push_with_a_home_in_another_org_passes", an_ordinary_push_with_a_home_in_another_org_passes},
    {"a_new_branch_at_the_working_tip_proposes_nothing", a_new_branch_at_the_working_tip_proposes_nothing},
    {"a_new_branch_at_the_working_tip_with_an_unheard_other_home_passes",
     a_new_branch_at_the_working_tip_with_an_unheard_other_home_passes},
    {"a_new_branch_with_a_commit_meets_the_working_branch", a_new_branch_with_a_commit_meets_the_working_branch},
    {"a_copy_reads_only_its_own_org", a_copy_reads_only_its_own_org},
    {"an_unreadable_home_of_the_original_is_unverifiable", an_unreadable_home_of_the_original_is_unverifiable},
    {"a_force_push_whose_previous_tip_is_gone_is_warned", a_force_push_whose_previous_tip_is_gone_is_warned},
    {"a_force_push_dropping_the_file_is_refused_when_the_previous_tip_is_fetched",
     a_force_push_dropping_the_file_is_refused_when_the_previous_tip_is_fetched},
    {"a_red_push_proposing_a_home_becomes_the_next_push_base",
     a_red_push_proposing_a_home_becomes_the_next_push_base},
    {"a_red_push_stating_an_id_becomes_the_next_push_base", a_red_push_stating_an_id_becomes_the_next_push_base},
    {"a_force_pushed_stated_id_at_a_home_of_the_original_is_refused",
     a_force_pushed_stated_id_at_a_home_of_the_original_is_refused},
    {"a_force_pushed_stated_id_dropping_the_other_home_is_refused",
     a_force_pushed_stated_id_dropping_the_other_home_is_refused},
    {"a_merge_never_hides_an_adopted_ancestor", a_merge_never_hides_an_adopted_ancestor},
    {"a_personal_account_proposed_as_a_home_is_refused", a_personal_account_proposed_as_a_home_is_refused},
    {"a_force_push_adding_an_unheld_home_is_refused", a_force_push_adding_an_unheld_home_is_refused},
    {"a_copy_of_the_declaring_repo_in_its_account_claims_nothing",
     a_copy_of_the_declaring_repo_in_its_account_claims_nothing},
    {"a_web_home_is_warned", a_web_home_is_warned},
    {"a_move_behind_70_versions_is_still_read", a_move_behind_70_versions_is_still_read},
    {"h1_a_copy_serving_its_own_file_never_decides_the_org", h1_a_copy_serving_its_own_file_never_decides_the_org},
    {"h1_a_proposed_home_in_an_unheld_account_is_refused", h1_a_proposed_home_in_an_unheld_account_is_refused},
    {"h2_a_move_behind_33_url_only_commits_is_judged_at_its_home",
     h2_a_move_behind_33_url_only_commits_is_judged_at_its_home},
    {"h3_a_deletion_behind_33_commits_is_refused", h3_a_deletion_behind_33_commits_is_refused},
    {"h4_a_stated_id_at_a_home_of_the_original_is_refused", h4_a_stated_id_at_a_home_of_the_original_is_refused},
    {"h4_a_stated_id_inside_the_original_history_is_refused",
     h4_a_stated_id_inside_the_original_history_is_refused},
    {"h4_a_deletion_after_a_stated_id_is_refused", h4_a_deletion_after_a_stated_id_is_refused},
    {"a_place_that_never_served_x_unstated_may_state_its_first_own_commit",
     a_place_that_never_served_x_unstated_may_state_its_first_own_commit},
    {"a_place_whose_number_was_an_admitted_home_of_x_may_never_state_an_id",
     a_place_whose_number_was_an_admitted_home_of_x_may_never_state_an_id},
    {"a_mirror_never_listed_as_a_home_may_state_its_first_own_commit",
     a_mirror_never_listed_as_a_home_may_state_its_first_own_commit},
    {"with_no_witness_a_stated_id_on_a_new_branch_is_the_single_home_residual",
     with_no_witness_a_stated_id_on_a_new_branch_is_the_single_home_residual},
    {"a_home_outside_the_tree_needs_incoming", a_home_outside_the_tree_needs_incoming},
    {"a_repo_whose_home_no_org_holds_may_propose_any_home", a_repo_whose_home_no_org_holds_may_propose_any_home},
    {"a_home_in_an_account_no_org_holds_needs_incoming",
     a_home_in_an_account_no_org_holds_needs_incoming},
    {"fork_conditions_are_judged_once_at_the_stating_version",
     fork_conditions_are_judged_once_at_the_stating_version},
    {"a_force_push_is_judged_against_base_and_merge_base", a_force_push_is_judged_against_base_and_merge_base},
    {"an_all_zero_previous_falls_back_to_the_merge_base", an_all_zero_previous_falls_back_to_the_merge_base},
    {"home_is_matched_by_lookup_to_account_and_id", home_is_matched_by_lookup_to_account_and_id},
    {"an_unreadable_other_home_warns_and_never_fails", an_unreadable_other_home_warns_and_never_fails},
    {"adoption_required_comes_from_the_declaration", adoption_required_comes_from_the_declaration},
    {"a_check_without_home_notes_home_unknown", a_check_without_home_notes_home_unknown},
    {"a_copy_running_the_check_is_noted_not_a_home_and_judged_by_its_own_accounts_org",
     a_copy_running_the_check_is_noted_not_a_home_and_judged_by_its_own_accounts_org},
    {"check_refuses_a_rebased_root", check_refuses_a_rebased_root},
    {"check_warns_on_a_narrow_at_and_prints_the_line", check_warns_on_a_narrow_at_and_prints_the_line},
    {"check_warns_on_a_url_dependency", check_warns_on_a_url_dependency},
    {"a_literal_names_a_repo_the_org_holds", a_literal_names_a_repo_the_org_holds},
    {"an_org_of_products_may_name_its_repos_in_code", an_org_of_products_may_name_its_repos_in_code},
    {"only_files_where_a_literal_executes_are_checked", only_files_where_a_literal_executes_are_checked},
    {"a_name_after_a_slash_is_a_path", a_name_after_a_slash_is_a_path},
    {"an_owner_and_name_after_a_host_stay_a_literal", an_owner_and_name_after_a_host_stay_a_literal},
    {"a_package_scope_is_no_literal", a_package_scope_is_no_literal},
    {"a_climb_after_an_unknown_variable_is_not_judged", a_climb_after_an_unknown_variable_is_not_judged},
    {"check_refuses_an_owner_repo_literal_outside_exempt_places",
     check_refuses_an_owner_repo_literal_outside_exempt_places},
    {"an_implementation_behind_its_standard_is_a_note_on_a_feature_branch_and_an_error_on_development",
     an_implementation_behind_its_standard_is_a_note_on_a_feature_branch_and_an_error_on_development},
    {"a_pinned_implementation_behind_is_only_noted_on_development",
     a_pinned_implementation_behind_is_only_noted_on_development},
    {"an_implementation_outside_its_standard_is_unsupported", an_implementation_outside_its_standard_is_unsupported},
    {"a_dependency_pinned_behind_its_standard_is_behind", a_dependency_pinned_behind_its_standard_is_behind},
    {"behind_is_an_error_on_the_default_branch_of_a_repo_without_development",
     behind_is_an_error_on_the_default_branch_of_a_repo_without_development},
    {"a_dependency_pinned_below_oldest_is_unsupported_unless_pinned_by_a_task",
     a_dependency_pinned_below_oldest_is_unsupported_unless_pinned_by_a_task},
    {"lowering_or_dropping_a_standard_is_refused_and_raising_oldest_is_noted",
     lowering_or_dropping_a_standard_is_refused_and_raising_oldest_is_noted},
    {"an_item_below_version_is_behind_per_name", an_item_below_version_is_behind_per_name},
    {"an_item_naming_a_name_the_repo_does_not_own_is_unsupported", an_item_naming_a_name_the_repo_does_not_own_is_unsupported},
    {"an_item_naming_a_retired_name_is_unsupported", an_item_naming_a_retired_name_is_unsupported},
    {"deleting_an_entry_not_retired_at_the_base_is_dropped", deleting_an_entry_not_retired_at_the_base_is_dropped},
    {"a_required_standard_with_no_item_is_missing_on_the_working_branch", a_required_standard_with_no_item_is_missing_on_the_working_branch},
    {"a_required_standard_with_no_item_is_a_note_elsewhere", a_required_standard_with_no_item_is_a_note_elsewhere},
    {"a_waived_item_is_noted_every_run", a_waived_item_is_noted_every_run},
    {"an_org_below_inherits_the_required_standards_repos", an_org_below_inherits_the_required_standards_repos},
    {"a_required_registry_unreadable_is_unverifiable", a_required_registry_unreadable_is_unverifiable},
    {"a_registry_raises_a_standard_and_its_own_item_in_one_push",
     a_registry_raises_a_standard_and_its_own_item_in_one_push},
    {"a_registry_raising_a_standard_alone_is_behind_itself",
     a_registry_raising_a_standard_alone_is_behind_itself},
    {"a_registry_adds_and_retires_a_required_standard_with_its_own_item",
     a_registry_adds_and_retires_a_required_standard_with_its_own_item},
    {"a_registry_dropping_an_unretired_standard_with_its_own_item_is_refused",
     a_registry_dropping_an_unretired_standard_with_its_own_item_is_refused},
    {"a_copy_of_the_registry_never_decides_what_the_org_requires_of_it",
     a_copy_of_the_registry_never_decides_what_the_org_requires_of_it},
    {"a_mirror_of_the_registry_is_judged_as_the_registry",
     a_mirror_of_the_registry_is_judged_as_the_registry},
    {"a_registry_naming_a_standard_it_does_not_declare_is_told_of_the_change",
     a_registry_naming_a_standard_it_does_not_declare_is_told_of_the_change},
    {"a_registry_whose_host_budget_is_spent_is_unverifiable",
     a_registry_whose_host_budget_is_spent_is_unverifiable},
    {"a_dependency_whose_host_budget_is_spent_stays_unresolved",
     a_dependency_whose_host_budget_is_spent_stays_unresolved},
    {"a_required_registry_no_credential_can_read_is_unverifiable",
     a_required_registry_no_credential_can_read_is_unverifiable},
    {"an_implementation_of_a_registry_no_credential_can_read_is_unverifiable",
     an_implementation_of_a_registry_no_credential_can_read_is_unverifiable},
    {"an_implementation_whose_home_serves_another_repo_is_unresolved",
     an_implementation_whose_home_serves_another_repo_is_unresolved},
    {"a_dependency_no_credential_can_read_stays_unresolved",
     a_dependency_no_credential_can_read_stays_unresolved},
    {"a_registry_implementing_its_own_required_standards_is_accepted",
     a_registry_implementing_its_own_required_standards_is_accepted},
    {"an_implementation_whose_standard_is_half_heard_is_unverifiable",
     an_implementation_whose_standard_is_half_heard_is_unverifiable},
    {"a_pin_whose_standard_is_half_heard_is_unverifiable",
     a_pin_whose_standard_is_half_heard_is_unverifiable},
    {"a_pin_whose_listed_home_is_silent_is_unverifiable", a_pin_whose_listed_home_is_silent_is_unverifiable},
    {"a_pin_answered_only_from_the_cache_is_unverifiable",
     a_pin_answered_only_from_the_cache_is_unverifiable},
    {"an_implementation_naming_part_of_its_homes_is_narrow",
     an_implementation_naming_part_of_its_homes_is_narrow},
    {"a_force_push_lowering_the_standard_is_judged_against_the_replaced_tip",
     a_force_push_lowering_the_standard_is_judged_against_the_replaced_tip},
    {"a_pin_above_its_standards_tip_says_the_standard_was_lowered",
     a_pin_above_its_standards_tip_says_the_standard_was_lowered},
    {"a_pin_whose_file_cannot_be_read_is_unresolved",
     a_pin_whose_file_cannot_be_read_is_unresolved},
    {"a_pin_by_url_to_a_standard_repo_is_judged",
     a_pin_by_url_to_a_standard_repo_is_judged},
    {"an_undecided_working_branch_is_warned",
     an_undecided_working_branch_is_warned},
    {"the_clone_decides_the_working_branch_without_a_place",
     the_clone_decides_the_working_branch_without_a_place},
    {"siblings_clones_nested_paths", siblings_clones_nested_paths},
    {"a_first_check_never_starts_git_for_each_commit", a_first_check_never_starts_git_for_each_commit},
    {"siblings_refuses_a_copy", siblings_refuses_a_copy},
    {"siblings_places_what_nested_names_at_the_dependencys_own_commits",
     siblings_places_what_nested_names_at_the_dependencys_own_commits},
    {"a_nested_name_the_dependency_does_not_list_is_refused", a_nested_name_the_dependency_does_not_list_is_refused},
    {"a_copied_entry_is_warned_of", a_copied_entry_is_warned_of},
    {"a_nested_name_never_means_a_copied_entry", a_nested_name_never_means_a_copied_entry},
    {"a_nested_name_of_two_entries_is_refused", a_nested_name_of_two_entries_is_refused},
    {"nested_dependencies_on_disk_need_no_home", nested_dependencies_on_disk_need_no_home},
    {"nested_dependencies_without_a_path_need_no_home_once_there",
     nested_dependencies_without_a_path_need_no_home_once_there},
    {"a_dead_home_of_one_dependency_blocks_no_other", a_dead_home_of_one_dependency_blocks_no_other},
    {"a_home_that_is_down_is_no_error_of_a_nested_name", a_home_that_is_down_is_no_error_of_a_nested_name},
    {"an_entry_that_cannot_be_read_blocks_no_other_name", an_entry_that_cannot_be_read_blocks_no_other_name},
    {"an_unreadable_entry_before_the_one_named_is_passed_over", an_unreadable_entry_before_the_one_named_is_passed_over},
    {"nested_is_read_from_the_commit_and_never_from_the_hosts_word",
     nested_is_read_from_the_commit_and_never_from_the_hosts_word},
    {"nested_beside_a_url_is_refused_by_check_too", nested_beside_a_url_is_refused_by_check_too},
    {"a_copied_entry_deeper_down_is_named_whole", a_copied_entry_deeper_down_is_named_whole},
    {"update_moves_every_dependency_to_the_tip_of_its_branch", update_moves_every_dependency_to_the_tip_of_its_branch},
    {"update_never_moves_a_pin_back_or_aside", update_never_moves_a_pin_back_or_aside},
    {"update_leaves_a_pin_its_task_holds", update_leaves_a_pin_its_task_holds},
    {"update_moves_a_repo_not_on_naula_only_when_named", update_moves_a_repo_not_on_naula_only_when_named},
    {"update_turns_copied_entries_into_nested", update_turns_copied_entries_into_nested},
    {"update_names_every_home_in_at", update_names_every_home_in_at},
    {"update_keeps_a_copy_inside_a_copy_that_stays",
     update_keeps_a_copy_inside_a_copy_that_stays},
    {"update_names_homes_that_diverged",
     update_names_homes_that_diverged},
    {"update_ends_red_on_a_rewritten_history_of_a_nested_repo",
     update_ends_red_on_a_rewritten_history_of_a_nested_repo},
    {"update_says_a_folder_is_unknown_where_a_home_is_down",
     update_says_a_folder_is_unknown_where_a_home_is_down},
    {"update_folds_no_copy_that_says_more_than_its_place",
     update_folds_no_copy_that_says_more_than_its_place},
    {"update_keeps_a_home_that_is_only_down",
     update_keeps_a_home_that_is_only_down},
    {"update_leaves_a_pin_whose_new_commit_drops_a_nested_name",
     update_leaves_a_pin_whose_new_commit_drops_a_nested_name},
    {"update_goes_on_past_a_home_that_is_down",
     update_goes_on_past_a_home_that_is_down},
    {"update_keeps_the_folder_of_a_dependency_that_changed_its_name",
     update_keeps_the_folder_of_a_dependency_that_changed_its_name},
    {"update_says_why_a_copy_stays",
     update_says_why_a_copy_stays},
    {"update_takes_the_newest_commit_that_passed", update_takes_the_newest_commit_that_passed},
    {"update_leaves_a_pin_where_nothing_newer_passed", update_leaves_a_pin_where_nothing_newer_passed},
    {"update_takes_the_tip_of_a_repo_without_ci", update_takes_the_tip_of_a_repo_without_ci},
    {"update_never_goes_back_to_an_older_passed_commit", update_never_goes_back_to_an_older_passed_commit},
    {"update_never_goes_aside_to_a_passed_commit_without_the_pin",
     update_never_goes_aside_to_a_passed_commit_without_the_pin},
    {"update_says_when_checks_cannot_be_read", update_says_when_checks_cannot_be_read},
    {"update_counts_a_green_run_on_another_branch", update_counts_a_green_run_on_another_branch},
    {"update_judges_a_repo_not_on_naula_by_the_same_rule", update_judges_a_repo_not_on_naula_by_the_same_rule},
    {"update_goes_by_the_file_of_the_commit_it_takes", update_goes_by_the_file_of_the_commit_it_takes},
    {"update_keeps_the_folder_by_the_name_of_the_commit_it_takes",
     update_keeps_the_folder_by_the_name_of_the_commit_it_takes},
    {"update_looks_at_no_more_than_fifty_commits", update_looks_at_no_more_than_fifty_commits},
    {"update_takes_a_commit_that_passed_at_one_home",
     update_takes_a_commit_that_passed_at_one_home},
    {"update_takes_the_tip_where_no_home_has_ci",
     update_takes_the_tip_where_no_home_has_ci},
    {"update_names_the_gravest_answer_of_its_homes",
     update_names_the_gravest_answer_of_its_homes},
    {"update_leaves_a_pin_where_a_home_cannot_be_read",
     update_leaves_a_pin_where_a_home_cannot_be_read},
    {"update_leaves_a_pin_where_a_home_was_not_heard",
     update_leaves_a_pin_where_a_home_was_not_heard},
    {"update_judges_each_home_on_its_own_development_branch",
     update_judges_each_home_on_its_own_development_branch},
    {"update_moves_by_another_host_where_one_is_spent",
     update_moves_by_another_host_where_one_is_spent},
    {"update_leaves_a_pin_where_a_spent_host_may_know_more",
     update_leaves_a_pin_where_a_spent_host_may_know_more},
    {"update_needs_no_host_after_the_checks", update_needs_no_host_after_the_checks},
    {"update_moves_a_repo_whose_file_was_never_naulas",
     update_moves_a_repo_whose_file_was_never_naulas},
    {"update_counts_the_commits_of_the_branchs_own_line",
     update_counts_the_commits_of_the_branchs_own_line},
    {"update_names_the_commit_whose_nested_names_fail",
     update_names_the_commit_whose_nested_names_fail},
    {"update_never_takes_a_tip_that_dropped_its_ci",
     update_never_takes_a_tip_that_dropped_its_ci},
    {"update_never_takes_a_commit_whose_file_cannot_be_read",
     update_never_takes_a_commit_whose_file_cannot_be_read},
    {"update_asks_a_home_that_is_gone_once_more_than_resolving_does",
     update_asks_a_home_that_is_gone_once_more_than_resolving_does},
    {"update_asks_a_spent_host_once_and_leaves_the_rest", update_asks_a_spent_host_once_and_leaves_the_rest},
    {"a_copy_never_rewrites_the_true_repos_file", a_copy_never_rewrites_the_true_repos_file},
    {"sync_is_a_no_op_on_a_laid_out_root", sync_is_a_no_op_on_a_laid_out_root},
    {"hold_adds_an_org_and_lays_it_out", hold_adds_an_org_and_lays_it_out},
    {"init_keeps_the_quiet_list_of_a_root_not_yet_made", init_keeps_the_quiet_list_of_a_root_not_yet_made},
    {"a_released_orgs_link_goes_with_the_last_of_its_clones", a_released_orgs_link_goes_with_the_last_of_its_clones},
    {"an_empty_repo_named_like_an_org_is_only_noted", an_empty_repo_named_like_an_org_is_only_noted},
    {"an_org_four_levels_down_is_found_again", an_org_four_levels_down_is_found_again},
    {"a_plain_folder_the_clones_leave_makes_way_for_the_orgs_link",
     a_plain_folder_the_clones_leave_makes_way_for_the_orgs_link},
    {"a_plain_folder_with_a_persons_file_keeps_the_orgs_place",
     a_plain_folder_with_a_persons_file_keeps_the_orgs_place},
    {"a_category_of_an_orgs_name_makes_way_once_its_rule_is_changed",
     a_category_of_an_orgs_name_makes_way_once_its_rule_is_changed},
    {"a_renamed_entry_leaves_no_folder_of_the_org_inside_it", a_renamed_entry_leaves_no_folder_of_the_org_inside_it},
    {"a_released_orgs_link_goes_with_the_last_clone_of_the_org_inside_it",
     a_released_orgs_link_goes_with_the_last_clone_of_the_org_inside_it},
    {"what_a_released_org_leaves_is_named_once_another_takes_its_name",
     what_a_released_org_leaves_is_named_once_another_takes_its_name},
    {"release_removes_an_orgs_links_but_never_a_dirty_clone", release_removes_an_orgs_links_but_never_a_dirty_clone},
    {"clone_names_the_folder_by_twelve_hex", clone_names_the_folder_by_twelve_hex},
    {"siblings_refuses_a_link_in_its_own_siblings_folder", siblings_refuses_a_link_in_its_own_siblings_folder},
    {"siblings_refuses_a_link_a_dependency_tracks", siblings_refuses_a_link_a_dependency_tracks},
    {"siblings_compares_paths_ignoring_case", siblings_compares_paths_ignoring_case},
    {"siblings_checks_every_commit_on_its_own_home_before_cloning",
     siblings_checks_every_commit_on_its_own_home_before_cloning},
    {"siblings_stops_a_fetch_past_its_byte_limit", siblings_stops_a_fetch_past_its_byte_limit},
    {"siblings_removes_a_held_temporary_pack_of_a_stopped_fetch", siblings_removes_a_held_temporary_pack_of_a_stopped_fetch},
    {"siblings_keeps_a_temporary_pack_that_was_there_before_the_fetch",
     siblings_keeps_a_temporary_pack_that_was_there_before_the_fetch},
    {"siblings_waits_for_another_runs_lock_on_the_history_cache",
     siblings_waits_for_another_runs_lock_on_the_history_cache},
    {"siblings_fetches_beside_a_lock_file_no_run_holds", siblings_fetches_beside_a_lock_file_no_run_holds},
    {"siblings_fetches_into_one_cache_one_run_at_a_time", siblings_fetches_into_one_cache_one_run_at_a_time},
    {"sync_refuses_while_a_listed_repo_is_unread", sync_refuses_while_a_listed_repo_is_unread},
    {"clone_of_a_refused_repo_writes_nothing", clone_of_a_refused_repo_writes_nothing},
    {"check_passes_the_adoption_of_an_existing_repo", check_passes_the_adoption_of_an_existing_repo},
    {"check_refuses_a_shallow_checkout", check_refuses_a_shallow_checkout},
    {"check_fails_closed_past_its_finding_limit", check_fails_closed_past_its_finding_limit},
    {"check_takes_zeros_as_no_previous", check_takes_zeros_as_no_previous},
    {"check_ignores_an_inherited_git_dir", check_ignores_an_inherited_git_dir},
    {"check_prints_findings_as_json_with_the_verdict", check_prints_findings_as_json_with_the_verdict},
    {"check_exempts_uses_only_as_a_step_key", check_exempts_uses_only_as_a_step_key},
    {"check_reads_a_repo_in_a_folder_named_outside_the_code_page",
     check_reads_a_repo_in_a_folder_named_outside_the_code_page},
    {"sync_resumes_a_move_with_its_memory_bank", sync_resumes_a_move_with_its_memory_bank},
    {"the_folder_of_a_renamed_entry_moves_journalled_with_its_memory_banks",
     the_folder_of_a_renamed_entry_moves_journalled_with_its_memory_banks},
    {"check_counts_an_unheard_home_as_unverifiable", check_counts_an_unheard_home_as_unverifiable},
    {"sync_skips_a_fork_whose_parent_serves_its_id", sync_skips_a_fork_whose_parent_serves_its_id},
    {"sync_keeps_our_repo_when_a_stated_home_holds_another_repo", sync_keeps_our_repo_when_a_stated_home_holds_another_repo},
    {"sync_notes_an_empty_repo_as_unadopted", sync_notes_an_empty_repo_as_unadopted},
    {"init_and_sync_take_a_root_with_a_trailing_separator", init_and_sync_take_a_root_with_a_trailing_separator},
    {"sync_takes_the_lock_before_cloning", sync_takes_the_lock_before_cloning},
    {"sync_keeps_a_linked_copys_checkout_from_a_fork_of_its_id", sync_keeps_a_linked_copys_checkout_from_a_fork_of_its_id},
    {"an_acceptance_is_recorded_though_another_repo_is_refused",
     an_acceptance_is_recorded_though_another_repo_is_refused},
    {"sync_refuses_a_fork_taking_a_checkout_naula_linked", sync_refuses_a_fork_taking_a_checkout_naula_linked},
    {"sync_refuses_an_empty_repo_naula_linked", sync_refuses_an_empty_repo_naula_linked},
    {"release_keeps_an_edited_one_line_rules_file", release_keeps_an_edited_one_line_rules_file},
    {"sync_refuses_a_fork_of_our_name_in_another_held_account",
     sync_refuses_a_fork_of_our_name_in_another_held_account},
    {"sync_moves_nothing_when_our_repo_beside_a_fork_of_its_name_is_made_a_copy",
     sync_moves_nothing_when_our_repo_beside_a_fork_of_its_name_is_made_a_copy},
    {"sync_converges_after_a_home_refused_the_rename", sync_converges_after_a_home_refused_the_rename},
    {"a_home_that_moved_after_the_plan_takes_no_push", a_home_that_moved_after_the_plan_takes_no_push},
    {"a_home_that_moved_after_the_plan_takes_no_rename", a_home_that_moved_after_the_plan_takes_no_rename},
    {"a_home_that_moved_after_the_plan_takes_no_settings", a_home_that_moved_after_the_plan_takes_no_settings},
    {"a_serving_home_that_moved_after_the_plan_gives_no_branches",
     a_serving_home_that_moved_after_the_plan_gives_no_branches},
    {"a_home_that_moved_after_the_plan_is_not_transferred", a_home_that_moved_after_the_plan_is_not_transferred},
    {"a_home_somebody_moved_where_the_file_wants_it_is_taken_by_the_next_sync",
     a_home_somebody_moved_where_the_file_wants_it_is_taken_by_the_next_sync},
    {"a_home_whose_host_still_shows_the_account_it_left_takes_its_settings",
     a_home_whose_host_still_shows_the_account_it_left_takes_its_settings},
    {"no_mirror_is_made_while_the_serving_home_is_elsewhere", no_mirror_is_made_while_the_serving_home_is_elsewhere},
    {"no_mirror_is_made_while_the_serving_home_is_silent", no_mirror_is_made_while_the_serving_home_is_silent},
    {"a_serving_home_left_out_after_its_rename_is_found_again",
     a_serving_home_left_out_after_its_rename_is_found_again},
    {"branches_come_from_the_address_the_serving_home_has_now",
     branches_come_from_the_address_the_serving_home_has_now},
    {"branches_fetched_while_the_address_changed_are_sent_nowhere",
     branches_fetched_while_the_address_changed_are_sent_nowhere},
    {"resolve_prints_tip_and_admitted_as_json", resolve_prints_tip_and_admitted_as_json},
    {"sync_reconciles_from_the_true_tip_and_catches_up_stale_homes",
     sync_reconciles_from_the_true_tip_and_catches_up_stale_homes},
    {"two_homes_extended_while_each_was_down_diverge_and_resolve_prints_the_merge",
     two_homes_extended_while_each_was_down_diverge_and_resolve_prints_the_merge},
    {"rename_is_refused_before_push_when_a_home_has_the_name", rename_is_refused_before_push_when_a_home_has_the_name},
    {"rename_is_refused_for_a_reusable_workflow_repo", rename_is_refused_for_a_reusable_workflow_repo},
    {"a_repo_adopting_and_moving_in_one_version_resolves_and_transfers", a_repo_adopting_and_moving_in_one_version_resolves_and_transfers},
    {"transfer_moves_the_checkout_only_across_orgs", transfer_moves_the_checkout_only_across_orgs},
    {"sync_dry_run_writes_nothing_and_says_what_the_real_run_does", sync_dry_run_writes_nothing_and_says_what_the_real_run_does},
    {"sync_says_the_metadata_members_the_host_took", sync_says_the_metadata_members_the_host_took},
    {"new_and_sync_push_to_no_address_a_host_redirects_to", new_and_sync_push_to_no_address_a_host_redirects_to},
    {"planned_move_creates_the_new_home_and_pushes_every_ref", planned_move_creates_the_new_home_and_pushes_every_ref},
    {"retire_refuses_while_a_dependent_lacks_the_new_home", retire_refuses_while_a_dependent_lacks_the_new_home},
    {"retire_refuses_while_the_old_home_times_out", retire_refuses_while_the_old_home_times_out},
    {"retire_archives_only_after_the_listing_commit_is_pushed", retire_archives_only_after_the_listing_commit_is_pushed},
    {"adopt_keeps_paths_and_repeats", adopt_keeps_paths_and_repeats},
    {"adopt_is_idempotent", adopt_is_idempotent},
    {"adopt_proposes_the_fork_exception_on_a_shared_root", adopt_proposes_the_fork_exception_on_a_shared_root},
    {"adopt_drops_claims_and_place", adopt_drops_claims_and_place},
    {"adopt_takes_the_home_from_an_ssh_remote", adopt_takes_the_home_from_an_ssh_remote},
    {"adopt_shows_no_credential_of_a_remote", adopt_shows_no_credential_of_a_remote},
    {"stamp_finds_the_home_of_an_ssh_clone", stamp_finds_the_home_of_an_ssh_clone},
    {"adopt_takes_the_home_and_the_name_from_the_remote", adopt_takes_the_home_and_the_name_from_the_remote},
    {"adopt_derives_the_id_of_a_dependency_still_on_format_one", adopt_derives_the_id_of_a_dependency_still_on_format_one},
    {"new_creates_every_home_and_the_link", new_creates_every_home_and_the_link},
    {"new_takes_visibility_and_resources_from_the_org", new_takes_visibility_and_resources_from_the_org},
    {"add_writes_id_at_and_commit", add_writes_id_at_and_commit},
    {"reconcile_refuses_a_home_no_held_org_owns", reconcile_refuses_a_home_no_held_org_owns},
    {"reconcile_creates_in_a_held_account_without_acceptance", reconcile_creates_in_a_held_account_without_acceptance},
    {"sync_of_an_org_reconciles_only_its_repos", sync_of_an_org_reconciles_only_its_repos},
    {"adopt_refuses_to_invent_an_org", adopt_refuses_to_invent_an_org},
    {"sync_never_serves_from_a_hint_the_checkout_never_listed",
     sync_never_serves_from_a_hint_the_checkout_never_listed},
    {"sync_pushes_into_a_home_outside_the_root_only_once_accepted",
     sync_pushes_into_a_home_outside_the_root_only_once_accepted},
    {"sync_pushes_into_a_held_accounts_home_without_acceptance",
     sync_pushes_into_a_held_accounts_home_without_acceptance},
    {"sync_never_accepts_a_home_it_only_found", sync_never_accepts_a_home_it_only_found},
    {"transfer_refuses_a_source_never_accepted", transfer_refuses_a_source_never_accepted},
    {"sync_never_serves_from_a_dropped_home_never_accepted", sync_never_serves_from_a_dropped_home_never_accepted},
    {"sync_writes_metadata_only_into_a_home_the_run_may_write",
     sync_writes_metadata_only_into_a_home_the_run_may_write},
    {"check_enforces_only_the_naming_an_org_states", check_enforces_only_the_naming_an_org_states},
    {"naming_applies_downward_to_a_suborg", naming_applies_downward_to_a_suborg},
    {"a_parent_that_does_not_list_the_org_imposes_nothing", a_parent_that_does_not_list_the_org_imposes_nothing},
    {"naming_of_an_org_not_holding_the_account_is_refused", naming_of_an_org_not_holding_the_account_is_refused},
    {"naming_of_an_unheard_org_fails_closed", naming_of_an_unheard_org_fails_closed},
    {"naming_refuses_a_name_another_account_of_the_org_holds", naming_refuses_a_name_another_account_of_the_org_holds},
    {"shared_repo_depending_on_an_application_repo_is_refused", shared_repo_depending_on_an_application_repo_is_refused},
    {"an_org_without_naming_gets_the_shape_only", an_org_without_naming_gets_the_shape_only},
    {"every_naula_remote_naula_sets_carries_naula_at", every_naula_remote_naula_sets_carries_naula_at},
    {"naming_keeps_uniqueness_an_error_in_an_account_the_repo_lists", naming_keeps_uniqueness_an_error_in_an_account_the_repo_lists},
    {"a_repo_whose_account_no_org_holds_gets_the_shape_only", a_repo_whose_account_no_org_holds_gets_the_shape_only},
    {"a_member_of_naming_another_org_cannot_relax_the_accounts_own", a_member_of_naming_another_org_cannot_relax_the_accounts_own},
    {"the_working_tree_cannot_take_a_repo_out_of_its_org", the_working_tree_cannot_take_a_repo_out_of_its_org},
    {"deleting_repo_json_sheds_no_rule", deleting_repo_json_sheds_no_rule},
    {"a_declarer_in_an_account_others_confirm_is_contested", a_declarer_in_an_account_others_confirm_is_contested},
    {"naming_refuses_an_org_nested_past_its_depth", naming_refuses_an_org_nested_past_its_depth},
    {"naming_refuses_orgs_that_name_each_other_as_parents", naming_refuses_orgs_that_name_each_other_as_parents},
    {"an_unreadable_repo_file_in_the_account_fails_closed", an_unreadable_repo_file_in_the_account_fails_closed},
    {"a_format_one_repo_in_the_account_claims_nothing", a_format_one_repo_in_the_account_claims_nothing},
    {"a_second_declaring_repo_in_the_account_is_refused", a_second_declaring_repo_in_the_account_is_refused},
    {"a_dependency_outside_the_orgs_is_never_scanned", a_dependency_outside_the_orgs_is_never_scanned},
    {"a_rename_is_found_under_the_name_it_starts_from", a_rename_is_found_under_the_name_it_starts_from},
    {"moving_out_of_shared_keeps_the_rule_for_that_push", moving_out_of_shared_keeps_the_rule_for_that_push},
    {"repos_merges_an_orgs_repos_by_id_across_its_accounts", repos_merges_an_orgs_repos_by_id_across_its_accounts},
    {"init_clones_once_a_repo_two_accounts_of_its_org_list", init_clones_once_a_repo_two_accounts_of_its_org_list},
    {"init_refuses_a_fork_of_its_id_in_a_second_account_of_its_org",
     init_refuses_a_fork_of_its_id_in_a_second_account_of_its_org},
    {"init_reads_an_adopted_repos_custody_without_its_other_files",
     init_reads_an_adopted_repos_custody_without_its_other_files},
    {"init_reads_the_version_only_a_merge_holds_whatever_git_shows_of_merges",
     init_reads_the_version_only_a_merge_holds_whatever_git_shows_of_merges},
    {"init_reads_a_hundred_versions_of_a_file_without_the_whole_history",
     init_reads_a_hundred_versions_of_a_file_without_the_whole_history},
    {"init_reads_a_repo_whose_file_was_once_a_folder",
     init_reads_a_repo_whose_file_was_once_a_folder},
    {"sync_refuses_a_repo_whose_file_is_a_folder_now", sync_refuses_a_repo_whose_file_is_a_folder_now},
    {"sync_refuses_a_repo_whose_file_is_a_submodule_now", sync_refuses_a_repo_whose_file_is_a_submodule_now},
    {"repos_tries_a_home_again_alone_whose_fetch_beside_others_failed",
     repos_tries_a_home_again_alone_whose_fetch_beside_others_failed},
    {"init_never_reads_a_repo_whose_host_keeps_a_version_of_its_file_back",
     init_never_reads_a_repo_whose_host_keeps_a_version_of_its_file_back},
    {"init_reads_an_unadopted_repos_id_from_its_commits_alone",
     init_reads_an_unadopted_repos_id_from_its_commits_alone},
    {"sync_reads_the_whole_history_where_the_commits_alone_are_broken",
     sync_reads_the_whole_history_where_the_commits_alone_are_broken},
    {"init_never_asks_a_shallow_repo_for_the_commits_it_lacks",
     init_never_asks_a_shallow_repo_for_the_commits_it_lacks},
    {"sync_reads_the_whole_history_where_the_commits_alone_are_too_slow",
     sync_reads_the_whole_history_where_the_commits_alone_are_too_slow},
    {"sync_reads_the_commits_alone_again_after_a_git_was_killed",
     sync_reads_the_commits_alone_again_after_a_git_was_killed},
    {"a_git_killed_over_the_config_leaves_no_host_in_the_commits_store",
     a_git_killed_over_the_config_leaves_no_host_in_the_commits_store},
    {"sync_reads_a_whole_history_again_after_a_git_was_killed",
     sync_reads_a_whole_history_again_after_a_git_was_killed},
    {"sync_never_gives_a_hand_made_clone_of_an_archived_repo_to_a_live_fork",
     sync_never_gives_a_hand_made_clone_of_an_archived_repo_to_a_live_fork},
    {"repos_never_answers_from_an_earlier_fetch_where_the_home_is_now_shallow",
     repos_never_answers_from_an_earlier_fetch_where_the_home_is_now_shallow},
    {"sync_never_gives_an_archived_repos_checkout_to_a_live_fork_in_its_account",
     sync_never_gives_an_archived_repos_checkout_to_a_live_fork_in_its_account},
    {"sync_never_gives_an_archived_repos_checkout_to_a_live_fork_in_another_org",
     sync_never_gives_an_archived_repos_checkout_to_a_live_fork_in_another_org},
    {"init_skips_an_archived_fork_in_the_account_of_the_repo_it_forks",
     init_skips_an_archived_fork_in_the_account_of_the_repo_it_forks},
    {"sync_skips_an_archived_fork_in_the_account_of_another_org",
     sync_skips_an_archived_fork_in_the_account_of_another_org},
    {"repos_lists_an_archived_fork_in_the_account_of_the_repo_it_forks_as_a_copy",
     repos_lists_an_archived_fork_in_the_account_of_the_repo_it_forks_as_a_copy},
    {"init_places_an_archived_repo_whose_file_it_cannot_read",
     init_places_an_archived_repo_whose_file_it_cannot_read},
    {"init_refuses_a_live_repo_whose_file_it_cannot_read", init_refuses_a_live_repo_whose_file_it_cannot_read},
    {"init_skips_an_unadopted_fork_in_a_second_account_of_its_org",
     init_skips_an_unadopted_fork_in_a_second_account_of_its_org},
    {"init_skips_an_archived_fork_in_a_second_account_of_its_org",
     init_skips_an_archived_fork_in_a_second_account_of_its_org},
    {"init_skips_an_unadopted_fork_whose_account_is_listed_first",
     init_skips_an_unadopted_fork_whose_account_is_listed_first},
    {"one_unadopted_id_in_two_accounts_of_its_org_is_refused",
     one_unadopted_id_in_two_accounts_of_its_org_is_refused},
    {"repos_lists_a_copy_in_another_account_with_its_verdict", repos_lists_a_copy_in_another_account_with_its_verdict},
    {"repos_leaves_out_an_account_the_org_does_not_hold", repos_leaves_out_an_account_the_org_does_not_hold},
    {"repos_holds_an_archive_account_its_owner_vouches_for", repos_holds_an_archive_account_its_owner_vouches_for},
    {"owning_one_of_the_two_accounts_confirms_nothing", owning_one_of_the_two_accounts_confirms_nothing},
    {"an_org_also_served_by_a_stranger_captures_no_owned_account",
     an_org_also_served_by_a_stranger_captures_no_owned_account},
    {"a_repo_naming_another_org_wins_over_owning_its_account", a_repo_naming_another_org_wins_over_owning_its_account},
    {"an_owner_the_host_does_not_name_confirms_nothing_and_is_no_complete_list",
     an_owner_the_host_does_not_name_confirms_nothing_and_is_no_complete_list},
    {"two_held_orgs_listing_one_owned_account_hold_neither", two_held_orgs_listing_one_owned_account_hold_neither},
    {"check_never_counts_an_owner_as_a_confirmation", check_never_counts_an_owner_as_a_confirmation},
    {"an_unheard_owner_changes_nothing_laid_out",
     an_unheard_owner_changes_nothing_laid_out},
    {"an_unheard_owner_gives_a_contested_account_to_no_org",
     an_unheard_owner_gives_a_contested_account_to_no_org},
    {"a_stated_home_that_stays_silent_is_still_counted",
     a_stated_home_that_stays_silent_is_still_counted},
    {"a_listing_that_may_hide_repos_removes_nothing",
     a_listing_that_may_hide_repos_removes_nothing},
    {"a_listing_made_with_no_credential_removes_nothing", a_listing_made_with_no_credential_removes_nothing},
    {"an_account_a_repo_confirms_waits_for_no_owner", an_account_a_repo_confirms_waits_for_no_owner},
    {"a_released_orgs_extra_account_waits_for_no_owner", a_released_orgs_extra_account_waits_for_no_owner},
    {"a_refused_role_of_the_declaring_account_keeps_what_is_laid_out",
     a_refused_role_of_the_declaring_account_keeps_what_is_laid_out},
    {"a_refused_role_of_the_extra_account_keeps_what_is_laid_out",
     a_refused_role_of_the_extra_account_keeps_what_is_laid_out},
    {"a_host_that_tells_no_roles_any_more_keeps_what_is_laid_out",
     a_host_that_tells_no_roles_any_more_keeps_what_is_laid_out},
    {"a_refused_role_gives_its_account_to_no_rival", a_refused_role_gives_its_account_to_no_rival},
    {"a_denied_role_of_the_declaring_account_lets_go", a_denied_role_of_the_declaring_account_lets_go},
    {"a_denied_role_of_the_extra_account_lets_go", a_denied_role_of_the_extra_account_lets_go},
    {"a_file_that_lists_an_account_no_more_lets_go", a_file_that_lists_an_account_no_more_lets_go},
    {"a_run_asks_each_accounts_role_once", a_run_asks_each_accounts_role_once},
    {"a_listing_by_another_person_removes_nothing", a_listing_by_another_person_removes_nothing},
    {"a_listing_by_a_host_without_roles_removes_nothing", a_listing_by_a_host_without_roles_removes_nothing},
    {"an_org_moved_by_its_owner_is_done_for_a_member", an_org_moved_by_its_owner_is_done_for_a_member},
    {"an_org_moved_by_its_owner_is_done_for_who_holds_no_credential",
     an_org_moved_by_its_owner_is_done_for_who_holds_no_credential},
    {"a_renamed_org_whose_old_name_is_taken_is_done", a_renamed_org_whose_old_name_is_taken_is_done},
    {"a_move_that_left_a_known_repo_behind_is_not_done", a_move_that_left_a_known_repo_behind_is_not_done},
    {"a_repo_hidden_in_an_extra_account_is_never_called_deleted",
     a_repo_hidden_in_an_extra_account_is_never_called_deleted},
    {"another_persons_org_keeps_no_link_of_his_own", another_persons_org_keeps_no_link_of_his_own},
    {"an_account_its_org_no_longer_lists_is_let_go_beside_a_hiding_one",
     an_account_its_org_no_longer_lists_is_let_go_beside_a_hiding_one},
    {"an_account_its_repo_states_is_let_go_beside_a_hiding_one",
     an_account_its_repo_states_is_let_go_beside_a_hiding_one},
    {"a_release_leaves_a_project_of_the_same_name_alone", a_release_leaves_a_project_of_the_same_name_alone},
    {"a_repo_naming_another_org_lets_go_of_its_account", a_repo_naming_another_org_lets_go_of_its_account},
    {"a_silence_about_the_credential_is_heard_once", a_silence_about_the_credential_is_heard_once},
    {"a_repo_moved_by_hand_to_another_held_org_stays_where_it_is",
     a_repo_moved_by_hand_to_another_held_org_stays_where_it_is},
    {"a_repo_moved_by_hand_to_an_account_no_org_holds_stays_where_it_is",
     a_repo_moved_by_hand_to_an_account_no_org_holds_stays_where_it_is},
    {"a_repo_moved_by_hand_reaches_its_new_org_the_way_the_run_says",
     a_repo_moved_by_hand_reaches_its_new_org_the_way_the_run_says},
    {"a_repo_stating_no_homes_moved_by_hand_is_laid_out_in_its_new_org",
     a_repo_stating_no_homes_moved_by_hand_is_laid_out_in_its_new_org},
    {"a_checkout_the_fault_put_aside_comes_back_once_custody_settles_it",
     a_checkout_the_fault_put_aside_comes_back_once_custody_settles_it},
    {"a_repo_whose_number_goes_unheard_stays_where_it_is", a_repo_whose_number_goes_unheard_stays_where_it_is},
    {"an_unheard_repo_that_confirms_an_account_lets_go_of_nothing",
     an_unheard_repo_that_confirms_an_account_lets_go_of_nothing},
    {"a_declaring_repo_moved_by_hand_changes_nothing", a_declaring_repo_moved_by_hand_changes_nothing},
    {"a_repo_moved_by_hand_beside_a_home_no_org_holds_stays_where_it_is",
     a_repo_moved_by_hand_beside_a_home_no_org_holds_stays_where_it_is},
    {"hold_clears_the_link_naula_made_where_the_org_goes", hold_clears_the_link_naula_made_where_the_org_goes},
    {"hold_refuses_a_link_naula_did_not_make_where_the_org_goes",
     hold_refuses_a_link_naula_did_not_make_where_the_org_goes},
    {"a_hold_killed_after_any_change_is_finished_by_the_next_run_1",
     a_hold_killed_after_any_change_is_finished_by_the_next_run_1},
    {"a_hold_killed_after_any_change_is_finished_by_the_next_run_2",
     a_hold_killed_after_any_change_is_finished_by_the_next_run_2},
    {"a_hold_killed_after_any_change_is_finished_by_the_next_run_3",
     a_hold_killed_after_any_change_is_finished_by_the_next_run_3},
    {"a_hold_killed_after_any_change_is_finished_by_the_next_run_4",
     a_hold_killed_after_any_change_is_finished_by_the_next_run_4},
    {"a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_1",
     a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_1},
    {"a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_2",
     a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_2},
    {"a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_3",
     a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_3},
    {"a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_4",
     a_hold_killed_inside_the_links_removal_is_finished_by_the_next_run_4},
    {"a_dry_run_says_the_link_that_makes_way_for_an_org_once", a_dry_run_says_the_link_that_makes_way_for_an_org_once},
    {"a_settled_fork_never_takes_an_unsettled_repos_checkout", a_settled_fork_never_takes_an_unsettled_repos_checkout},
    {"an_archived_fork_never_takes_the_checkout_of_a_repo_that_left",
     an_archived_fork_never_takes_the_checkout_of_a_repo_that_left},
    {"an_archived_fork_in_the_same_org_never_takes_the_checkout_of_a_repo_that_left",
     an_archived_fork_in_the_same_org_never_takes_the_checkout_of_a_repo_that_left},
    {"an_adopted_fork_never_takes_the_checkout_of_a_repo_that_left",
     an_adopted_fork_never_takes_the_checkout_of_a_repo_that_left},
    {"an_unadopted_fork_never_takes_the_checkout_of_a_repo_that_left",
     an_unadopted_fork_never_takes_the_checkout_of_a_repo_that_left},
    {"a_fork_in_the_same_org_never_takes_the_checkout_of_a_repo_that_left",
     a_fork_in_the_same_org_never_takes_the_checkout_of_a_repo_that_left},
    {"a_fork_never_takes_the_checkout_of_a_repo_settled_elsewhere",
     a_fork_never_takes_the_checkout_of_a_repo_settled_elsewhere},
    {"a_clone_made_by_hand_keeps_its_link_when_its_repo_is_moved",
     a_clone_made_by_hand_keeps_its_link_when_its_repo_is_moved},
    {"a_kept_repo_moved_by_hand_stops_nothing_else", a_kept_repo_moved_by_hand_stops_nothing_else},
    {"a_link_in_an_orgs_way_names_the_unsettled_repo_it_is_for",
     a_link_in_an_orgs_way_names_the_unsettled_repo_it_is_for},
    {"an_unsettled_repo_keeps_its_link_while_its_org_is_renamed",
     an_unsettled_repo_keeps_its_link_while_its_org_is_renamed},
    {"a_file_where_an_orgs_link_goes_stays_and_the_org_has_none",
     a_file_where_an_orgs_link_goes_stays_and_the_org_has_none},
    {"a_folder_where_a_link_goes_stops_nothing_else", a_folder_where_a_link_goes_stops_nothing_else},
    {"a_linked_worktree_is_never_taken_for_the_checkout", a_linked_worktree_is_never_taken_for_the_checkout},
    {"a_layout_run_prints_no_path_as_a_command_to_the_terminal", a_layout_run_prints_no_path_as_a_command_to_the_terminal},
    {"a_layout_run_prints_no_word_of_a_host_as_a_command_to_the_terminal",
     a_layout_run_prints_no_word_of_a_host_as_a_command_to_the_terminal},
    {"a_move_killed_before_its_worktrees_are_mended_is_finished_by_the_next_run",
     a_move_killed_before_its_worktrees_are_mended_is_finished_by_the_next_run},
    {"a_move_killed_after_any_change_is_finished_by_the_next_run",
     a_move_killed_after_any_change_is_finished_by_the_next_run},
    {"a_clone_whose_worktree_holds_a_submodule_is_not_moved", a_clone_whose_worktree_holds_a_submodule_is_not_moved},
    {"a_worktree_lying_in_another_clone_is_mended_with_both", a_worktree_lying_in_another_clone_is_mended_with_both},
    {"a_worktree_of_a_clone_nested_in_a_moved_one_is_mended", a_worktree_of_a_clone_nested_in_a_moved_one_is_mended},
    {"a_worktree_of_a_submodules_repo_is_mended", a_worktree_of_a_submodules_repo_is_mended},
    {"a_stale_record_never_takes_another_clones_worktree", a_stale_record_never_takes_another_clones_worktree},
    {"a_worktree_renamed_by_hand_is_mended", a_worktree_renamed_by_hand_is_mended},
    {"a_worktree_nobody_finds_is_named_with_the_way_to_mend_it",
     a_worktree_nobody_finds_is_named_with_the_way_to_mend_it},
    {"no_rules_are_imported_through_a_folder_naula_did_not_make",
     no_rules_are_imported_through_a_folder_naula_did_not_make},
    {"a_worktree_of_a_clone_outside_the_root_is_mended_on_both_sides",
     a_worktree_of_a_clone_outside_the_root_is_mended_on_both_sides},
    {"a_clone_with_a_read_only_worktree_is_not_moved", a_clone_with_a_read_only_worktree_is_not_moved},
    {"a_move_that_breaks_a_worktree_is_taken_back", a_move_that_breaks_a_worktree_is_taken_back},
    {"a_clone_whose_locked_worktree_is_gone_moves_once_it_is_unlocked",
     a_clone_whose_locked_worktree_is_gone_moves_once_it_is_unlocked},
    {"a_worktree_that_fails_after_the_move_can_be_left_out", a_worktree_that_fails_after_the_move_can_be_left_out},
    {"a_clone_stays_for_such_a_record_though_another_repo_took_the_folder",
     a_clone_stays_for_such_a_record_though_another_repo_took_the_folder},
    {"a_clone_stays_while_a_record_leaves_it_and_comes_back_by_its_name",
     a_clone_stays_while_a_record_leaves_it_and_comes_back_by_its_name},
    {"a_clone_whose_settings_name_its_full_path_is_not_moved",
     a_clone_whose_settings_name_its_full_path_is_not_moved},
    {"a_clone_whose_settings_leave_it_and_come_back_is_not_moved",
     a_clone_whose_settings_leave_it_and_come_back_is_not_moved},
    {"a_clone_that_fails_after_its_move_is_put_back",
     a_clone_that_fails_after_its_move_is_put_back},
    {"a_clone_stays_while_the_record_of_a_lost_worktree_names_its_full_path",
     a_clone_stays_while_the_record_of_a_lost_worktree_names_its_full_path},
    {"a_worktree_reached_by_two_paths_is_one", a_worktree_reached_by_two_paths_is_one},
    {"a_copied_worktree_is_named_and_neither_is_to_be_removed",
     a_copied_worktree_is_named_and_neither_is_to_be_removed},
    {"a_clone_put_back_stops_neither_this_run_nor_the_next", a_clone_put_back_stops_neither_this_run_nor_the_next},
    {"a_resumed_run_that_puts_a_clone_back_goes_on", a_resumed_run_that_puts_a_clone_back_goes_on},
    {"clones_moved_one_after_the_other_into_one_place_are_followed",
     clones_moved_one_after_the_other_into_one_place_are_followed},
    {"a_clone_put_back_keeps_its_link", a_clone_put_back_keeps_its_link},
    {"a_clone_put_back_keeps_no_release_from_its_end", a_clone_put_back_keeps_no_release_from_its_end},
    {"an_archived_clone_stays_for_a_worktree_whose_path_holds_a_line_break",
     an_archived_clone_stays_for_a_worktree_whose_path_holds_a_line_break},
    {"a_git_file_a_program_holds_open_is_said_to_be_held", a_git_file_a_program_holds_open_is_said_to_be_held},
    {"a_worktree_whose_path_holds_a_line_break_keeps_its_clone",
     a_worktree_whose_path_holds_a_line_break_keeps_its_clone},
    {"the_way_to_mend_a_lost_worktree_takes_over_no_other", the_way_to_mend_a_lost_worktree_takes_over_no_other},
    {"an_archived_clone_whose_worktree_was_renamed_is_never_removed",
     an_archived_clone_whose_worktree_was_renamed_is_never_removed},
    {"an_archived_clone_with_a_living_worktree_is_never_removed",
     an_archived_clone_with_a_living_worktree_is_never_removed},
    {"a_second_clone_beside_the_checkout_stops_no_sync", a_second_clone_beside_the_checkout_stops_no_sync},
    {"the_way_back_follows_what_the_file_says_now", the_way_back_follows_what_the_file_says_now},
    {"worktrees_held_by_relative_paths_are_mended_too", worktrees_held_by_relative_paths_are_mended_too},
    {"sync_keeps_an_archived_repos_clone_and_links_it_below_archive",
     sync_keeps_an_archived_repos_clone_and_links_it_below_archive},
    {"sync_leaves_the_checkout_of_an_archived_repo_to_it",
     sync_leaves_the_checkout_of_an_archived_repo_to_it},
    {"a_clone_of_a_deleted_repo_is_never_taken_for_an_archived_one",
     a_clone_of_a_deleted_repo_is_never_taken_for_an_archived_one},
    {"a_clone_of_a_hidden_repo_is_never_taken_for_an_archived_one",
     a_clone_of_a_hidden_repo_is_never_taken_for_an_archived_one},
    {"a_clone_of_a_hidden_repo_is_never_taken_for_its_fork",
     a_clone_of_a_hidden_repo_is_never_taken_for_its_fork},
    {"a_stray_clone_keeps_no_repo_from_its_own", a_stray_clone_keeps_no_repo_from_its_own},
    {"a_dry_run_removes_no_folder_another_hand_made", a_dry_run_removes_no_folder_another_hand_made},
    {"a_clone_from_an_unknown_host_stays_whatever_its_file_states",
     a_clone_from_an_unknown_host_stays_whatever_its_file_states},
    {"what_a_clone_of_no_known_host_is_told_is_true",
     what_a_clone_of_no_known_host_is_told_is_true},
    {"a_clone_is_its_repos_by_every_url_of_a_known_host", a_clone_is_its_repos_by_every_url_of_a_known_host},
    {"the_way_out_for_a_clone_of_ones_own_fork_works",
     the_way_out_for_a_clone_of_ones_own_fork_works},
    {"a_lost_worktree_that_held_a_submodule_does_not_keep_its_clone",
     a_lost_worktree_that_held_a_submodule_does_not_keep_its_clone},
    {"the_way_out_of_a_submodules_full_path_works",
     the_way_out_of_a_submodules_full_path_works},
    {"a_clone_marked_bare_moves_with_its_worktrees",
     a_clone_marked_bare_moves_with_its_worktrees},
    {"the_way_out_of_an_old_unfinished_journal_works", the_way_out_of_an_old_unfinished_journal_works},
    {"the_way_out_of_an_old_unfinished_journal_takes_the_memory_bank_along",
     the_way_out_of_an_old_unfinished_journal_takes_the_memory_bank_along},
    {"a_finished_removal_of_an_earlier_naula_stops_no_run", a_finished_removal_of_an_earlier_naula_stops_no_run},
    {"two_new_repos_of_one_id_are_named_and_neither_is_cloned", two_new_repos_of_one_id_are_named_and_neither_is_cloned},
    {"the_way_out_of_two_new_repos_of_one_id_works", the_way_out_of_two_new_repos_of_one_id_works},
    {"a_repo_laid_out_nowhere_is_not_cloned_where_its_fork_goes", a_repo_laid_out_nowhere_is_not_cloned_where_its_fork_goes},
    {"a_fork_with_its_own_clone_never_takes_an_unsettled_repos", a_fork_with_its_own_clone_never_takes_an_unsettled_repos},
    {"a_fork_never_takes_one_of_two_clones_of_an_unsettled_repo", a_fork_never_takes_one_of_two_clones_of_an_unsettled_repo},
    {"a_fork_never_takes_an_unsettled_repos_clone_for_one_found_later",
     a_fork_never_takes_an_unsettled_repos_clone_for_one_found_later},
    {"a_fork_with_its_own_clone_leaves_one_that_names_no_repo", a_fork_with_its_own_clone_leaves_one_that_names_no_repo},
    {"a_clone_from_a_host_naula_does_not_know_is_never_taken_by_its_first_commit",
     a_clone_from_a_host_naula_does_not_know_is_never_taken_by_its_first_commit},
    {"several_clones_of_a_repo_all_stay_until_one_is_left", several_clones_of_a_repo_all_stay_until_one_is_left},
    {"a_toggle_made_by_its_owner_is_done_for_a_member", a_toggle_made_by_its_owner_is_done_for_a_member},
    {"a_toggle_that_left_its_member_behind_is_not_done", a_toggle_that_left_its_member_behind_is_not_done},
    {"a_known_number_the_host_refuses_proves_no_move", a_known_number_the_host_refuses_proves_no_move},
    {"another_orgs_refused_repo_holds_back_no_move", another_orgs_refused_repo_holds_back_no_move},
    {"a_number_hidden_from_a_members_limited_token_only_warns", a_number_hidden_from_a_members_limited_token_only_warns},
    {"a_number_hidden_from_its_owners_limited_token_proves_no_move",
     a_number_hidden_from_its_owners_limited_token_proves_no_move},
    {"a_listing_by_a_member_removes_nothing", a_listing_by_a_member_removes_nothing},
    {"a_listing_whose_owner_is_refused_removes_nothing", a_listing_whose_owner_is_refused_removes_nothing},
    {"a_listing_whose_owner_is_silent_removes_nothing", a_listing_whose_owner_is_silent_removes_nothing},
    {"an_account_listed_whole_is_believed_beside_one_that_may_hide",
     an_account_listed_whole_is_believed_beside_one_that_may_hide},
    {"a_link_kept_for_a_hidden_repo_says_so_where_an_org_goes",
     a_link_kept_for_a_hidden_repo_says_so_where_an_org_goes},
    {"a_repo_named_like_a_hidden_one_is_told_why_it_gets_no_link",
     a_repo_named_like_a_hidden_one_is_told_why_it_gets_no_link},
    {"a_home_asked_for_in_an_owned_account_is_named_with_its_repo",
     a_home_asked_for_in_an_owned_account_is_named_with_its_repo},
    {"an_org_move_is_never_carried_from_a_listing_that_may_hide_repos",
     an_org_move_is_never_carried_from_a_listing_that_may_hide_repos},
    {"a_run_that_lost_its_credential_names_each_account_once", a_run_that_lost_its_credential_names_each_account_once},
    {"repos_never_calls_a_listing_that_may_hide_repos_complete",
     repos_never_calls_a_listing_that_may_hide_repos_complete},
    {"owning_an_account_whose_listing_may_hide_repos_confirms_nothing",
     owning_an_account_whose_listing_may_hide_repos_confirms_nothing},
    {"a_copy_in_an_owned_account_names_no_org",
     a_copy_in_an_owned_account_names_no_org},
    {"repos_finds_its_accounts_whatever_their_case",
     repos_finds_its_accounts_whatever_their_case},
    {"owning_an_account_a_suborg_entry_lists_holds_it_for_nobody",
     owning_an_account_a_suborg_entry_lists_holds_it_for_nobody},
    {"an_account_held_for_the_layout_alone_is_said_once",
     an_account_held_for_the_layout_alone_is_said_once},
    {"repos_lists_a_private_repo_only_with_a_credential_and_marks_it_not_visible", repos_lists_a_private_repo_only_with_a_credential_and_marks_it_not_visible},
    {"repos_finds_an_org_by_name_in_the_root", repos_finds_an_org_by_name_in_the_root},
    {"stamp_prints_the_coordinates_a_release_takes", stamp_prints_the_coordinates_a_release_takes},
    {"stamp_refuses_an_unadopted_checkout_and_an_unresolvable_home",
     stamp_refuses_an_unadopted_checkout_and_an_unresolvable_home},
    {"confirms_a_home_derived_from_its_org", confirms_a_home_derived_from_its_org},
    {"refuses_a_derived_home_whose_account_org_does_not_place_it", refuses_a_derived_home_whose_account_org_does_not_place_it},
    {"rename_with_a_defaulted_import_name_is_refused_with_the_line", rename_with_a_defaulted_import_name_is_refused_with_the_line},
    {"check_notes_derivable_homes", check_notes_derivable_homes},
    {"homes_derivable_is_never_noted_on_a_list_that_drops_a_home", homes_derivable_is_never_noted_on_a_list_that_drops_a_home},
    {"siblings_reads_import_name_from_the_dependency_at_its_commit", siblings_reads_import_name_from_the_dependency_at_its_commit},
    {"an_entry_without_path_for_such_a_pin_is_refused", an_entry_without_path_for_such_a_pin_is_refused},
    {"adopt_leaves_out_what_is_derivable", adopt_leaves_out_what_is_derivable},
    {"adopt_writes_path_for_a_pin_whose_file_gives_no_import_name", adopt_writes_path_for_a_pin_whose_file_gives_no_import_name},
    {"a_derived_home_matches_its_account_ignoring_case", a_derived_home_matches_its_account_ignoring_case},
    {"deleting_homes_the_org_does_not_derive_is_refused", deleting_homes_the_org_does_not_derive_is_refused},
    {"add_refuses_a_repo_already_listed_with_a_path", add_refuses_a_repo_already_listed_with_a_path},
    {"new_leaves_derivable_homes_unwritten", new_leaves_derivable_homes_unwritten},
    {"a_change_is_never_name_taken_at_the_place_it_was_pushed_to", a_change_is_never_name_taken_at_the_place_it_was_pushed_to},
    {"siblings_finds_a_checked_out_dependency_offline", siblings_finds_a_checked_out_dependency_offline},
    {"siblings_never_reads_a_replaced_commit_under_siblings", siblings_never_reads_a_replaced_commit_under_siblings},    {"init_records_the_laid_out_tip_as_applied_and_prints_it", init_records_the_laid_out_tip_as_applied_and_prints_it},
    {"only_naula_org_commit_writes_the_trailer", only_naula_org_commit_writes_the_trailer},
    {"new_in_a_suborg_commits_its_id_to_members", new_in_a_suborg_commits_its_id_to_members},
    {"new_names_what_it_made_when_the_members_commit_fails", new_names_what_it_made_when_the_members_commit_fails},
    {"a_settled_sync_asks_a_host_each_question_once", a_settled_sync_asks_a_host_each_question_once},
    {"a_dry_run_asks_a_host_nothing_twice", a_dry_run_asks_a_host_nothing_twice},
    {"a_real_sync_asks_again_around_a_write", a_real_sync_asks_again_around_a_write},
    {"a_repo_listed_in_part_is_looked_up", a_repo_listed_in_part_is_looked_up},
    {"a_push_looks_its_home_up_again_right_before_it", a_push_looks_its_home_up_again_right_before_it},
    {"ci_and_check_name_what_a_waiting_org_move_would_move", ci_and_check_name_what_a_waiting_org_move_would_move},
    {"a_sync_by_the_old_name_follows_the_rename_it_carries", a_sync_by_the_old_name_follows_the_rename_it_carries},
    {"an_accepted_toggle_keeps_the_moved_repos_held", an_accepted_toggle_keeps_the_moved_repos_held},
    {"an_accepted_account_holds_only_its_own_suborg", an_accepted_account_holds_only_its_own_suborg},
    {"a_dropped_suborg_drops_its_accepted_account", a_dropped_suborg_drops_its_accepted_account},
    {"an_unsigned_change_of_a_suborg_account_waits", an_unsigned_change_of_a_suborg_account_waits},
    {"owning_a_suborg_account_alone_never_holds_it", owning_a_suborg_account_alone_never_holds_it},
    {"accepting_an_unrelated_change_holds_no_suborg_account", accepting_an_unrelated_change_holds_no_suborg_account},
    {"the_wait_names_every_suborg_account_a_change_adds", the_wait_names_every_suborg_account_a_change_adds},
    {"a_spent_budget_is_unheard_and_asked_nothing_more", a_spent_budget_is_unheard_and_asked_nothing_more},
    {"new_in_a_suborg_commits_members_unsigned_while_no_signer_is_listed",
     new_in_a_suborg_commits_members_unsigned_while_no_signer_is_listed},
    {"new_refuses_an_unsignable_members_commit_before_creating_anything",
     new_refuses_an_unsignable_members_commit_before_creating_anything},
    {"sync_adds_a_repo_found_in_the_suborgs_own_account_to_members", sync_adds_a_repo_found_in_the_suborgs_own_account_to_members},
    {"a_scheduled_sync_never_signs_or_commits", a_scheduled_sync_never_signs_or_commits},
    {"writes_target_only_homes_admitted_under_the_applied_state", writes_target_only_homes_admitted_under_the_applied_state},
    {"create_into_a_parent_placement_needs_no_acceptance", create_into_a_parent_placement_needs_no_acceptance},
    {"check_takes_a_members_suborg_naming_and_its_shared_names", check_takes_a_members_suborg_naming_and_its_shared_names},
    {"a_rules_change_is_gated_and_local", a_rules_change_is_gated_and_local},
    {"the_gate_judges_a_suborg_declared_by_its_own_repo", the_gate_judges_a_suborg_declared_by_its_own_repo},
    {"a_declaring_repo_without_a_checkout_is_still_judged", a_declaring_repo_without_a_checkout_is_still_judged},
    {"an_unfetchable_declaring_repo_refuses_the_run", an_unfetchable_declaring_repo_refuses_the_run},
    {"the_secrets_place_is_private", the_secrets_place_is_private},
    {"adopt_in_a_suborg_commits_its_id_to_members", adopt_in_a_suborg_commits_its_id_to_members},
    {"two_homes_of_one_true_version_in_a_shared_account_are_one_repo_never_contested", two_homes_of_one_true_version_in_a_shared_account_are_one_repo_never_contested},
    {"a_member_of_a_parent_placed_suborg_is_laid_out_in_its_folder", a_member_of_a_parent_placed_suborg_is_laid_out_in_its_folder},
    {"a_pending_org_with_projects_and_naming_is_laid_out", a_pending_org_with_projects_and_naming_is_laid_out},
    {"an_unsigned_hold_never_widens_the_push_half", an_unsigned_hold_never_widens_the_push_half},
    {"new_refuses_while_its_org_change_waits", new_refuses_while_its_org_change_waits},
    {"a_members_change_never_moves_a_served_repo", a_members_change_never_moves_a_served_repo},
    {"an_aliased_root_never_re_trusts_a_pending_change", an_aliased_root_never_re_trusts_a_pending_change},
    {"an_unreadable_applied_state_refuses", an_unreadable_applied_state_refuses},
    {"a_members_commit_signs_only_the_id", a_members_commit_signs_only_the_id},
    {"a_tip_moving_after_the_gate_is_never_applied_unjudged", a_tip_moving_after_the_gate_is_never_applied_unjudged},
    {"a_members_id_two_repos_share_is_contested_in_check", a_members_id_two_repos_share_is_contested_in_check},
    {"a_relative_secrets_place_is_refused", a_relative_secrets_place_is_refused},
    {"accept_org_names_the_applied_org", accept_org_names_the_applied_org},
    {"a_root_reached_by_another_spelling_keeps_its_applied_state", a_root_reached_by_another_spelling_keeps_its_applied_state},
    {"hold_trusts_only_the_org_it_adds", hold_trusts_only_the_org_it_adds},
    {"a_missing_applied_state_refuses_and_removes_nothing", a_missing_applied_state_refuses_and_removes_nothing},
    {"the_true_tip_must_be_on_the_fetched_working_branch", the_true_tip_must_be_on_the_fetched_working_branch},
    {"init_through_an_alias_records_the_root_it_made", init_through_an_alias_records_the_root_it_made},
    {"a_rewritten_declaring_history_is_named_rewritten", a_rewritten_declaring_history_is_named_rewritten},
    {"sync_notes_a_misplaced_member", sync_notes_a_misplaced_member},
    {"a_change_merged_on_the_website_waits_for_acceptance", a_change_merged_on_the_website_waits_for_acceptance},
    {"a_toggle_moves_only_the_suborgs_members_out_of_the_parent", a_toggle_moves_only_the_suborgs_members_out_of_the_parent},
    {"an_org_move_refuses_while_a_moving_repo_is_reached_by_a_literal", an_org_move_refuses_while_a_moving_repo_is_reached_by_a_literal},
    {"an_unaccepted_rename_keeps_defaulted_accounts_where_they_are_served", an_unaccepted_rename_keeps_defaulted_accounts_where_they_are_served},
    {"a_recorded_acceptance_never_covers_an_account_change", a_recorded_acceptance_never_covers_an_account_change},
    {"a_stated_account_does_not_follow_the_org_name", a_stated_account_does_not_follow_the_org_name},
    {"an_org_change_moves_the_repos_of_its_second_account_on_one_host",
     an_org_change_moves_the_repos_of_its_second_account_on_one_host},
    {"a_rename_moved_by_hand_waits_even_once_the_hosts_match", a_rename_moved_by_hand_waits_even_once_the_hosts_match},
    {"an_org_move_reads_the_workflows_of_a_repo_the_root_never_laid_out", an_org_move_reads_the_workflows_of_a_repo_the_root_never_laid_out},
    {"an_org_move_refuses_while_a_moving_repos_workflows_cannot_be_read", an_org_move_refuses_while_a_moving_repos_workflows_cannot_be_read},
    {"an_account_acceptance_opens_only_a_change_naming_every_account_it_moves_into", an_account_acceptance_opens_only_a_change_naming_every_account_it_moves_into},
    {"a_failed_listing_of_a_moving_account_refuses_the_move", a_failed_listing_of_a_moving_account_refuses_the_move},
    {"a_journalled_move_stops_when_the_true_tip_no_longer_asks_for_it", a_journalled_move_stops_when_the_true_tip_no_longer_asks_for_it},
    {"an_org_change_beyond_the_move_limit_refuses_before_any_write", an_org_change_beyond_the_move_limit_refuses_before_any_write},
    {"an_org_rename_moves_nothing_but_its_link", an_org_rename_moves_nothing_but_its_link},
    {"an_org_move_reads_the_workflows_of_every_branch_and_tag", an_org_move_reads_the_workflows_of_every_branch_and_tag},
    {"first_contact_takes_the_id_as_the_first_parent_root", first_contact_takes_the_id_as_the_first_parent_root},
    {"sync_holds_an_id_two_repos_of_one_account_serve_and_lays_out_the_rest", sync_holds_an_id_two_repos_of_one_account_serve_and_lays_out_the_rest},
    {"sync_keeps_the_checkout_of_a_deleted_repo_and_passes", sync_keeps_the_checkout_of_a_deleted_repo_and_passes},
    {"sync_fails_for_a_missing_repo_its_account_does_not_confirm_gone",
     sync_fails_for_a_missing_repo_its_account_does_not_confirm_gone},
    {"sync_finds_the_serving_home_of_a_pre_naula_checkout_whose_file_states_no_homes",
     sync_finds_the_serving_home_of_a_pre_naula_checkout_whose_file_states_no_homes},
    {"sync_refuses_a_pre_naula_checkout_two_held_accounts_serve", sync_refuses_a_pre_naula_checkout_two_held_accounts_serve},
    {"sync_refuses_a_pre_naula_checkout_served_outside_its_placement", sync_refuses_a_pre_naula_checkout_served_outside_its_placement},
    {"sync_finds_a_pre_naula_checkout_only_once_every_account_answers", sync_finds_a_pre_naula_checkout_only_once_every_account_answers},
    {"sync_refuses_a_pre_naula_checkout_whose_copy_sits_in_the_parent_orgs_account", sync_refuses_a_pre_naula_checkout_whose_copy_sits_in_the_parent_orgs_account},
    {"sync_never_calls_an_org_it_could_not_read_unheld", sync_never_calls_an_org_it_could_not_read_unheld},
    {"sync_refuses_a_pre_naula_checkout_whose_placement_is_unheard", sync_refuses_a_pre_naula_checkout_whose_placement_is_unheard},
    {"sync_refuses_to_serve_a_pre_naula_checkout_from_an_unaccepted_account", sync_refuses_to_serve_a_pre_naula_checkout_from_an_unaccepted_account},
    {"sync_serves_a_pre_naula_checkout_from_an_account_accepted_for_the_run", sync_serves_a_pre_naula_checkout_from_an_account_accepted_for_the_run},
    {"sync_searches_an_account_by_its_listing_from_the_second_checkout_on", sync_searches_an_account_by_its_listing_from_the_second_checkout_on},
    {"sync_searches_by_name_where_a_listing_may_hide_repos", sync_searches_by_name_where_a_listing_may_hide_repos},
    {"sync_reads_an_accounts_org_once_for_all_its_checkouts", sync_reads_an_accounts_org_once_for_all_its_checkouts},
    {"a_write_is_never_decided_from_a_kept_listing", a_write_is_never_decided_from_a_kept_listing},
    {"sync_finds_a_copy_by_an_accounts_listing", sync_finds_a_copy_by_an_accounts_listing},
    {"sync_names_the_accounts_searched_for_a_pre_naula_checkout_found_nowhere", sync_names_the_accounts_searched_for_a_pre_naula_checkout_found_nowhere},
    {"new_makes_a_private_repo_in_a_public_org_and_nothing_widens", new_makes_a_private_repo_in_a_public_org_and_nothing_widens},
};

int main(int count, char **values) {
    naula_json_use_allocator();
    if (count != 2) {
        fprintf(stderr, "usage: cli_test <test name>\n");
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
