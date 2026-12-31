#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "ci_made.h"
#include "cli_fixture.h"
#include "disk.h"
#include "http_fixture.h"
#include "naula/json.h"
#include "naula/memory.h"

#define GUARDED_ANSWER "sent " TOKEN " and " TOKEN " as " LOGIN_IN_BASE64 "\n"
#define COMMIT "4b825dc642cb6eb9a060e54bf8d69288fbee4904"
#define MISSING "1111111111111111111111111111111111111111"
#define TOKEN "secret-of-one-job"
#define LOGIN_IN_BASE64 "eC1hY2Nlc3MtdG9rZW46c2VjcmV0LW9mLW9uZS1qb2I="
#define MANY_BYTES (101L * 1024 * 1024)
#define HALF_OF_MANY (60L * 1024 * 1024)
#define PART_OF_MANY (15L * 1024 * 1024)
#define FILES_OF_THREE_BATCHES 85
#define FILES_OF_THREE_QUESTIONS 700

#if defined(_WIN32)
#define LINK_A_CHART "[\"cmd\",\"/c\",\"mklink\",\"/J\",\"charts\\\\a.svg\",\"..\\\\runner\"]"
#else
#define LINK_A_CHART "[\"ln\",\"-s\",\"../../runner\",\"charts/a.svg\"]"
#endif

/** `site` is where the job ran, `runner` a checkout one commit deep that never ran it, `home` the bare repo both push to. */
static char site[1024];
static char runner[1024];
static char home[1024];
static char files[1024];
static char start[65];

static void in_folder(char *out, const char *folder, const char *relative) {
    snprintf(out, 1100, "%.900s/%.190s", folder, relative);
}

static void put(const char *folder, const char *relative, const char *text) {
    char path[1100];
    in_folder(path, folder, relative);
    write_text(path, text);
}

static void act_as_a_host(void) {
    here.environment[2] = "NAULA_CI_AUTHOR=Starter <7+starter@users.example.invalid>";
    here.environment[3] = "NAULA_CI_COMMITTER=bot[bot] <1+bot[bot]@users.example.invalid>";
}

static void make_home(const char *writes) {
    char text[TEXT_SIZE];
    char url[1100];
    snprintf(text, sizeof text,
             "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]],"
             "\"writes\":%s},\"test\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]}}}", writes);
    const char *first[] = {"ci.json", text, "PAGE.md", "old", "charts/a.svg", "a", "charts/b.svg", "b", "notes.txt", "notes",
                           NULL};
    start_case();
    configure_git("[user]\n\tname = Person\n\temail = person@example.invalid\n[core]\n\tautocrlf = false\n");
    make_repo("first", first);
    bare_clone("first", "origin");
    forge_url("origin", url);
    path_in(site, "site");
    path_in(runner, "runner");
    path_in(home, "origin");
    path_in(files, "files");
    git(NULL, "clone", "--quiet", "-c", "core.autocrlf=false", url, site, NULL);
    git(NULL, "clone", "--quiet", "--depth", "1", "-c", "core.autocrlf=false", url, runner, NULL);
    revision(home, "main", start);
    act_as_a_host();
}

/** A folder as `naula ci run --files` leaves it, made by hand so that it may hold what naula would never hand on. */
static void hand_over_page(void) {
    char text[128];
    snprintf(text, sizeof text, "%s\n", start);
    put(files, "base", text);
    put(files, "unchanged", "");
    put(files, "files/PAGE.md", "new");
    put(files, "files/charts/a.svg", "a");
    put(files, "files/charts/b.svg", "b");
}

static int commit_handed(void) {
    return naula("ci", "commit", "page", "--repo", runner, "--files", files, NULL);
}

static void expect_home(const char *revision_text, const char *wanted, const char *label) {
    const char *show[] = {"git", "show", "-s", "--format=%an <%ae>|%cn <%ce>|%s|%P", revision_text, NULL};
    const char *read[] = {"git", "show", revision_text, NULL};
    naula_run_result result;
    if (run_in(home, strchr(revision_text, ':') == NULL ? show : read, NULL, &result)) {
        expect_text(result.exit_code == 0 ? result.output : "(missing)", wanted, 1, label);
    }
    naula_run_result_release(&result);
}

static void expect_paths(const char *wanted) {
    const char *list[] = {"git", "diff-tree", "-r", "--no-renames", "--name-status", "--no-commit-id", "main", NULL};
    naula_run_result result;
    if (run_in(home, list, NULL, &result)) {
        check_text(result.output, wanted, "the paths of the commit");
    }
    naula_run_result_release(&result);
}

static void expect_untouched(const char *label) {
    char now[65];
    revision(home, "main", now);
    check_text(now, start, label);
}

static void expect_refused(int code, const char *refusal, const char *detail) {
    expect_exit(code, 1, refusal);
    expect_text(here.last.error, refusal, 1, "the refusal's code");
    expect_text(here.last.error, detail, 1, "the refusal's detail");
    expect_untouched(refusal);
}

static void push_from_first(const char *name, const char *text) {
    char first[1024];
    path_in(first, "first");
    commit_file("first", name, text);
    git(first, "push", "--quiet", home, "main", NULL);
    revision(home, "main", start);
}

/** Gives the job these commands and brings the place it runs up to them. */
static void run_as_page(const char *commands) {
    char text[TEXT_SIZE];
    snprintf(text, sizeof text,
             "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"run\":[%s],"
             "\"writes\":[\"PAGE.md\",\"charts/*.svg\"]}}}", commands);
    push_from_first("ci.json", text);
    git(site, "pull", "--quiet", NULL);
}

static int hand_over(void) {
    return naula("ci", "run", "page", "--repo", site, "--files", files, NULL);
}

static void allow_to_run(const char *folder, const char *relative) {
#if !defined(_WIN32)
    char path[1100];
    in_folder(path, folder, relative);
    const char *allow[] = {"chmod", "+x", path, NULL};
    naula_run_result allowed;
    CHECK(run_in(NULL, allow, NULL, &allowed) && allowed.exit_code == 0);
    naula_run_result_release(&allowed);
#else
    (void)folder;
    (void)relative;
#endif
}

static void handed_files_are_committed_for_who_started_the_run(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_paths("M\tPAGE.md\n");
    expect_home("main", "Starter <7+starter@users.example.invalid>|bot[bot] <1+bot[bot]@users.example.invalid>|", "its people");
    expect_home("main:PAGE.md", "new", "the file");
}

static void what_run_hands_over_commit_takes(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page("[\"" NAULA_CI_TOOL "\",\"write\",\"charts/.c.svg\",\"c\"],[\"" NAULA_CI_TOOL
                "\",\"remove\",\"charts/a.svg\"]");
    expect_exit(hand_over(), 0, "naula ci run page --files");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_paths("A\tcharts/.c.svg\nD\tcharts/a.svg\n");
    git(site, "checkout", "--quiet", "--", "charts/a.svg", NULL);
    git(site, "clean", "--quiet", "--force", "charts", NULL);
    expect_exit(hand_over(), 1, "a folder that is there");
    expect_text(here.last.error, "ci-files-folder-taken", 1, "the refusal's code");
}

static void a_file_git_ignores_is_handed_over_where_writes_names_it(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    push_from_first(".gitignore", "*.svg\n");
    run_as_page("[\"" NAULA_CI_TOOL "\",\"write\",\"charts/c.svg\",\"c\"]");
    expect_exit(hand_over(), 0, "naula ci run page --files");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_paths("A\tcharts/c.svg\n");
}

