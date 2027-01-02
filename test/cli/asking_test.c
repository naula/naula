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
    expect_output("whose size no host states", 0, "every host stated one");
    snprintf(served(101)->facts, sizeof served(101)->facts, "\"size\":null,");
    expect_exit(sync_root(), 1, "a sync where one host states no size");
    expect_output("2.6 GB as their hosts state it, without 1 whose size no host states", 1, "it says so");
}

static void a_long_run_says_how_far_it_is(void) {
    make_root();
    here.environment[0] = "NAULA_TEST_PACE=1";
    expect_exit(naula("sync", "--root", root, "--yes", NULL), 0, "a sync somebody watches");
    expect_text(here.last.error, "repos read from their hosts: 1 so far", 1, "how many were read");
    expect_exit(naula("sync", "--root", root, "--yes", NULL), 0, "a second one, with clones");
    expect_text(here.last.error, "clones compared with their hosts: 0 of ", 1, "how many were compared");
    here.environment[0] = NULL;
    expect_exit(naula("sync", "--root", root, "--yes", NULL), 0, "a sync nobody watches");
    expect_text(here.last.error, "so far", 0, "a line for nobody");
}

static void only_a_clear_yes_is_a_yes(void) {
    const char *const answers[] = {"NAULA_TEST_ANSWER=\n", "NAULA_TEST_ANSWER=maybe", "NAULA_TEST_ANSWER=yess",
                                   "NAULA_TEST_ANSWER= y"};
    make_root();
    for (size_t index = 0; index < sizeof answers / sizeof answers[0]; index++) {
        here.environment[0] = answers[index];
        expect_exit(sync_root(), 1, answers[index]);
        expect_refusal("not-confirmed", answers[index]);
        expect_untouched(answers[index]);
    }
    here.environment[0] = "NAULA_TEST_ANSWER=YES\n";
    expect_exit(sync_root(), 0, "a sync answered with a whole yes");
    expect_path(root, "tool", 1, "it is carried out");
}

/** The program a test starts finds its input at its end. */
static void the_end_of_the_input_is_a_no(void) {
    make_root();
    here.environment[0] = "NAULA_TEST_TERMINAL=1";
    const char *arguments[] = {NAULA_PROGRAM, "sync", "--root", root, NULL};
    expect_exit(run_program(arguments), 1, "a sync whose input ends");
    expect_output("[y/N]", 1, "it asked");
    expect_refusal("not-confirmed", "no answer is a no");
    expect_untouched("after no answer");
}

static size_t times_said(const char *text) {
    size_t count = 0;
    for (const char *found = strstr(here.last.output, text); found != NULL; found = strstr(found + 1, text)) {
        count++;
    }
    return count;
}

/** beta, held too, serves a fork that claims the tool's id, so the run lays out the rest and ends in a refusal. */
static void contest_the_tool(void) {
    char from[1024];
    char fork[1024];
    char file[TEXT_SIZE];
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    path_in(from, "alpha-tool");
    path_in(fork, "beta-tool");
    git(NULL, "clone", "--quiet", from, fork, NULL);
    app_file(file, "tool", "beta", NULL);
    commit_file("beta-tool", "repo.json", file);
    serve(203, "beta", "tool", "beta-tool", NULL);
}

static void a_preview_that_ends_in_a_refusal_still_asks(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    contest_the_tool();
    set_folder_rules(root, "{\"name\":\"docs\",\"folder\":\"papers\"}");
    here.environment[0] = SAYS_YES;
    expect_exit(sync_root(), 1, "a sync beside a contested id");
    expect_output("[y/N]", 1, "it asked");
    expect_refusal("id-contested", "it ends as its preview did");
    expect_path(root, "papers/docs", 1, "the rest is laid out");
}

static void a_link_alone_is_asked_about(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    expect_exit(sync_root(), 0, "the second, which brings the hosts to what the first cloned");
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"apps\"}");
    here.environment[0] = SAYS_NO;
    expect_exit(sync_root(), 1, "a sync that moves a link alone");
    expect_output("[y/N]", 1, "it asked");
    expect_path(root, "tool", 1, "the link after a no");
    expect_absent(root, "apps", "the new folder after a no");
}

static void what_stays_is_said_once(void) {
    make_root();
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"../out\"}");
    here.environment[0] = SAYS_YES;
    expect_exit(sync_root(), 1, "a sync with a rule that names no folder");
    CHECK(times_said("left-alone category-invalid") == 1);
}

