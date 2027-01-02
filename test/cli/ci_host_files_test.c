#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/provider.h"

#define COMMIT "27f206b27f206b27f206b27f206b27f206b27f20"
#define NUMBERS                                                                                                         \
    "\"numbers\":{\"on\":{\"push\":[\"default\"],\"schedule\":\"17 5 * * *\",\"manual\":true},"                         \
    "\"run\":[[\"python3\",\"tools/numbers.py\"]],\"writes\":[\"numbers.json\",\"charts/*.svg\"]}"
#define TEST "\"test\":{\"on\":{\"pull\":true,\"push\":[\"default\",\"development\"]},\"run\":[[\"tool\"]]}"
#define NUMBERS_FILE ".github/workflows/naula-numbers.yml"
#define TEST_FILE ".github/workflows/naula-test.yml"

static char repo[1024];
static char text[1 << 16];

static void put(const char *relative, const char *content) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", repo, relative);
    write_text(path, content);
}

static int holds(const char *relative) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", repo, relative);
    return exists(path);
}

static const char *read(const char *relative) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", repo, relative);
    read_text(path, text, sizeof text);
    return text;
}

static void put_jobs(const char *jobs) {
    char file[TEXT_SIZE];
    snprintf(file, sizeof file, "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{%s}}", jobs);
    put("ci.json", file);
}

static void make_site(const char *jobs) {
    const char *files[] = {"notes.txt", "notes", NULL};
    start_case();
    make_repo("site", files);
    path_in(repo, "site");
    git(repo, "remote", "add", "origin", "https://github.com/invented/site.git", NULL);
    put_jobs(jobs);
}

static void expect_done(const char *word) {
    expect_exit(naula("ci", word, "--repo", repo, NULL), 0, word);
}

static void expect_refused(const char *word, const char *code, const char *detail) {
    expect_exit(naula("ci", word, "--repo", repo, NULL), 1, word);
    expect_text(here.last.error, code, 1, "the refusal's code");
    expect_text(here.last.error, detail, 1, "the refusal's detail");
}

static void the_file_of_a_job_that_writes_is_this_one(void) {
    static char wanted[1 << 16];
    make_site(NUMBERS);
    read_text(NAULA_CI_GITHUB_FIXTURES "/naula-numbers.yml", wanted, sizeof wanted);
    expect_done("write");
    check_text(read(NUMBERS_FILE), wanted, "the made file");
    expect_done("check");
}

/** Asking for naula takes the token, in a step that ends before anything is built or run. */
static void expect_no_token_from_the_build_on(const char *job) {
    const char *build = strstr(job, "- name: Build naula\n");
    CHECK(build != NULL && strstr(build, "token") == NULL);
}

static void a_job_without_writes_gets_no_right_to_write(void) {
    make_site(TEST);
    expect_done("write");
    expect_text(read(TEST_FILE), "  pull_request:\n", 1, "its triggers");
    expect_text(text, "permissions: {}\n", 1, "the rights of the file");
    expect_text(text, "      contents: read\n", 1, "the rights of the job");
    expect_text(text, "contents: write", 0, "the rights of the job");
    expect_text(text, "pull_request_target", 0, "its triggers");
    expect_no_token_from_the_build_on(text);
    expect_text(text, "secrets", 0, "what the job is given");
}

/** The right to write stands below the commit job alone, and no job keeps a login in its checkout. */
static void only_the_commit_job_may_write(void) {
    make_site(NUMBERS);
    expect_done("write");
    read(NUMBERS_FILE);
    const char *commit_job = strstr(text, "  'numbers-commit':\n");
    const char *write = strstr(text, "contents: write");
    CHECK(commit_job != NULL && write > commit_job && strstr(commit_job, "ci run") == NULL);
    char *first_job = commit_job == NULL ? NULL : naula_memory_duplicate_text(text);
    if (first_job != NULL) {
        first_job[commit_job - text] = '\0';
        expect_no_token_from_the_build_on(first_job);
    }
    naula_memory_release(first_job);
    size_t checkouts = 0;
    size_t without_login = 0;
    for (const char *at = text; (at = strstr(at, "actions/checkout@")) != NULL; at++) {
        checkouts++;
    }
    for (const char *at = text; (at = strstr(at, "persist-credentials: false")) != NULL; at++) {
        without_login++;
    }
    CHECK(checkouts == 2 && without_login == 2);
}