static void a_link_the_job_leaves_is_no_removed_file(void) {
    unsigned long error = 0;
    char path[1100];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page("[\"" NAULA_CI_TOOL "\",\"remove\",\"charts/a.svg\"]," LINK_A_CHART);
    expect_exit(hand_over(), 1, "naula ci run page --files");
    in_folder(path, site, "charts/a.svg");
    CHECK(exists(path));
    CHECK(!exists(files));
    CHECK(disk_link_remove(site, "charts/a.svg", DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
}

/** The home is asked for the commit the job started from, not for one the job made. */
static void the_base_is_read_before_the_job_runs(void) {
    char path[1100];
    char text[128];
    char wanted[128];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page("[\"git\",\"-c\",\"user.name=x\",\"-c\",\"user.email=x@example.invalid\",\"commit\",\"--quiet\","
                "\"--allow-empty\",\"-m\",\"x\"]");
    expect_exit(hand_over(), 0, "naula ci run page --files");
    in_folder(path, files, "base");
    read_text(path, text, sizeof text);
    snprintf(wanted, sizeof wanted, "%s\n", start);
    check_text(text, wanted, "the base");
}

static void a_failed_job_hands_nothing_over(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page("[\"" NAULA_CI_TOOL "\",\"fail\",\"3\"]");
    CHECK(hand_over() != 0);
    CHECK(!exists(files));
}

static void nothing_is_committed_where_nothing_differs(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    put(files, "files/PAGE.md", "old");
    put(runner, "notes.txt", "not the job's");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_text(here.last.output, "nothing differs", 1, "what it says");
    expect_untouched("the default branch");
}

static void a_commit_stands_on_the_newest_tip(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    push_from_first("notes.txt", "newer");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_home("main", start, "its parent");
    expect_home("main:notes.txt", "newer", "what somebody else pushed");
    expect_paths("M\tPAGE.md\n");
}

static void a_file_changed_there_meanwhile_stops_it(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    push_from_first("PAGE.md", "by hand");
    expect_refused(commit_handed(), "ci-changed-meanwhile", "PAGE.md");
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    push_from_first("charts/z.svg", "by hand");
    expect_refused(commit_handed(), "ci-changed-meanwhile", "charts/z.svg");
}

static const char *here_path(const char *name) {
    static char path[1024];
    path_in(path, name);
    return path;
}

/** The home's hook refuses the first push and moves the branch as somebody else would in that moment. */
static void a_branch_that_moves_during_the_push_is_tried_again(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    commit_file("first", "notes.txt", "newer");
    put(home, "hooks/pre-receive",
        "#!/bin/sh\n[ -e moved ] && exit 0\n: > moved\n"
        "unset GIT_QUARANTINE_PATH GIT_OBJECT_DIRECTORY GIT_ALTERNATE_OBJECT_DIRECTORIES\n"
        "git fetch --quiet ../first main && git update-ref refs/heads/main FETCH_HEAD\nexit 1\n");
    allow_to_run(home, "hooks/pre-receive");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_home("main:notes.txt", "newer", "what somebody else pushed");
    expect_home("main:PAGE.md", "new", "the job's file");
}

static void a_push_the_home_refuses_is_not_tried_again(void) {
    char path[1100];
    char text[64];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    put(home, "hooks/pre-receive", "#!/bin/sh\necho asked >> asked\nprintf 'a\\r::error::b\\n' >&2\nexit 1\n");
    allow_to_run(home, "hooks/pre-receive");
    expect_refused(commit_handed(), "git-failed", "::error::b");
    for (const char *at = here.last.error; (at = strchr(at, '\r')) != NULL; at++) {
        CHECK(at[1] == '\n');
    }
    in_folder(path, home, "asked");
    read_text(path, text, sizeof text);
    check_text(text, "asked\n", "how often the home was asked");
}

static void a_push_never_forces(void) {
    char trace[1100];
    char path[1100];
    static char text[1 << 20];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    in_folder(path, here.folder, "trace.txt");
    snprintf(trace, sizeof trace, "GIT_TRACE=%.1000s", path);
    here.environment[4] = trace;
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    read_text(path, text, sizeof text);
    expect_text(text, "push --quiet", 1, "git's own trace");
    expect_text(text, "force", 0, "git's own trace");
    expect_text(text, " +", 0, "git's own trace");
}

static void a_home_of_the_longer_ids_is_committed_to(void) {
    char url[1100];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    git(NULL, "init", "--quiet", "--object-format=sha256", "-b", "main", here_path("long"), NULL);
    put(here_path("long"), "ci.json", "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},"
                                      "\"run\":[[\"tool\"]],\"writes\":[\"PAGE.md\",\"charts/*.svg\"]}}}");
    commit_file("long", "PAGE.md", "old");
    bare_clone("long", "long-home");
    forge_url("long-home", url);
    path_in(home, "long-home");
    path_in(runner, "long-runner");
    git(NULL, "clone", "--quiet", "--depth", "1", url, runner, NULL);
    revision(home, "main", start);
    CHECK(strlen(start) == 64);
    hand_over_page();
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_home("main:PAGE.md", "new", "the file");
}

static void a_mode_stays_as_it_is(void) {
    char first[1024];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    path_in(first, "first");
    git(first, "update-index", "--chmod=+x", "PAGE.md", NULL);
    git(first, "commit", "--quiet", "-m", "mode", NULL);
    git(first, "push", "--quiet", home, "main", NULL);
    revision(home, "main", start);
    hand_over_page();
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    const char *list[] = {"git", "ls-tree", "main", "PAGE.md", NULL};
    naula_run_result result;
    if (run_in(home, list, NULL, &result)) {
        expect_text(result.output, "100755 blob", 1, "the mode of a program");
    }
    naula_run_result_release(&result);
}

static void a_star_that_names_less_removes_and_a_promised_file_never(void) {
    char path[1100];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    in_folder(path, files, "files/charts/b.svg");
    CHECK(remove(path) == 0);
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_paths("M\tPAGE.md\nD\tcharts/b.svg\n");
    revision(home, "main", start);
    in_folder(path, files, "files/PAGE.md");
    CHECK(remove(path) == 0);
    expect_refused(commit_handed(), "ci-output-missing", "PAGE.md");
}

/** put for a name in any character, which C's own calls cannot open on every system. */
static void put_any(const char *folder, const char *relative) {
    unsigned long error = 0;
    for (const char *slash = strchr(relative, '/'); slash != NULL; slash = strchr(slash + 1, '/')) {
        char below[256];
        snprintf(below, sizeof below, "%.*s", (int)(slash - relative), relative);
        disk_folder_make(folder, below, DISK_FOR_PLAN_STEP, &error);
    }
    CHECK(disk_file_replace(folder, relative, (const uint8_t *)"x", 1, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
}

/** Hands over one file more than the job may write and expects the whole refused. */
static void expect_extra_refused(const char *path, const char *code) {
    make_home("[\"PAGE.md\",\"charts/*.svg\",\"charts/*\"]");
    hand_over_page();
    put_any(files, path);
    expect_refused(commit_handed(), code, "");
}

static void a_file_writes_does_not_name_is_refused(void) {
    expect_extra_refused("files/notes.txt", "ci-file-unnamed");
    expect_extra_refused("files/charts/deeper/a.svg", "ci-file-unnamed");
}

static void what_says_what_runs_is_refused_in_any_case(void) {
    expect_extra_refused("files/.github/workflows/x.yml", "ci-file-unnamed");
    expect_extra_refused("files/.GitHub/workflows/x.yml", "ci-file-unnamed");
    expect_extra_refused("files/CI.json", "ci-file-unnamed");
    expect_extra_refused("files/.git/config", "ci-file-unsafe");
    expect_extra_refused("files/charts/.GIT/config", "ci-file-unsafe");
}

static void a_path_another_file_system_reads_otherwise_is_refused(void) {
    expect_extra_refused("files/.g\xe2\x80\x8cithub/x.yml", "ci-file-unsafe");
    expect_extra_refused("files/.g\xc4\xb1thub/x.yml", "ci-file-unsafe");
    expect_extra_refused("files/charts/GITHUB~1", "ci-file-unsafe");
    expect_extra_refused("files/charts/a b.svg", "ci-file-unsafe");
#if !defined(_WIN32)
    expect_extra_refused("files/charts/..\\..\\ci.json", "ci-file-unsafe");
    expect_extra_refused("files/charts/a.svg:stream", "ci-file-unsafe");
    expect_extra_refused("files/charts/con", "ci-file-unsafe");
    expect_extra_refused("files/charts/a.svg.", "ci-file-unsafe");
    expect_extra_refused("files/charts/a\nb.svg", "ci-file-unsafe");
#endif
}

static void a_link_is_refused(void) {
    unsigned long error = 0;
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    CHECK(disk_link_make(files, "files/charts/c.svg", site, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    expect_refused(commit_handed(), "ci-file-not-plain", "charts/c.svg");
    CHECK(disk_link_remove(files, "files/charts/c.svg", DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    char below[1100];
    in_folder(below, files, "files");
    remove_folder(below);
    CHECK(disk_link_make(files, "files", site, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
    expect_refused(commit_handed(), "ci-files-not-handed-over", "page");
    CHECK(disk_link_remove(files, "files", DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
}

/** Puts an entry of `mode` with the id of the first commit into the home, as a link or a submodule there would stand. */
static void expect_entry_refused(const char *mode, const char *object) {
    char first[1024];
    char entry[160];
    char id[65];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    path_in(first, "first");
    revision(first, object, id);
    snprintf(entry, sizeof entry, "%s,%s,charts/c.svg", mode, id);
    git(first, "update-index", "--add", "--cacheinfo", entry, NULL);
    git(first, "commit", "--quiet", "-m", "entry", NULL);
    git(first, "push", "--quiet", home, "main", NULL);
    revision(home, "main", start);
    hand_over_page();
    put(files, "files/charts/c.svg", "c");
    expect_refused(commit_handed(), "ci-file-not-plain", "charts/c.svg");
}

static void a_link_and_a_submodule_there_are_never_replaced(void) {
    expect_entry_refused("120000", "HEAD:PAGE.md");
    expect_entry_refused("160000", "HEAD");
}

static void put_bytes(const char *folder, const char *relative, long count) {
    char path[1100];
    in_folder(path, folder, relative);
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL && fseek(file, count, SEEK_SET) == 0 && fputc('x', file) == 'x' && fclose(file) == 0);
}

static void a_huge_file_is_refused(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    put_bytes(files, "files/charts/a.svg", MANY_BYTES);
    expect_refused(commit_handed(), "ci-files-too-large", "bytes");
    remove_folder(files);
    hand_over_page();
    put_bytes(files, "files/PAGE.md", HALF_OF_MANY);
    put_bytes(files, "files/charts/a.svg", HALF_OF_MANY);
    expect_refused(commit_handed(), "ci-files-too-large", "bytes");
    remove_folder(files);
    hand_over_page();
    put_bytes(files, "base", MANY_BYTES);
    expect_refused(commit_handed(), "ci-files-not-handed-over", "page");
    remove_folder(files);
}

static void a_job_that_makes_too_much_hands_nothing_over(void) {
    char relative[64];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    for (int number = 0; number < 7; number++) {
        snprintf(relative, sizeof relative, "charts/%d.svg", number);
        put_bytes(here_path("first"), relative, PART_OF_MANY);
    }
    git(here_path("first"), "add", "charts", NULL);
    run_as_page("[\"" NAULA_CI_TOOL "\",\"say\",\"done\"]");
    expect_exit(hand_over(), 1, "naula ci run page --files");
    expect_text(here.last.error, "ci-files-too-large", 1, "the refusal's code");
    remove_folder(site);
}

static void too_many_files_are_refused(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    for (int number = 0; number <= CI_MADE_COUNT_LIMIT; number++) {
        char relative[64];
        snprintf(relative, sizeof relative, "files/charts/%d.svg", number);
        put(files, relative, "x");
    }
    expect_refused(commit_handed(), "ci-files-too-large", "files");
    remove_folder(files);
}

static void every_batch_of_many_files_is_committed(void) {
    const char *list[] = {"git", "ls-tree", "-r", "--name-only", "main", "charts/", NULL};
    char relative[64];
    char content[32];
    naula_run_result result;
    int count = 0;
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    for (int number = 100; number < 100 + FILES_OF_THREE_BATCHES; number++) {
        snprintf(relative, sizeof relative, "files/charts/%d.svg", number);
        snprintf(content, sizeof content, "chart %d", number);
        put(files, relative, content);
    }
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    if (run_in(home, list, NULL, &result)) {
        for (const char *at = result.output; (at = strchr(at, '\n')) != NULL; at++) {
            count++;
        }
    }
    naula_run_result_release(&result);
    CHECK(count == FILES_OF_THREE_BATCHES + 2);
    snprintf(relative, sizeof relative, "main:charts/%d.svg", 99 + FILES_OF_THREE_BATCHES);
    expect_home(relative, content, "the last file");
}

static void a_folder_without_its_base_is_refused(void) {
    static const char *const texts[] = {"", "\n", "HEAD\n", COMMIT, COMMIT "\n\n", COMMIT "\nmore\n", "page " COMMIT "\n",
                                        "--upload-pack=x\n"};
    for (size_t index = 0; index < sizeof texts / sizeof texts[0]; index++) {
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        hand_over_page();
        put(files, "base", texts[index]);
        expect_refused(commit_handed(), "ci-files-not-handed-over", "page");
    }
    remove_folder(files);
    expect_refused(commit_handed(), "ci-files-not-handed-over", "page");
}

/** Reading ci.json refuses such a `writes` first, so the commit job's own look is asked itself. */
static void a_protected_file_is_refused_again_where_it_is_committed(void) {
    char *entries[] = {"*"};
    char charts[1100];
    ci_job job;
    ci_made made;
    naula_refusal refusal = {.size = sizeof refusal};
    memset(&job, 0, sizeof job);
    job.name = "page";
    job.writes.items = entries;
    job.writes.count = 1;
    make_home("[\"PAGE.md\"]");
    hand_over_page();
    in_folder(charts, files, "files/charts");
    remove_folder(charts);
    CHECK(ci_made_handed_over(&job, files, &made, &refusal) == NAULA_OK);
    ci_made_release(&made);
    put(files, "files/ci.json", "{}");
    CHECK(ci_made_handed_over(&job, files, &made, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "ci-file-unnamed", "the refusal's code");
    ci_made_release(&made);
}

static void expect_nothing_ran(const char *label) {
    char path[1024];
    path_in(path, "ran");
    if (exists(path)) {
        fprintf(stderr, "%s: a program ran\n", label);
        check_failures++;
    }
}

/** A program that leaves a mark and hands on what it is given, as git would run it from a setting. */
static void make_marker(char *command, size_t capacity) {
    char mark[1024];
    char script[1024];
    char text[1100];
    path_in(mark, "ran");
    path_in(script, "marker.sh");
    snprintf(text, sizeof text, "#!/bin/sh\n: > '%s'\ncat\n", mark);
    write_text(script, text);
    snprintf(command, capacity, "sh '%s'", script);
}

static void plant_hooks(const char *folder, const char *command) {
    static const char *const names[] = {"pre-push", "reference-transaction", "post-index-change", "pre-auto-gc"};
    char text[1100];
    snprintf(text, sizeof text, "#!/bin/sh\n%s\n", command);
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        char relative[128];
        snprintf(relative, sizeof relative, "hooks/%s", names[index]);
        put(folder, relative, text);
        allow_to_run(folder, relative);
    }
}

/** Every setting that starts a program or turns bytes or an address into another. */
static void write_hostile_configuration(char *text, size_t capacity, const char *command) {
    char templates[1024];
    char url[1100];
    path_in(templates, "templates");
    forge_url("origin", url);
    plant_hooks(templates, command);
    snprintf(text, capacity,
             "[core]\n\tfsmonitor = %s\n\thooksPath = %s/hooks\n\tautocrlf = true\n\tsshCommand = %s\n"
             "[filter \"ran\"]\n\tclean = %s\n\tsmudge = %s\n\tprocess = %s\n\trequired = true\n"
             "[init]\n\ttemplateDir = %s\n[credential]\n\thelper = %s\n[commit]\n\tgpgSign = true\n"
             "[gpg]\n\tprogram = %s\n[url \"file:///nowhere/\"]\n\tinsteadOf = %s\n\tpushInsteadOf = %s\n",
             command, templates, command, command, command, command, templates, command, command, url, url);
}

static void nothing_the_repo_sets_up_runs_or_changes_a_byte(void) {
    char command[1100];
    char text[TEXT_SIZE];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    push_from_first(".gitattributes", "* text=auto eol=crlf filter=ran ident\n");
    hand_over_page();
    put(files, "files/PAGE.md", "one\r\ntwo\r\n$Id$\n");
    make_marker(command, sizeof command);
    write_hostile_configuration(text, sizeof text, command);
    put(runner, ".gitattributes", "* text=auto eol=crlf filter=ran ident\n");
    put(runner, ".git/info/attributes", "* filter=ran\n");
    put(runner, ".git/hostile", text);
    git(runner, "config", "include.path", "hostile", NULL);
    plant_hooks(runner, command);
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_home("main:PAGE.md", "one\r\ntwo\r\n$Id$\n", "the bytes");
    expect_nothing_ran("the repo's configuration");
}

/** The mark is taken away at the end of the job, so what is found after it a git of naula's started. */
static void a_monitor_the_job_leaves_is_not_started(void) {
    char command[1100];
    char commands[TEXT_SIZE];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    make_marker(command, sizeof command);
    snprintf(commands, sizeof commands,
             "[\"git\",\"config\",\"core.fsmonitor\",\"%s\"],[\"git\",\"update-index\",\"--fsmonitor\"],"
             "[\"" NAULA_CI_TOOL "\",\"write\",\"PAGE.md\",\"new\"],[\"" NAULA_CI_TOOL "\",\"write\",\"../ran\",\"x\"],"
             "[\"" NAULA_CI_TOOL "\",\"remove\",\"../ran\"]", command);
    run_as_page(commands);
    expect_exit(hand_over(), 0, "naula ci run page --files");
    expect_nothing_ran("the file monitor of the job");
}

static void nothing_the_person_sets_up_runs_or_changes_a_byte(void) {
    char command[1100];
    char text[TEXT_SIZE];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    push_from_first(".gitattributes", "* filter=ran\n");
    hand_over_page();
    put(files, "files/PAGE.md", "one\r\ntwo\n");
    make_marker(command, sizeof command);
    write_hostile_configuration(text, sizeof text, command);
    configure_git(text);
    put(here.folder, "home/.config/git/attributes", "* filter=ran\n");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_home("main:PAGE.md", "one\r\ntwo\n", "the bytes");
    expect_nothing_ran("the person's configuration");
}

static void a_git_folder_in_the_handed_files_is_refused(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    put(files, "git/config", "[core]\n\tbare = true\n");
    expect_refused(commit_handed(), "ci-files-folder-taken", "git");
}

/** With `ident` a checkout holds other bytes than git does, and a job that leaves the file alone hands those on. */
static void a_file_the_job_left_alone_is_unchanged(void) {
    char path[1100];
    char text[256];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    push_from_first(".gitattributes", "*.md ident\n");
    push_from_first("PAGE.md", "$Id$\n");
    run_as_page("[\"" NAULA_CI_TOOL "\",\"say\",\"done\"]");
    in_folder(path, site, "PAGE.md");
    read_text(path, text, sizeof text);
    CHECK(strncmp(text, "$Id: ", 5) == 0);
    expect_exit(hand_over(), 0, "naula ci run page --files");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_text(here.last.output, "nothing differs", 1, "what it says");
    expect_untouched("the default branch");
    push_from_first("PAGE.md", "by hand $Id$\n");
    expect_refused(commit_handed(), "ci-changed-meanwhile", "PAGE.md");
}

/** Where one machine does both, the checkout holds what the job made and says nothing of what it was before. */
static void every_change_is_committed_from_the_checkout_the_job_ran_in(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page("[\"" NAULA_CI_TOOL "\",\"write\",\"PAGE.md\",\"new\"],[\"" NAULA_CI_TOOL
                "\",\"write\",\"charts/c.svg\",\"c\"]");
    expect_exit(hand_over(), 0, "naula ci run page --files");
    expect_exit(naula("ci", "commit", "page", "--repo", site, "--files", files, NULL), 0, "naula ci commit page --files");
    expect_paths("M\tPAGE.md\nA\tcharts/c.svg\n");
    expect_home("main:PAGE.md", "new", "the file");
}

static void a_list_of_unchanged_files_that_contradicts_them_is_refused(void) {
    static const char *const lists[] = {"notes.txt\n", "charts/gone.svg\n", "PAGE.md", "PAGE.md\nPAGE.md\n", "\n",
                                        "../PAGE.md\n", "charts/new.svg\n"};
    char path[1100];
    for (size_t index = 0; index < sizeof lists / sizeof lists[0]; index++) {
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        hand_over_page();
        put(files, "files/charts/new.svg", "new");
        put(files, "unchanged", lists[index]);
        expect_refused(commit_handed(), "ci-files-contradict", "unchanged");
    }
    in_folder(path, files, "unchanged");
    CHECK(remove(path) == 0);
    expect_refused(commit_handed(), "ci-files-not-handed-over", "page");
}

static void a_checkout_without_a_file_a_star_names_hands_nothing_over(void) {
    char path[1100];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page("[\"" NAULA_CI_TOOL "\",\"write\",\"PAGE.md\",\"new\"]");
    git(site, "sparse-checkout", "set", "--no-cone", "/*", "!/charts/b.svg", NULL);
    in_folder(path, site, "charts/b.svg");
    CHECK(!exists(path));
    expect_exit(hand_over(), 1, "naula ci run page --files");
    expect_text(here.last.error, "ci-file-not-checked-out", 1, "the refusal's code");
    expect_text(here.last.error, "charts/b.svg", 1, "the refusal's detail");
    CHECK(!exists(files));
    git(site, "sparse-checkout", "set", "--no-cone", "/*", "!/PAGE.md", NULL);
    expect_exit(hand_over(), 0, "a file the job itself has to make");
}

static const char *site_path(const char *relative) {
    static char path[1100];
    in_folder(path, site, relative);
    return path;
}

/** Expects the hand over refused before the job starts, with this file and code. */
static void expect_not_started(const char *way, const char *code, const char *path) {
    expect_exit(hand_over(), 1, way);
    expect_text(here.last.error, code, 1, way);
    expect_text(here.last.error, path, 1, way);
    expect_text(here.last.output, "wrote PAGE.md", 0, way);
    CHECK(!exists(files));
}

#define WRITES_PAGE "[\"" NAULA_CI_TOOL "\",\"write\",\"PAGE.md\",\"new\"]"

/** What an earlier run left would be taken for what was there, and the change be lost without a word. */
static void what_an_earlier_run_left_is_refused_before_the_job(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page(WRITES_PAGE);
    expect_exit(naula("ci", "run", "page", "--repo", site, NULL), 0, "naula ci run page");
    expect_not_started("a second run", "ci-file-changed-before", "PAGE.md");
    expect_text(here.last.error, "commit it, or restore or remove it, then run again", 1, "the way out");
    expect_exit(naula("ci", "run", "page", "--repo", site, NULL), 0, "naula ci run page again");
    git(site, "checkout", "--quiet", "--", "PAGE.md", NULL);
    expect_exit(hand_over(), 0, "the file restored");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_paths("M\tPAGE.md\n");
}

static void an_edit_of_the_person_is_refused_before_the_job(void) {
    static const struct {
        const char *way;
        const char *path;
        const char *words[3];
        int is_put_back;
    } edits[] = {
        {"a changed file", "charts/a.svg", {NULL}, 0},
        {"a staged file", "charts/a.svg", {"add", "charts/a.svg"}, 0},
        {"a staged file whose bytes were put back", "charts/a.svg", {"add", "charts/a.svg"}, 1},
        {"a file git is told to skip", "charts/a.svg", {"update-index", "--skip-worktree", "charts/a.svg"}, 0},
        {"a file git is told to take for unchanged", "charts/a.svg", {"update-index", "--assume-unchanged", "charts/a.svg"}, 0},
        {"an untracked file", "charts/new.svg", {NULL}, 0},
        {"a staged new file", "charts/new.svg", {"add", "charts/new.svg"}, 0},
        {"a file to be added later", "charts/new.svg", {"add", "--intent-to-add", "charts/new.svg"}, 0},
        {"an ignored file", "charts/new.svg", {"config", "core.excludesFile", "../ignored"}, 0},
    };
    for (size_t index = 0; index < sizeof edits / sizeof edits[0]; index++) {
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        run_as_page(WRITES_PAGE);
        put(here.folder, "ignored", "*.svg\n");
        put(site, edits[index].path, "z");
        if (edits[index].words[0] != NULL) {
            git(site, edits[index].words[0], edits[index].words[1], edits[index].words[2], NULL);
        }
        if (edits[index].is_put_back) {
            put(site, edits[index].path, "a");
        }
        expect_not_started(edits[index].way, "ci-file-changed-before", edits[index].path);
    }
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page(WRITES_PAGE);
    CHECK(remove(site_path("charts/a.svg")) == 0);
    put(site, "charts/a.svg/inner.txt", "x");
    expect_not_started("a folder in the place of a file", "ci-file-changed-before", "charts/a.svg");
}

/** A checkout may hold other bytes than the commit does, and is then as it was laid down all the same. */
static void line_ends_of_a_checkout_are_no_change(void) {
    char path[1100];
    char text[64];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    push_from_first(".gitattributes", "charts/a.svg text eol=crlf\n");
    push_from_first("charts/a.svg", "one\ntwo\n");
    run_as_page(WRITES_PAGE);
    in_folder(path, site, "charts/a.svg");
    read_text(path, text, sizeof text);
    check_text(text, "one\r\ntwo\r\n", "the file as the checkout lays it down");
    expect_exit(hand_over(), 0, "naula ci run page --files");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_paths("M\tPAGE.md\n");
}

/** Only the filter could tell whether such a file was changed, and an earlier job may have named the program it is. */
static void a_filter_is_not_started_to_judge_a_file(void) {
    static const char *const names[] = {"mark", "unspecified", "unset", "set"};
    char command[1100];
    char key[64];
    char line[64];
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        make_marker(command, sizeof command);
        run_as_page(WRITES_PAGE);
        snprintf(line, sizeof line, "*.svg filter=%s\n", names[index]);
        put(site, ".git/info/attributes", line);
        snprintf(key, sizeof key, "filter.%s.clean", names[index]);
        git(site, "config", key, command, NULL);
        put(site, "charts/a.svg", "z");
        expect_not_started(names[index], "ci-file-filtered", "charts/a.svg");
        expect_nothing_ran(names[index]);
        put(site, "charts/a.svg", "a");
        expect_exit(hand_over(), 0, "a file that is as its commit");
        expect_nothing_ran(names[index]);
    }
}

/** Takes back what a run handed over and wrote, so that the next one may start. */
static void take_back_the_run(void) {
    remove_folder(files);
    put(site, "PAGE.md", "old");
}

/** Commits charts whose names together are more than naula gives git at once. */
static void push_many_charts(void) {
    char relative[64];
    char first[1024];
    path_in(first, "first");
    for (int number = 0; number < FILES_OF_THREE_QUESTIONS; number++) {
        snprintf(relative, sizeof relative, "charts/%d.svg", number);
        put(first, relative, "one\ntwo\n");
    }
    git(first, "add", "--all", NULL);
    git(first, "commit", "--quiet", "--message", "charts", NULL);
    git(first, "push", "--quiet", home, "main", NULL);
}

static void many_charts_are_judged_one_by_one(void) {
    char command[1100];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    push_from_first(".gitattributes", "charts/*.svg text eol=crlf\n");
    push_many_charts();
    run_as_page(WRITES_PAGE);
    expect_exit(hand_over(), 0, "naula ci run page --files");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_paths("M\tPAGE.md\n");
    take_back_the_run();
    put(site, "charts/0.svg", "changed\n");
    expect_not_started("a changed file, the first of many", "ci-file-changed-before", "charts/0.svg");
    put(site, "charts/0.svg", "one\ntwo\n");
    put(site, "charts/99.svg", "changed\n");
    expect_not_started("a changed file, the last of many", "ci-file-changed-before", "charts/99.svg");
    make_marker(command, sizeof command);
    git(site, "config", "filter.mark.clean", command, NULL);
    put(site, ".git/info/attributes", "charts/99.svg filter=mark\n");
    expect_not_started("a filtered file among many", "ci-file-filtered", "charts/99.svg");
    expect_nothing_ran("a filtered file among many");
}

/** git starts no program for these and lays the file down as it does any other. */
static void a_filter_that_names_no_program_is_none(void) {
    static const char *const attributes[] = {"-filter", "filter", "filter=missing"};
    char line[64];
    for (size_t index = 0; index < sizeof attributes / sizeof attributes[0]; index++) {
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        snprintf(line, sizeof line, "charts/*.svg text eol=crlf %s\n", attributes[index]);
        push_from_first(".gitattributes", line);
        push_from_first("charts/a.svg", "one\ntwo\n");
        run_as_page(WRITES_PAGE);
        git(site, "config", "filter.missing-too.clean", "other", NULL);
        expect_exit(hand_over(), 0, attributes[index]);
        take_back_the_run();
        put(site, "charts/a.svg", "z");
        expect_not_started(attributes[index], "ci-file-changed-before", "charts/a.svg");
    }
}

static void a_checkout_without_a_commit_is_told_so(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page(WRITES_PAGE);
    git(site, "checkout", "--quiet", "--orphan", "unborn", NULL);
    expect_not_started("a repo with no commit", "ci-no-commit", "commit");
}

/** A repo whose commit is gone is damaged, and a new commit would not mend it. */
static void a_lost_commit_is_not_taken_for_none(void) {
    static const char *const damages[][2] = {{".git/HEAD", MISSING "\n"}, {".git/refs/heads/main", MISSING "\n"},
                                             {".git/refs/heads/main", "junk\n"}};
    for (size_t index = 0; index < sizeof damages / sizeof damages[0]; index++) {
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        run_as_page(WRITES_PAGE);
        put(site, damages[index][0], damages[index][1]);
        expect_not_started(damages[index][0], "ci-commit-missing", "HEAD");
        expect_text(here.last.error, "ci-no-commit", 0, "a repo with commits");
    }
}

static void a_path_longer_than_windows_takes_is_handed_over_and_committed(void) {
    static const char person[] = "[user]\n\tname = Person\n\temail = person@example.invalid\n";
    char config[256];
    char name[190] = "charts/";
    char first[1024];
    unsigned long error = 0;
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    snprintf(config, sizeof config, "%s[core]\n\tautocrlf = false\n\tlongpaths = true\n", person);
    configure_git(config);
    memset(name + strlen("charts/"), 'x', sizeof name - sizeof "charts/.svg");
    memcpy(name + sizeof name - sizeof ".svg", ".svg", sizeof ".svg");
    path_in(first, "first");
    CHECK(disk_file_replace(first, name, (const uint8_t *)"x", 1, DISK_FOR_NAULA_FILE, &error) == NAULA_OK);
    run_as_page(WRITES_PAGE);
    CHECK(exists(site_path(name)));
    expect_exit(hand_over(), 0, "naula ci run page --files");
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_paths("M\tPAGE.md\n");
    take_back_the_run();
    configure_git(person);
    expect_exit(hand_over(), 0, "for a person whose git takes no long path");
}

/** Puts a git before the real one that prints `answer` when asked `question`. */
static void answer_in_place_of_git(const char *question, const char *answer) {
    static char search[4096];
    char script[TEXT_SIZE];
    snprintf(script, sizeof script,
             "#!/bin/sh\nPATH=${PATH#*:}\ncase \" $* \" in *' %s '*) printf '%s'; exit 0;; esac\nexec git \"$@\"\n", question, answer);
    put(here.folder, "front/git", script);
    allow_to_run(here.folder, "front/git");
    snprintf(search, sizeof search, "PATH=%.900s/front:%.3000s", here.folder, getenv("PATH"));
    here.environment[4] = search;
}

static void an_answer_of_git_that_is_cut_short_is_refused(void) {
#if !defined(_WIN32)
    static const char *const answers[][2] = {
        {"check-attr", "charts/a.svg"},
        {"check-attr", "charts/a.svg\\000"},
        {"check-attr", "charts/a.svg\\000filter\\000"},
        {"check-attr", "charts/a.svg\\000filter\\000mark"},
        {"check-attr", "charts/a.svg\\000text\\000set\\000charts/a.svg\\000"},
        {"--get-regexp", "x\\000"},
        {"--get-regexp", "filter.clean\\nmark.x\\000"},
        {"--get-regexp", "filter.mark.clean\\nmark"},
    };
    for (size_t index = 0; index < sizeof answers / sizeof answers[0]; index++) {
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        push_from_first(".gitattributes", "charts/*.svg text eol=crlf\n");
        push_from_first("charts/a.svg", "one\ntwo\n");
        run_as_page(WRITES_PAGE);
        answer_in_place_of_git(answers[index][0], answers[index][1]);
        expect_not_started(answers[index][1], "ci-git-unreadable", answers[index][0][0] == 'c' ? "check-attr" : "config");
    }
#endif
}

static void a_file_below_the_top_is_told_so_before_its_files_are_sought(void) {
    char below[1100];
    char text[TEXT_SIZE];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    run_as_page(WRITES_PAGE);
    in_folder(below, site, "ci.json");
    read_text(below, text, sizeof text);
    put(site, "below/ci.json", text);
    in_folder(below, site, "below");
    expect_exit(naula("ci", "run", "page", "--repo", below, "--files", files, NULL), 1, "a folder below the top");
    expect_text(here.last.error, "ci-not-at-the-top", 1, "the refusal's code");
    CHECK(!exists(files));
}

static void what_the_machine_sets_up_runs_nothing(void) {
    char command[1100];
    char text[TEXT_SIZE];
    char system[1100];
    char templates[1100];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    make_marker(command, sizeof command);
    write_hostile_configuration(text, sizeof text, command);
    put(here.folder, "system", text);
    snprintf(system, sizeof system, "GIT_CONFIG_SYSTEM=%.900s/system", here.folder);
    snprintf(templates, sizeof templates, "GIT_TEMPLATE_DIR=%.900s/templates", here.folder);
    here.environment[4] = system;
    here.environment[5] = templates;
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_nothing_ran("the machine's configuration");
}

/** What a program of the repo could reach, an include or the person's own configuration, names no home. */
static void only_the_checkout_itself_names_the_home(void) {
    char text[1400];
    char url[1100];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    forge_url("origin", url);
    git(runner, "remote", "remove", "origin", NULL);
    snprintf(text, sizeof text, "[remote \"origin\"]\n\turl = %s\n", url);
    put(runner, ".git/more", text);
    git(runner, "config", "include.path", "more", NULL);
    expect_refused(commit_handed(), "ci-no-remote", "runner");
    git(runner, "config", "--unset", "include.path", NULL);
    configure_git(text);
    expect_refused(commit_handed(), "ci-no-remote", "runner");
}

static void the_checkout_and_the_handed_files_stay_as_they_are(void) {
    const char *state[] = {"git", "status", "--porcelain", NULL};
    char path[1100];
    char before[65];
    char after[65];
    naula_run_result result;
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    revision(runner, "HEAD", before);
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    revision(runner, "HEAD", after);
    check_text(after, before, "HEAD of the checkout");
    CHECK(run_in(runner, state, NULL, &result) && result.output_length == 0);
    naula_run_result_release(&result);
    in_folder(path, files, "git");
    CHECK(!exists(path));
}

static void words_of_the_home_stay_on_one_line(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    git(home, "config", "receive.maxInputSize", "1", NULL);
    expect_refused(commit_handed(), "git-failed", "git push");
    const char *detail = strstr(here.last.error, "git-failed");
    const char *end = detail == NULL ? NULL : strchr(detail, '\n');
    CHECK(end != NULL && strncmp(end, "\n  fix: ", 8) == 0);
}

static void a_job_without_writes_and_a_repo_without_a_remote_are_refused(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    expect_refused(naula("ci", "commit", "test", "--repo", runner, "--files", files, NULL), "ci-job-writes-nothing", "test");
    expect_refused(naula("ci", "commit", "pages", "--repo", runner, "--files", files, NULL), "ci-job-unknown", "pages");
    git(runner, "remote", "remove", "origin", NULL);
    expect_refused(commit_handed(), "ci-no-remote", "runner");
}

/** What such a job writes stands in the resolved form alone. */
static void a_shared_workflow_is_committed_by_its_resolved_form(void) {
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    put(runner, "ci.json",
        "{\"format\":1,\"naula\":\"" COMMIT "\",\"shared\":{\"flow\":{\"id\":\"git:" COMMIT "\","
        "\"at\":[{\"url\":\"https://flows.example.invalid/flow.git\",\"domain\":\"flows.example.invalid\"}],\"commit\":\"" COMMIT "\",\"path\":\"flow.json\"}},"
        "\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"use\":\"flow\"}}}");
    expect_refused(commit_handed(), "ci-resolved-missing", "ci.resolved.json");
}

static void a_person_out_of_shape_is_refused(void) {
    static const char *const people[] = {"NAULA_CI_AUTHOR=starter", "NAULA_CI_AUTHOR=<a@b>", "NAULA_CI_AUTHOR=a <b> c",
                                         "NAULA_CI_AUTHOR", "NAULA_CI_AUTHOR= <a@b>", "NAULA_CI_AUTHOR=a <>", "NAULA_CI_AUTHOR=a <b>\nGIT_DIR=x"};
    for (size_t index = 0; index < sizeof people / sizeof people[0]; index++) {
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        hand_over_page();
        here.environment[2] = people[index];
        expect_refused(commit_handed(), "ci-person-invalid", "NAULA_CI_AUTHOR");
    }
}

/** Points the runner at a server that wants a login, sends the token back in its answer and keeps what it was asked. */
static http_fixture *start_guarded_home(char url[80]) {
    static const http_route routes[] = {
        {"/site.git/info/refs?service=git-upload-pack", 401,
         "WWW-Authenticate: Basic realm=\"x\"\r\nContent-Type: text/plain\r\n", GUARDED_ANSWER, sizeof GUARDED_ANSWER - 1,
         HTTP_ROUTE_BODY_LENGTH,
         NULL, NULL, 0, 0},
    };
    http_fixture *server = http_fixture_start(routes, sizeof routes / sizeof routes[0]);
    CHECK(server != NULL);
    snprintf(url, 80, "http://127.0.0.1:%u/site.git", server == NULL ? 0u : (unsigned)http_fixture_port(server));
    return server;
}

static void expect_no_token_in(const char *folder, const char *relative) {
    char path[1100];
    static char text[1 << 20];
    in_folder(path, folder, relative);
    read_text(path, text, sizeof text);
    CHECK(text[0] != '\0');
    CHECK(strstr(text, TOKEN) == NULL && strstr(text, LOGIN_IN_BASE64) == NULL);
}

static char *commit_with_token(const char *url, http_fixture *server) {
    static char trace[1100];
    static char wire[1100];
    snprintf(trace, sizeof trace, "GIT_TRACE2=%.900s/trace.txt", here.folder);
    snprintf(wire, sizeof wire, "GIT_TRACE_CURL=%.900s/trace.txt", here.folder);
    here.environment[4] = "NAULA_CI_TOKEN=" TOKEN;
    here.environment[5] = "NAULA_CI_USER=x-access-token";
    here.environment[6] = trace;
    here.environment[7] = wire;
    here.environment[8] = "GIT_TRACE_CURL_NO_DATA=1";
    git(runner, "remote", "set-url", "origin", url, NULL);
    expect_exit(commit_handed(), 1, "naula ci commit page --files");
    return server == NULL ? NULL : http_fixture_stop(server);
}

static void the_token_reaches_the_home_and_nothing_that_is_kept(void) {
    static char trace[1 << 20];
    char bound[160];
    char path[1100];
    char url[80];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    http_fixture *server = start_guarded_home(url);
    char *asked = commit_with_token(url, server);
    expect_text(asked == NULL ? "" : asked, "Authorization: Basic " LOGIN_IN_BASE64, 1, "what the home was sent");
    expect_output(TOKEN, 0, "what naula prints");
    expect_output(LOGIN_IN_BASE64, 0, "what naula prints");
    expect_output("sent *****", 1, "the home's own words");
    expect_no_token_in(here.folder, "trace.txt");
    expect_no_token_in(runner, ".git/config");
    snprintf(bound, sizeof bound, "credential.%.*s.helper=", (int)(strlen(url) - strlen("/site.git")), url);
    in_folder(path, here.folder, "trace.txt");
    read_text(path, trace, sizeof trace);
    expect_text(trace, bound, 1, "where the login is bound to");
    naula_memory_release(asked);
}

static void a_login_of_the_person_is_never_sent(void) {
    char url[80];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    configure_git("[user]\n\tname = Person\n");
    put(here.folder, "home/.netrc", "machine 127.0.0.1 login person password hidden\n");
    put(here.folder, "home/_netrc", "machine 127.0.0.1 login person password hidden\n");
    http_fixture *server = start_guarded_home(url);
    git(runner, "remote", "set-url", "origin", url, NULL);
    expect_exit(commit_handed(), 1, "naula ci commit page --files");
    char *asked = server == NULL ? NULL : http_fixture_stop(server);
    expect_text(asked == NULL ? "" : asked, "GET /site.git/info/refs", 1, "what the home was asked");
    expect_text(asked == NULL ? "" : asked, "Authorization", 0, "what the home was sent");
    naula_memory_release(asked);
}

/** The server asks for a login itself and names another host, as a home that wants the token of its neighbour would. */
static void a_home_that_sends_git_elsewhere_gets_nothing_there(void) {
    char target[160];
    char headers[260];
    char url[80];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    http_fixture *other = start_guarded_home(target);
    snprintf(headers, sizeof headers, "Location: %s/info/refs?service=git-upload-pack\r\n", target);
    const http_route routes[] = {{"/site.git/info/refs?service=git-upload-pack", 302, headers, "", 0,
                                  HTTP_ROUTE_BODY_LENGTH, NULL, NULL, 0, 0}};
    http_fixture *server = http_fixture_start(routes, 1);
    CHECK(server != NULL);
    snprintf(url, sizeof url, "http://127.0.0.1:%u/site.git", server == NULL ? 0u : (unsigned)http_fixture_port(server));
    naula_memory_release(commit_with_token(url, server));
    char *asked = other == NULL ? NULL : http_fixture_stop(other);
    expect_text(asked == NULL ? "" : asked, "GET", 0, "what the other home was asked");
    naula_memory_release(asked);
}

static void a_token_goes_over_https_alone(void) {
    static const char *const urls[] = {"http://home.example.invalid/site.git", "ssh://home.example.invalid/site.git",
                                       "home.example.invalid:site.git", "https://someone@home.example.invalid/site.git",
                                       "https://*.example.invalid/site.git", "https://home.example.invalid?/site.git",
                                       "https://home.example.invalid#/site.git", "https://home=x.example.invalid/site.git"};
    for (size_t index = 0; index < sizeof urls / sizeof urls[0]; index++) {
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        hand_over_page();
        commit_with_token(urls[index], NULL);
        expect_text(here.last.error, "ci-token-needs-https", 1, urls[index]);
    }
}

/** The first address answers as a home without a branch does, the second as none at all. */
static void a_password_of_an_address_is_never_shown(void) {
    static const char empty[] = "001e# service=git-upload-pack\n00000000";
    static const http_route routes[] = {
        {"/site.git/info/refs?service=git-upload-pack", 200,
         "Content-Type: application/x-git-upload-pack-advertisement\r\n", empty, sizeof empty - 1, HTTP_ROUTE_BODY_LENGTH,
         NULL, NULL, 0, 0}};
    static const char *const names[] = {"site", "none"};
    static const char *const codes[] = {"ci-no-default-branch", "git-failed"};
    for (size_t index = 0; index < 2; index++) {
        char url[120];
        make_home("[\"PAGE.md\",\"charts/*.svg\"]");
        hand_over_page();
        http_fixture *server = http_fixture_start(routes, 1);
        CHECK(server != NULL);
        snprintf(url, sizeof url, "http://person:hidden-word@127.0.0.1:%u/%s.git",
                 server == NULL ? 0u : (unsigned)http_fixture_port(server), names[index]);
        git(runner, "remote", "set-url", "origin", url, NULL);
        expect_refused(commit_handed(), codes[index], names[index]);
        expect_output("hidden-word", 0, "what naula prints");
        naula_memory_release(server == NULL ? NULL : http_fixture_stop(server));
    }
}

static void read_calls(const char *name, char *text, size_t capacity) {
    char path[1100];
    in_folder(path, here.folder, name);
    read_text(path, text, capacity);
}

/** A git in front of the real one writes down which calls were given the token and leads them to the home on the disk. */
static void only_a_git_that_talks_to_the_home_is_given_the_token(void) {
#if !defined(_WIN32)
    static const char address[] = "http://127.0.0.1:1/site.git";
    static const char *const talks[] = {" ls-remote ", " fetch ", " push "};
    char script[TEXT_SIZE];
    char url[1100];
    static char text[1 << 16];
    static char search[4096];
    make_home("[\"PAGE.md\",\"charts/*.svg\"]");
    hand_over_page();
    forge_url("origin", url);
    snprintf(script, sizeof script,
             "#!/bin/sh\nPATH=${PATH#*:}\nprintf '%%s\\n' \" $* \" >> '%.900s/all'\n[ -z \"$NAULA_CI_TOKEN\" ] && exec git \"$@\"\n"
             "printf '%%s\\n' \" $* \" >> '%.900s/given'\nexec git -c 'url.%.900s.insteadOf=%s' \"$@\"\n",
             here.folder, here.folder, url, address);
    put(here.folder, "front/git", script);
    allow_to_run(here.folder, "front/git");
    git(runner, "remote", "set-url", "origin", address, NULL);
    snprintf(search, sizeof search, "PATH=%.900s/front:%.3000s", here.folder, getenv("PATH"));
    here.environment[4] = "NAULA_CI_TOKEN=" TOKEN;
    here.environment[5] = search;
    expect_exit(commit_handed(), 0, "naula ci commit page --files");
    expect_home("main:PAGE.md", "new", "the file");
    read_calls("all", text, sizeof text);
    expect_text(text, " --version ", 1, "the calls");
    expect_text(text, " commit-tree ", 1, "the calls");
    read_calls("given", text, sizeof text);
    for (size_t index = 0; index < sizeof talks / sizeof talks[0]; index++) {
        expect_text(text, talks[index], 1, "the calls with the token");
    }
    for (char *line = strtok(text, "\n"); line != NULL; line = strtok(NULL, "\n")) {
        if (strstr(line, talks[0]) == NULL && strstr(line, talks[1]) == NULL && strstr(line, talks[2]) == NULL) {
            fprintf(stderr, "given the token: git%s\n", line);
            check_failures++;
        }
    }
#endif
}

typedef struct named_case {
    const char *name;
    void (*run)(void);
} named_case;

#define CASE(name) {#name, name}

static const named_case tests[] = {
    CASE(handed_files_are_committed_for_who_started_the_run),
    CASE(what_run_hands_over_commit_takes),
    CASE(a_file_git_ignores_is_handed_over_where_writes_names_it),
    CASE(a_link_the_job_leaves_is_no_removed_file),
    CASE(the_base_is_read_before_the_job_runs),
    CASE(a_failed_job_hands_nothing_over),
    CASE(a_job_that_makes_too_much_hands_nothing_over),
    CASE(nothing_is_committed_where_nothing_differs),
    CASE(a_commit_stands_on_the_newest_tip),
    CASE(a_file_changed_there_meanwhile_stops_it),
    CASE(a_branch_that_moves_during_the_push_is_tried_again),
    CASE(a_push_the_home_refuses_is_not_tried_again),
    CASE(a_push_never_forces),
    CASE(a_home_of_the_longer_ids_is_committed_to),
    CASE(a_mode_stays_as_it_is),
    CASE(a_star_that_names_less_removes_and_a_promised_file_never),
    CASE(a_file_writes_does_not_name_is_refused),
    CASE(what_says_what_runs_is_refused_in_any_case),
    CASE(a_path_another_file_system_reads_otherwise_is_refused),
    CASE(a_link_is_refused),
    CASE(a_link_and_a_submodule_there_are_never_replaced),
    CASE(a_huge_file_is_refused),
    CASE(too_many_files_are_refused),
    CASE(every_batch_of_many_files_is_committed),
    CASE(a_protected_file_is_refused_again_where_it_is_committed),
    CASE(a_folder_without_its_base_is_refused),
    CASE(nothing_the_repo_sets_up_runs_or_changes_a_byte),
    CASE(a_monitor_the_job_leaves_is_not_started),
    CASE(nothing_the_person_sets_up_runs_or_changes_a_byte),
    CASE(what_the_machine_sets_up_runs_nothing),
    CASE(only_the_checkout_itself_names_the_home),
    CASE(a_git_folder_in_the_handed_files_is_refused),
    CASE(a_file_the_job_left_alone_is_unchanged),
    CASE(every_change_is_committed_from_the_checkout_the_job_ran_in),
    CASE(a_list_of_unchanged_files_that_contradicts_them_is_refused),
    CASE(a_checkout_without_a_file_a_star_names_hands_nothing_over),
    CASE(what_an_earlier_run_left_is_refused_before_the_job),
    CASE(an_edit_of_the_person_is_refused_before_the_job),
    CASE(line_ends_of_a_checkout_are_no_change),
    CASE(a_filter_is_not_started_to_judge_a_file),
    CASE(many_charts_are_judged_one_by_one),
    CASE(a_filter_that_names_no_program_is_none),
    CASE(a_checkout_without_a_commit_is_told_so),
    CASE(a_lost_commit_is_not_taken_for_none),
    CASE(a_path_longer_than_windows_takes_is_handed_over_and_committed),
    CASE(an_answer_of_git_that_is_cut_short_is_refused),
    CASE(a_file_below_the_top_is_told_so_before_its_files_are_sought),
    CASE(the_checkout_and_the_handed_files_stay_as_they_are),
    CASE(words_of_the_home_stay_on_one_line),
    CASE(a_job_without_writes_and_a_repo_without_a_remote_are_refused),
    CASE(a_shared_workflow_is_committed_by_its_resolved_form),
    CASE(a_person_out_of_shape_is_refused),
    CASE(the_token_reaches_the_home_and_nothing_that_is_kept),
    CASE(a_login_of_the_person_is_never_sent),
    CASE(a_home_that_sends_git_elsewhere_gets_nothing_there),
    CASE(a_token_goes_over_https_alone),
    CASE(a_password_of_an_address_is_never_shown),
    CASE(only_a_git_that_talks_to_the_home_is_given_the_token),
};

int main(int count, char **values) {
    naula_json_use_allocator();
    for (size_t index = 0; count == 2 && index < sizeof tests / sizeof tests[0]; index++) {
        if (strcmp(values[1], tests[index].name) == 0) {
            case_number = index;
            tests[index].run();
            naula_run_result_release(&here.last);
            check_failures += fixture_check_failures();
            return check_summary(values[1]);
        }
    }
    fprintf(stderr, "usage: ci_commit_test <test name>\n");
    return 2;
}
