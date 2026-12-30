#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "download/sha256.h"
#include "naula/json.h"

#define SCRIPT(body) "return function(repo, settings)\n" body "\nend\n"
#define BY_SETTINGS SCRIPT("  return settings[repo.name]")
#define FAILING SCRIPT("  error('no idea')")
#define SAYS_NO "NAULA_TEST_ANSWER=n"
#define SAYS_YES "NAULA_TEST_ANSWER=y"

static char root[1024];
static char alpha[65];
static char beta_app[65];
static char gamma_thing[65];
static char root_file_before[TEXT_SIZE * 2];

static void in_root(char *out, size_t capacity, const char *relative) {
    snprintf(out, capacity, "%s/%s", root, relative);
}

static void root_file(char *out, size_t capacity) {
    char path[1100];
    in_root(path, sizeof path, ".naula.json");
    read_text(path, out, capacity);
}

/** A root that holds alpha, with its docs and its tool, and is not laid out yet. */
static void make_root(void) {
    start_case();
    make_orgs(alpha, beta_app, gamma_thing);
    path_in(root, "root");
    expect_exit(naula("init", root, "forge:101", NULL), 0, "init");
    root_file(root_file_before, sizeof root_file_before);
}

static void write_script(const char *name, const char *script) {
    char path[1200];
    in_root(path, sizeof path, ".naula");
    make_folder(path);
    snprintf(path, sizeof path, "%s/.naula/%s.lua", root, name);
    write_text(path, script);
}

/** Writes the script and one entry that names it with its sha256, `settings` being an object's text or NULL. */
static void state_script(char *out, size_t capacity, const char *name, const char *script, const char *settings) {
    download_sha256 hash;
    char hex[DOWNLOAD_SHA256_HEX_SIZE];
    write_script(name, script);
    download_sha256_start(&hash);
    download_sha256_add(&hash, (const uint8_t *)script, strlen(script));
    download_sha256_hex(&hash, hex);
    snprintf(out, capacity, "{\"script\":\"%s\",\"sha256\":\"%s\"%s%s}", name, hex, settings == NULL ? "" : ",\"settings\":",
             settings == NULL ? "" : settings);
}

/** Gives the root these lists of entries as its decisions, in place of any it had. */
static void decide_by(const char *category, const char *download) {
    static char text[TEXT_SIZE * 4];
    char path[1100];
    snprintf(text, sizeof text, "%s", root_file_before);
    char *end = strrchr(text, '}');
    CHECK(end != NULL);
    if (end != NULL) {
        snprintf(end, sizeof text - (size_t)(end - text), ",\"decisions\":{\"category\":[%s],\"download\":[%s]}}", category,
                 download);
    }
    in_root(path, sizeof path, ".naula.json");
    write_text(path, text);
}