/** Whether `check` stands between the build and `next`, so a file changed by hand ends the job before that. */
static void expect_checked_before(const char *job, const char *next) {
    const char *build = strstr(job, "- name: Build naula\n");
    const char *check = strstr(job, "/naula\" ci check'\n");
    const char *then = strstr(job, next);
    CHECK(build != NULL && check > build && then > check);
}

static void the_minutes_of_a_job_hold_on_the_host(void) {
    make_site("\"test\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]],\"minutes\":90}");
    expect_done("write");
    expect_text(read(TEST_FILE), "      - name: Run the job\n        timeout-minutes: 90\n        run: ", 1, "the step");
    expect_text(text, "    runs-on: ubuntu-24.04\n    timeout-minutes: 120\n", 1, "the job, with the steps around it");
    make_site(TEST);
    expect_done("write");
    expect_text(read(TEST_FILE), "timeout-minutes", 0, "a job that names none");
}

static void a_job_runs_on_a_machine_of_each_of_its_systems(void) {
    make_site("\"test\":{\"on\":{\"manual\":true},\"systems\":[\"linux-x64\",\"windows-x64\",\"macos-arm64\"],\"run\":[[\"tool\"]]}");
    expect_done("write");
    expect_text(read(TEST_FILE), "          - system: 'linux-x64'\n            runner: 'ubuntu-24.04'\n", 1, "linux");
    expect_text(text, "          - system: 'windows-x64'\n            runner: 'windows-2025'\n", 1, "windows");
    expect_text(text, "          - system: 'macos-arm64'\n            runner: 'macos-15'\n", 1, "macos");
    expect_text(text, "      fail-fast: false\n", 1, "one machine's failure stops no other");
    expect_text(text, "    runs-on: ${{ matrix.runner }}\n", 1, "the machine");
    make_site("\"test\":{\"on\":{\"manual\":true},\"systems\":[\"windows-x64\"],\"run\":[[\"tool\"]]}");
    expect_done("write");
    expect_text(read(TEST_FILE), "    runs-on: windows-2025\n", 1, "the one machine");
    expect_text(text, "matrix", 0, "a job on one system");
}

static void a_push_to_any_branch_starts_the_job(void) {
    make_site("\"test\":{\"on\":{\"push\":[\"any\"]},\"run\":[[\"tool\"]]}");
    expect_done("write");
    expect_text(read(TEST_FILE), "  push:\n    branches: ['**']\n", 1, "its triggers");
    expect_text(text, "    if: ", 0, "a condition on the branch");
}

#define ON_PUSHES "\"on\":{\"push\":[\"any\"],\"pull\":true},"

static void a_file_is_named_after_the_job_that_waits_for_none(void) {
    make_site("\"promote\":{" ON_PUSHES "\"needs\":[\"test\"],\"run\":[[\"tool\"]]},\"test\":{" ON_PUSHES "\"run\":[[\"tool\"]]}");
    expect_done("write");
    CHECK(holds(TEST_FILE) && !holds(".github/workflows/naula-promote.yml"));
    expect_text(read(TEST_FILE), "\nname: 'test'\n", 1, "its name on the host");
}

