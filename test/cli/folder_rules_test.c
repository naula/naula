#include <string.h>

#include "check.h"
#include "folder_rules.h"

#define COUNT(items) (sizeof(items) / sizeof(items)[0])

static char *topics[] = {"cli", "library"};

static const cli_fact LIBRARY[] = {
    {"name", "Json-Reader", NULL, 0, 0, 0, CLI_FACT_TEXT}, {"id", "git:1a", NULL, 0, 0, 0, CLI_FACT_TEXT},
    {"org", "acme", NULL, 0, 0, 0, CLI_FACT_TEXT},         {"topics", NULL, topics, 2, 0, 0, CLI_FACT_LIST},
    {"language", "C", NULL, 0, 0, 0, CLI_FACT_TEXT},       {"is_fork", NULL, NULL, 0, 0, 1, CLI_FACT_FLAG},
    {"is_archived", NULL, NULL, 0, 0, 0, CLI_FACT_FLAG},
};

/** A repo whose host answered neither its topics nor whether it is a fork. */
static const cli_fact UNTOLD[] = {
    {"topics", NULL, NULL, 0, 0, 0, CLI_FACT_UNREAD},
    {"is_fork", NULL, NULL, 0, 0, 0, CLI_FACT_UNREAD},
};

/** A repo whose host names no language and has no forks, and whose topics it did not answer. */
static const cli_fact SILENT[] = {
    {"name", "tool", NULL, 0, 0, 0, CLI_FACT_TEXT},
    {"id", "git:2b", NULL, 0, 0, 0, CLI_FACT_TEXT},
    {"org", "acme", NULL, 0, 0, 0, CLI_FACT_TEXT},
    {"topics", NULL, NULL, 0, 0, 0, CLI_FACT_UNREAD},
};

static folder_answer ask(const naula_folder_rule *rules, size_t count, folder_question question) {
    return folder_rules_ask(rules, count, question, LIBRARY, COUNT(LIBRARY));
}

static void expect_match(naula_folder_rule rule, int wanted, const char *label) {
    rule.folder = "somewhere";
    folder_answer answer = ask(&rule, 1, FOLDER_PLACE);
    if (answer.unread != NULL || (answer.rule == 0) != wanted) {
        fprintf(stderr, "%s: %s\n", label, wanted ? "did not match" : "matched");
        check_failures++;
    }
}

static void every_condition_is_held_against_its_fact(void) {
    expect_match((naula_folder_rule){.org = "ACME"}, 1, "an org in another case");
    expect_match((naula_folder_rule){.org = "acm"}, 0, "the start of an org");
    expect_match((naula_folder_rule){.language = "c"}, 1, "a language in another case");
    expect_match((naula_folder_rule){.language = "C++"}, 0, "a language that starts the same");
    expect_match((naula_folder_rule){.topic = "library"}, 1, "the second topic");
    expect_match((naula_folder_rule){.topic = "lib"}, 0, "the start of a topic");
    expect_match((naula_folder_rule){.fork = NAULA_RULE_YES}, 1, "a fork");
    expect_match((naula_folder_rule){.fork = NAULA_RULE_NO}, 0, "no fork");
    expect_match((naula_folder_rule){.archived = NAULA_RULE_NO}, 1, "not archived");
    expect_match((naula_folder_rule){.archived = NAULA_RULE_YES}, 0, "archived");
    expect_match((naula_folder_rule){.org = "acme", .topic = "library", .fork = NAULA_RULE_YES}, 1, "all of three");
    expect_match((naula_folder_rule){.org = "acme", .topic = "plugin", .fork = NAULA_RULE_YES}, 0, "two of three");
    expect_match((naula_folder_rule){.folder = NULL}, 1, "a rule that asks for nothing");
}

static void a_star_stands_for_any_characters(void) {
    static const struct {
        char *pattern;
        int matches;
    } patterns[] = {{"json-reader", 1}, {"*", 1},          {"json*", 1},      {"*-reader", 1},   {"j*n*r", 1},
                    {"*r*r", 1},        {"json-reader*", 1}, {"json", 0},     {"*json", 0},      {"*-reade", 0},
                    {"j*x*r", 0},       {"json-reader?", 0}, {"", 0}};
    for (size_t index = 0; index < COUNT(patterns); index++) {
        expect_match((naula_folder_rule){.name = patterns[index].pattern}, patterns[index].matches,
                     patterns[index].pattern);
    }
}

