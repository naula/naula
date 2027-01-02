#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "disk.h"
#include "naula/json.h"

#define SAYS_NO "NAULA_TEST_ANSWER=n"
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

static int sync_root(void) {
    return naula("sync", "--root", root, NULL);
}

static int ask_where(const char *repo) {
    return naula("where", repo, "--root", root, NULL);
}

static void clone_to(unsigned number, const char *relative) {
    char url[1100];
    char path[1300];
    snprintf(url, sizeof url, "file://%s%s", served(number)->path[0] == '/' ? "" : "/", served(number)->path);
    snprintf(path, sizeof path, "%s/%s", root, relative);
    git(NULL, "clone", "--quiet", url, path, NULL);
}

static void the_first_rule_that_answers_counts(void) {
    make_root();
    snprintf(served(102)->topics, sizeof served(102)->topics, "\"tools\"");
    set_folder_rules(root, "{\"topic\":\"TOOLS\",\"folder\":\"apps/small\"},{\"name\":\"*o*\",\"folder\":\"rest\"}");
    expect_exit(sync_root(), 0, "a sync with two rules");
    expect_path(root, "apps/small/tool", 1, "the tool, which both rules match");
    expect_path(root, "rest/docs", 1, "the docs, which only the second matches");
    expect_absent(root, "rest/tool", "no second link");
    expect_absent(root, "tool", "nor one in the org's own folder");
}

static void a_new_rule_moves_the_link_and_takes_the_empty_folder(void) {
    make_root();
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"apps/small\"}");
    expect_exit(sync_root(), 0, "the first sync");
    expect_path(root, "apps/small/tool", 1, "the first folder");
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"programs\"}");
    expect_exit(sync_root(), 0, "a sync after another rule");
    expect_path(root, "programs/tool", 1, "the new folder");
    expect_absent(root, "apps", "the old ones, empty now");
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\".\"},{\"folder\":\"rest\"}");
    expect_exit(sync_root(), 0, "a sync with a rule for the org's own folder");
    expect_path(root, "tool", 1, "the org's own folder");
}

static void make_root_with_a_tool_of_unread_fork(void) {
    make_root();
    snprintf(served(102)->facts, sizeof served(102)->facts, "\"fork\":null,");
}

static void an_unread_fact_leaves_its_repo_alone(void) {
    make_root_with_a_tool_of_unread_fork();
    expect_exit(sync_root(), 0, "the first sync");
    set_folder_rules(root, "{\"name\":\"tool\",\"fork\":true,\"folder\":\"programs\"},{\"folder\":\"rest\"}");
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
    set_folder_rules(root, "{\"download\":false}");
    expect_exit(sync_root(), 0, "a sync that downloads nothing");
    expect_path(root, "docs", 1, "the repo that declares the org is downloaded all the same");
    expect_absent(root, "tool", "the tool is not");
    set_folder_rules(root, "");
    expect_exit(sync_root(), 0, "a sync without rules");
    expect_path(root, "tool", 1, "the tool");
    set_folder_rules(root, "{\"download\":false}");
    expect_exit(sync_root(), 0, "a sync that would download nothing again");
    expect_path(root, "tool", 1, "what is there stays and is laid out");
}

static void a_folder_that_cannot_be_leaves_its_repo_alone_out(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"../out\"},{\"name\":\"docs\",\"folder\":\"papers\"}");
    expect_exit(sync_root(), 1, "a sync with a rule that names no folder");
    expect_output("left-alone category-invalid", 1, "it names the repo");
    expect_text(here.last.error, "category-invalid", 1, "it ends red");
    expect_path(root, "papers/docs", 1, "the other repo is laid out");
    expect_path(root, "tool", 1, "the repo keeps the link it had");
}

static void a_folder_too_long_for_a_disk_leaves_its_repo_alone_out(void) {
    char segment[257];
    char rules[600];
    memset(segment, 'a', sizeof segment - 1);
    segment[sizeof segment - 1] = '\0';
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    snprintf(rules, sizeof rules, "{\"name\":\"tool\",\"folder\":\"%s\"},{\"name\":\"docs\",\"folder\":\"papers\"}", segment);
    set_folder_rules(root, rules);
    expect_exit(sync_root(), 1, "a sync with a folder of 256 letters");
    expect_text(here.last.error, "category-invalid", 1, "it ends red");
    expect_path(root, "papers/docs", 1, "the other repo is laid out");
    expect_path(root, "tool", 1, "the repo keeps the link it had");
}