/** They share the file of the first, each with its own starts, since a job waits only for one of its own file. */
static void jobs_that_need_each_other_share_a_file(void) {
    make_site("\"test\":{" ON_PUSHES "\"run\":[[\"tool\"]]},\"lint\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]},"
              "\"ship\":{\"on\":{\"push\":[\"development\"]},\"needs\":[\"test\"],\"run\":[[\"tool\"]]}");
    expect_done("write");
    CHECK(holds(".github/workflows/naula-lint.yml") && !holds(".github/workflows/naula-ship.yml"));
    expect_text(read(TEST_FILE), "\n  'ship':\n    needs: ['test']\n    if: >-\n      (github.event_name == 'push' && "
                                 "github.ref == 'refs/heads/development')\n", 1, "the job that waits");
    expect_text(text, "\n  'test':\n    if: >-\n      (github.event_name == 'push' && github.ref_type == 'branch') ||\n"
                      "      (github.event_name == 'pull_request')\n", 1, "the job it waits for");
    expect_text(text, "'lint'", 0, "a job nobody waits for");
    expect_done("check");
}

static void a_job_waits_for_the_commit_of_one_that_writes(void) {
    make_site(NUMBERS ",\"ship\":{\"on\":{\"schedule\":\"17 5 * * *\"},\"needs\":[\"numbers\"],\"run\":[[\"tool\"]]}");
    expect_done("write");
    expect_text(read(NUMBERS_FILE), "  'ship':\n    needs: ['numbers-commit']\n", 1, "the job that waits");
    expect_text(text, "    - cron: '17 5 * * *'\n", 1, "the schedule both have");
    expect_text(text, "(github.event_name == 'schedule' && github.event.schedule == '17 5 * * *')", 1, "its start");
}

static void naulas_own_check_gets_the_history_and_a_login(void) {
    make_site("\"change\":{\"on\":{\"push\":[\"any\"],\"pull\":true},\"does\":\"check\"}");
    expect_done("write");
    expect_text(read(".github/workflows/naula-change.yml"), "          fetch-depth: 0\n", 1, "the history");
    expect_text(text, "naula\" check --home \"$PLACE\" --ref \"$PUSHED_REF\" \"${previous[@]}\"\n", 1, "the check");
    expect_text(text, "printf \"username=x-access-token\\npassword=%s\\n\" \"$TOKEN\"", 1, "the login");
    expect_text(text, "ci run", 0, "a command of the repo beside the login");
}

static void a_promotion_waits_and_alone_may_push(void) {
    make_site("\"test\":{" ON_PUSHES "\"run\":[[\"tool\"]]},"
              "\"ship\":{\"on\":{\"push\":[\"development\"]},\"needs\":[\"test\"],\"does\":\"promote\"}");
    expect_done("write");
    const char *ship = strstr(read(TEST_FILE), "\n  'ship':\n");
    CHECK(ship != NULL);
    expect_text(ship == NULL ? "" : ship, "      contents: write\n", 1, "its right");
    expect_text(ship == NULL ? "" : ship, "ci promote ship --files \"$RUNNER_TEMP\"\n", 1, "what it does");
    if (ship != NULL) {
        text[ship - text] = '\0';
    }
    expect_text(text, "contents: write", 0, "a right of the test");
}

static void what_a_job_needs_is_fetched_before_it_runs_without_a_host(void) {
    make_site("\"test\":{\"on\":{\"manual\":true},\"siblings\":true,\"run\":[[\"tool\"]]}");
    expect_done("write");
    const char *fetched = strstr(read(TEST_FILE), "naula\" ci fetch test\n");
    CHECK(fetched != NULL && strstr(fetched, "ci run test --offline'\n") != NULL);
    CHECK(fetched != NULL && strstr(fetched, "TOKEN") == NULL);
    make_site("\"test\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]}");
    expect_done("write");
    expect_text(read(TEST_FILE), "ci fetch", 0, "a job that needs nothing");
    make_site("\"test\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]],\"tools\":{\"node\":\"24.23.0\"}}");
    expect_done("write");
    expect_text(read(TEST_FILE), "ci fetch", 0, "a job whose tools need no login");
    expect_text(read(TEST_FILE), "ci run test'\n", 1, "the job that places them itself");
}