/** Has the next run find `from` in the place of `to` once it has its answer, or for NULL the link there gone. */
static void change_after_the_answer(const char *from, const char *to) {
    static char source[1200];
    static char target[1200];
    snprintf(source, sizeof source, "NAULA_TEST_AFTER_ANSWER_FROM=%s", from == NULL ? "" : from);
    snprintf(target, sizeof target, "NAULA_TEST_AFTER_ANSWER_TO=%s", to);
    here.environment[0] = SAYS_YES;
    here.environment[1] = target;
    here.environment[2] = from == NULL ? NULL : source;
}

static void a_disk_changed_after_the_answer_stops_the_run(void) {
    char from[1100];
    char to[1100];
    make_root();
    snprintf(from, sizeof from, "%s/.naula.json", root);
    snprintf(to, sizeof to, "%s/tool", root);
    change_after_the_answer(from, to);
    expect_exit(sync_root(), 1, "a sync whose disk changed after the answer");
    expect_refusal("changed-since-shown", "it says why it stops");
    expect_output("shown before and gone now: link ", 1, "and what is not so any more");
    expect_absent(root, "repos", "nothing is cloned");
    expect_absent(root, "docs", "nothing is linked");
    here.environment[1] = NULL;
    here.environment[2] = NULL;
    expect_exit(sync_root(), 0, "a sync that shows it as it is now");
    expect_path(root, "docs", 1, "the rest is laid out");
}

/** Writes the forge as it stands to a file of its own, which the next run finds once it has its answer. */
static void change_the_forge_after_the_answer(void) {
    char forge[1100];
    char later[1100];
    static char text[TEXT_SIZE * 8];
    write_forge();
    path_in(forge, "forge.json");
    path_in(later, "forge-later.json");
    read_text(forge, text, sizeof text);
    write_text(later, text);
    change_after_the_answer(later, forge);
}

static void make_settled_root(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    expect_exit(sync_root(), 0, "the second, which brings the hosts to what the first cloned");
}

static void a_repo_new_after_nothing_was_shown_stops_the_run(void) {
    char file[TEXT_SIZE];
    make_settled_root();
    app_file(file, "surprise", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("alpha-surprise", files);
    serve(103, "alpha", "surprise", "alpha-surprise", NULL);
    change_the_forge_after_the_answer();
    here.repo_count--;
    expect_exit(sync_root(), 1, "a sync whose host has a new repo after nothing was shown");
    expect_output("[y/N]", 0, "nothing was asked");
    expect_refusal("changed-since-shown", "it says why it stops");
    expect_output("new since it was shown: clone surprise ", 1, "and what is new");
    expect_absent(root, "surprise", "the new repo");
}

static void a_host_changed_after_nothing_was_shown_is_not_written_to(void) {
    char topics[128];
    char log[TEXT_SIZE * 2];
    make_settled_root();
    snprintf(topics, sizeof topics, "%s", served(102)->topics);
    snprintf(log, sizeof log, "%s", here.log);
    served(102)->topics[0] = '\0';
    change_the_forge_after_the_answer();
    snprintf(served(102)->topics, sizeof served(102)->topics, "%s", topics);
    expect_exit(sync_root(), 1, "a sync whose host lost a topic after nothing was shown");
    expect_refusal("changed-since-shown", "it says why it stops");
    expect_output("new since it was shown: metadata ", 1, "and what it would write");
    check_text(here.log, log, "nothing is written to the host");
}

static void a_rules_file_edited_after_the_answer_is_never_replaced(void) {
    static const char OWN_NOTES[] = "an hour of work\n";
    char from[1100];
    char to[1100];
    char text[TEXT_SIZE];
    make_settled_root();
    path_in(from, "own-notes.md");
    write_text(from, OWN_NOTES);
    snprintf(to, sizeof to, "%s/CLAUDE.md", root);
    change_after_the_answer(from, to);
    expect_exit(sync_root(), 1, "a sync whose rules file was edited after nothing was shown");
    expect_refusal("CLAUDE.md", "it names the file");
    read_text(to, text, sizeof text);
    check_text(text, OWN_NOTES, "the text somebody wrote");
    here.environment[1] = NULL;
    here.environment[2] = NULL;
    expect_exit(sync_root(), 1, "a sync that finds the edited file");
    here.environment[0] = NULL;
    expect_exit(sync_root(), 1, "a sync with --yes that finds it");
    expect_refusal("file-edited", "it refuses to replace it");
    read_text(to, text, sizeof text);
    check_text(text, OWN_NOTES, "the text after every run");
}

static void a_link_gone_after_the_answer_is_not_made_again_unsaid(void) {
    char to[1100];
    make_settled_root();
    snprintf(to, sizeof to, "%s/tool", root);
    change_after_the_answer(NULL, to);
    expect_exit(sync_root(), 1, "a sync whose link went after nothing was shown");
    expect_refusal("changed-since-shown", "it says why it stops");
    expect_output("new since it was shown: link ", 1, "and what it would make");
    expect_absent(root, "tool", "the link");
}

/** beta is held and laid out, then renamed delta by its own repo.json. */
static void rename_beta(void) {
    char alpha[65];
    char beta_app[65];
    char gamma_thing[65];
    char renamed[TEXT_SIZE];
    start_case();
    make_orgs(alpha, beta_app, gamma_thing);
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 0, "init");
    expect_exit(naula("hold", "forge:201", "--root", root, NULL), 0, "hold beta");
    snprintf(renamed, sizeof renamed,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"beta\"}],\"org\":{\"name\":\"delta\",\"parent\":{\"id\":\"git:%s\",\"at\":["
             "{\"url\":\"https://forge.invalid/n/101\",\"number\":\"forge:101\"}]},"
             "\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}],\"rules\":\"RULES.md\"}}\n",
             alpha);
    commit_file("beta-docs", "repo.json", renamed);
}

