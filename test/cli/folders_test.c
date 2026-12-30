#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "naula/json.h"

#define SAYS_YES "NAULA_TEST_ANSWER=y"

static char root[1024];
static char alpha[65];
static char beta_app[65];
static char gamma_thing[65];
static char tool[65];
static char root_file_before[TEXT_SIZE * 2];

static void root_file(char *out, size_t capacity) {
    char path[1100];
    snprintf(path, sizeof path, "%s/.naula.json", root);
    read_text(path, out, capacity);
}

/** A root that holds alpha, with its docs and its tool, and is not laid out yet. */
static void make_root(void) {
    char folder[1024];
    start_case();
    make_orgs(alpha, beta_app, gamma_thing);
    path_in(folder, "alpha-tool");
    root_commit(folder, tool);
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 0, "init");
    root_file(root_file_before, sizeof root_file_before);
}

/** Gives the root these rules in place of any it had. */
static void set_rules(const char *rules) {
    static char text[TEXT_SIZE * 4];
    char path[1100];
    snprintf(text, sizeof text, "%s", root_file_before);
    char *end = strrchr(text, '}');
    CHECK(end != NULL);
    if (end != NULL) {
        snprintf(end, sizeof text - (size_t)(end - text), ",\"folders\":[%s]}", rules);
    }
    snprintf(path, sizeof path, "%s/.naula.json", root);
    write_text(path, text);
}

static int sync_root(void) {
    return naula("sync", "--root", root, NULL);
}

static int ask_where(const char *repo) {
    return naula("where", repo, "--root", root, NULL);
}

static void the_first_rule_that_answers_counts(void) {
    make_root();
    snprintf(served(102)->topics, sizeof served(102)->topics, "\"tools\"");
    set_rules("{\"topic\":\"TOOLS\",\"folder\":\"apps/small\"},{\"name\":\"*o*\",\"folder\":\"rest\"}");
    expect_exit(sync_root(), 0, "a sync with two rules");
    expect_path(root, "apps/small/tool", 1, "the tool, which both rules match");
    expect_path(root, "rest/docs", 1, "the docs, which only the second matches");
    expect_absent(root, "rest/tool", "no second link");
    expect_absent(root, "tool", "nor one in the org's own folder");
}

static void a_new_rule_moves_the_link_and_takes_the_empty_folder(void) {
    make_root();
    set_rules("{\"name\":\"tool\",\"folder\":\"apps/small\"}");
    expect_exit(sync_root(), 0, "the first sync");
    expect_path(root, "apps/small/tool", 1, "the first folder");
    set_rules("{\"name\":\"tool\",\"folder\":\"programs\"}");
    expect_exit(sync_root(), 0, "a sync after another rule");
    expect_path(root, "programs/tool", 1, "the new folder");
    expect_absent(root, "apps", "the old ones, empty now");
    set_rules("{\"name\":\"tool\",\"folder\":\".\"},{\"folder\":\"rest\"}");
    expect_exit(sync_root(), 0, "a sync with a rule for the org's own folder");
    expect_path(root, "tool", 1, "the org's own folder");
}

/** The forge tells of no repo whether it is a fork until a case says so. */
static void an_unread_fact_leaves_its_repo_alone(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    set_rules("{\"name\":\"tool\",\"fork\":true,\"folder\":\"programs\"},{\"folder\":\"rest\"}");
    expect_exit(sync_root(), 0, "a sync that could not read a fact");
    expect_output("left-alone facts-unread", 1, "it names the repo");
    expect_output("rule 1 of folders in .naula.json asks for its fork", 1, "and the fact");
    expect_path(root, "tool", 1, "the repo keeps its place");
    expect_path(root, "rest/docs", 1, "the rest goes on");
    expect_exit(ask_where("tool"), 0, "where, for that repo");
    expect_output("folder unknown: rule 1 (name tool, fork true) asks for its fork", 1, "where says so too");
}

static void a_repo_not_downloaded_is_left_out_and_never_removed(void) {
    make_root();
    set_rules("{\"download\":false}");
    expect_exit(sync_root(), 0, "a sync that downloads nothing");
    expect_path(root, "docs", 1, "the repo that declares the org is downloaded all the same");
    expect_absent(root, "tool", "the tool is not");
    set_rules("");
    expect_exit(sync_root(), 0, "a sync without rules");
    expect_path(root, "tool", 1, "the tool");
    set_rules("{\"download\":false}");
    expect_exit(sync_root(), 0, "a sync that would download nothing again");
    expect_path(root, "tool", 1, "what is there stays and is laid out");
}

static void a_folder_that_cannot_be_leaves_its_repo_alone_out(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    set_rules("{\"name\":\"tool\",\"folder\":\"../out\"},{\"name\":\"docs\",\"folder\":\"papers\"}");
    expect_exit(sync_root(), 1, "a sync with a rule that names no folder");
    expect_output("left-alone category-invalid", 1, "it names the repo");
    expect_text(here.last.error, "category-invalid", 1, "it ends red");
    expect_path(root, "papers/docs", 1, "the other repo is laid out");
    expect_path(root, "tool", 1, "the repo keeps the link it had");
}

