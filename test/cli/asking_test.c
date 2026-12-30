#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "naula/json.h"

#define SAYS_NO "NAULA_TEST_ANSWER=n"
#define SAYS_YES "NAULA_TEST_ANSWER=y"

static char root[1024];
static char root_file_before[TEXT_SIZE * 2];

static void root_file(char *out, size_t capacity) {
    char path[1100];
    snprintf(path, sizeof path, "%s/.naula.json", root);
    read_text(path, out, capacity);
}

/** A root that holds alpha, with its docs and its tool, and is not laid out yet. */
static void make_root(void) {
    char alpha[65];
    char beta_app[65];
    char gamma_thing[65];
    start_case();
    make_orgs(alpha, beta_app, gamma_thing);
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 0, "init");
    root_file(root_file_before, sizeof root_file_before);
}

static int sync_root(void) {
    return naula("sync", "--root", root, NULL);
}

/** Nothing but what naula init and the test wrote lies in the root, and no host was written to. */
static void expect_untouched(const char *label) {
    expect_absent(root, "repos", label);
    expect_absent(root, "docs", label);
    expect_absent(root, "tool", label);
    CHECK(here.log[0] == '\0' || strcmp(here.log, "[]") == 0);
}

static void expect_refusal(const char *code, const char *label) {
    expect_text(here.last.error, code, 1, label);
}

static void init_lays_nothing_out(void) {
    make_root();
    expect_path(root, ".naula.json", 0, "the root file");
    expect_output("naula sync", 1, "init says what comes next");
    expect_untouched("after init");
    expect_exit(sync_root(), 0, "the first sync");
    expect_path(root, "docs", 1, "the first sync lays out");
    expect_path(root, "tool", 1, "a repo with a project topic is linked in its org's own folder");
    expect_absent(root, "tools", "a project places nothing");
}

static void sync_without_a_terminal_needs_yes(void) {
    make_root();
    const char *arguments[] = {NAULA_PROGRAM, "sync", "--root", root, NULL};
    expect_exit(run_program(arguments), 1, "a sync nobody can answer");
    expect_refusal("yes-needed", "it says what it needs");
    expect_untouched("after a sync nobody can answer");
    expect_exit(naula("sync", "--root", root, "--dry-run", NULL), 0, "a dry run asks nothing");
}

static void a_no_changes_nothing(void) {
    make_root();
    here.environment[0] = SAYS_NO;
    expect_exit(sync_root(), 1, "a sync answered with no");
    expect_output("would clone tool", 1, "it was told what would be cloned");
    expect_output("would link", 1, "and what would be linked");
    expect_output("[y/N]", 1, "and was asked");
    expect_refusal("not-confirmed", "a no is a refusal");
    expect_untouched("after a no");
}

static void a_yes_carries_out_what_was_shown(void) {
    make_root();
    here.environment[0] = SAYS_YES;
    expect_exit(sync_root(), 0, "a sync answered with yes");
    expect_path(root, "docs", 1, "docs");
    expect_path(root, "tool", 1, "tool");
}

static void nothing_to_change_asks_nothing(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    expect_exit(sync_root(), 0, "the second, which brings the hosts to what the first cloned");
    here.environment[0] = SAYS_NO;
    expect_exit(sync_root(), 0, "a sync with nothing to change");
    expect_output("[y/N]", 0, "it asks nothing");
}

static void hold_release_and_clone_ask_too(void) {
    char now[TEXT_SIZE * 2];
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    here.environment[0] = SAYS_NO;
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 1, "a hold answered with no");
    expect_exit(naula("clone", "forge:301", "--root", root, NULL), 1, "a clone answered with no");
    root_file(now, sizeof now);
    check_text(now, root_file_before, "the root file after two noes");
    expect_absent(root, "beta", "the org not held");
    expect_absent(root, "thing", "the repo not cloned");
    here.environment[0] = SAYS_YES;
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "a hold answered with yes");
    expect_exit(naula("clone", "forge:301", "--root", root, NULL), 0, "a clone answered with yes");
    expect_path(root, "beta/app", 1, "the org held");
    expect_path(root, "thing", 1, "the repo cloned");
    here.environment[0] = SAYS_NO;
    expect_exit(naula("release", "beta", "--root", root, NULL), 1, "a release answered with no");
    expect_output("would remove", 1, "it names the rules file that would go");
    expect_path(root, "beta/app", 1, "the org is still held");
    expect_path(root, "beta/CLAUDE.md", 0, "its rules stay");
    here.environment[0] = SAYS_YES;
    expect_exit(naula("release", "beta", "--root", root, NULL), 0, "a release answered with yes");
    expect_absent(root, "beta/app", "the org released");
    expect_absent(root, "beta/CLAUDE.md", "its rules are gone");
}

static void the_size_of_the_clones_is_said_first(void) {
    make_root();
    snprintf(served(101)->facts, sizeof served(101)->facts, "\"size\":500000,");
    snprintf(served(102)->facts, sizeof served(102)->facts, "\"size\":2500000,");
    here.environment[0] = SAYS_NO;
    expect_exit(sync_root(), 1, "a sync answered with no");
    expect_output("would clone 2 repos in all, 3.1 GB as their hosts state it", 1, "the size of all clones");
    expect_output("tool is 2.6 GB", 1, "the large one by name");
    expect_output("docs is", 0, "and no other");
}

typedef struct named_test {
    const char *name;
    void (*run)(void);
} named_test;

static const named_test tests[] = {
    {"init_lays_nothing_out", init_lays_nothing_out},
    {"sync_without_a_terminal_needs_yes", sync_without_a_terminal_needs_yes},
    {"a_no_changes_nothing", a_no_changes_nothing},
    {"a_yes_carries_out_what_was_shown", a_yes_carries_out_what_was_shown},
    {"nothing_to_change_asks_nothing", nothing_to_change_asks_nothing},
    {"hold_release_and_clone_ask_too", hold_release_and_clone_ask_too},
    {"the_size_of_the_clones_is_said_first", the_size_of_the_clones_is_said_first},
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
    fprintf(stderr, "usage: asking_test <test name>\n");
    return 2;
}