static void the_link_of_a_renamed_org_is_shown_before_it_goes(void) {
    char line[1200];
    rename_beta();
    expect_exit(naula("sync", "--root", root, "--accept-org", "beta", "--dry-run", NULL), 0, "a dry run of the rename");
    snprintf(line, sizeof line, "would unlink %s/beta", root);
    expect_output(line, 1, "it says that the old name goes");
    snprintf(line, sizeof line, "would link %s/delta", root);
    expect_output(line, 1, "and the new one comes");
    CHECK(times_said("would remove ") == 0 && times_said("would move ") == 0);
    here.environment[0] = SAYS_YES;
    expect_exit(naula("sync", "--root", root, "--accept-org", "beta", NULL), 0, "the rename, shown and confirmed");
    expect_absent(root, "beta", "the old name");
    expect_path(root, "delta/CLAUDE.md", 0, "the rules under the new name");
}

static void a_no_says_what_the_run_before_it_left_was_finished(void) {
    char lock[1100];
    make_root();
    here.environment[0] = "NAULA_TEST_DIE_AFTER_CHANGES=3";
    expect_exit(sync_root(), 70, "a sync killed partway");
    snprintf(lock, sizeof lock, "%s/.naula-journal/lock", root);
    CHECK(remove(lock) == 0);
    here.environment[0] = SAYS_NO;
    expect_exit(sync_root(), 1, "a sync that finishes it first and is answered with no");
    expect_refusal("not-confirmed", "the no is taken");
    expect_refusal("was finished", "it says what was done all the same");
    expect_text(here.last.error, "nothing was changed", 0, "and not that nothing was");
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
    {"a_long_run_says_how_far_it_is", a_long_run_says_how_far_it_is},
    {"only_a_clear_yes_is_a_yes", only_a_clear_yes_is_a_yes},
    {"the_end_of_the_input_is_a_no", the_end_of_the_input_is_a_no},
    {"a_preview_that_ends_in_a_refusal_still_asks", a_preview_that_ends_in_a_refusal_still_asks},
    {"a_link_alone_is_asked_about", a_link_alone_is_asked_about},
    {"what_stays_is_said_once", what_stays_is_said_once},
    {"a_disk_changed_after_the_answer_stops_the_run", a_disk_changed_after_the_answer_stops_the_run},
    {"a_repo_new_after_nothing_was_shown_stops_the_run", a_repo_new_after_nothing_was_shown_stops_the_run},
    {"a_host_changed_after_nothing_was_shown_is_not_written_to", a_host_changed_after_nothing_was_shown_is_not_written_to},
    {"a_rules_file_edited_after_the_answer_is_never_replaced", a_rules_file_edited_after_the_answer_is_never_replaced},
    {"a_link_gone_after_the_answer_is_not_made_again_unsaid", a_link_gone_after_the_answer_is_not_made_again_unsaid},
    {"the_link_of_a_renamed_org_is_shown_before_it_goes", the_link_of_a_renamed_org_is_shown_before_it_goes},
    {"a_no_says_what_the_run_before_it_left_was_finished", a_no_says_what_the_run_before_it_left_was_finished},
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
