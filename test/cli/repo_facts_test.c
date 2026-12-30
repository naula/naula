#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli.h"
#include "cli_fixture.h"
#include "decide_run.h"
#include "memory_testing.h"
#include "naula/home.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "repo_facts.h"
#include "repository_internal.h"
#include "sync_internal.h"

#define PATIENT_LIMIT 60000u

#define SCRIPT(body) "return function(repo, settings)\n" body "\nend\n"

/** Answers every member of `repo` in order, a missing one not at all. */
#define TELL_ALL                                                                                        \
    SCRIPT("  local told = {}\n"                                                                        \
           "  for name, value in pairs(repo) do\n"                                                      \
           "    local text = type(value) == 'table' and '[' .. table.concat(value, ' ') .. ']' or tostring(value)\n" \
           "    told[#told + 1] = name .. '=' .. text\n"                                                \
           "  end\n"                                                                                    \
           "  return table.concat(told, ';')")

/** A root read in this process, as `naula sync` reads it before it plans. */
typedef struct gathered {
    cli_arguments arguments;
    cli_context context;
    sync_request request;
    sync_model model;
} gathered;

static void gather(gathered *run, char *root) {
    naula_refusal refusal = cli_fresh_refusal();
    memset(run, 0, sizeof *run);
    run->arguments.root = root;
    write_forge();
    naula_status status = sync_open_root(&run->arguments, &run->context, &run->request, &refusal);
    if (status == NAULA_OK) {
        status = sync_gate_open(&run->context, &run->request, stderr, &run->request.gate, &refusal);
    }
    if (status == NAULA_OK) {
        status = sync_gather(&run->context, &run->request, &run->model, &refusal);
    }
    if (status != NAULA_OK) {
        fprintf(stderr, "the root was not read: %s: %s\n", refusal.code, refusal.detail);
        check_failures++;
    }
}

static void let_go(gathered *run) {
    sync_model_release(&run->model);
    sync_gate_release(run->request.gate);
    sync_request_release(&run->request);
    cli_context_close(&run->context);
}

static const sync_repo *gathered_named(const gathered *run, const char *name) {
    for (size_t index = 0; index < run->model.repo_count; index++) {
        if (strcmp(run->model.repos[index].layout.name, name) == 0) {
            return &run->model.repos[index];
        }
    }
    fprintf(stderr, "no repo %s was gathered\n", name);
    check_failures++;
    return NULL;
}

static sync_facts facts_of(gathered *run, const char *name) {
    sync_facts facts;
    memset(&facts, 0, sizeof facts);
    facts.repository = naula_repository_fresh();
    const sync_repo *repo = gathered_named(run, name);
    CHECK(repo == NULL || sync_facts_of(&run->model, repo, &facts) == NAULA_OK);
    return facts;
}

static size_t asked(const char *operation, unsigned number) {
    static char reads[TEXT_SIZE * 8];
    char path[1024];
    char line[96];
    size_t count = 0;
    path_in(path, "reads.txt");
    read_text(path, reads, sizeof reads);
    snprintf(line, sizeof line, "%s - %u\n", operation, number);
    for (const char *at = reads; (at = strstr(at, line)) != NULL; at++) {
        count++;
    }
    return count;
}

/** Asks `script` about one repo in naula-decide itself; `answer` receives its text, or the refusal's code and detail. */
static void ask(const char *script, const cli_fact_source *source, char *answer, size_t capacity) {
    decide_fact facts[CLI_FACT_COUNT];
    decide_subject subject = {"spisor/app", facts, cli_repo_facts(source, facts)};
    decide_question question = {"facts", (const uint8_t *)script, strlen(script), "{}", &subject, 1};
    decide_answer *answers = NULL;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = decide_run_with(NAULA_DECIDE, PATIENT_LIMIT, &question, &answers, &refusal);
    if (status != NAULA_OK) {
        snprintf(answer, capacity, "%s: %s", refusal.code, refusal.detail);
    } else {
        snprintf(answer, capacity, "%s", answers[0].kind == DECIDE_TEXT ? answers[0].text : "(no text)");
    }
    decide_answers_release(answers, status == NAULA_OK ? 1 : 0);
}

static void expect_told(const sync_facts *facts, const char *script, const char *wanted, const char *label) {
    static char answer[DECIDE_ANSWER_LIMIT + 1];
    char project[] = "apps";
    char *projects[] = {project};
    cli_fact_source source = {"app", "git:1a2b", "spisor", projects, 1, facts->home, &facts->repository};
    ask(script, &source, answer, sizeof answer);
    check_text(answer, wanted, label);
}