static void a_folder_named_like_a_repo_leaves_that_repo_its_link(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"Docs\"}");
    expect_exit(sync_root(), 1, "a sync with a folder where another repo's link is");
    expect_output("tool cannot be linked in the category \"Docs\"", 1, "it names the repo and its folder");
    expect_output("docs cannot be linked", 0, "and not the other repo");
    expect_path(root, "docs", 1, "that one keeps its link");
    expect_path(root, "tool", 1, "and so does the repo left out");
}

static void a_new_repo_named_like_a_folder_of_links_is_left_out_alone(void) {
    make_root();
    set_folder_rules(root, "{\"name\":\"docs\",\"folder\":\"tool\"},{\"name\":\"tool\",\"download\":false}");
    expect_exit(sync_root(), 0, "a sync before tool is downloaded");
    expect_path(root, "tool/docs", 1, "the folder holds a link");
    set_folder_rules(root, "{\"name\":\"docs\",\"folder\":\"tool\"}");
    expect_exit(sync_root(), 1, "a sync with a new repo named like the folder");
    expect_output("tool gets no link", 1, "it names the new repo");
    expect_output("a rule", 1, "and the way out");
    expect_output("docs cannot be linked", 0, "and not the repo that was there");
    expect_path(root, "tool/docs", 1, "that one keeps its link");
}

/** The new repo's link goes where the folder of the other was, so that one is left with no link at all. */
static void a_repo_that_lost_its_link_is_not_said_to_keep_it(void) {
    make_root();
    set_folder_rules(root, "{\"name\":\"docs\",\"folder\":\"tool\"},{\"name\":\"tool\",\"download\":false}");
    expect_exit(sync_root(), 0, "a sync before tool is downloaded");
    set_folder_rules(root, "{\"name\":\"docs\",\"folder\":\"tool/deep\"}");
    expect_exit(sync_root(), 1, "a sync that moves docs deeper while tool is new");
    expect_output("docs cannot be linked", 1, "it names the repo left out");
    expect_absent(root, "tool/docs", "whose link is gone");
    expect_absent(root, "tool/deep/docs", "and has no new one");
    expect_output("keeps the link it had", 0, "it does not say the link was kept");
    expect_output("the link it has where nothing else goes there", 1, "it says when one is");
}

static void a_checkout_whose_folder_cannot_be_stays_where_it_is(void) {
    make_root();
    clone_to(102, "mine/tool");
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"../out\"}");
    expect_exit(sync_root(), 1, "a first sync with a rule that names no folder");
    expect_output("left-alone category-invalid", 1, "it names the repo");
    expect_path(root, "mine/tool", 0, "its checkout is where it was");
    expect_path(root, "docs", 1, "the other repo is laid out");
}

static void a_repo_whose_place_is_taken_keeps_its_link(void) {
    char path[1100];
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    snprintf(path, sizeof path, "%s/apps", root);
    make_folder(path);
    snprintf(path, sizeof path, "%s/apps/tool", root);
    write_text(path, "a person's own\n");
    set_folder_rules(root, "{\"name\":\"tool\",\"folder\":\"apps\"}");
    expect_exit(sync_root(), 0, "a sync that finds the new place taken");
    expect_output("left-alone path-occupied", 1, "it says so");
    expect_path(root, "tool", 1, "the repo keeps the link it had");
    expect_path(root, "apps/tool", 0, "what a person put there stays");
}

static void an_unread_fact_of_a_download_leaves_its_repo_alone(void) {
    make_root_with_a_tool_of_unread_fork();
    set_folder_rules(root, "{\"name\":\"tool\",\"fork\":true,\"download\":false}");
    expect_exit(sync_root(), 0, "a sync that could not read whether to download");
    expect_output("left-alone facts-unread", 1, "it names the repo");
    expect_absent(root, "tool", "the repo is not cloned on a guess");
    expect_path(root, "docs", 1, "the rest goes on");
}

static void no_folder_is_asked_for_an_archived_repo(void) {
    make_root_with_a_tool_of_unread_fork();
    served(102)->archived = 1;
    set_folder_rules(root, "{\"name\":\"tool\",\"fork\":true,\"folder\":\"programs\"}");
    expect_exit(sync_root(), 0, "a sync with a rule only a live repo is asked");
    expect_output("facts-unread", 0, "no fact of it is needed");
    expect_path(root, "archive/tool", 1, "it lies among the archived");
}