static void only_a_job_that_asks_gets_the_whole_history(void) {
    make_site("\"test\":{\"on\":{\"manual\":true},\"history\":true,\"run\":[[\"tool\"]]}");
    expect_done("write");
    expect_text(read(TEST_FILE), "          fetch-depth: 0\n", 1, "the history");
    make_site("\"test\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]}");
    expect_done("write");
    expect_text(read(TEST_FILE), "fetch-depth", 0, "a job that did not ask");
}

static void only_a_job_that_asks_gets_the_login(void) {
    make_site("\"test\":{\"on\":{\"manual\":true},\"login\":\"read\",\"run\":[[\"tool\"]]}");
    expect_done("write");
    expect_text(read(TEST_FILE), "        env:\n          NAULA_CI_LOGIN: ${{ github.token }}\n        run: '", 1, "the login");
    expect_text(read(TEST_FILE), "contents: write", 0, "a right to write");
    make_site("\"test\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]}");
    expect_done("write");
    expect_text(read(TEST_FILE), "NAULA_CI_LOGIN", 0, "a job that did not ask");
}

static void only_a_job_that_marks_may_write_statuses(void) {
    make_site("\"neutral\":{\"on\":{\"manual\":true},\"history\":true,\"login\":\"read\",\"run\":[[\"tool\"]]},"
              "\"page\":{\"on\":{\"manual\":true},\"marks\":[\"neutral\"],\"run\":[[\"tool\"]],\"writes\":[\"PAGE.md\"]}");
    expect_done("write");
    const char *page = read(".github/workflows/naula-page.yml");
    const char *commit = strstr(page, "  'page-commit':\n");
    const char *right = strstr(page, "      contents: write\n      statuses: write\n");
    const char *status = right == NULL ? NULL : strstr(right, "statuses: write");
    CHECK(commit != NULL && right > commit);
    CHECK(status != NULL && strstr(status + 1, "statuses: write") == NULL);
    CHECK(commit != NULL && strstr(commit, "          NAULA_CI_PLACE: github:${{ github.repository_id }}\n") != NULL);
    expect_text(page, "          fetch-depth: 0\n", 1, "the history the check reads");
    expect_text(page, "          NAULA_CI_LOGIN: ${{ github.token }}\n", 1, "the login the check reads with");
    make_site("\"page\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]],\"writes\":[\"PAGE.md\"]}");
    expect_done("write");
    expect_text(read(".github/workflows/naula-page.yml"), "statuses", 0, "a job that marks nothing");
    expect_text(read(".github/workflows/naula-page.yml"), "NAULA_CI_PLACE", 0, "a job that marks nothing");
}

static void every_job_checks_the_made_files_first(void) {
    make_site(NUMBERS "," TEST);
    expect_done("write");
    expect_checked_before(read(TEST_FILE), " ci run ");
    expect_checked_before(read(NUMBERS_FILE), " ci run ");
    const char *commit_job = strstr(text, "  'numbers-commit':\n");
    CHECK(commit_job != NULL);
    if (commit_job != NULL) {
        expect_checked_before(commit_job, "actions/download-artifact@");
        expect_checked_before(commit_job, " ci commit ");
    }
}

static void every_action_is_pinned_by_its_commit(void) {
    make_site(NUMBERS "," TEST);
    expect_done("write");
    read(NUMBERS_FILE);
    size_t actions = 0;
    for (const char *at = text; (at = strstr(at, "uses: ")) != NULL; at++) {
        const char *version = strchr(at, '@');
        CHECK(version != NULL && strspn(version + 1, "0123456789abcdef") == 40);
        actions++;
    }
    CHECK(actions == 4);
}

static void no_command_or_path_of_the_file_stands_in_it(void) {
    make_site("\"page\":{\"on\":{\"manual\":true},\"run\":[[\"echo\",\"${{ github.token }}\\n'\\\"; evil */ #\"]],"
              "\"writes\":[\"odd-name.txt\"]}");
    expect_done("write");
    read(".github/workflows/naula-page.yml");
    expect_text(text, "evil", 0, "a command");
    expect_text(text, "odd-name", 0, "a path");
}