/** The text that fits starts inside what the pattern took for its start at first. */
static void a_star_gives_back_what_it_did_not_need(void) {
    const cli_fact name = {"name", "aab", NULL, 0, 0, 0, CLI_FACT_TEXT};
    const naula_folder_rule rule = {.name = "*ab", .folder = "somewhere"};
    CHECK(folder_rules_ask(&rule, 1, FOLDER_PLACE, &name, 1).rule == 0);
}

static void a_list_holds_its_ids_and_nothing_else(void) {
    char *ids[] = {"git:9f", "git:1a"};
    char *others[] = {"git:9f", "git:1"};
    char *names[] = {"old-name", "older-name"};
    naula_folder_rule list = {.repo_ids = ids, .repo_names = names, .repo_count = 2, .folder = "apps"};
    expect_match(list, 1, "an id in the list, under another name");
    CHECK(folder_rule_is_list(&list));
    CHECK(folder_rule_find(&list, "git:1a") == 1 && folder_rule_find(&list, "git:1") == 2);
    list.repo_ids = others;
    expect_match(list, 0, "an id that only starts the same");
    list.download = NAULA_RULE_NO;
    CHECK(!folder_rule_is_list(&list));
}

static void the_first_rule_that_answers_the_question_counts(void) {
    naula_folder_rule rules[] = {{.topic = "plugin", .folder = "plugins"},
                                 {.fork = NAULA_RULE_YES, .download = NAULA_RULE_NO},
                                 {.topic = "library", .folder = "libs", .download = NAULA_RULE_YES},
                                 {.folder = "rest"}};
    CHECK(ask(rules, COUNT(rules), FOLDER_PLACE).rule == 2);
    CHECK(ask(rules, COUNT(rules), FOLDER_DOWNLOAD).rule == 1);
    CHECK(ask(rules, 2, FOLDER_PLACE).rule == FOLDER_NO_RULE);
    CHECK(ask(NULL, 0, FOLDER_PLACE).rule == FOLDER_NO_RULE);
}

static folder_answer ask_silent(const naula_folder_rule *rules, size_t count) {
    return folder_rules_ask(rules, count, FOLDER_PLACE, SILENT, COUNT(SILENT));
}

static void an_unread_fact_stops_at_the_first_rule_that_needs_it(void) {
    naula_folder_rule rules[] = {{.name = "other", .topic = "library", .folder = "a"},
                                 {.name = "tool", .topic = "library", .folder = "b"},
                                 {.name = "tool", .folder = "c"}};
    folder_answer answer = ask_silent(rules, COUNT(rules));
    CHECK(answer.rule == 1);
    check_text(answer.unread, "topic", "the fact that could not be read");
    CHECK(ask_silent(&rules[2], 1).rule == 0 && ask_silent(&rules[2], 1).unread == NULL);
    naula_folder_rule late = {.topic = "library", .archived = NAULA_RULE_YES, .folder = "d"};
    CHECK(ask_silent(&late, 1).rule == FOLDER_NO_RULE);
}

static void the_first_of_two_unread_facts_is_named(void) {
    const naula_folder_rule rule = {.topic = "library", .fork = NAULA_RULE_YES, .folder = "somewhere"};
    check_text(folder_rules_ask(&rule, 1, FOLDER_PLACE, UNTOLD, COUNT(UNTOLD)).unread, "topic", "the first unread fact");
}

static void a_fact_its_host_does_not_have_is_read(void) {
    naula_folder_rule language = {.language = "C", .folder = "a"};
    naula_folder_rule no_fork = {.fork = NAULA_RULE_NO, .folder = "a"};
    naula_folder_rule fork = {.fork = NAULA_RULE_YES, .folder = "a"};
    CHECK(ask_silent(&language, 1).rule == FOLDER_NO_RULE);
    CHECK(ask_silent(&no_fork, 1).rule == 0);
    CHECK(ask_silent(&fork, 1).rule == FOLDER_NO_RULE);
}

int main(void) {
    every_condition_is_held_against_its_fact();
    a_star_stands_for_any_characters();
    a_star_gives_back_what_it_did_not_need();
    a_list_holds_its_ids_and_nothing_else();
    the_first_rule_that_answers_the_question_counts();
    an_unread_fact_stops_at_the_first_rule_that_needs_it();
    the_first_of_two_unread_facts_is_named();
    a_fact_its_host_does_not_have_is_read();
    return check_summary("folder_rules_test");
}