static void expect_code(const sync_facts *facts, const char *script, const char *code, const char *label) {
    static char answer[DECIDE_ANSWER_LIMIT + 1];
    cli_fact_source source = {"app", "git:1a2b", NULL, NULL, 0, facts->home, &facts->repository};
    ask(script, &source, answer, sizeof answer);
    if (strncmp(answer, code, strlen(code)) != 0) {
        fprintf(stderr, "%s: expected %s, got \"%s\"\n", label, code, answer);
        check_failures++;
    }
}

/** alpha with a second account, `mirror`: tool lies in both and only the mirror serves its newest commit. */
static void make_root(char *root) {
    char docs[TEXT_SIZE];
    char tool[TEXT_SIZE];
    char bare[1024];
    homes_file(docs, "docs", "alpha", NULL,
               ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
               "{\"provider\":\"forge\",\"account\":\"mirror\"}]}");
    homes_file(tool, "tool", "alpha", "mirror", NULL);
    const char *docs_files[] = {"repo.json", docs, NULL};
    const char *tool_files[] = {"repo.json", tool, NULL};
    const char *plain_files[] = {"README.md", "plain\n", NULL};
    start_case();
    make_repo("docs", docs_files);
    make_repo("tool", tool_files);
    bare_clone("tool", "tool-behind");
    commit_file("tool", "NEWS.md", "newer\n");
    make_repo("plain", plain_files);
    serve(101, "alpha", "docs", "docs", NULL);
    serve(102, "alpha", "tool", "tool-behind", "\"old\"");
    serve(112, "mirror", "tool", "tool", "\"apps\",\"c\"");
    serve(103, "alpha", "plain", "plain", NULL);
    set_role("alpha", "owner");
    set_role("mirror", "owner");
    snprintf(served(101)->facts, sizeof served(101)->facts, "\"language\":\"C\",\"language_apart\":true,\"fork\":false,\"size\":2,");
    snprintf(served(102)->facts, sizeof served(102)->facts,
             "\"description\":\"the one behind\",\"language\":\"Cobol\",\"fork\":true,\"size\":1,");
    snprintf(served(112)->facts, sizeof served(112)->facts,
             "\"description\":\"the \\\"newest\\\"\\n; one\",\"language\":\"C++\",\"language_apart\":true,\"fork\":false,"
             "\"size\":3,\"completion_forbidden\":true,");
    served(112)->is_private = 1;
    snprintf(served(103)->facts, sizeof served(103)->facts,
             "\"description\":\"\",\"language\":null,\"fork\":\"no\",\"size\":-4,");
    path_in(bare, "reads.txt");
    remove(bare);
    init_root(root);
    remove(bare);
}

static void a_script_is_told_what_the_home_at_the_true_tip_says(gathered *run) {
    sync_facts facts = facts_of(run, "tool");
    CHECK(facts.home != NULL && facts.home->number == 112);
    expect_told(&facts, TELL_ALL,
                "name=app;id=git:1a2b;provider=forge;account=mirror;org=spisor;org_projects=[apps];"
                "description=the \"newest\"\n; one;topics=[apps c];language=C++;is_fork=false;is_archived=false;"
                "is_private=true;size_bytes=3072",
                "every fact of the home at the true tip");
    CHECK(asked("complete_facts", 112) == 0);
    sync_facts_release(&facts);
}

/** The plain repo states no file, so no custody judges it, and its host states two facts in a way nobody can read. */
static void what_is_absent_is_missing_and_what_is_unread_ends_the_script(gathered *run) {
    sync_facts facts = facts_of(run, "plain");
    CHECK(facts.home != NULL && facts.home->number == 103);
    expect_told(&facts,
                SCRIPT("  return type(repo.description) .. ' ' .. type(repo.language) .. ' ' .. type(repo.host) .. ' '"
                       " .. #repo.topics .. ' ' .. tostring(repo.is_private)"),
                "nil nil nil 0 false", "what its host does not state");
    expect_code(&facts, SCRIPT("  return repo.is_fork and 'forks' or 'own'"), "facts-unread", "a fork nobody can read");
    expect_code(&facts, SCRIPT("  return repo.size_bytes == nil and 'none' or 'some'"), "facts-unread",
                "a size nobody can read");
    expect_code(&facts, SCRIPT("  return repo.org == nil and repo.org_projects == nil and 'no org' or 'org'"), "no org",
                "a repo of no org");
    sync_facts_release(&facts);
}