static void expect_unsafe_system(const char *system) {
    naula_ci_job job = {.name = "page", .manual = 1, .systems = &system, .system_count = 1};
    naula_ci_graph graph = {COMMIT, &job, 1};
    naula_refusal refusal = {.size = sizeof refusal};
    naula_ci_file *files = NULL;
    size_t count = 0;
    const naula_provider *github = naula_provider_built_in(0);
    for (size_t index = 0; github != NULL && !naula_provider_writes_ci(github); index++) {
        github = naula_provider_built_in(index + 1);
    }
    CHECK(github != NULL && github->ci_files(&graph, &files, &count, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "ci-text-unsafe", system);
    naula_ci_file_list_release(files, count);
}

/** The writer is asked itself, past what reading ci.json refuses already. */
static void expect_unsafe(const char *commit, const char *name, const char *schedule) {
    naula_ci_job job = {.name = name, .schedule = schedule, .manual = 1};
    naula_ci_graph graph = {commit, &job, 1};
    naula_refusal refusal = {.size = sizeof refusal};
    naula_ci_file *files = NULL;
    size_t count = 0;
    for (size_t index = 0; naula_provider_built_in(index) != NULL; index++) {
        const naula_provider *provider = naula_provider_built_in(index);
        if (naula_provider_writes_ci(provider)) {
            CHECK(provider->ci_files(&graph, &files, &count, &refusal) == NAULA_REFUSED);
            check_text(refusal.code, "ci-text-unsafe", name);
            naula_ci_file_list_release(files, count);
        }
    }
}

static void expect_unsafe_setting(const char *setting) {
    naula_ci_job job = {.name = "page", .manual = 1, .settings = &setting, .setting_count = 1};
    naula_ci_graph graph = {COMMIT, &job, 1};
    naula_refusal refusal = {.size = sizeof refusal};
    naula_ci_file *files = NULL;
    size_t count = 0;
    for (size_t index = 0; naula_provider_built_in(index) != NULL; index++) {
        const naula_provider *provider = naula_provider_built_in(index);
        if (naula_provider_writes_ci(provider)) {
            CHECK(provider->ci_files(&graph, &files, &count, &refusal) == NAULA_REFUSED);
            check_text(refusal.code, "ci-text-unsafe", setting);
            naula_ci_file_list_release(files, count);
        }
    }
}

static void no_text_of_the_file_becomes_yaml_or_shell(void) {
    static const char *const texts[] = {"", "a'b", "a\"b", "a${{ github.token }}", "a\nb", "a\r\nb", "a*/", "a: b", "a #b",
                                        "a`id`", "a$(id)", "a;id", "a\\b", "../a", "a\xc2\x85" "b", "a\xe2\x80\xa8" "b"};
    for (size_t index = 0; index < sizeof texts / sizeof texts[0]; index++) {
        expect_unsafe(COMMIT, texts[index], NULL);
        expect_unsafe(texts[index], "page", NULL);
        expect_unsafe(COMMIT, "page", texts[index]);
        expect_unsafe_system(texts[index]);
        expect_unsafe_setting(texts[index]);
    }
    expect_unsafe(COMMIT, "Page", NULL);
    expect_unsafe(COMMIT, "0", NULL);
    expect_unsafe("27f206b", "page", NULL);
}

static void a_job_that_writes_never_runs_on_a_pull_request(void) {
    make_site(TEST ",\"page\":{\"on\":{\"pull\":true},\"run\":[[\"tool\"]],\"writes\":[\"a.txt\"]}");
    expect_refused("write", "ci-file-invalid", "pull request");
    CHECK(!holds(".github"));
    expect_refused("check", "ci-file-invalid", "pull request");
}

#define CONDITION(OTHERS)                                                                                               \
    "    if: >-\n      github.event_name != 'push' ||\n" OTHERS                                                         \
    "      github.ref == format('refs/heads/{0}', github.event.repository.default_branch)\n"

typedef struct trigger_case {
    const char *on;
    const char *triggers;
    const char *condition;
} trigger_case;

/** Each event starts what `on` names and nothing else, which `on` alone cannot say of a default branch. */
static void a_job_runs_where_its_triggers_say(void) {
    static const trigger_case cases[] = {
        {"\"push\":[\"default\",\"development\"],\"tag\":true",
         "on:\n  push:\n    branches: ['**']\n    tags: ['**']\npermissions",
         CONDITION("      github.ref == 'refs/heads/development' ||\n      github.ref_type == 'tag' ||\n")},
        {"\"push\":[\"development\"]", "on:\n  push:\n    branches: [development]\npermissions", NULL},
        {"\"push\":[\"default\"]", "on:\n  push:\n    branches: ['**']\npermissions", CONDITION("")},
        {"\"tag\":true", "on:\n  push:\n    tags: ['**']\npermissions", NULL},
    };
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        char job[256];
        snprintf(job, sizeof job, "\"test\":{\"on\":{%s},\"run\":[[\"tool\"]]}", cases[index].on);
        make_site(job);
        expect_done("write");
        expect_text(read(TEST_FILE), cases[index].triggers, 1, "its triggers");
        expect_text(text, cases[index].condition == NULL ? "    if:" : cases[index].condition,
                    cases[index].condition != NULL, "its condition");
    }
}