static void categorize(const char *settings) {
    char entry[TEXT_SIZE];
    state_script(entry, sizeof entry, "by-name", BY_SETTINGS, settings);
    decide_by(entry, "");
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

static void the_first_script_that_answers_counts(void) {
    char first[TEXT_SIZE];
    char second[TEXT_SIZE];
    char both[TEXT_SIZE * 2 + 2];
    make_root();
    state_script(first, sizeof first, "first", BY_SETTINGS, "{\"tool\":\"apps/small\"}");
    state_script(second, sizeof second, "second", SCRIPT("  return repo.org .. '-rest'"), NULL);
    snprintf(both, sizeof both, "%s,%s", first, second);
    decide_by(both, "");
    expect_exit(sync_root(), 0, "a sync with two scripts");
    expect_path(root, "apps/small/tool", 1, "where the first script puts the tool");
    expect_path(root, "alpha-rest/docs", 1, "where the second puts what the first left open");
    expect_absent(root, "alpha-rest/tool", "the second was not asked about the tool");
    expect_absent(root, "tool", "no second link");
}

static void a_new_answer_moves_the_link_and_takes_the_empty_folder(void) {
    make_root();
    categorize("{\"tool\":\"apps/small\"}");
    expect_exit(sync_root(), 0, "the first sync");
    expect_path(root, "apps/small/tool", 1, "the first category");
    categorize("{\"tool\":\"programs\"}");
    expect_exit(sync_root(), 0, "a sync after another answer");
    expect_path(root, "programs/tool", 1, "the new category");
    expect_absent(root, "apps", "the folders of the old one, empty now");
}

static void a_script_that_fails_leaves_everything_as_it_is(void) {
    static const struct {
        const char *script;
        const char *code;
    } failing[] = {
        {FAILING, "script-failed"},
        {SCRIPT("  return true"), "script-answer-invalid"},
        {SCRIPT("  return repo.size_bytes and 'sized' or 'unsized'"), "facts-unread"},
    };
    char entry[TEXT_SIZE];
    make_root();
    snprintf(served(102)->facts, sizeof served(102)->facts, "\"size\":-4,");
    for (size_t index = 0; index < sizeof failing / sizeof failing[0]; index++) {
        state_script(entry, sizeof entry, "failing", failing[index].script, NULL);
        decide_by(entry, "");
        expect_exit(sync_root(), 1, failing[index].code);
        expect_refusal(failing[index].code, "the refusal");
        expect_refusal("failing", "the refusal names the script");
        expect_untouched(failing[index].code);
    }
    state_script(entry, sizeof entry, "failing", SCRIPT("  return 'yes'"), NULL);
    decide_by("", entry);
    expect_exit(sync_root(), 1, "a text for whether to download");
    expect_refusal("script-answer-invalid", "the refusal");
    expect_untouched("after a text for whether to download");
}

static void only_the_bytes_that_were_agreed_to_run(void) {
    char path[1200];
    make_root();
    categorize("{\"tool\":\"apps\"}");
    write_script("by-name", SCRIPT("  return 'elsewhere'"));
    expect_exit(sync_root(), 1, "a script changed since");
    expect_refusal("script-changed", "the refusal");
    expect_untouched("after a changed script");
    in_root(path, sizeof path, ".naula/by-name.lua");
    remove(path);
    expect_exit(sync_root(), 1, "a script that is gone");
    expect_refusal("script-missing", "the refusal");
    expect_untouched("after a missing script");
}

static void a_repo_not_downloaded_is_left_out_and_never_removed(void) {
    char entry[TEXT_SIZE];
    make_root();
    state_script(entry, sizeof entry, "nothing", SCRIPT("  return false"), NULL);
    decide_by("", entry);
    expect_exit(sync_root(), 0, "a sync that downloads nothing");
    expect_path(root, "docs", 1, "the repo that declares the org is downloaded all the same");
    expect_absent(root, "tool", "the tool is not");
    decide_by("", "");
    expect_exit(sync_root(), 0, "a sync that downloads all");
    expect_path(root, "tool", 1, "the tool");
    decide_by("", entry);
    expect_exit(sync_root(), 0, "a sync that would download nothing again");
    expect_path(root, "tool", 1, "what is there stays and is laid out");
}

static void a_category_that_cannot_be_leaves_its_repo_alone_out(void) {
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    categorize("{\"tool\":\"../out\",\"docs\":\"papers\"}");
    expect_exit(sync_root(), 1, "a sync with a category that is no folder");
    expect_output("left-alone category-invalid", 1, "it names the repo");
    expect_refusal("category-invalid", "it ends red");
    expect_path(root, "papers/docs", 1, "the other repo is laid out");
    expect_path(root, "tool", 1, "the repo keeps the link it had");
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

static void a_repo_named_to_clone_is_cloned_where_its_script_says(void) {
    char category[TEXT_SIZE];
    char download[TEXT_SIZE];
    make_root();
    state_script(category, sizeof category, "by-name", BY_SETTINGS, "{\"thing\":\"foreign\"}");
    state_script(download, sizeof download, "nothing", SCRIPT("  return false"), NULL);
    decide_by(category, download);
    expect_exit(naula("clone", "forge:301", "--root", root, NULL), 0, "clone gamma's thing");
    expect_path(root, "foreign/thing", 1, "the repo named is cloned, in its category");
    expect_absent(root, "tool", "no other repo is");
}

static void new_asks_before_it_creates_anything(void) {
    char entry[TEXT_SIZE];
    make_root();
    expect_exit(sync_root(), 0, "the first sync");
    state_script(entry, sizeof entry, "failing", SCRIPT("  if repo.name == 'fresh' then error('no idea') end"), NULL);
    decide_by(entry, "");
    expect_exit(naula("new", "alpha", "fresh", "--root", root, NULL), 1, "new, where a script fails");
    expect_refusal("script-failed", "the refusal");
    expect_output("create alpha/fresh", 0, "nothing was created");
    state_script(entry, sizeof entry, "failing", SCRIPT("  if repo.name == 'tool' then error('no idea') end"), NULL);
    decide_by(entry, "");
    expect_exit(naula("new", "alpha", "fresh", "--root", root, NULL), 1, "new, where a script fails for another repo");
    expect_output("create alpha/fresh", 0, "nothing was created then either");
    state_script(entry, sizeof entry, "topic", SCRIPT("  return repo.topics[1] or (repo.is_private and 'closed' or nil)"), NULL);
    decide_by(entry, "");
    expect_exit(naula("new", "alpha", "fresh", "--project", "tools", "--root", root, NULL), 0, "new in a category");
    expect_path(root, "tools/fresh", 1, "the new repo in the category its script answers");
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
    {"the_first_script_that_answers_counts", the_first_script_that_answers_counts},
    {"a_new_answer_moves_the_link_and_takes_the_empty_folder", a_new_answer_moves_the_link_and_takes_the_empty_folder},
    {"a_script_that_fails_leaves_everything_as_it_is", a_script_that_fails_leaves_everything_as_it_is},
    {"only_the_bytes_that_were_agreed_to_run", only_the_bytes_that_were_agreed_to_run},
    {"a_repo_not_downloaded_is_left_out_and_never_removed", a_repo_not_downloaded_is_left_out_and_never_removed},
    {"a_category_that_cannot_be_leaves_its_repo_alone_out", a_category_that_cannot_be_leaves_its_repo_alone_out},
    {"the_size_of_the_clones_is_said_first", the_size_of_the_clones_is_said_first},
    {"a_repo_named_to_clone_is_cloned_where_its_script_says", a_repo_named_to_clone_is_cloned_where_its_script_says},
    {"new_asks_before_it_creates_anything", new_asks_before_it_creates_anything},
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
    fprintf(stderr, "usage: decisions_test <test name>\n");
    return 2;
}