static void a_repo_named_to_clone_is_cloned_where_its_rule_says(void) {
    make_root();
    set_folder_rules(root, "{\"name\":\"thing\",\"folder\":\"foreign\"},{\"download\":false}");
    expect_exit(naula("clone", "forge:301", "--root", root, NULL), 0, "clone gamma's thing");
    expect_path(root, "foreign/thing", 1, "the repo named is cloned, in its folder");
    expect_absent(root, "tool", "no other repo is");
}

static void a_new_repo_lies_where_its_rule_says(void) {
    make_root();
    set_folder_rules(root, "{\"topic\":\"tools\",\"folder\":\"programs\"},{\"download\":false}");
    expect_exit(sync_root(), 0, "the first sync");
    expect_exit(naula("new", "alpha", "fresh", "--project", "tools", "--root", root, NULL), 0, "new");
    expect_path(root, "programs/fresh", 1, "the new repo in the folder of its topic");
}

/** The topic tool's repo.json states reaches its host in the second run, whose preview already counts on it. */
static void what_was_shown_is_what_is_done(void) {
    make_root();
    set_folder_rules(root, "{\"topic\":\"tools\",\"folder\":\"programs\"}");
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
    set_folder_rules(root, rules);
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

static void link_by_hand(const char *folder, const char *target) {
    char path[1200];
    unsigned long error = 0;
    snprintf(path, sizeof path, "%s/%s", root, folder);
    make_folder(path);
    CHECK(disk_link_make(path, "tool", target, DISK_FOR_PLAN_STEP, &error) == NAULA_OK);
}

static int organize(void) {
    return naula("organize", "--root", root, NULL);
}

static void expect_unwritten(const char *label) {
    char now[TEXT_SIZE * 2];
    root_file(now, sizeof now);
    check_text(now, root_file_before, label);
}

static void organize_keeps_every_repo_where_it_lies(void) {
    char written[TEXT_SIZE * 2];
    make_root();
    clone_to(101, "docs");
    clone_to(102, "tools/small/my-tool");
    expect_exit(organize(), 0, "organize");
    expect_output("list alpha/tool in tools/small", 1, "the repo and its folder");
    expect_output("alpha/docs", 0, "one in the org's own folder needs no list");
    expect_path(root, "tools/small/my-tool/repo.json", 0, "organize moves nothing");
    root_file(written, sizeof written);
    expect_text(written, "\"folders\"", 1, "the rules");
    expect_text(written, tool, 1, "the repo by its id");
    expect_exit(sync_root(), 0, "the first sync");
    expect_path(root, "tools/small/tool", 1, "the tool, below the folder it lay in");
    expect_path(root, "docs", 1, "the docs");
    expect_exit(organize(), 0, "organize once more");
    expect_output("nothing to list", 1, "it has nothing to add");
}

static void organize_asks_before_it_writes(void) {
    make_root();
    clone_to(102, "tools/tool");
    here.environment[0] = SAYS_NO;
    expect_exit(organize(), 1, "organize answered with no");
    expect_output("list alpha/tool in tools", 1, "it showed the list");
    expect_unwritten("the root file after a no");
    const char *arguments[] = {NAULA_PROGRAM, "organize", "--root", root, NULL};
    here.environment[0] = NULL;
    expect_exit(run_program(arguments), 1, "organize with nobody to ask");
    expect_text(here.last.error, "yes-needed", 1, "what it needs");
    expect_exit(naula("organize", "--root", root, "--dry-run", NULL), 0, "a dry run");
    expect_output("list alpha/tool in tools", 1, "a dry run shows the list");
    expect_unwritten("the root file after a dry run");
    here.environment[0] = SAYS_YES;
    expect_exit(organize(), 0, "organize answered with yes");
    expect_output("wrote 1 repo into the folders", 1, "it says what it wrote");
}

static void organize_names_what_it_cannot_place(void) {
    make_root();
    clone_to(101, "archive/docs");
    clone_to(102, "one/tool");
    clone_to(102, "two/tool");
    expect_exit(organize(), 0, "organize");
    expect_output("not listed alpha/docs: it is live and lies among the archived", 1, "a live repo among the archived");
    expect_output("not listed tool: ", 1, "a repo checked out twice");
    expect_output("nothing to list", 1, "and nothing else is left");
    expect_unwritten("the root file with nothing to list");
}

static void organize_says_nothing_of_an_archived_repo(void) {
    make_root();
    served(102)->archived = 1;
    clone_to(102, "one/tool");
    clone_to(102, "two/tool");
    expect_exit(organize(), 0, "organize");
    expect_output("not listed", 0, "an archived repo has its place without a rule");
    expect_unwritten("the root file with an archived repo alone");
}

static void organize_adds_what_is_new(void) {
    char written[TEXT_SIZE * 2];
    make_root();
    snprintf(served(102)->topics, sizeof served(102)->topics, "\"tools\"");
    set_folder_rules(root, "{\"topic\":\"tools\",\"folder\":\"programs\"},{\"name\":\"other\",\"folder\":\"rest\"}");
    clone_to(101, "papers/docs");
    clone_to(102, "programs/tool");
    expect_exit(organize(), 0, "organize beside rules written by hand");
    expect_output("list alpha/docs in papers", 1, "what no rule places");
    expect_output("alpha/tool", 0, "what a rule places where it lies");
    root_file(written, sizeof written);
    expect_text(written, "\"other\"", 1, "the rule nothing matches stays");
    expect_text(written, "\"topic\"", 1, "and the one of the topic");
    expect_exit(sync_root(), 0, "the first sync");
    expect_path(root, "papers/docs", 1, "the docs");
    expect_path(root, "programs/tool", 1, "the tool");
}

static void organize_lists_no_repo_with_several_links(void) {
    char target[1300];
    char checkout[128];
    make_root();
    checkout_of(tool, checkout, NULL);
    clone_to(102, checkout);
    snprintf(target, sizeof target, "%s/%s", root, checkout);
    link_by_hand("one", target);
    link_by_hand("two", target);
    expect_exit(organize(), 0, "organize");
    expect_output("not listed alpha/tool: several links lead to it", 1, "it does not choose one");
}

static void organize_lists_a_live_repo_where_more_archived_lie(void) {
    make_root();
    for (unsigned number = 110; number < 112; number++) {
        char name[32];
        char folder[64];
        char file[TEXT_SIZE];
        char place[64];
        snprintf(name, sizeof name, "old%u", number);
        snprintf(folder, sizeof folder, "alpha-%s", name);
        snprintf(place, sizeof place, "museum/%s", name);
        app_file(file, name, "alpha", NULL);
        const char *files[] = {"repo.json", file, NULL};
        make_repo(folder, files);
        serve(number, "alpha", name, folder, NULL);
        served(number)->archived = 1;
        clone_to(number, place);
    }
    clone_to(102, "museum/tool");
    expect_exit(organize(), 0, "organize");
    expect_output("list alpha/tool in museum", 1, "the live one");
    expect_output("alpha/old", 0, "an archived one");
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
    {"organize_keeps_every_repo_where_it_lies", organize_keeps_every_repo_where_it_lies},
    {"organize_asks_before_it_writes", organize_asks_before_it_writes},
    {"organize_names_what_it_cannot_place", organize_names_what_it_cannot_place},
    {"organize_says_nothing_of_an_archived_repo", organize_says_nothing_of_an_archived_repo},
    {"organize_adds_what_is_new", organize_adds_what_is_new},
    {"a_folder_too_long_for_a_disk_leaves_its_repo_alone_out", a_folder_too_long_for_a_disk_leaves_its_repo_alone_out},
    {"a_folder_named_like_a_repo_leaves_that_repo_its_link", a_folder_named_like_a_repo_leaves_that_repo_its_link},
    {"a_new_repo_named_like_a_folder_of_links_is_left_out_alone",
     a_new_repo_named_like_a_folder_of_links_is_left_out_alone},
    {"a_repo_that_lost_its_link_is_not_said_to_keep_it", a_repo_that_lost_its_link_is_not_said_to_keep_it},
    {"a_checkout_whose_folder_cannot_be_stays_where_it_is", a_checkout_whose_folder_cannot_be_stays_where_it_is},
    {"a_repo_whose_place_is_taken_keeps_its_link", a_repo_whose_place_is_taken_keeps_its_link},
    {"an_unread_fact_of_a_download_leaves_its_repo_alone", an_unread_fact_of_a_download_leaves_its_repo_alone},
    {"no_folder_is_asked_for_an_archived_repo", no_folder_is_asked_for_an_archived_repo},
    {"organize_lists_no_repo_with_several_links", organize_lists_no_repo_with_several_links},
    {"organize_lists_a_live_repo_where_more_archived_lie", organize_lists_a_live_repo_where_more_archived_lie},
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