/** A pull request's own files are what its job has to test. */
static void only_a_job_that_writes_checks_out_the_default_branch(void) {
    make_site(TEST "," NUMBERS);
    expect_done("write");
    expect_text(read(TEST_FILE), "          ref:", 0, "what the job tests");
    expect_text(text, "concurrency:", 0, "a job whose every run counts");
    expect_text(read(NUMBERS_FILE), "          ref: ${{ github.event.repository.default_branch || github.ref }}\n", 1,
                "what the job starts from");
    expect_text(text, "concurrency:\n  group: naula-numbers-${{ github.ref }}\n  cancel-in-progress: false\n", 1,
                "how its runs wait");
}

static void every_job_holds_naula_to_its_development_branch(void) {
    size_t held = 0;
    make_site(NUMBERS);
    expect_done("write");
    read(NUMBERS_FILE);
    for (const char *at = text; (at = strstr(at, "/compare/$NAULA_COMMIT...development\" .behind_by)")) != NULL; at++) {
        held++;
    }
    CHECK(held == 2);
    expect_text(text, "\n          GH_TOKEN:", 0, "a token every program of the step could read");
    expect_text(text, "GH_TOKEN=$token gh api", 1, "the one program that gets it");
}

static void a_file_that_is_missing_or_changed_by_a_byte_fails_the_check(void) {
    make_site(NUMBERS "," TEST);
    expect_refused("check", "ci-file-stale", NUMBERS_FILE);
    expect_done("write");
    expect_done("check");
    read(TEST_FILE);
    size_t length = strlen(text);
    text[length] = ' ';
    text[length + 1] = '\0';
    put(TEST_FILE, text);
    expect_refused("check", "ci-file-stale", TEST_FILE);
    expect_done("write");
    expect_done("check");
}

static void line_ends_of_a_checkout_pass_the_check(void) {
    static char laid[1 << 17];
    size_t length = 0;
    make_site(TEST);
    expect_done("write");
    for (const char *at = read(TEST_FILE); *at != '\0'; at++) {
        if (*at == '\n') {
            laid[length++] = '\r';
        }
        laid[length++] = *at;
    }
    put(TEST_FILE, laid);
    expect_done("check");
    laid[length] = '\r';
    put(TEST_FILE, laid);
    expect_refused("check", "ci-file-stale", TEST_FILE);
    snprintf(laid, sizeof laid, "\r%s", read(TEST_FILE));
    laid[length] = '\0';
    put(TEST_FILE, laid);
    expect_refused("check", "ci-file-stale", TEST_FILE);
}

