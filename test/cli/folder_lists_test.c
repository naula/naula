#include <string.h>

#include "check.h"
#include "folder_lists.h"
#include "memory_testing.h"
#include "naula/memory.h"

static char *topics[] = {"library"};

static naula_root_file empty_file(void) {
    naula_root_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    file.top.size = sizeof file.top;
    return file;
}

static void add_topic_rule(naula_root_file *file, const char *folder) {
    file->folders = naula_memory_reallocate(file->folders, (file->folder_count + 1) * sizeof *file->folders);
    naula_folder_rule *rule = &file->folders[file->folder_count++];
    memset(rule, 0, sizeof *rule);
    rule->topic = naula_memory_duplicate_text("library");
    rule->folder = naula_memory_duplicate_text(folder);
}

/** Puts a repo that carries the topic `library`, or one whose topics are unread. */
static naula_status put_told(naula_root_file *file, const char *name, const char *folder, int is_told,
                             folder_outcome *outcome) {
    char id[32];
    snprintf(id, sizeof id, "git:%s", name);
    cli_fact facts[2];
    memset(facts, 0, sizeof facts);
    facts[0].name = "id";
    facts[0].kind = CLI_FACT_TEXT;
    facts[0].text = id;
    facts[1].name = "topics";
    facts[1].kind = is_told ? CLI_FACT_LIST : CLI_FACT_UNREAD;
    facts[1].list = topics;
    facts[1].list_count = 1;
    folder_entry entry = {id, name, folder, facts, 2};
    return folder_lists_put(file, &entry, outcome);
}

static void put(naula_root_file *file, const char *name, const char *folder, folder_outcome wanted) {
    folder_outcome outcome = FOLDER_KEPT;
    CHECK(put_told(file, name, folder, 1, &outcome) == NAULA_OK);
    if (outcome != wanted) {
        fprintf(stderr, "%s in %s came out as %d\n", name, folder, (int)outcome);
        check_failures++;
    }
}

/** Every rule as `folder[topic]=names;`, in its order. */
static void expect_rules(const naula_root_file *file, const char *wanted, const char *label) {
    char told[512] = "";
    for (size_t index = 0; index < file->folder_count; index++) {
        const naula_folder_rule *rule = &file->folders[index];
        size_t length = strlen(told);
        snprintf(told + length, sizeof told - length, "%s%s=", rule->folder, rule->topic == NULL ? "" : "[topic]");
        for (size_t repo = 0; repo < rule->repo_count; repo++) {
            length = strlen(told);
            snprintf(told + length, sizeof told - length, "%s%s", repo == 0 ? "" : ",", rule->repo_names[repo]);
        }
        length = strlen(told);
        snprintf(told + length, sizeof told - length, ";");
    }
    check_text(told, wanted, label);
}

static void lists_grow_by_folder(void) {
    naula_root_file file = empty_file();
    put(&file, "one", "apps", FOLDER_LISTED);
    put(&file, "two", "libs/c", FOLDER_LISTED);
    put(&file, "three", "apps", FOLDER_LISTED);
    put(&file, "four", ".", FOLDER_KEPT);
    expect_rules(&file, "apps=one,three;libs/c=two;", "one list for each folder");
    put(&file, "three", "apps", FOLDER_KEPT);
    expect_rules(&file, "apps=one,three;libs/c=two;", "the same again changes nothing");
    naula_root_file_release(&file);
}

static void a_moved_repo_changes_its_list(void) {
    naula_root_file file = empty_file();
    put(&file, "one", "apps", FOLDER_LISTED);
    put(&file, "two", "apps", FOLDER_LISTED);
    put(&file, "one", "libs", FOLDER_LISTED);
    expect_rules(&file, "apps=two;libs=one;", "from one list to another");
    put(&file, "two", ".", FOLDER_LISTED);
    expect_rules(&file, "libs=one;", "out of the last one, which goes");
    naula_root_file_release(&file);
}

static void a_rule_written_by_hand_stays_and_is_listed_before(void) {
    naula_root_file file = empty_file();
    add_topic_rule(&file, "libs");
    put(&file, "one", "libs", FOLDER_KEPT);
    expect_rules(&file, "libs[topic]=;", "what the rule says already needs no list");
    put(&file, "two", "apps", FOLDER_LISTED);
    put(&file, "three", ".", FOLDER_LISTED);
    expect_rules(&file, "apps=two;.=three;libs[topic]=;", "the lists stand before it");
    put(&file, "two", "libs", FOLDER_LISTED);
    expect_rules(&file, ".=three;libs[topic]=;", "back to what the rule says");
    naula_root_file_release(&file);
}

/** The rule asks for a topic no repo here has, so nothing but its place in the file tells where a new list goes. */
static void a_new_list_joins_those_the_file_starts_with(void) {
    naula_root_file file = empty_file();
    add_topic_rule(&file, "libs");
    put(&file, "two", "apps", FOLDER_LISTED);
    naula_folder_rule list = file.folders[0];
    file.folders[0] = file.folders[1];
    file.folders[1] = list;
    file.folders[0].topic[0] = 'x';
    put(&file, "three", "tools", FOLDER_LISTED);
    expect_rules(&file, "tools=three;libs[topic]=;apps=two;", "before the rule written by hand");
    naula_root_file_release(&file);
}

static void an_unread_fact_lists_nothing(void) {
    naula_root_file file = empty_file();
    folder_outcome outcome = FOLDER_KEPT;
    add_topic_rule(&file, "libs");
    CHECK(put_told(&file, "one", "apps", 0, &outcome) == NAULA_OK && outcome == FOLDER_UNREAD);
    expect_rules(&file, "libs[topic]=;", "nothing was listed");
    naula_root_file_release(&file);
}

static void every_failed_allocation_is_survived(void) {
    uint64_t before = naula_memory_live_blocks();
    naula_status status = NAULA_OUT_OF_MEMORY;
    for (uint64_t attempt = 1; status == NAULA_OUT_OF_MEMORY; attempt++) {
        naula_root_file file = empty_file();
        folder_outcome outcome = FOLDER_KEPT;
        put(&file, "one", "apps", FOLDER_LISTED);
        naula_memory_fail_at(attempt);
        status = put_told(&file, "two", "apps", 1, &outcome);
        if (status == NAULA_OK) {
            status = put_told(&file, "one", "libs", 1, &outcome);
        }
        naula_memory_fail_at(0);
        naula_root_file_release(&file);
        CHECK(naula_memory_live_blocks() == before);
    }
    CHECK(status == NAULA_OK);
}

int main(void) {
    lists_grow_by_folder();
    a_moved_repo_changes_its_list();
    a_rule_written_by_hand_stays_and_is_listed_before();
    a_new_list_joins_those_the_file_starts_with();
    an_unread_fact_lists_nothing();
    every_failed_allocation_is_survived();
    return check_summary("folder_lists_test");
}