/** Without a listing the language its number leaves open stays unread, until the home is asked for it. */
static void what_no_answer_held_is_asked_for_once_it_is_needed(gathered *run) {
    sync_listings_release(&run->model);
    sync_facts facts = facts_of(run, "docs");
    expect_code(&facts, SCRIPT("  return repo.language"), "facts-unread", "a language no answer held");
    expect_told(&facts, SCRIPT("  return type(repo.description) .. ' ' .. repo.account"), "nil alpha",
                "the facts beside it");
    CHECK(asked("complete_facts", 101) == 0);
    CHECK(sync_complete_facts(&run->context, &facts) == NAULA_OK && asked("complete_facts", 101) == 1);
    expect_told(&facts, SCRIPT("  return repo.language"), "C", "the language once it was asked for");
    CHECK(sync_complete_facts(&run->context, &facts) == NAULA_OK && asked("complete_facts", 101) == 1);
    sync_facts_release(&facts);
}

/** No home at the true tip was heard: nothing of what it would say is guessed from the listing or the file. */
static void a_silent_home_leaves_every_fact_of_it_unread(gathered *run) {
    static const char *const members[] = {"provider", "host",       "account",     "description", "topics",
                                          "language", "is_fork",    "is_archived", "is_private",  "size_bytes"};
    const sync_repo *repo = gathered_named(run, "tool");
    sync_repo unheard;
    if (repo == NULL) {
        return;
    }
    unheard = *repo;
    unheard.resolution.home_count = 0;
    sync_facts facts;
    CHECK(sync_facts_of(&run->model, &unheard, &facts) == NAULA_OK && facts.home == NULL);
    CHECK(sync_complete_facts(&run->context, &facts) == NAULA_OK);
    for (size_t index = 0; index < sizeof members / sizeof members[0]; index++) {
        char script[256];
        snprintf(script, sizeof script, "return function(repo) return repo.%s == nil and 'none' or 'some' end",
                 members[index]);
        expect_code(&facts, script, "facts-unread", members[index]);
    }
    expect_told(&facts, SCRIPT("  return repo.name .. ' ' .. repo.id .. ' ' .. repo.org"), "app git:1a2b spisor",
                "what naula knows itself");
    sync_facts_release(&facts);
}

static void a_refused_completion_leaves_the_fact_unread(gathered *run) {
    sync_facts facts = facts_of(run, "tool");
    CHECK(sync_complete_facts(&run->context, &facts) == NAULA_OK && asked("complete_facts", 112) == 1);
    expect_code(&facts, SCRIPT("  return repo.language"), "facts-unread", "a language its host refuses");
    sync_facts_release(&facts);
}

static void running_out_of_memory_leaves_nothing(gathered *run) {
    const sync_repo *repo = gathered_named(run, "tool");
    naula_status status = NAULA_OUT_OF_MEMORY;
    for (uint64_t attempt = 1; repo != NULL && status == NAULA_OUT_OF_MEMORY && attempt < 100; attempt++) {
        sync_facts facts;
        uint64_t before = naula_memory_live_blocks();
        naula_memory_fail_at(attempt);
        status = sync_facts_of(&run->model, repo, &facts);
        naula_memory_fail_at(0);
        CHECK(status == NAULA_OK || facts.home == NULL);
        sync_facts_release(&facts);
        CHECK(naula_memory_live_blocks() == before);
    }
    CHECK(status == NAULA_OK);
}

static void github_is_named_by_its_own_host(void) {
    naula_place home;
    naula_refusal refusal = cli_fresh_refusal();
    decide_fact facts[CLI_FACT_COUNT];
    naula_repository repository = naula_repository_fresh();
    memset(&home, 0, sizeof home);
    home.size = sizeof home;
    CHECK(naula_place_parse("github:7", &home, &refusal) == NAULA_OK);
    cli_fact_source source = {"app", "git:1a2b", "spisor", NULL, 0, &home, &repository};
    CHECK(cli_repo_facts(&source, facts) == CLI_FACT_COUNT);
    check_text(facts[3].name, "host", "the host's place");
    check_text(facts[3].text, "github.com", "the host of a home that names none");
    naula_place_release(&home);
}

int main(void) {
    static char root[1024];
    static gathered run;
    naula_json_use_allocator();
    make_root(root);
    gather(&run, root);
    a_script_is_told_what_the_home_at_the_true_tip_says(&run);
    what_is_absent_is_missing_and_what_is_unread_ends_the_script(&run);
    a_silent_home_leaves_every_fact_of_it_unread(&run);
    running_out_of_memory_leaves_nothing(&run);
    what_no_answer_held_is_asked_for_once_it_is_needed(&run);
    a_refused_completion_leaves_the_fact_unread(&run);
    let_go(&run);
    github_is_named_by_its_own_host();
    check_failures += fixture_check_failures();
    return check_summary("repo_facts_test");
}