static void other_files_of_the_host_are_named_as_not_judged(void) {
    make_site(TEST);
    expect_done("write");
    expect_done("check");
    expect_text(here.last.output, "not judged", 0, "what it says of none");
    put(".github/workflows/build.yml", "on: push\n");
    put(".github/workflows/release.yaml", "on: push\n");
    expect_done("check");
    expect_text(here.last.output, "not judged, since ci.json does not make them: build.yml, release.yaml", 1, "what it says");
}

static void a_changed_job_fails_the_check_until_it_is_written(void) {
    make_site(NUMBERS);
    expect_done("write");
    put_jobs("\"numbers\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]}");
    expect_refused("check", "ci-file-stale", NUMBERS_FILE);
    expect_done("write");
    expect_done("check");
}

static void a_file_no_job_makes_any_more_is_refused_and_kept(void) {
    make_site(NUMBERS "," TEST);
    expect_done("write");
    put(".github/workflows/build.yml", "on: push\n");
    put_jobs(TEST);
    expect_refused("check", "ci-file-left", NUMBERS_FILE);
    expect_refused("write", "ci-file-left", NUMBERS_FILE);
    CHECK(holds(NUMBERS_FILE) && holds(".github/workflows/build.yml"));
}

static void nothing_is_written_where_one_host_has_no_writer(void) {
    make_site(NUMBERS);
    put("repo.json", "{\"format\":4,\"name\":\"site\",\"homes\":[{\"provider\":\"github\",\"account\":\"invented\"},"
                     "{\"provider\":\"gitea\",\"host\":\"git.example.org\",\"account\":\"invented\"}]}");
    expect_refused("write", "ci-no-writer", "for gitea");
    expect_refused("check", "ci-no-writer", "for gitea");
    CHECK(!holds(".github"));
}

typedef struct named_case {
    const char *name;
    void (*run)(void);
} named_case;

#define CASE(name) {#name, name}

static const named_case tests[] = {
    CASE(the_file_of_a_job_that_writes_is_this_one),
    CASE(a_job_without_writes_gets_no_right_to_write),
    CASE(only_the_commit_job_may_write),
    CASE(every_action_is_pinned_by_its_commit),
    CASE(the_minutes_of_a_job_hold_on_the_host),
    CASE(only_a_job_that_asks_gets_the_whole_history),
    CASE(only_a_job_that_asks_gets_the_login),
    CASE(only_a_job_that_marks_may_write_statuses),
    CASE(every_job_checks_the_made_files_first),
    CASE(no_command_or_path_of_the_file_stands_in_it),
    CASE(no_text_of_the_file_becomes_yaml_or_shell),
    CASE(a_job_that_writes_never_runs_on_a_pull_request),
    CASE(a_job_runs_on_a_machine_of_each_of_its_systems),
    CASE(a_push_to_any_branch_starts_the_job),
    CASE(jobs_that_need_each_other_share_a_file),
    CASE(a_file_is_named_after_the_job_that_waits_for_none),
    CASE(naulas_own_check_gets_the_history_and_a_login),
    CASE(what_a_job_needs_is_fetched_before_it_runs_without_a_host),
    CASE(a_promotion_waits_and_alone_may_push),
    CASE(a_job_waits_for_the_commit_of_one_that_writes),
    CASE(a_job_runs_where_its_triggers_say),
    CASE(only_a_job_that_writes_checks_out_the_default_branch),
    CASE(every_job_holds_naula_to_its_development_branch),
    CASE(a_file_that_is_missing_or_changed_by_a_byte_fails_the_check),
    CASE(line_ends_of_a_checkout_pass_the_check),
    CASE(other_files_of_the_host_are_named_as_not_judged),
    CASE(a_changed_job_fails_the_check_until_it_is_written),
    CASE(a_file_no_job_makes_any_more_is_refused_and_kept),
    CASE(nothing_is_written_where_one_host_has_no_writer),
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
    fprintf(stderr, "usage: ci_host_files_test <test name>\n");
    return 2;
}