static void a_repo_named_to_clone_is_cloned_where_its_rule_says(void) {
    make_root();
    set_rules("{\"name\":\"thing\",\"folder\":\"foreign\"},{\"download\":false}");
    expect_exit(naula("clone", "forge:301", "--root", root, NULL), 0, "clone gamma's thing");
    expect_path(root, "foreign/thing", 1, "the repo named is cloned, in its folder");
    expect_absent(root, "tool", "no other repo is");
}

static void a_new_repo_lies_where_its_rule_says(void) {
    make_root();
    set_rules("{\"topic\":\"tools\",\"folder\":\"programs\"},{\"download\":false}");
    expect_exit(sync_root(), 0, "the first sync");
    expect_exit(naula("new", "alpha", "fresh", "--project", "tools", "--root", root, NULL), 0, "new");
    expect_path(root, "programs/fresh", 1, "the new repo in the folder of its topic");
}

/** The topic tool's repo.json states reaches its host in the second run, whose preview already counts on it. */
static void what_was_shown_is_what_is_done(void) {
    make_root();
    set_rules("{\"topic\":\"tools\",\"folder\":\"programs\"}");
    expect_exit(sync_root(), 0, "the first sync");
    expect_path(root, "tool", 1, "the tool, whose host shows no topic yet");
    here.environment[0] = SAYS_YES;
    expect_exit(sync_root(), 0, "a sync that writes the topic to the host");
    expect_output("would link", 1, "it showed the move");
    expect_path(root, "programs/tool", 1, "and made it");
}

static void where_names_the_rule_and_the_facts(void) {
    char rules[TEXT_SIZE];
    char wanted[TEXT_SIZE];
    make_root();
    snprintf(rules, sizeof rules,
             "{\"repo\":{\"git:%s\":\"a\",\"git:%s\":\"b\"},\"folder\":\"apps\"},{\"fork\":false,\"download\":false}", alpha,
             tool);
    set_rules(rules);
    snprintf(served(102)->topics, sizeof served(102)->topics, "\"tools\"");
    snprintf(served(102)->facts, sizeof served(102)->facts, "\"fork\":false,");
    expect_exit(ask_where("alpha/tool"), 0, "where, before the first sync");
    snprintf(wanted, sizeof wanted, "alpha/tool git:%s", tool);
    expect_output(wanted, 1, "the repo");
    expect_output("checkout none", 1, "where it lies");
    snprintf(wanted, sizeof wanted, "folder apps: rule 1 (repo git:%s)", tool);
    expect_output(wanted, 1, "the rule for its folder, with this repo alone");
    expect_output("download no: rule 2 (fork false)", 1, "the rule for its download");
    expect_output("fact topics tools", 1, "a fact it saw");
    expect_exit(ask_where("docs"), 0, "where, for the repo that declares the org");
    expect_output("download yes: it declares its org", 1, "it is on disk whatever a rule says");
    expect_exit(ask_where("nothing"), 1, "where, for a repo no org has");
    expect_text(here.last.error, "repo-not-held", 1, "the refusal");
    expect_absent(root, "repos", "where changed nothing");
}

static void where_without_rules_names_the_orgs_folder(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    expect_exit(ask_where(tool), 1, "an id without its kind");
    expect_exit(ask_where("tool"), 0, "where");
    expect_output("folder of its org: no rule gives it one", 1, "its folder");
    expect_output("download yes: no rule says otherwise", 1, "its download");
    expect_output("/root/tool", 1, "its link");
}

typedef struct named_test {
    const char *name;
    void (*run)(void);
} named_test;

static const named_test tests[] = {
    {"the_first_rule_that_answers_counts", the_first_rule_that_answers_counts},
    {"a_new_rule_moves_the_link_and_takes_the_empty_folder", a_new_rule_moves_the_link_and_takes_the_empty_folder},
    {"an_unread_fact_leaves_its_repo_alone", an_unread_fact_leaves_its_repo_alone},
    {"a_repo_not_downloaded_is_left_out_and_never_removed", a_repo_not_downloaded_is_left_out_and_never_removed},
    {"a_folder_that_cannot_be_leaves_its_repo_alone_out", a_folder_that_cannot_be_leaves_its_repo_alone_out},
    {"a_repo_named_to_clone_is_cloned_where_its_rule_says", a_repo_named_to_clone_is_cloned_where_its_rule_says},
    {"a_new_repo_lies_where_its_rule_says", a_new_repo_lies_where_its_rule_says},
    {"what_was_shown_is_what_is_done", what_was_shown_is_what_is_done},
    {"where_names_the_rule_and_the_facts", where_names_the_rule_and_the_facts},
    {"where_without_rules_names_the_orgs_folder", where_without_rules_names_the_orgs_folder},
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
    fprintf(stderr, "usage: folders_test <test name>\n");
    return 2;
}
