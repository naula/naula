#include <stdio.h>
#include <string.h>

#include "check.h"
#include "layout_internal.h"
#include "memory_testing.h"
#include "naula/layout.h"
#include "naula/memory.h"

#define ROOT "T:/root"
#define SPISOR "/orgs/bbbbbbbbbbbb"
#define WEIVEL "/orgs/cccccccccccc"
#define FOREBAY SPISOR "/orgs/e2323bb8ca3e"
#define PINAXIS "/orgs/999999999999"
#define DOCS_ENTRY "/orgs/80d515de057a"
#define LAB_ENTRY "/orgs/c6b169e8f672"
#define MAX_REPOS 16
#define MAX_ORGS 8

typedef struct scenario {
    naula_org_declaration top;
    naula_org_declaration orgs[MAX_ORGS];
    naula_id org_repositories[MAX_ORGS];
    size_t org_count;
    naula_id top_repository;
    naula_layout_repo repos[MAX_REPOS];
    size_t repo_count;
    const char *dropped[4];
    size_t dropped_count;
    naula_reference extra[4];
    const char *extra_orgs[4];
    size_t extra_count;
    naula_layout_link links[16];
    size_t link_count;
    naula_layout_owned owned[4];
    size_t owned_count;
} scenario;

static naula_home intisy_accounts[] = {{sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "intisy", NULL, NULL}};
static naula_home spisor_accounts[] = {{sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "spisor", NULL, NULL}};
static naula_home forebay_accounts[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "forebay", NULL, NULL}};
static naula_home weivel_accounts[] = {{sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "weivel", NULL, NULL}};
static naula_home pinaxis_accounts[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "pinaxis", NULL, NULL}};
static char *tools_project[] = {"tools"};
static char *tools_description[] = {"Programs used to build the rest"};
static char *spisor_projects[] = {"shared", "platform"};
static char *spisor_descriptions[] = {"What any application uses", "The Java server side"};

static char hex_texts[MAX_REPOS * 2][41];
static size_t hex_used;

static const char *hex_of(char digit) {
    char *text = hex_texts[hex_used++ % (MAX_REPOS * 2)];
    memset(text, digit, 40);
    text[40] = '\0';
    return text;
}

static naula_id git_id(const char *hex) {
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    id.kind = NAULA_ID_GIT;
    snprintf(id.commit, sizeof id.commit, "%s", hex);
    return id;
}

static naula_place intisy_docs_place = {sizeof(naula_place), NAULA_HOME_PROVIDER, "github", NULL, 1, NULL, NULL};
static naula_reference intisy_docs_reference = {sizeof(naula_reference), "git:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
                                                NULL, &intisy_docs_place, 1};
static naula_place spisor_docs_place = {sizeof(naula_place), NAULA_HOME_PROVIDER, "github", NULL, 2, NULL, NULL};
static naula_reference spisor_docs_reference = {sizeof(naula_reference), "git:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
                                                NULL, &spisor_docs_place, 1};
static naula_place weivel_records_place = {sizeof(naula_place), NAULA_HOME_PROVIDER, "github", NULL, 3, NULL, NULL};
static naula_reference weivel_records_reference = {sizeof(naula_reference),
                                                   "git:cccccccccccccccccccccccccccccccccccccccc", NULL,
                                                   &weivel_records_place, 1};

static naula_org_declaration declaration(const char *name, naula_reference *parent, naula_home *accounts,
                                         const char *rules) {
    naula_org_declaration org;
    memset(&org, 0, sizeof org);
    org.size = sizeof org;
    org.name = (char *)name;
    org.parent = parent;
    org.accounts = accounts;
    org.account_count = 1;
    org.rules = (char *)rules;
    return org;
}

static naula_org_declaration forebay_suborg;

#define HOME_POOL_SIZE 512

static naula_home home_pool[HOME_POOL_SIZE];
static size_t home_pool_used;

/** One home of the pool, a GitHub account, so a repo built by value can point at it. */
static naula_home *pooled_home(const char *account) {
    naula_home *home = &home_pool[home_pool_used++ % HOME_POOL_SIZE];
    memset(home, 0, sizeof *home);
    home->size = sizeof *home;
    home->kind = NAULA_HOME_PROVIDER;
    home->provider = "github";
    home->account = (char *)account;
    return home;
}

static naula_layout_repo repo_at(const char *hex, const char *name, const char *account, const char *current_path) {
    naula_layout_repo repo;
    memset(&repo, 0, sizeof repo);
    repo.size = sizeof repo;
    repo.id = git_id(hex);
    repo.name = (char *)name;
    repo.homes = pooled_home(account);
    repo.home_count = 1;
    repo.current_path = (char *)current_path;
    repo.adopted = 1;
    return repo;
}

static void add_link_made(scenario *world, const char *path, const char *target, int made_by_naula) {
    naula_layout_link *link = &world->links[world->link_count++];
    link->size = sizeof *link;
    link->path = (char *)path;
    link->target = (char *)target;
    link->made_by_naula = made_by_naula;
}

static void add_link(scenario *world, const char *path, const char *target) {
    add_link_made(world, path, target, 1);
}

static void add_foreign_link(scenario *world, const char *path, const char *target) {
    add_link_made(world, path, target, 0);
}

static naula_layout_repo *add_repo(scenario *world, naula_layout_repo repo) {
    world->repos[world->repo_count] = repo;
    return &world->repos[world->repo_count++];
}

static void set_topics(naula_layout_repo *repo, char **topics, size_t count) {
    repo->topics = topics;
    repo->topic_count = count;
}

static char tools_category[] = "tools";
static char shared_category[] = "shared";

static naula_layout_repo *add_categorized(scenario *world, naula_layout_repo repo, const char *category) {
    naula_layout_repo *added = add_repo(world, repo);
    added->category = (char *)category;
    return added;
}

static void start_world(scenario *world) {
    memset(world, 0, sizeof *world);
    hex_used = 0;
    home_pool_used = 0;
    world->top = declaration("intisy", NULL, intisy_accounts, "RULES.md");
    world->top.project_names = tools_project;
    world->top.project_descriptions = tools_description;
    world->top.project_count = 1;
    world->top_repository = git_id(hex_of('a'));

    forebay_suborg = declaration("forebay", NULL, forebay_accounts, "forebay/CLAUDE.md");
    world->orgs[0] = declaration("spisor", &intisy_docs_reference, spisor_accounts, "RULES.md");
    world->orgs[0].project_names = spisor_projects;
    world->orgs[0].project_descriptions = spisor_descriptions;
    world->orgs[0].project_count = 2;
    world->orgs[0].suborgs = &forebay_suborg;
    world->orgs[0].suborg_count = 1;
    world->org_repositories[0] = git_id(hex_of('b'));
    world->orgs[1] = declaration("weivel", &intisy_docs_reference, weivel_accounts, "RULES.md");
    world->org_repositories[1] = git_id(hex_of('c'));
    world->orgs[2] = declaration("pinaxis", &intisy_docs_reference, pinaxis_accounts, NULL);
    world->org_repositories[2] = git_id(hex_of('9'));
    world->org_count = 3;

    add_repo(world, repo_at(hex_of('a'), "docs", "intisy", NULL));
    add_categorized(world, repo_at(hex_of('d'), "naula", "intisy", NULL), tools_category);
    add_repo(world, repo_at(hex_of('b'), "docs", "spisor", NULL));
    add_categorized(world, repo_at(hex_of('e'), "library", "spisor", NULL), shared_category);
    add_repo(world, repo_at(hex_of('f'), "host", "forebay", NULL));
    add_repo(world, repo_at(hex_of('c'), "records", "weivel", NULL));
    add_repo(world, repo_at(hex_of('9'), "docs", "pinaxis", NULL));
}

static naula_layout_input input_of(const scenario *world) {
    naula_layout_input input;
    memset(&input, 0, sizeof input);
    input.size = sizeof input;
    input.root = ROOT;
    input.top = &world->top;
    input.orgs = world->orgs;
    input.org_count = world->org_count;
    input.org_repositories = world->org_repositories;
    input.top_repository = &world->top_repository;
    input.dropped = world->dropped;
    input.dropped_count = world->dropped_count;
    input.repos = world->repos;
    input.repo_count = world->repo_count;
    input.extra = world->extra;
    input.extra_orgs = world->extra_orgs;
    input.extra_count = world->extra_count;
    input.existing_links = world->links;
    input.existing_link_count = world->link_count;
    input.owned_accounts = world->owned;
    input.owned_account_count = world->owned_count;
    return input;
}

static naula_status plan_world(const scenario *world, naula_layout_plan *plan, naula_refusal *refusal) {
    memset(plan, 0, sizeof *plan);
    plan->size = sizeof *plan;
    memset(refusal, 0, sizeof *refusal);
    refusal->size = sizeof *refusal;
    naula_layout_input input = input_of(world);
    naula_status status = naula_layout_plan_make(&input, plan, refusal);
    if (status != NAULA_OK && strcmp(refusal->code, "") != 0) {
        fprintf(stderr, "  (plan refused: %s: %s)\n", refusal->code, refusal->detail);
    }
    return status;
}

static const naula_layout_step *find_step(const naula_layout_plan *plan, uint32_t kind, const char *path) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind == kind && step->path != NULL && strcmp(step->path, path) == 0) {
            return step;
        }
    }
    return NULL;
}

static size_t step_index(const naula_layout_plan *plan, uint32_t kind, const char *path) {
    const naula_layout_step *step = find_step(plan, kind, path);
    return step == NULL ? (size_t)-1 : (size_t)(step - plan->steps);
}

static const naula_layout_step *find_report(const naula_layout_plan *plan, const char *code, const char *path) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind == NAULA_REPORT && strcmp(step->code, code) == 0 &&
            (path == NULL || (step->path != NULL && strcmp(step->path, path) == 0))) {
            return step;
        }
    }
    return NULL;
}

static size_t count_kind(const naula_layout_plan *plan, uint32_t kind) {
    size_t count = 0;
    for (size_t index = 0; index < plan->step_count; index++) {
        count += plan->steps[index].kind == kind;
    }
    return count;
}

static int links_to(const naula_layout_plan *plan, const char *link, const char *target) {
    const naula_layout_step *step = find_step(plan, NAULA_MAKE_LINK, link);
    if (step == NULL) {
        fprintf(stderr, "  no link at %s\n", link);
        return 0;
    }
    return check_text(step->target, target, link);
}

static int writes(const naula_layout_plan *plan, const char *path, const char *content) {
    const naula_layout_step *step = find_step(plan, NAULA_WRITE_FILE, path);
    if (step == NULL) {
        fprintf(stderr, "  no file written at %s\n", path);
        return 0;
    }
    return check_text(step->content, content, path);
}

static void nests_a_suborg_under_its_parent(void) {
    scenario world;
    start_world(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR) != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT FOREBAY) != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT FOREBAY "/repos") != NULL);
    CHECK(find_report(&plan, "account-not-owned", ROOT "/spisor/forebay") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT FOREBAY "/host") == NULL);
    CHECK(step_index(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR) <
          step_index(&plan, NAULA_MAKE_FOLDER, ROOT FOREBAY));
    naula_layout_plan_release(&plan);
}

/** Every step lies below the root and the applier takes the root as given, so none makes it. */
static void plan_never_makes_the_root_folder(void) {
    scenario world;
    start_world(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT) == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT "/repos") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_suborg_holds_its_account_once_a_repo_there_confirms_it(void) {
    scenario world;
    start_world(&world);
    world.repos[4].member_of = &spisor_docs_reference;
    add_repo(&world, repo_at(hex_of('1'), "proxy", "forebay", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "account-not-owned", NULL) == NULL);
    CHECK(links_to(&plan, ROOT FOREBAY "/host", ROOT FOREBAY "/repos/ffffffffffff"));
    CHECK(links_to(&plan, ROOT FOREBAY "/proxy", ROOT FOREBAY "/repos/111111111111"));
    CHECK(find_report(&plan, "member-of-unknown", NULL) == NULL);
    CHECK(find_report(&plan, "member-of-unlisted", NULL) == NULL);
    naula_layout_plan_release(&plan);
}

static naula_home intisy_and_archive_accounts[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "intisy", NULL, NULL},
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "intisy-archive", NULL, NULL}};

static void start_world_holding_the_archive(scenario *world) {
    start_world(world);
    world->top.accounts = intisy_and_archive_accounts;
    world->top.account_count = 2;
    add_repo(world, repo_at(hex_of('1'), "old-tool", "intisy-archive", NULL));
}

static void an_org_holds_an_extra_account_through_a_confirming_repo(void) {
    scenario world;
    start_world_holding_the_archive(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "account-not-owned", ROOT) != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/old-tool") == NULL);
    naula_layout_plan_release(&plan);

    world.repos[world.repo_count - 1].member_of = &intisy_docs_reference;
    add_repo(&world, repo_at(hex_of('2'), "older-tool", "intisy-archive", NULL));
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "account-not-owned", ROOT) == NULL);
    CHECK(links_to(&plan, ROOT "/old-tool", ROOT "/repos/111111111111"));
    CHECK(links_to(&plan, ROOT "/older-tool", ROOT "/repos/222222222222"));
    naula_layout_plan_release(&plan);
}

static void own_account(scenario *world, const naula_id *declaring, const naula_home *account) {
    world->owned[world->owned_count++] = (naula_layout_owned){sizeof(naula_layout_owned), declaring, account};
}

static void an_org_holds_an_extra_account_its_owner_vouches_for(void) {
    scenario world;
    start_world_holding_the_archive(&world);
    own_account(&world, &world.top_repository, &intisy_and_archive_accounts[1]);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "account-not-owned", ROOT) == NULL);
    CHECK(links_to(&plan, ROOT "/old-tool", ROOT "/repos/111111111111"));
    naula_layout_plan_release(&plan);
}

/** Owning an account holds it for the org the answer names alone, and only where that org lists it. */
static void an_owned_account_holds_for_no_other_org(void) {
    scenario world;
    start_world_holding_the_archive(&world);
    own_account(&world, &world.org_repositories[1], &intisy_and_archive_accounts[1]);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "account-not-owned", ROOT) != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/old-tool") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT WEIVEL "/old-tool") == NULL);
    naula_layout_plan_release(&plan);
}

static naula_home weivel_and_spisor_accounts[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "weivel", NULL, NULL},
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "spisor", NULL, NULL}};

static naula_home weivel_and_archive_accounts[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "weivel", NULL, NULL},
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "intisy-archive", NULL, NULL}};

static void two_orgs_listing_one_owned_account_hold_neither(void) {
    scenario world;
    start_world_holding_the_archive(&world);
    world.orgs[1].accounts = weivel_and_archive_accounts;
    world.orgs[1].account_count = 2;
    own_account(&world, &world.top_repository, &intisy_and_archive_accounts[1]);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT "/old-tool", ROOT "/repos/111111111111"));
    CHECK(find_report(&plan, "account-not-owned", ROOT "/weivel") != NULL);
    naula_layout_plan_release(&plan);

    own_account(&world, &world.org_repositories[1], &weivel_and_archive_accounts[1]);
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "member-of-contested", ROOT) != NULL);
    CHECK(find_report(&plan, "member-of-contested", ROOT "/weivel") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/old-tool") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT WEIVEL "/old-tool") == NULL);
    naula_layout_plan_release(&plan);
}

static void a_member_of_or_a_declaring_repo_wins_over_an_owned_account(void) {
    scenario world;
    start_world_holding_the_archive(&world);
    world.orgs[1].accounts = weivel_and_archive_accounts;
    world.orgs[1].account_count = 2;
    own_account(&world, &world.top_repository, &intisy_and_archive_accounts[1]);
    add_repo(&world, repo_at(hex_of('2'), "older-tool", "intisy-archive", NULL))->member_of = &weivel_records_reference;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "member-of-contested", ROOT) != NULL);
    CHECK(find_report(&plan, "member-of-contested", ROOT "/weivel") == NULL);
    CHECK(links_to(&plan, ROOT WEIVEL "/old-tool", ROOT WEIVEL "/repos/111111111111"));
    naula_layout_plan_release(&plan);

    start_world(&world);
    world.orgs[1].accounts = weivel_and_spisor_accounts;
    world.orgs[1].account_count = 2;
    own_account(&world, &world.org_repositories[1], &weivel_and_spisor_accounts[1]);
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "member-of-contested", ROOT "/weivel") != NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee"));
    naula_layout_plan_release(&plan);
}

/** A sub-org entry's account waits for its acceptance, whoever owns it (spec 8.2.1). */
static void owning_an_account_never_holds_it_for_a_suborg_entry(void) {
    scenario world;
    start_world(&world);
    own_account(&world, &world.org_repositories[0], &forebay_accounts[0]);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "account-not-owned", ROOT "/spisor/forebay") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_strangers_member_of_confirms_nothing(void) {
    scenario world;
    start_world_holding_the_archive(&world);
    add_repo(&world, repo_at(hex_of('2'), "claimer", "stranger", ROOT "/claimer"))->member_of =
        &intisy_docs_reference;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "account-not-owned", ROOT) != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/old-tool") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/claimer") == NULL);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/claimer") == NULL);
    CHECK(find_report(&plan, "member-of-unlisted", ROOT "/claimer") != NULL);
    naula_layout_plan_release(&plan);
}

static naula_place unknown_docs_place = {sizeof(naula_place), NAULA_HOME_PROVIDER, "github", NULL, 4, NULL, NULL};
static naula_reference unknown_docs_reference = {sizeof(naula_reference),
                                                 "git:6666666666666666666666666666666666666666", NULL,
                                                 &unknown_docs_place, 1};

static void a_member_of_naming_an_org_nobody_holds_is_reported(void) {
    const char *dropped[] = {NULL, "spisor"};
    naula_reference *references[] = {&unknown_docs_reference, &spisor_docs_reference};
    for (size_t index = 0; index < 2; index++) {
        scenario world;
        start_world(&world);
        world.dropped[0] = dropped[index];
        world.dropped_count = dropped[index] == NULL ? 0 : 1;
        world.repos[4].member_of = references[index];
        world.repos[4].current_path = ROOT "/host";
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        const naula_layout_step *report = find_report(&plan, "member-of-unknown", ROOT "/host");
        CHECK(report != NULL && strstr(report->content, "host") != NULL);
        CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/host") == NULL);
        naula_layout_plan_release(&plan);
    }
}

static naula_home weivel_and_forebay_accounts[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "weivel", NULL, NULL},
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "forebay", NULL, NULL}};

static void two_confirmation_only_claims_hold_neither(void) {
    scenario world;
    start_world(&world);
    world.orgs[1].accounts = weivel_and_forebay_accounts;
    world.orgs[1].account_count = 2;
    world.repos[4].member_of = &spisor_docs_reference;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT FOREBAY "/host", ROOT FOREBAY "/repos/ffffffffffff"));
    CHECK(find_report(&plan, "account-not-owned", ROOT "/weivel") != NULL);
    naula_layout_plan_release(&plan);

    add_repo(&world, repo_at(hex_of('1'), "proxy", "forebay", NULL))->member_of = &weivel_records_reference;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "member-of-contested", ROOT "/spisor/forebay") != NULL);
    CHECK(find_report(&plan, "member-of-contested", ROOT "/weivel") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT FOREBAY "/host") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT WEIVEL "/proxy") == NULL);
    CHECK(find_report(&plan, "member-of-unlisted", NULL) == NULL);
    naula_layout_plan_release(&plan);
}

static void a_declaring_repo_wins_over_a_confirmation_only_claim(void) {
    scenario world;
    start_world(&world);
    world.orgs[1].accounts = weivel_and_spisor_accounts;
    world.orgs[1].account_count = 2;
    world.repos[3].member_of = &weivel_records_reference;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "member-of-contested", ROOT "/weivel") != NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee"));
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT WEIVEL "/library") == NULL);
    CHECK(find_report(&plan, "member-of-unlisted", NULL) == NULL);
    naula_layout_plan_release(&plan);
}

static void a_suborg_entry_listing_its_parents_account_is_reported(void) {
    scenario world;
    start_world(&world);
    forebay_suborg.accounts = spisor_accounts;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "suborg-lists-parent-account", ROOT "/spisor/forebay") != NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee"));
    naula_layout_plan_release(&plan);
}

static naula_reference evil_url_reference = {sizeof(naula_reference), NULL, "https://evil.example/x.git", NULL, 0};

static void a_member_of_by_an_unknown_url_confirms_nothing(void) {
    scenario world;
    start_world(&world);
    world.repos[5].member_of = &evil_url_reference;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "member-of-unknown", ROOT WEIVEL "/repos/cccccccccccc") != NULL);
    CHECK(links_to(&plan, ROOT WEIVEL "/records", ROOT WEIVEL "/repos/cccccccccccc"));
    naula_layout_plan_release(&plan);
}

static void places_a_held_org_without_its_parent_at_the_root(void) {
    scenario world;
    start_world(&world);
    world.orgs[1].parent = &spisor_docs_reference;
    world.dropped[0] = "spisor";
    world.dropped_count = 1;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT WEIVEL) != NULL);
    CHECK(links_to(&plan, ROOT WEIVEL "/records", ROOT WEIVEL "/repos/cccccccccccc"));
    naula_layout_plan_release(&plan);
}

static void generates_one_import_line_per_org_with_rules(void) {
    scenario world;
    start_world(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(writes(&plan, ROOT "/CLAUDE.md", "@docs/RULES.md\n"));
    CHECK(writes(&plan, ROOT SPISOR "/CLAUDE.md", "@docs/RULES.md\n"));
    CHECK(writes(&plan, ROOT WEIVEL "/CLAUDE.md", "@records/RULES.md\n"));
    CHECK(count_kind(&plan, NAULA_WRITE_FILE) == 4);
    naula_layout_plan_release(&plan);
}

static void forebay_suborg_imports_through_its_parents_docs(void) {
    scenario world;
    start_world(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(writes(&plan, ROOT FOREBAY "/CLAUDE.md", "@" ROOT SPISOR "/docs/forebay/CLAUDE.md\n"));
    naula_layout_plan_release(&plan);
}

static void org_without_rules_gets_no_claude_file(void) {
    scenario world;
    start_world(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT PINAXIS) != NULL);
    CHECK(find_step(&plan, NAULA_WRITE_FILE, ROOT PINAXIS "/CLAUDE.md") == NULL);
    naula_layout_plan_release(&plan);
}

static naula_place handbook_place = {sizeof(naula_place), NAULA_HOME_PROVIDER, "github", NULL, 8, NULL, NULL};
static naula_reference handbook_reference = {sizeof(naula_reference), "git:8888888888888888888888888888888888888888",
                                             NULL, &handbook_place, 1};

/** weivel's rules live in `handbook`, a repo of its own beside its declaring repo, homed in `account`. */
static void rules_in_handbook(scenario *world, const char *account) {
    world->orgs[1].rules_repo = &handbook_reference;
    add_repo(world, repo_at(hex_of('8'), "handbook", account, NULL));
}

static void rules_import_through_another_repo_of_the_org(void) {
    scenario world;
    start_world(&world);
    rules_in_handbook(&world, "weivel");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(writes(&plan, ROOT WEIVEL "/CLAUDE.md", "@handbook/RULES.md\n"));
    CHECK(find_report(&plan, "rules-repo-foreign", NULL) == NULL);
    naula_layout_plan_release(&plan);
}

static void rules_repo_in_a_foreign_account_gets_no_claude_file(void) {
    scenario world;
    start_world(&world);
    rules_in_handbook(&world, "spisor");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_WRITE_FILE, ROOT WEIVEL "/CLAUDE.md") == NULL);
    CHECK(find_report(&plan, "rules-repo-foreign", ROOT "/weivel") != NULL);
    CHECK(writes(&plan, ROOT SPISOR "/CLAUDE.md", "@docs/RULES.md\n"));
    naula_layout_plan_release(&plan);
}

static void one_repo_declaring_an_org_twice_with_other_rules_is_refused(void) {
    scenario world;
    start_world(&world);
    rules_in_handbook(&world, "weivel");
    world.orgs[world.org_count] = world.orgs[1];
    world.orgs[world.org_count].rules_repo = NULL;
    world.org_repositories[world.org_count++] = world.org_repositories[1];
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(strcmp(refusal.code, "layout-input-invalid") == 0);
    naula_layout_plan_release(&plan);
    start_world(&world);
    world.orgs[world.org_count] = world.orgs[1];
    world.org_repositories[world.org_count++] = world.org_repositories[1];
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    naula_layout_plan_release(&plan);
}

static void a_rules_repo_homed_in_the_org_wins_over_a_copy_found_first(void) {
    scenario world;
    start_world(&world);
    world.orgs[1].rules_repo = &handbook_reference;
    add_repo(&world, repo_at(hex_of('8'), "handbook-copy", "spisor", NULL));
    add_repo(&world, repo_at(hex_of('8'), "handbook", "weivel", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    plan_world(&world, &plan, &refusal);
    CHECK(find_report(&plan, "rules-repo-foreign", NULL) == NULL);
    naula_layout_plan_release(&plan);
}

static void a_listed_suborg_declaring_itself_takes_its_members_from_its_own_declaration(void) {
    scenario world;
    start_world(&world);
    world.orgs[world.org_count] = declaration("forebay", &spisor_docs_reference, forebay_accounts, "RULES.md");
    world.org_repositories[world.org_count++] = git_id(hex_of('7'));
    add_repo(&world, repo_at(hex_of('7'), "records", "forebay", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    const naula_layout_step *report = find_report(&plan, "suborg-declares-itself", ROOT "/spisor/forebay");
    CHECK(report != NULL && strstr(report->content, "authorizes") != NULL &&
          strstr(report->content, "supplies its members") != NULL && strstr(report->content, "deleted") == NULL);
    CHECK(find_report(&plan, "suborg-entry-stale", NULL) == NULL);
    CHECK(writes(&plan, ROOT SPISOR "/orgs/777777777777/CLAUDE.md", "@records/RULES.md\n"));
    CHECK(links_to(&plan, ROOT SPISOR "/orgs/777777777777/host", ROOT SPISOR "/orgs/777777777777/repos/ffffffffffff"));
    naula_layout_plan_release(&plan);
}

static void links_in_the_category_a_repo_is_given(void) {
    scenario world;
    start_world(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee"));
    CHECK(links_to(&plan, ROOT "/tools/naula", ROOT "/repos/dddddddddddd"));
    CHECK(step_index(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/shared") <
          step_index(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shared/library"));
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/platform") == NULL);
    naula_layout_plan_release(&plan);
}

static void links_at_the_org_top_without_a_category(void) {
    scenario world;
    start_world(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT "/docs", ROOT "/repos/aaaaaaaaaaaa"));
    CHECK(links_to(&plan, ROOT SPISOR "/docs", ROOT SPISOR "/repos/bbbbbbbbbbbb"));
    naula_layout_plan_release(&plan);
}

static char *one_topic[] = {"shared"};
static char *two_topics[] = {"shared", "platform"};

static void a_project_topic_places_nothing(void) {
    scenario world;
    start_world(&world);
    set_topics(add_repo(&world, repo_at(hex_of('1'), "both", "spisor", NULL)), two_topics, 2);
    set_topics(add_repo(&world, repo_at(hex_of('2'), "single", "spisor", NULL)), one_topic, 1);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT SPISOR "/both", ROOT SPISOR "/repos/111111111111"));
    CHECK(links_to(&plan, ROOT SPISOR "/single", ROOT SPISOR "/repos/222222222222"));
    naula_layout_plan_release(&plan);
}

static void a_category_may_be_several_folders_deep(void) {
    scenario world;
    start_world(&world);
    add_categorized(&world, repo_at(hex_of('1'), "sodium", "spisor", NULL), "minecraft/mods");
    add_categorized(&world, repo_at(hex_of('2'), "launcher", "spisor", NULL), "minecraft");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT SPISOR "/minecraft/mods/sodium", ROOT SPISOR "/repos/111111111111"));
    CHECK(links_to(&plan, ROOT SPISOR "/minecraft/launcher", ROOT SPISOR "/repos/222222222222"));
    size_t outer = step_index(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/minecraft");
    size_t inner = step_index(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/minecraft/mods");
    CHECK(outer != (size_t)-1 && inner != (size_t)-1 && outer < inner);
    CHECK(find_report(&plan, "category-invalid", NULL) == NULL);
    naula_layout_plan_release(&plan);
}

static int is_linked(const naula_layout_plan *plan, const char *checkout) {
    for (size_t index = 0; index < plan->step_count; index++) {
        if (plan->steps[index].kind == NAULA_MAKE_LINK && strcmp(plan->steps[index].target, checkout) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Plans the world with one more repo in `category`, and wants that repo alone left out, `other` named beside it. */
static void expect_category_refused(const char *category, const char *other) {
    scenario world;
    start_world(&world);
    add_categorized(&world, repo_at(hex_of('1'), "added", "spisor", NULL), category);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    const naula_layout_step *report = find_report(&plan, "category-invalid", ROOT SPISOR "/repos/111111111111");
    if (report == NULL || is_linked(&plan, ROOT SPISOR "/repos/111111111111")) {
        fprintf(stderr, "  the category \"%s\" was not refused\n", category);
        check_failures++;
    } else if (other != NULL) {
        CHECK(report->target != NULL && check_text(report->target, other, category));
    }
    CHECK(links_to(&plan, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee"));
    CHECK(links_to(&plan, ROOT SPISOR "/docs", ROOT SPISOR "/repos/bbbbbbbbbbbb"));
    naula_layout_plan_release(&plan);
}

static void a_category_that_is_no_folder_leaves_its_repo_alone_out(void) {
    static const char *const categories[] = {
        "",         "/",       "a//b",    "a/",        "/a",       "..",        "a/..",            "a/./b",
        ".hidden",  "a/.git",  "repos",   "a/repos",   "Archive",  "a/archive", "claude.md",       "a/CLAUDE.local.md",
        "con",      "a/nul.x", "a\\b",    "C:",        "trailing.", "a/b ",     "T:/elsewhere",    "a\nb",
        "repo.json", "a/Repo.json"};
    for (size_t index = 0; index < sizeof categories / sizeof categories[0]; index++) {
        expect_category_refused(categories[index], NULL);
    }
}

/** `count` segments of `length` letters each, joined by `/`. */
static void write_segments(char *out, size_t count, size_t length) {
    for (size_t index = 0; index < count; index++) {
        memset(out, 'a', length);
        out[length] = index + 1 == count ? '\0' : '/';
        out += length + 1;
    }
}

static void a_category_too_long_for_a_disk_leaves_its_repo_alone_out(void) {
    char category[2048];
    write_segments(category, 1, 256);
    expect_category_refused(category, NULL);
    write_segments(category, 2, 256);
    expect_category_refused(category, NULL);
    write_segments(category, 10, 120);
    expect_category_refused(category, NULL);

    scenario world;
    start_world(&world);
    write_segments(category, 1, 255);
    add_categorized(&world, repo_at(hex_of('1'), "added", "spisor", NULL), category);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "category-invalid", NULL) == NULL);
    CHECK(is_linked(&plan, ROOT SPISOR "/repos/111111111111"));
    naula_layout_plan_release(&plan);
}

static void a_category_never_takes_the_folder_of_an_org(void) {
    expect_category_refused("forebay", ROOT SPISOR "/forebay");
    expect_category_refused("Forebay/inner", ROOT SPISOR "/forebay");
    scenario world;
    start_world(&world);
    world.repos[1].category = "spisor/tools";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "category-invalid", ROOT "/repos/dddddddddddd") != NULL);
    CHECK(!is_linked(&plan, ROOT "/repos/dddddddddddd"));
    naula_layout_plan_release(&plan);
}

static void a_repo_keeps_its_link_where_the_category_of_another_goes(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "Shared", "spisor", NULL));
    add_categorized(&world, repo_at(hex_of('2'), "mods", "spisor", NULL), "minecraft");
    add_categorized(&world, repo_at(hex_of('3'), "sodium", "spisor", NULL), "minecraft/mods/client");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT SPISOR "/Shared", ROOT SPISOR "/repos/111111111111"));
    CHECK(links_to(&plan, ROOT SPISOR "/minecraft/mods", ROOT SPISOR "/repos/222222222222"));
    CHECK(!is_linked(&plan, ROOT SPISOR "/repos/eeeeeeeeeeee") && !is_linked(&plan, ROOT SPISOR "/repos/333333333333"));
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/shared") == NULL);
    const naula_layout_step *left_out = find_report(&plan, "category-invalid", ROOT SPISOR "/repos/eeeeeeeeeeee");
    CHECK(left_out != NULL && left_out->target != NULL &&
          check_text(left_out->target, ROOT SPISOR "/repos/111111111111", "the repo whose link is there"));
    CHECK(left_out != NULL && strstr(left_out->content, "\"shared\"") != NULL);
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/repos/333333333333") != NULL);
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/repos/111111111111") == NULL);
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/repos/222222222222") == NULL);
    CHECK(find_report(&plan, "name-collides", NULL) == NULL);
    naula_layout_plan_release(&plan);
}

/** apps holds a link already, so the new repo of that name gives way. */
static void expect_newcomer_left_out(const char *newcomer_path, const char *reported_at) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "Apps", "spisor", newcomer_path));
    add_categorized(&world, repo_at(hex_of('2'), "first", "spisor", ROOT SPISOR "/repos/222222222222"), "apps");
    add_categorized(&world, repo_at(hex_of('3'), "second", "spisor", NULL), "apps/deep");
    add_link(&world, ROOT SPISOR "/apps/first", ROOT SPISOR "/repos/222222222222");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_REMOVE_LINK) == 0 && !is_linked(&plan, ROOT SPISOR "/repos/111111111111"));
    CHECK(links_to(&plan, ROOT SPISOR "/apps/deep/second", ROOT SPISOR "/repos/333333333333"));
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/repos/222222222222") == NULL);
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/repos/333333333333") == NULL);
    const naula_layout_step *left_out = find_report(&plan, "category-invalid", reported_at);
    CHECK(left_out != NULL && left_out->target != NULL &&
          check_text(left_out->target, ROOT SPISOR "/Apps", "the folder that holds links"));
    CHECK(left_out != NULL && strstr(left_out->content, "Apps gets no link: " ROOT SPISOR "/Apps is a folder") != NULL &&
          strstr(left_out->content, "a rule") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_new_repo_named_like_a_folder_of_links_is_left_out_alone(void) {
    expect_newcomer_left_out(NULL, ROOT SPISOR "/repos/111111111111");
    expect_newcomer_left_out(ROOT SPISOR "/mine/apps", ROOT SPISOR "/mine/apps");
}

/** Plans a repo and another whose category has its name, with `link` the one link there is, NULL for none. */
static void expect_named_folder_left_out(const char *link, const char *target) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "apps", "spisor", ROOT SPISOR "/repos/111111111111"));
    add_categorized(&world, repo_at(hex_of('2'), "first", "spisor", ROOT SPISOR "/repos/222222222222"), "apps");
    if (link != NULL) {
        add_link(&world, link, target);
    }
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT SPISOR "/apps", ROOT SPISOR "/repos/111111111111"));
    CHECK(!is_linked(&plan, ROOT SPISOR "/repos/222222222222"));
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/repos/222222222222") != NULL);
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/repos/111111111111") == NULL);
    naula_layout_plan_release(&plan);
}

static void a_link_there_first_leaves_out_the_repo_whose_category_goes_through_it(void) {
    expect_named_folder_left_out(ROOT SPISOR "/apps", ROOT SPISOR "/repos/111111111111");
}

static void a_category_named_like_a_repo_is_left_out_where_neither_is_there_yet(void) {
    expect_named_folder_left_out(NULL, NULL);
    expect_named_folder_left_out(ROOT SPISOR "/apps/gone", ROOT SPISOR "/repos/999999999999");
}

/** Neither a bad category nor one another repo's link stands in moves a clone to where nothing would lead to it. */
static void a_clone_its_category_leaves_out_stays_where_it_is(void) {
    scenario world;
    start_world(&world);
    add_categorized(&world, repo_at(hex_of('1'), "added", "spisor", ROOT SPISOR "/apps/added"), "../out");
    add_repo(&world, repo_at(hex_of('2'), "taken", "spisor", NULL));
    add_categorized(&world, repo_at(hex_of('3'), "below", "spisor", ROOT SPISOR "/apps/below"), "taken");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    CHECK(!is_linked(&plan, ROOT SPISOR "/repos/111111111111") && !is_linked(&plan, ROOT SPISOR "/repos/333333333333"));
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/apps/added") != NULL);
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/apps/below") != NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/taken", ROOT SPISOR "/repos/222222222222"));
    naula_layout_plan_release(&plan);
}

static void a_repo_whose_new_place_is_taken_keeps_its_old_link(void) {
    scenario world;
    start_world(&world);
    add_categorized(&world, repo_at(hex_of('1'), "added", "spisor", ROOT SPISOR "/repos/111111111111"), "apps");
    add_link(&world, ROOT SPISOR "/old/added", ROOT SPISOR "/repos/111111111111");
    add_foreign_link(&world, ROOT SPISOR "/apps", "T:/elsewhere");
    add_repo(&world, repo_at(hex_of('2'), "same", "spisor", ROOT SPISOR "/repos/222222222222"));
    add_repo(&world, repo_at(hex_of('3'), "same", "spisor", ROOT SPISOR "/repos/333333333333"));
    add_link(&world, ROOT SPISOR "/before", ROOT SPISOR "/repos/222222222222");
    add_link(&world, ROOT SPISOR "/same", ROOT SPISOR "/repos/333333333333");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/apps/added") != NULL);
    CHECK(find_report(&plan, "name-collides", ROOT SPISOR "/repos/222222222222") != NULL);
    CHECK(count_kind(&plan, NAULA_REMOVE_LINK) == 0 && count_kind(&plan, NAULA_REMOVE_FOLDER) == 0);
    naula_layout_plan_release(&plan);
}

static void a_repo_left_out_keeps_the_link_it_has(void) {
    scenario world;
    start_world(&world);
    add_categorized(&world, repo_at(hex_of('1'), "added", "spisor", ROOT SPISOR "/repos/111111111111"), "a/../b");
    add_categorized(&world, repo_at(hex_of('2'), "below", "spisor", ROOT SPISOR "/repos/222222222222"), "first");
    add_repo(&world, repo_at(hex_of('3'), "first", "spisor", NULL));
    add_link(&world, ROOT SPISOR "/apps/deep/added", ROOT SPISOR "/repos/111111111111");
    add_link(&world, ROOT SPISOR "/apps/deep/gone", ROOT SPISOR "/repos/999999999999");
    add_link(&world, ROOT SPISOR "/apps/below", ROOT SPISOR "/repos/222222222222");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "category-invalid", ROOT SPISOR "/repos/111111111111") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/apps/deep/added") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/apps/below") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/apps/deep/gone") != NULL);
    CHECK(count_kind(&plan, NAULA_REMOVE_FOLDER) == 0);
    naula_layout_plan_release(&plan);
}

static void a_repo_left_out_loses_a_link_that_is_in_the_way(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "shared", "spisor", ROOT SPISOR "/repos/111111111111"));
    add_categorized(&world, repo_at(hex_of('2'), "second", "spisor", ROOT SPISOR "/repos/222222222222"), "..");
    add_repo(&world, repo_at(hex_of('3'), "taken", "spisor", ROOT SPISOR "/repos/333333333333"));
    add_link(&world, ROOT SPISOR "/shared/second", ROOT SPISOR "/repos/222222222222");
    add_link(&world, ROOT SPISOR "/taken", ROOT SPISOR "/repos/222222222222");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/second") != NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/shared", ROOT SPISOR "/repos/111111111111"));
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/taken") != NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/taken", ROOT SPISOR "/repos/333333333333"));
    naula_layout_plan_release(&plan);
}

static void an_emptied_folder_goes_with_its_last_link(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "apps", "spisor", ROOT SPISOR "/repos/111111111111"));
    add_link(&world, ROOT SPISOR "/apps/web/library", ROOT SPISOR "/repos/eeeeeeeeeeee");
    add_link(&world, ROOT SPISOR "/shared/old/library", ROOT SPISOR "/repos/eeeeeeeeeeee");
    add_link(&world, ROOT SPISOR "/top", ROOT SPISOR "/repos/bbbbbbbbbbbb");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    size_t link = step_index(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/apps/web/library");
    size_t inner = step_index(&plan, NAULA_REMOVE_FOLDER, ROOT SPISOR "/apps/web");
    size_t outer = step_index(&plan, NAULA_REMOVE_FOLDER, ROOT SPISOR "/apps");
    CHECK(link < inner && inner < outer && outer != (size_t)-1);
    CHECK(outer < step_index(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/apps"));
    CHECK(find_step(&plan, NAULA_REMOVE_FOLDER, ROOT SPISOR "/shared/old") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_FOLDER, ROOT SPISOR "/shared") == NULL);
    CHECK(count_kind(&plan, NAULA_REMOVE_FOLDER) == 3);
    naula_layout_plan_release(&plan);
}

static void a_repo_not_downloaded_is_neither_made_nor_removed(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "large", "spisor", NULL))->not_downloaded = 1;
    add_repo(&world, repo_at(hex_of('2'), "here", "spisor", ROOT "/old/here"))->not_downloaded = 1;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    for (size_t index = 0; index < plan.step_count; index++) {
        CHECK(plan.steps[index].path == NULL || strstr(plan.steps[index].path, "111111111111") == NULL);
        CHECK(plan.steps[index].path == NULL || strstr(plan.steps[index].path, "large") == NULL);
    }
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/here") != NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/here", ROOT SPISOR "/repos/222222222222"));
    naula_layout_plan_release(&plan);
}

static void tells_the_org_a_repo_is_laid_out_in(void) {
    scenario world;
    start_world(&world);
    world.repos[4].member_of = &spisor_docs_reference;
    add_repo(&world, repo_at(hex_of('1'), "stranger", "nobody", NULL));
    add_repo(&world, repo_at(hex_of('2'), "left", "spisor", NULL))->left_code = "homes-unsettled";
    layout_holding holdings[MAX_REPOS];
    naula_layout_input input = input_of(&world);
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    CHECK(layout_holdings_of(&input, holdings, &refusal) == NAULA_OK);
    CHECK(holdings[0].org == &world.top && holdings[0].serves_the_org);
    CHECK(holdings[1].org == &world.top && !holdings[1].serves_the_org);
    CHECK(holdings[2].org == &world.orgs[0] && holdings[2].serves_the_org);
    CHECK(holdings[3].org == &world.orgs[0] && !holdings[3].serves_the_org);
    CHECK(holdings[4].org == &forebay_suborg && !holdings[4].serves_the_org);
    CHECK(holdings[7].org == NULL && !holdings[7].serves_the_org);
    CHECK(holdings[8].org == NULL && holdings[8].folder == NULL);
    check_text(holdings[1].folder, ROOT, "the folder of the top org");
    check_text(holdings[3].folder, ROOT SPISOR, "the folder of an org");
    check_text(holdings[4].folder, ROOT FOREBAY, "the folder of a nested org");
    for (size_t index = 0; index < world.repo_count; index++) {
        naula_memory_release(holdings[index].folder);
    }
}

static void refuses_a_name_colliding_with_repos(void) {
    const char *names[] = {"repos", "archive", "CLAUDE.md", "Repos", "forebay", ".claude"};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        scenario world;
        start_world(&world);
        add_repo(&world, repo_at(hex_of('1'), names[index], "spisor", NULL));
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        if (find_report(&plan, "name-collides", ROOT SPISOR "/repos/111111111111") == NULL) {
            fprintf(stderr, "  %s was not refused\n", names[index]);
            check_failures++;
        }
        for (size_t step = 0; step < plan.step_count; step++) {
            CHECK(!(plan.steps[step].kind == NAULA_MAKE_LINK &&
                    strcmp(plan.steps[step].target, ROOT SPISOR "/repos/111111111111") == 0));
        }
        naula_layout_plan_release(&plan);
    }
}

static void refuses_an_org_folder_colliding_with_repos(void) {
    const char *names[] = {"repos", "Archive", "CLAUDE.md"};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        scenario world;
        start_world(&world);
        forebay_suborg.name = (char *)names[index];
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
        CHECK(check_text(refusal.code, "name-collides", names[index]));
        CHECK(plan.step_count == 0 && plan.steps == NULL);
        forebay_suborg.name = "forebay";
    }
}

static void refuses_an_unsafe_org_name_or_rules_path(void) {
    const char *names[] = {"..", "con", "nul.txt", ".git", "a/b", "trailing.", ""};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        scenario world;
        start_world(&world);
        world.orgs[1].name = (char *)names[index];
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
        CHECK(check_text(refusal.code, "name-invalid", names[index]));
    }
    scenario world;
    start_world(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    world.orgs[1].rules = "../outside/RULES.md";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "name-invalid", "rules ../outside"));
}

static void a_hostile_repo_name_is_never_a_path(void) {
    const char *names[] = {"..", "../escape", "con", "aux.json", ".git", ".GIT", "x\\y", "dot.", ""};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        scenario world;
        start_world(&world);
        add_repo(&world, repo_at(hex_of('1'), names[index], "spisor", NULL));
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        if (find_report(&plan, "name-invalid", ROOT SPISOR "/repos/111111111111") == NULL) {
            fprintf(stderr, "  %s was not refused\n", names[index]);
            check_failures++;
        }
        for (size_t step = 0; step < plan.step_count; step++) {
            CHECK(!(plan.steps[step].kind == NAULA_MAKE_LINK &&
                    strcmp(plan.steps[step].target, ROOT SPISOR "/repos/111111111111") == 0));
        }
        naula_layout_plan_release(&plan);
    }
}

static void names_differing_only_in_case_collide(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "Docs", "spisor", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "name-collides", ROOT SPISOR "/repos/111111111111") != NULL);
    CHECK(find_report(&plan, "name-collides", ROOT SPISOR "/repos/bbbbbbbbbbbb") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/docs") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/Docs") == NULL);
    naula_layout_plan_release(&plan);
}

static naula_home shared_account[] = {{sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "Spisor", NULL, NULL}};

static void refuses_an_account_held_by_two_orgs(void) {
    scenario world;
    start_world(&world);
    world.orgs[2].accounts = shared_account;
    world.repos[6].homes[0].account = "Spisor";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "account-held-twice", "account"));
    CHECK(strstr(refusal.detail, "spisor") != NULL && strstr(refusal.detail, "pinaxis") != NULL);
    CHECK(plan.step_count == 0);
}

static naula_org_declaration cycle_entries[2];

static void refuses_a_parent_cycle(void) {
    scenario world;
    start_world(&world);
    world.orgs[0].parent = &weivel_records_reference;
    world.orgs[1].parent = &spisor_docs_reference;
    cycle_entries[0] = forebay_suborg;
    cycle_entries[1] = declaration("weivel", NULL, weivel_accounts, NULL);
    world.orgs[0].suborgs = cycle_entries;
    world.orgs[0].suborg_count = 2;
    naula_org_declaration spisor_entry = declaration("spisor", NULL, spisor_accounts, NULL);
    world.orgs[1].suborgs = &spisor_entry;
    world.orgs[1].suborg_count = 1;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "parent-cycle", "cycle"));
    CHECK(strstr(refusal.detail, "spisor") != NULL && strstr(refusal.detail, "weivel") != NULL);
    start_world(&world);
    world.orgs[0].parent = &weivel_records_reference;
    world.orgs[1].parent = &spisor_docs_reference;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "parent-not-listing", ROOT "/spisor") != NULL);
    CHECK(find_report(&plan, "parent-not-listing", ROOT "/weivel") != NULL);
    naula_layout_plan_release(&plan);
    start_world(&world);
    world.orgs[0].parent = &spisor_docs_reference;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "parent-cycle", "own parent"));
}

static naula_home other_accounts[] = {{sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "other", NULL, NULL}};

/** A repo with homes in `first` and `second`, built by value with its two homes kept for the plan. */
static naula_layout_repo *add_two_home_repo(scenario *world, char digit, const char *name, const char *first,
                                            const char *second, const char *current_path) {
    naula_layout_repo *repo = add_repo(world, repo_at(hex_of(digit), name, first, current_path));
    naula_home *homes = &home_pool[home_pool_used];
    home_pool_used += 2;
    homes[0] = *repo->homes;
    homes[1] = *repo->homes;
    homes[1].account = (char *)second;
    repo->homes = homes;
    repo->home_count = 2;
    return repo;
}

/**
 * Homes in two sub-orgs of one parent belong to that parent; homes in orgs that share no tree (one laid out alone,
 * with no parent) give no place and are reported `homes-in-two-orgs`.
 */
static void layout_gives_no_link_to_homes_in_two_unrelated_orgs(void) {
    scenario world;
    start_world(&world);
    world.orgs[3] = declaration("other", NULL, other_accounts, "RULES.md");
    world.org_repositories[3] = git_id(hex_of('8'));
    world.org_count = 4;
    add_repo(&world, repo_at(hex_of('8'), "docs", "other", NULL));
    add_two_home_repo(&world, '1', "split", "spisor", "other", ROOT "/old/split");
    add_two_home_repo(&world, '2', "shared", "spisor", "weivel", NULL);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "homes-in-two-orgs", ROOT "/old/split") != NULL);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/split") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/split") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/other/split") == NULL);
    CHECK(links_to(&plan, ROOT "/shared", ROOT "/repos/222222222222"));
    naula_layout_plan_release(&plan);
}

static void plan_refuses_two_repos_with_one_id(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('e'), "shelf-data", "spisor", ROOT "/old/shelf-data"));
    world.repos[3].current_path = ROOT "/old/library";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    const naula_layout_step *first = find_report(&plan, "id-collision", ROOT "/old/library");
    const naula_layout_step *second = find_report(&plan, "id-collision", ROOT "/old/shelf-data");
    CHECK(first != NULL && second != NULL);
    if (first != NULL && second != NULL) {
        CHECK(check_text(first->target, ROOT "/old/shelf-data", "first names the second"));
        CHECK(strstr(first->content, "shelf-data") != NULL && strstr(first->content, "library") != NULL);
        CHECK(strstr(first->content, "naula adopt --fork-id") != NULL);
        CHECK(strstr(second->content, "naula adopt --fork-id") != NULL);
    }
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shared/library") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shelf-data") == NULL);
    naula_layout_plan_release(&plan);
}

/** A link naula recorded to the checkout two repos of one id share stays: the plan cannot say whose it is. */
static void plan_keeps_the_recorded_link_of_two_repos_with_one_id(void) {
    scenario world;
    start_world(&world);
    world.repos[3].current_path = ROOT SPISOR "/repos/eeeeeeeeeeee";
    add_repo(&world, repo_at(hex_of('e'), "library", "weivel", NULL));
    add_link_made(&world, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee", 1);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "id-collision", ROOT SPISOR "/repos/eeeeeeeeeeee") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/library") == NULL);
    CHECK(count_kind(&plan, NAULA_REMOVE_LINK) == 0);
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    naula_layout_plan_release(&plan);
}

static void plan_refuses_a_twelve_hex_collision_naming_both(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at("0123456789ab0000000000000000000000000000", "first", "spisor", NULL));
    add_repo(&world, repo_at("0123456789abffffffffffffffffffffffffffffffffffffffffffffffffffff", "second", "weivel",
                             ROOT "/old/second"));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    const naula_layout_step *first = find_report(&plan, "twelve-hex-collision", ROOT SPISOR "/repos/0123456789ab");
    const naula_layout_step *second = find_report(&plan, "twelve-hex-collision", ROOT "/old/second");
    CHECK(first != NULL && second != NULL);
    if (first != NULL) {
        CHECK(strstr(first->content, "first") != NULL && strstr(first->content, "second") != NULL);
    }
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/second") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/first") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT WEIVEL "/second") == NULL);
    naula_layout_plan_release(&plan);
}

static naula_home codeberg_spisor[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "forgejo", "codeberg.org", "spisor", NULL, NULL}};

static void a_mirror_account_never_decides_the_org(void) {
    scenario world;
    start_world(&world);
    world.orgs[2].accounts = codeberg_spisor;
    world.repos[6].homes[0].provider = "forgejo";
    world.repos[6].homes[0].host = "codeberg.org";
    world.repos[6].homes[0].account = "spisor";
    naula_layout_repo *mirrored = add_repo(&world, repo_at(hex_of('1'), "mirrored", "spisor", NULL));
    naula_layout_repo *on_codeberg = add_repo(&world, repo_at(hex_of('2'), "on-codeberg", "spisor", NULL));
    on_codeberg->homes[0].provider = "forgejo";
    on_codeberg->homes[0].host = "Codeberg.org";
    naula_layout_repo *elsewhere = add_repo(&world, repo_at(hex_of('3'), "elsewhere", "spisor", ROOT "/old/elsewhere"));
    elsewhere->homes[0].provider = "forgejo";
    elsewhere->homes[0].host = "git.example.org";
    (void)mirrored;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT SPISOR "/mirrored", ROOT SPISOR "/repos/111111111111"));
    CHECK(links_to(&plan, ROOT PINAXIS "/on-codeberg", ROOT PINAXIS "/repos/222222222222"));
    CHECK(find_report(&plan, "not-held", ROOT "/old/elsewhere") != NULL);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/elsewhere") == NULL);
    naula_layout_plan_release(&plan);
}

static void plan_lays_an_archived_clone_out_below_archive(void) {
    scenario world;
    start_world(&world);
    naula_layout_repo *old = add_repo(&world, repo_at(hex_of('1'), "backend", "spisor", ROOT "/old/backend"));
    old->archived = 1;
    naula_layout_repo *never_cloned = add_repo(&world, repo_at(hex_of('2'), "argocd", "spisor", NULL));
    never_cloned->archived = 1;
    add_categorized(&world, repo_at(hex_of('3'), "kendo", "spisor", ROOT SPISOR "/repos/333333333333"), shared_category)
        ->archived = 1;
    add_link(&world, ROOT SPISOR "/kendo", ROOT SPISOR "/repos/333333333333");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    const naula_layout_step *move = find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/backend");
    CHECK(move != NULL && strcmp(move->target, ROOT SPISOR "/repos/111111111111") == 0);
    CHECK(links_to(&plan, ROOT SPISOR "/archive/backend", ROOT SPISOR "/repos/111111111111"));
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/archive") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/backend") == NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/archive/argocd", ROOT SPISOR "/repos/222222222222"));
    CHECK(links_to(&plan, ROOT SPISOR "/archive/kendo", ROOT SPISOR "/repos/333333333333"));
    const naula_layout_step *old_link = find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/kendo");
    CHECK(old_link != NULL && strcmp(old_link->target, ROOT SPISOR "/repos/333333333333") == 0);
    naula_layout_plan_release(&plan);
}

static void never_moves_a_clone_holding_another_checkout(void) {
    scenario world;
    start_world(&world);
    naula_layout_repo *old = add_repo(&world, repo_at(hex_of('1'), "kendo", "spisor", ROOT "/store/kendo"));
    old->archived = 1;
    add_repo(&world, repo_at(hex_of('2'), "inner", "nobody", ROOT "/store/kendo/inner"));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/store/kendo") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/store/kendo") != NULL);
    CHECK(find_report(&plan, "not-held", ROOT "/store/kendo/inner") != NULL);
    naula_layout_plan_release(&plan);
}

static void places_an_unadopted_repo_from_its_host_with_a_note(void) {
    scenario world;
    start_world(&world);
    naula_layout_repo *fork = add_repo(&world, repo_at(hex_of('1'), "SensibleFork", "spisor", NULL));
    fork->category = shared_category;
    fork->adopted = 0;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT SPISOR "/shared/SensibleFork", ROOT SPISOR "/repos/111111111111"));
    CHECK(find_report(&plan, "unadopted", ROOT SPISOR "/repos/111111111111") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_first_shape_repo_reads_as_adopted(void) {
    scenario world;
    start_world(&world);
    for (size_t index = 0; index < world.repo_count; index++) {
        world.repos[index].size = (uint32_t)(offsetof(naula_layout_repo, current_path) + sizeof(char *));
        world.repos[index].adopted = 0;
    }
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "unadopted", NULL) == NULL);
    naula_layout_plan_release(&plan);
    world.repos[0].size = 8;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "short repo"));
}

static void a_dropped_org_is_not_laid_out(void) {
    scenario world;
    start_world(&world);
    world.dropped[0] = "Weivel";
    world.dropped[1] = "forebay";
    world.dropped_count = 2;
    world.repos[5].current_path = ROOT "/old/records";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    for (size_t index = 0; index < plan.step_count; index++) {
        const naula_layout_step *step = &plan.steps[index];
        if (step->kind != NAULA_REPORT) {
            CHECK(strstr(step->path, "weivel") == NULL && strstr(step->path, "forebay") == NULL);
        }
    }
    CHECK(find_report(&plan, "not-held", ROOT "/old/records") != NULL);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/records") == NULL);
    naula_layout_plan_release(&plan);
}

static naula_reference sensible_reference = {sizeof(naula_reference), "git:5555555555555555555555555555555555555555",
                                             NULL, NULL, 0};

static void an_extra_repo_is_kept_in_its_named_org(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('5'), "SensibleToolbox", "Slimefun-Addon-Community", NULL));
    add_repo(&world, repo_at(hex_of('6'), "stranger", "someone", "T:/elsewhere/stranger"));
    world.extra[0] = sensible_reference;
    world.extra_orgs[0] = "weivel";
    world.extra_count = 1;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT WEIVEL "/SensibleToolbox", ROOT WEIVEL "/repos/555555555555"));
    CHECK(find_report(&plan, "not-held", "T:/elsewhere/stranger") != NULL);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, "T:/elsewhere/stranger") == NULL);
    naula_layout_plan_release(&plan);
}

static void a_homeless_repo_is_kept_local_without_a_link(void) {
    scenario world;
    start_world(&world);
    naula_layout_repo *loose = add_repo(&world, repo_at(hex_of('1'), "scratch", "spisor", ROOT SPISOR "/scratch"));
    loose->home_count = 0;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    const naula_layout_step *move = find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT SPISOR "/scratch");
    CHECK(move != NULL && strcmp(move->target, ROOT SPISOR "/repos/local-scratch") == 0);
    for (size_t index = 0; index < plan.step_count; index++) {
        CHECK(!(plan.steps[index].kind == NAULA_MAKE_LINK && strstr(plan.steps[index].target, "local-") != NULL));
    }
    naula_layout_plan_release(&plan);
    loose->current_path = ROOT SPISOR "/repos/local-scratch";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    naula_layout_plan_release(&plan);
}

static void a_repo_left_as_it_is_is_never_taken_for_a_homeless_one(void) {
    scenario world;
    start_world(&world);
    naula_layout_repo *moved = add_repo(&world, repo_at(hex_of('1'), "moved", "spisor", ROOT SPISOR "/repos/111111111111"));
    moved->home_count = 0;
    moved->left_code = "repo-unsettled";
    moved->left_why = "its number answers another account";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT SPISOR "/repos/111111111111") == NULL);
    const naula_layout_step *report = find_report(&plan, "repo-unsettled", ROOT SPISOR "/repos/111111111111");
    CHECK(report != NULL && strstr(report->content, "its number answers another account") != NULL);
    CHECK(find_report(&plan, "not-held", ROOT SPISOR "/repos/111111111111") == NULL);
    naula_layout_plan_release(&plan);

    moved->size = (uint32_t)offsetof(naula_layout_repo, left_code);
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT SPISOR "/repos/111111111111") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_homeless_repo_outside_the_root_is_left_alone(void) {
    scenario world;
    start_world(&world);
    naula_layout_repo *loose = add_repo(&world, repo_at(hex_of('1'), "scratch", "spisor", "T:/elsewhere/scratch"));
    loose->home_count = 0;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, "T:/elsewhere/scratch") == NULL);
    CHECK(find_report(&plan, "not-held", "T:/elsewhere/scratch") != NULL);
    naula_layout_plan_release(&plan);
}

static void two_repos_claiming_one_checkout_are_left_alone(void) {
    scenario world;
    start_world(&world);
    world.repos[3].current_path = ROOT SPISOR "/repos/eeeeeeeeeeee";
    add_repo(&world, repo_at(hex_of('1'), "impostor", "spisor", ROOT SPISOR "/repos/eeeeeeeeeeee"));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT SPISOR "/repos/eeeeeeeeeeee") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/repos/eeeeeeeeeeee") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/impostor") == NULL);
    naula_layout_plan_release(&plan);
}

static void moves_a_checkout_out_of_its_link_path_before_linking(void) {
    scenario world;
    start_world(&world);
    world.repos[0].current_path = ROOT "/docs";
    world.repos[2].current_path = ROOT SPISOR "/docs";
    world.repos[3].current_path = ROOT SPISOR "/shared/library";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    size_t top_move = step_index(&plan, NAULA_MOVE_CHECKOUT, ROOT "/docs");
    size_t top_link = step_index(&plan, NAULA_MAKE_LINK, ROOT "/docs");
    size_t docs_move = step_index(&plan, NAULA_MOVE_CHECKOUT, ROOT SPISOR "/docs");
    size_t docs_link = step_index(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/docs");
    size_t library_move = step_index(&plan, NAULA_MOVE_CHECKOUT, ROOT SPISOR "/shared/library");
    size_t library_link = step_index(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shared/library");
    size_t project_folder = step_index(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/shared");
    size_t repos_folder = step_index(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/repos");
    CHECK(top_move != (size_t)-1 && top_link != (size_t)-1 && top_move < top_link);
    CHECK(docs_move != (size_t)-1 && docs_link != (size_t)-1 && docs_move < docs_link);
    CHECK(library_move != (size_t)-1 && project_folder != (size_t)-1 && library_link != (size_t)-1);
    CHECK(library_move < project_folder && project_folder < library_link);
    CHECK(repos_folder < docs_move);
    naula_layout_plan_release(&plan);
}

static void swapped_checkouts_are_reported_not_moved(void) {
    scenario world;
    start_world(&world);
    world.repos[2].current_path = ROOT SPISOR "/repos/eeeeeeeeeeee";
    world.repos[3].current_path = ROOT SPISOR "/repos/bbbbbbbbbbbb";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/repos/eeeeeeeeeeee") != NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/repos/bbbbbbbbbbbb") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/docs") == NULL);
    naula_layout_plan_release(&plan);
}

static void a_checkout_moves_out_of_the_way_before_one_moves_in(void) {
    scenario world;
    start_world(&world);
    world.repos[2].current_path = ROOT SPISOR "/repos/eeeeeeeeeeee";
    world.repos[3].current_path = ROOT "/old/library";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    size_t out = step_index(&plan, NAULA_MOVE_CHECKOUT, ROOT SPISOR "/repos/eeeeeeeeeeee");
    size_t in = step_index(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/library");
    CHECK(out != (size_t)-1 && in != (size_t)-1 && out < in);
    naula_layout_plan_release(&plan);
}

static void refuses_a_checkout_holding_an_org_folder(void) {
    scenario world;
    start_world(&world);
    world.repos[3].current_path = ROOT SPISOR;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "path-occupied", "org folder"));
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "stray", "nobody", "T:/"));
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "path-occupied", "root"));
}

static int same_text(const char *left, const char *right) {
    return (left == NULL && right == NULL) || (left != NULL && right != NULL && strcmp(left, right) == 0);
}

static int same_step(const naula_layout_step *left, const naula_layout_step *right) {
    return left->kind == right->kind && same_text(left->path, right->path) && same_text(left->target, right->target) &&
           same_text(left->content, right->content) && strcmp(left->code, right->code) == 0;
}

static int plans_equal(const naula_layout_plan *left, const naula_layout_plan *right) {
    if (left->step_count != right->step_count) {
        return 0;
    }
    for (size_t index = 0; index < left->step_count; index++) {
        if (!same_step(&left->steps[index], &right->steps[index])) {
            return 0;
        }
    }
    return 1;
}

static void lay_out(scenario *world, const naula_layout_plan *plan) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        for (size_t repo = 0; repo < world->repo_count; repo++) {
            const char *current = world->repos[repo].current_path;
            if (current == NULL || strcmp(current, step->path) != 0) {
                continue;
            }
            if (step->kind == NAULA_MOVE_CHECKOUT) {
                world->repos[repo].current_path = step->target;
            }
        }
    }
}

static int is_compared(uint32_t kind) {
    return kind == NAULA_MOVE_CHECKOUT || kind == NAULA_WRITE_FILE || kind == NAULA_MAKE_LINK;
}

static int first_contains_each_compared_step(const naula_layout_plan *first, const naula_layout_plan *second) {
    int contained = 1;
    for (size_t index = 0; index < second->step_count; index++) {
        const naula_layout_step *step = &second->steps[index];
        if (!is_compared(step->kind)) {
            continue;
        }
        int found = 0;
        for (size_t other = 0; other < first->step_count && !found; other++) {
            found = same_step(step, &first->steps[other]);
        }
        if (!found) {
            fprintf(stderr, "  second plan adds or changes step %u at %s\n", step->kind, step->path);
            contained = 0;
        }
    }
    return contained;
}

static void plan_is_stable_for_unchanged_input(void) {
    scenario world;
    start_world(&world);
    world.repos[0].current_path = ROOT "/old/intisy-docs";
    add_link(&world, ROOT SPISOR "/shared/lib", ROOT SPISOR "/repos/eeeeeeeeeeee");
    world.repos[2].current_path = ROOT SPISOR "/docs";
    world.repos[3].current_path = ROOT SPISOR "/shared/library";
    naula_layout_repo *old = add_repo(&world, repo_at(hex_of('1'), "backend", "spisor", ROOT "/old/backend"));
    old->archived = 1;
    naula_layout_repo *gone = add_repo(&world, repo_at(hex_of('2'), "argocd", "spisor", ROOT "/old/argocd"));
    gone->archived = 1;
    naula_layout_plan first;
    naula_refusal refusal;
    CHECK(plan_world(&world, &first, &refusal) == NAULA_OK);
    CHECK(count_kind(&first, NAULA_MOVE_CHECKOUT) == 5);
    naula_layout_plan again;
    CHECK(plan_world(&world, &again, &refusal) == NAULA_OK);
    CHECK(plans_equal(&first, &again));
    naula_layout_plan_release(&again);

    CHECK(find_step(&first, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/lib") != NULL);
    lay_out(&world, &first);
    world.link_count = 0;
    for (size_t index = 0; index < first.step_count && world.link_count < 8; index++) {
        if (first.steps[index].kind == NAULA_MAKE_LINK) {
            add_link(&world, first.steps[index].path, first.steps[index].target);
        }
    }
    naula_layout_plan second;
    CHECK(plan_world(&world, &second, &refusal) == NAULA_OK);
    CHECK(count_kind(&second, NAULA_MOVE_CHECKOUT) == 0);
    for (size_t index = 0; index < second.step_count; index++) {
        const naula_layout_step *step = &second.steps[index];
        const naula_layout_step *made =
            step->kind == NAULA_REMOVE_LINK ? find_step(&second, NAULA_MAKE_LINK, step->path) : NULL;
        CHECK(made == NULL || strcmp(made->target, step->target) != 0);
        CHECK(!(step->kind == NAULA_REMOVE_LINK && strcmp(step->path, ROOT SPISOR "/shared/library") == 0));
    }
    CHECK(first_contains_each_compared_step(&first, &second));
    CHECK(count_kind(&second, NAULA_MAKE_LINK) == count_kind(&first, NAULA_MAKE_LINK));
    CHECK(count_kind(&second, NAULA_WRITE_FILE) == count_kind(&first, NAULA_WRITE_FILE));
    naula_layout_plan third;
    CHECK(plan_world(&world, &third, &refusal) == NAULA_OK);
    CHECK(plans_equal(&second, &third));
    naula_layout_plan_release(&third);
    naula_layout_plan_release(&second);
    naula_layout_plan_release(&first);
}

static void insert_first(scenario *world, naula_layout_repo repo) {
    memmove(&world->repos[1], &world->repos[0], world->repo_count * sizeof world->repos[0]);
    world->repos[0] = repo;
    world->repo_count++;
}

static void a_copy_of_a_declaring_repo_elsewhere_takes_no_account(void) {
    for (int first = 0; first < 2; first++) {
        scenario world;
        start_world(&world);
        world.repos[4].member_of = &spisor_docs_reference;
        naula_layout_repo copy = repo_at(hex_of('b'), "docs", "evil", NULL);
        if (first) {
            insert_first(&world, copy);
        } else {
            add_repo(&world, copy);
        }
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        CHECK(find_report(&plan, "account-not-owned", ROOT "/spisor") == NULL);
        CHECK(links_to(&plan, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee"));
        CHECK(links_to(&plan, ROOT FOREBAY "/host", ROOT FOREBAY "/repos/ffffffffffff"));
        naula_layout_plan_release(&plan);
    }
}

static void plan_does_not_depend_on_input_order_with_a_copy(void) {
    scenario before;
    start_world(&before);
    insert_first(&before, repo_at(hex_of('b'), "docs", "evil", NULL));
    scenario after;
    start_world(&after);
    add_repo(&after, repo_at(hex_of('b'), "docs", "evil", NULL));
    naula_layout_plan first;
    naula_layout_plan last;
    naula_refusal refusal;
    CHECK(plan_world(&before, &first, &refusal) == NAULA_OK);
    CHECK(plan_world(&after, &last, &refusal) == NAULA_OK);
    CHECK(plans_equal(&first, &last));
    naula_layout_plan_release(&first);
    naula_layout_plan_release(&last);
}

static naula_home only_stranger_account[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "stranger", NULL, NULL}};

static void a_stranger_named_like_a_listed_suborg_lands_at_the_root(void) {
    scenario world;
    start_world(&world);
    world.repos[4].member_of = &spisor_docs_reference;
    world.repos[4].current_path = ROOT FOREBAY "/repos/ffffffffffff";
    world.orgs[world.org_count] = declaration("forebay", &spisor_docs_reference, only_stranger_account, "RULES.md");
    world.org_repositories[world.org_count++] = git_id(hex_of('7'));
    add_repo(&world, repo_at(hex_of('7'), "records", "stranger", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "parent-not-listing", ROOT "/forebay") != NULL);
    CHECK(find_report(&plan, "suborg-declares-itself", NULL) == NULL);
    CHECK(writes(&plan, ROOT FOREBAY "/CLAUDE.md", "@" ROOT SPISOR "/docs/forebay/CLAUDE.md\n"));
    CHECK(links_to(&plan, ROOT FOREBAY "/host", ROOT FOREBAY "/repos/ffffffffffff"));
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT FOREBAY "/repos/ffffffffffff") == NULL);
    CHECK(links_to(&plan, ROOT "/orgs/777777777777/records", ROOT "/orgs/777777777777/repos/777777777777"));
    naula_layout_plan_release(&plan);
}

static void plan_does_not_depend_on_input_order(void) {
    scenario world;
    start_world(&world);
    naula_layout_plan forward;
    naula_refusal refusal;
    CHECK(plan_world(&world, &forward, &refusal) == NAULA_OK);
    for (size_t index = 0; index < world.repo_count / 2; index++) {
        naula_layout_repo swap = world.repos[index];
        world.repos[index] = world.repos[world.repo_count - 1 - index];
        world.repos[world.repo_count - 1 - index] = swap;
    }
    naula_layout_plan backward;
    CHECK(plan_world(&world, &backward, &refusal) == NAULA_OK);
    CHECK(plans_equal(&forward, &backward));
    naula_layout_plan_release(&forward);
    naula_layout_plan_release(&backward);
}


static naula_status plan_with_root(scenario *world, const char *root, naula_layout_plan *plan, naula_refusal *refusal) {
    memset(plan, 0, sizeof *plan);
    plan->size = sizeof *plan;
    memset(refusal, 0, sizeof *refusal);
    refusal->size = sizeof *refusal;
    naula_layout_input input = input_of(world);
    input.root = root;
    return naula_layout_plan_make(&input, plan, refusal);
}

static void refuses_an_unclean_root_or_current_path(void) {
    const char *roots[] = {"", "relative/root", "root", "T:root", "T:/root/../x", "T:/root/./x", "T:/root//x",
                           "T:/a:b", "/a/../b"};
    for (size_t index = 0; index < sizeof roots / sizeof roots[0]; index++) {
        scenario world;
        start_world(&world);
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_with_root(&world, roots[index], &plan, &refusal) == NAULA_REFUSED);
        CHECK(check_text(refusal.code, "layout-input-invalid", roots[index]));
    }
    const char *currents[] = {"relative/x", ROOT SPISOR "/repos/../../../Users", ROOT "/x/./y", ROOT "//x",
                              ROOT "/x:stream", ""};
    for (size_t index = 0; index < sizeof currents / sizeof currents[0]; index++) {
        scenario world;
        start_world(&world);
        add_repo(&world, repo_at(hex_of('1'), "stray", "nobody", currents[index]));
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
        CHECK(check_text(refusal.code, "layout-input-invalid", currents[index]));
    }
    scenario world;
    start_world(&world);
    add_link(&world, "relative/link", ROOT "/repos/aaaaaaaaaaaa");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "link path"));
    start_world(&world);
    add_link(&world, ROOT "/docs", ROOT "/repos/../../x");
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "link target"));
}

static void a_held_repo_outside_the_root_is_left_alone(void) {
    scenario world;
    start_world(&world);
    world.repos[1].current_path = "T:/old/naula";
    naula_layout_repo *old = add_repo(&world, repo_at(hex_of('1'), "backend", "spisor", "C:/Users/finn"));
    old->archived = 1;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, "T:/old/naula") == NULL);
    CHECK(find_report(&plan, "path-outside-root", "T:/old/naula") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/tools/naula") == NULL);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, "C:/Users/finn") == NULL);
    CHECK(find_report(&plan, "path-outside-root", "C:/Users/finn") != NULL);
    for (size_t index = 0; index < plan.step_count; index++) {
        const naula_layout_step *step = &plan.steps[index];
        if (step->kind == NAULA_MOVE_CHECKOUT || step->kind == NAULA_REMOVE_LINK) {
            CHECK(strncmp(step->path, ROOT "/", strlen(ROOT "/")) == 0);
        }
    }
    naula_layout_plan_release(&plan);
}

static void a_filesystem_root_is_refused_as_the_root(void) {
    const char *roots[] = {"/", "T:/", "T:\\", "T://"};
    for (size_t index = 0; index < sizeof roots / sizeof roots[0]; index++) {
        scenario world;
        start_world(&world);
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_with_root(&world, roots[index], &plan, &refusal) == NAULA_REFUSED);
        CHECK(check_text(refusal.code, "layout-input-invalid", roots[index]));
        CHECK(plan.step_count == 0);
    }
}

static void never_moves_a_clone_at_a_naula_made_path(void) {
    const char *moved_from[] = {ROOT SPISOR "/archive/x", ROOT SPISOR "/archive"};
    for (size_t index = 0; index < sizeof moved_from / sizeof moved_from[0]; index++) {
        scenario world;
        start_world(&world);
        add_repo(&world, repo_at(hex_of('1'), "mover", "spisor", moved_from[index]));
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        if (find_step(&plan, NAULA_MOVE_CHECKOUT, moved_from[index]) != NULL) {
            fprintf(stderr, "  the checkout at %s was moved\n", moved_from[index]);
            check_failures++;
        }
        CHECK(find_report(&plan, "path-occupied", moved_from[index]) != NULL);
        naula_layout_plan_release(&plan);
    }
}

static void a_clone_where_a_category_goes_moves_out_first(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "moved", "spisor", ROOT SPISOR "/shared"));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    size_t move = step_index(&plan, NAULA_MOVE_CHECKOUT, ROOT SPISOR "/shared");
    size_t folder = step_index(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/shared");
    CHECK(move != (size_t)-1 && folder != (size_t)-1 && move < folder);
    CHECK(links_to(&plan, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee"));
    CHECK(links_to(&plan, ROOT SPISOR "/moved", ROOT SPISOR "/repos/111111111111"));
    naula_layout_plan_release(&plan);
}

static void a_foreign_checkout_in_a_target_folder_blocks_the_repo(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('5'), "docs", "evil", ROOT "/repos/aaaaaaaaaaaa"));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/docs") == NULL);
    CHECK(find_step(&plan, NAULA_WRITE_FILE, ROOT "/CLAUDE.md") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/repos/aaaaaaaaaaaa") != NULL);
    naula_layout_plan_release(&plan);

    start_world(&world);
    add_repo(&world, repo_at(hex_of('5'), "inner", "evil", ROOT "/repos/dddddddddddd/inner"));
    world.repos[1].current_path = ROOT "/old/naula";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/naula") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/old/naula") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/tools/naula") == NULL);
    naula_layout_plan_release(&plan);
}

static void a_checkout_nested_in_another_is_left_alone(void) {
    scenario world;
    start_world(&world);
    world.repos[2].current_path = ROOT SPISOR "/repos/bbbbbbbbbbbb";
    world.repos[3].current_path = ROOT SPISOR "/repos/bbbbbbbbbbbb/siblings/library";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    CHECK(find_report(&plan, "nested-checkout", ROOT SPISOR "/repos/bbbbbbbbbbbb/siblings/library") != NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shared/library") == NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/docs", ROOT SPISOR "/repos/bbbbbbbbbbbb"));
    naula_layout_plan_release(&plan);

    start_world(&world);
    world.repos[3].current_path = ROOT "/old/library";
    world.repos[2].current_path = ROOT "/old/library/docs";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    CHECK(find_report(&plan, "nested-checkout", ROOT "/old/library/docs") != NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/old/library") != NULL);
    naula_layout_plan_release(&plan);
}

static void removes_the_link_left_by_a_rename(void) {
    scenario world;
    start_world(&world);
    add_link(&world, ROOT SPISOR "/shared/lib", ROOT SPISOR "/repos/eeeeeeeeeeee");
    add_link(&world, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    const naula_layout_step *removal = find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/lib");
    CHECK(removal != NULL && strcmp(removal->target, ROOT SPISOR "/repos/eeeeeeeeeeee") == 0);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/library") == NULL);
    CHECK(step_index(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/lib") <
          step_index(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shared/library"));
    naula_layout_plan_release(&plan);
}

static void removes_the_link_left_by_another_category(void) {
    scenario world;
    start_world(&world);
    add_link(&world, ROOT SPISOR "/platform/library", ROOT SPISOR "/repos/eeeeeeeeeeee");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/platform/library") != NULL);
    naula_layout_plan_release(&plan);
}

static void removes_the_links_of_a_dropped_org(void) {
    scenario world;
    start_world(&world);
    world.dropped[0] = "weivel";
    world.dropped_count = 1;
    add_link(&world, ROOT WEIVEL "/records", ROOT WEIVEL "/repos/cccccccccccc");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT WEIVEL "/records") != NULL);
    naula_layout_plan_release(&plan);
}

static void removes_the_links_of_a_renamed_org(void) {
    scenario world;
    start_world(&world);
    add_link(&world, ROOT "/oldspisor/docs", ROOT "/oldspisor/repos/bbbbbbbbbbbb");
    add_link(&world, ROOT "/oldspisor/forebay/host", ROOT "/oldspisor/forebay/repos/local-host");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/oldspisor/docs") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/oldspisor/forebay/host") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_checkout_reached_through_an_existing_link_is_left_alone(void) {
    scenario world;
    start_world(&world);
    world.repos[0].current_path = ROOT "/repos/aaaaaaaaaaaa";
    naula_layout_repo *old = add_repo(&world, repo_at(hex_of('1'), "backend", "spisor", ROOT "/oldlink/x"));
    old->archived = 1;
    add_link(&world, ROOT "/oldlink", ROOT "/repos/aaaaaaaaaaaa");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/oldlink/x") == NULL);
    CHECK(find_report(&plan, "under-existing-link", ROOT "/oldlink/x") != NULL);
    naula_layout_plan_release(&plan);

    start_world(&world);
    world.repos[0].current_path = ROOT "/repos/aaaaaaaaaaaa";
    world.repos[3].current_path = ROOT "/docs/nested";
    world.repos[2].current_path = ROOT "/docs";
    add_link(&world, ROOT "/docs", ROOT "/repos/aaaaaaaaaaaa");
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/docs/nested") == NULL);
    CHECK(find_report(&plan, "under-existing-link", ROOT "/docs/nested") != NULL);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/docs") == NULL);
    CHECK(find_report(&plan, "under-existing-link", ROOT "/docs") != NULL);
    naula_layout_plan_release(&plan);
}

static void removes_only_links_in_the_places_naula_links(void) {
    scenario world;
    start_world(&world);
    world.repos[0].current_path = ROOT "/repos/aaaaaaaaaaaa";
    add_foreign_link(&world, ROOT "/views/naula", ROOT "/repos/dddddddddddd");
    add_link(&world, ROOT "/repos/aaaaaaaaaaaa/siblings/naula", ROOT "/repos/dddddddddddd");
    add_link(&world, ROOT "/some/repos/x", ROOT "/some/repos/x2");
    add_link(&world, ROOT SPISOR "/shared/deep/lib", ROOT SPISOR "/repos/eeeeeeeeeeee");
    add_link(&world, ROOT SPISOR "/archive/old", ROOT SPISOR "/repos/111111111111");
    add_link(&world, ROOT "/tools/naula-old", ROOT "/repos/dddddddddddd");
    add_link(&world, ROOT "/elsewhere/repos/k/x", ROOT "/elsewhere/repos/k/repos/222222222222");
    add_link(&world, ROOT FOREBAY "/lib", ROOT SPISOR "/repos/eeeeeeeeeeee");
    add_link(&world, ROOT SPISOR "/shared/odd", ROOT SPISOR "/repos/not-a-checkout");
    add_link(&world, ROOT SPISOR "/shared/upper", ROOT SPISOR "/repos/EEEEEEEEEEEE");
    add_repo(&world, repo_at(hex_of('3'), "toolbox", "intisy", ROOT SPISOR "/platform"));
    add_link(&world, ROOT SPISOR "/platform/thing", ROOT SPISOR "/repos/999999999999");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/views/naula") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT FOREBAY "/lib") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/odd") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/upper") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/repos/aaaaaaaaaaaa/siblings/naula") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/some/repos/x") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/deep/lib") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/archive/old") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/tools/naula-old") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/elsewhere/repos/k/x") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/platform/thing") == NULL);
    naula_layout_plan_release(&plan);
}

static void removes_only_links_naula_recorded_making(void) {
    scenario world;
    start_world(&world);
    add_link(&world, ROOT "/views/naula", ROOT "/repos/dddddddddddd");
    add_foreign_link(&world, ROOT SPISOR "/old/library", ROOT SPISOR "/repos/eeeeeeeeeeee");
    add_foreign_link(&world, ROOT SPISOR "/docs-old", ROOT SPISOR "/repos/bbbbbbbbbbbb");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/views/naula") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/old/library") == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/docs-old") == NULL);
    naula_layout_plan_release(&plan);
}

static void a_foreign_link_where_naula_links_is_reported_and_left(void) {
    const char *targets[] = {ROOT SPISOR "/repos/eeeeeeeeeeee", "T:/somewhere/else"};
    for (size_t index = 0; index < 2; index++) {
        scenario world;
        start_world(&world);
        add_foreign_link(&world, ROOT SPISOR "/shared/library", targets[index]);
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shared/library") == NULL);
        CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/library") == NULL);
        CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/shared/library") != NULL);
        CHECK(links_to(&plan, ROOT SPISOR "/docs", ROOT SPISOR "/repos/bbbbbbbbbbbb"));
        naula_layout_plan_release(&plan);
    }
}

static void rules_never_load_through_a_foreign_link(void) {
    const char *targets[] = {ROOT SPISOR "/repos/bbbbbbbbbbbb", "T:/evil/rules"};
    for (size_t index = 0; index < 2; index++) {
        scenario world;
        start_world(&world);
        world.repos[2].current_path = ROOT SPISOR "/repos/bbbbbbbbbbbb";
        add_foreign_link(&world, ROOT SPISOR "/docs", targets[index]);
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        CHECK(writes(&plan, ROOT SPISOR "/CLAUDE.md", "@repos/bbbbbbbbbbbb/RULES.md\n"));
        CHECK(writes(&plan, ROOT FOREBAY "/CLAUDE.md", "@" ROOT SPISOR "/repos/bbbbbbbbbbbb/forebay/CLAUDE.md\n"));
        naula_layout_plan_release(&plan);

        world.repos[2].current_path = NULL;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        CHECK(find_step(&plan, NAULA_WRITE_FILE, ROOT SPISOR "/CLAUDE.md") == NULL);
        CHECK(find_report(&plan, "rules-repo-missing", ROOT "/spisor") != NULL);
        naula_layout_plan_release(&plan);
    }
}

static void leaves_links_naula_did_not_make(void) {
    scenario world;
    start_world(&world);
    add_link(&world, ROOT "/mine", "T:/somewhere/else");
    add_link(&world, ROOT "/tools/thing", ROOT "/notrepos/thing");
    add_link(&world, "T:/other/link", ROOT SPISOR "/repos/eeeeeeeeeeee");
    add_link(&world, ROOT "/r", ROOT "/repos");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_REMOVE_LINK) == 0);
    naula_layout_plan_release(&plan);
}

static void a_current_path_differing_only_in_case_is_in_place(void) {
    scenario world;
    start_world(&world);
    world.repos[2].current_path = "t:/ROOT/ORGS/bbbbbbbbbbbb/repos/BBBBBBBBBBBB";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    naula_layout_plan_release(&plan);
}

static void a_checkout_inside_its_own_target_is_left_alone(void) {
    scenario world;
    start_world(&world);
    world.repos[1].current_path = ROOT "/repos/dddddddddddd/x";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    CHECK(find_report(&plan, "path-occupied", ROOT "/repos/dddddddddddd/x") != NULL);
    naula_layout_plan_release(&plan);
}

static void an_extra_naming_an_unknown_or_ambiguous_org_is_reported(void) {
    const char *names[] = {"nosuch", "weivel"};
    for (size_t index = 0; index < 2; index++) {
        scenario world;
        start_world(&world);
        if (index == 1) {
            forebay_suborg.name = "weivel";
        }
        add_repo(&world, repo_at(hex_of('5'), "SensibleToolbox", "Slimefun-Addon-Community", ROOT "/old/stb"));
        world.extra[0] = sensible_reference;
        world.extra_orgs[0] = names[index];
        world.extra_count = 1;
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        CHECK(find_report(&plan, "org-unknown", ROOT "/old/stb") != NULL);
        CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/stb") == NULL);
        naula_layout_plan_release(&plan);
        forebay_suborg.name = "forebay";
    }
}

static void an_org_folder_always_takes_a_top_repos_link(void) {
    scenario world;
    start_world(&world);
    world.orgs[2].name = "docs";
    world.repos[0].current_path = ROOT "/repos/aaaaaaaaaaaa";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT PINAXIS "/repos") != NULL);
    CHECK(links_to(&plan, ROOT "/docs", ROOT PINAXIS));
    CHECK(find_report(&plan, "name-collides", ROOT "/repos/aaaaaaaaaaaa") != NULL);
    CHECK(find_report(&plan, "org-name-taken", NULL) == NULL);
    CHECK(writes(&plan, ROOT "/CLAUDE.md", "@repos/aaaaaaaaaaaa/RULES.md\n"));
    naula_layout_plan_release(&plan);

    world.repos[0].current_path = ROOT "/docs";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "path-occupied", "a checkout holding the org folder"));
}

static naula_reference fork_reference = {sizeof(naula_reference), "git:4444444444444444444444444444444444444444", NULL,
                                         NULL, 0};

static void a_repo_named_like_an_org_never_evicts_it(void) {
    scenario world;
    start_world(&world);
    world.repos[4].member_of = &spisor_docs_reference;
    world.repos[5].current_path = ROOT WEIVEL "/repos/cccccccccccc";
    add_link(&world, ROOT WEIVEL "/records", ROOT WEIVEL "/repos/cccccccccccc");
    add_repo(&world, repo_at(hex_of('2'), "weivel", "intisy", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "org-name-taken", NULL) == NULL);
    CHECK(find_report(&plan, "not-held", NULL) == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT WEIVEL "/records") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT WEIVEL) == NULL);
    CHECK(find_report(&plan, "name-collides", ROOT "/repos/222222222222") != NULL);
    CHECK(links_to(&plan, ROOT WEIVEL "/records", ROOT WEIVEL "/repos/cccccccccccc"));
    naula_layout_plan_release(&plan);
}

static void start_world_with_a_fork_named_spisor(scenario *world) {
    start_world(world);
    world->repos[4].member_of = &spisor_docs_reference;
    add_repo(world, repo_at(hex_of('4'), "spisor", "evil", NULL));
    world->extra[0] = fork_reference;
    world->extra_orgs[0] = NULL;
    world->extra_count = 1;
}

static void an_extra_fork_named_like_an_org_never_evicts_it(void) {
    scenario world;
    start_world_with_a_fork_named_spisor(&world);
    world.repos[2].current_path = ROOT SPISOR "/repos/bbbbbbbbbbbb";
    add_link(&world, ROOT SPISOR "/docs", ROOT SPISOR "/repos/bbbbbbbbbbbb");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "org-name-taken", NULL) == NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/docs") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR) == NULL);
    CHECK(find_report(&plan, "name-collides", ROOT "/repos/444444444444") != NULL);
    CHECK(links_to(&plan, ROOT FOREBAY "/host", ROOT FOREBAY "/repos/ffffffffffff"));
    naula_layout_plan_release(&plan);
}

static void a_fork_named_like_an_org_never_hands_its_account_to_another(void) {
    scenario world;
    start_world_with_a_fork_named_spisor(&world);
    world.orgs[1].accounts = weivel_and_spisor_accounts;
    world.orgs[1].account_count = 2;
    world.repos[3].member_of = &weivel_records_reference;
    world.repos[3].current_path = ROOT SPISOR "/repos/eeeeeeeeeeee";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "org-name-taken", NULL) == NULL);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT SPISOR "/repos/eeeeeeeeeeee") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT WEIVEL "/library") == NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee"));
    naula_layout_plan_release(&plan);
}

static void a_link_never_covers_a_checkout_that_stays(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('6'), "old", "intisy", NULL));
    add_repo(&world, repo_at(hex_of('5'), "x", "evil", ROOT "/old/x"));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/old") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/repos/666666666666") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_recorded_link_kept_over_a_checkout_still_blocks_folders_below_it(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('5'), "x", "evil", ROOT SPISOR "/shared/x"));
    add_link(&world, ROOT SPISOR "/shared", ROOT SPISOR "/repos/eeeeeeeeeeee");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/shared") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shared/library") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/shared/library") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_recorded_link_at_or_over_a_checkout_is_never_removed(void) {
    scenario world;
    start_world(&world);
    world.repos[0].current_path = ROOT "/docs";
    add_link(&world, ROOT "/docs", ROOT "/repos/aaaaaaaaaaaa");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/docs") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/docs") != NULL);
    naula_layout_plan_release(&plan);

    start_world(&world);
    add_repo(&world, repo_at(hex_of('5'), "x", "evil", ROOT SPISOR "/old/x"));
    add_link(&world, ROOT SPISOR "/old", ROOT SPISOR "/repos/eeeeeeeeeeee");
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/old") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/old") != NULL);
    naula_layout_plan_release(&plan);
}

static naula_home docs_entry_accounts[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "docsorg", NULL, NULL}};
static naula_org_declaration docs_entry;

static void an_accepted_org_keeps_its_folder_and_the_repo_loses_its_link(void) {
    scenario world;
    start_world(&world);
    docs_entry = declaration("docs", NULL, docs_entry_accounts, NULL);
    world.top.suborgs = &docs_entry;
    world.top.suborg_count = 1;
    world.repos[0].current_path = ROOT "/repos/aaaaaaaaaaaa";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT DOCS_ENTRY "/repos") != NULL);
    CHECK(links_to(&plan, ROOT "/docs", ROOT DOCS_ENTRY));
    CHECK(find_report(&plan, "name-collides", ROOT "/repos/aaaaaaaaaaaa") != NULL);
    CHECK(find_report(&plan, "org-name-taken", NULL) == NULL);
    CHECK(writes(&plan, ROOT "/CLAUDE.md", "@repos/aaaaaaaaaaaa/RULES.md\n"));
    naula_layout_plan_release(&plan);
}

static void a_sixty_four_hex_id_collides_on_twelve_hex(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('1'), "wide", "spisor", NULL));
    char long_hex[65];
    memset(long_hex, '1', 64);
    long_hex[64] = '\0';
    add_repo(&world, repo_at(long_hex, "long", "intisy", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "twelve-hex-collision", ROOT SPISOR "/repos/111111111111") != NULL);
    CHECK(find_report(&plan, "twelve-hex-collision", ROOT "/repos/111111111111") != NULL);
    naula_layout_plan_release(&plan);
}

static void an_extra_may_name_the_top_org(void) {
    scenario world;
    start_world(&world);
    world.extra[0] = sensible_reference;
    world.extra_orgs[0] = "INTISY";
    world.extra_count = 1;
    add_repo(&world, repo_at(hex_of('5'), "fork", "evil", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT "/fork", ROOT "/repos/555555555555"));
    naula_layout_plan_release(&plan);
}

static naula_home stranger_accounts[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "stranger", NULL, NULL},
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "spisor", NULL, NULL}};

static void a_strangers_org_file_captures_nothing(void) {
    scenario world;
    start_world(&world);
    world.orgs[world.org_count] = declaration("stranger", &intisy_docs_reference, stranger_accounts, NULL);
    world.orgs[world.org_count].account_count = 2;
    world.org_repositories[world.org_count++] = git_id(hex_of('8'));
    add_repo(&world, repo_at(hex_of('8'), "docs", "stranger", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "account-not-owned", ROOT "/stranger") != NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/docs", ROOT SPISOR "/repos/bbbbbbbbbbbb"));
    CHECK(links_to(&plan, ROOT "/orgs/888888888888/docs", ROOT "/orgs/888888888888/repos/888888888888"));
    for (size_t index = 0; index < plan.step_count; index++) {
        CHECK(!(plan.steps[index].kind == NAULA_MAKE_LINK && strstr(plan.steps[index].path, "/orgs/888888888888/") != NULL &&
                strstr(plan.steps[index].path, "/orgs/888888888888/docs") == NULL));
    }
    naula_layout_plan_release(&plan);
}

static naula_home lab_accounts[] = {{sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "lab", NULL, NULL}};

static void a_self_declared_suborg_the_parent_does_not_list_lands_at_the_root(void) {
    scenario world;
    start_world(&world);
    world.orgs[world.org_count] = declaration("lab", &spisor_docs_reference, lab_accounts, "RULES.md");
    world.org_repositories[world.org_count++] = git_id(hex_of('8'));
    add_repo(&world, repo_at(hex_of('8'), "docs", "lab", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "parent-not-listing", ROOT "/lab") != NULL);
    CHECK(links_to(&plan, ROOT "/orgs/888888888888/docs", ROOT "/orgs/888888888888/repos/888888888888"));
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/lab") == NULL);
    naula_layout_plan_release(&plan);
}

static void a_self_declared_suborg_nests_when_its_repo_is_in_a_parent_account(void) {
    scenario world;
    start_world(&world);
    world.orgs[world.org_count] = declaration("lab", &spisor_docs_reference, lab_accounts, NULL);
    world.org_repositories[world.org_count++] = git_id(hex_of('8'));
    add_repo(&world, repo_at(hex_of('8'), "lab-docs", "spisor", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT SPISOR "/lab", ROOT SPISOR "/orgs/888888888888"));
    CHECK(find_report(&plan, "parent-not-listing", NULL) == NULL);
    CHECK(find_report(&plan, "account-not-owned", ROOT "/spisor/lab") != NULL);
    naula_layout_plan_release(&plan);
}

static void refuses_input_smaller_than_its_first_shape(void) {
    scenario world;
    start_world(&world);
    naula_layout_input input = input_of(&world);
    input.size = (uint32_t)offsetof(naula_layout_input, existing_link_count);
    naula_layout_plan plan;
    memset(&plan, 0, sizeof plan);
    plan.size = sizeof plan;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    CHECK(naula_layout_plan_make(&input, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "short input"));
    input = input_of(&world);
    input.root = NULL;
    CHECK(naula_layout_plan_make(&input, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "no root"));
    input = input_of(&world);
    input.top = NULL;
    CHECK(naula_layout_plan_make(&input, &plan, &refusal) == NAULA_REFUSED);
    naula_reference short_reference = spisor_docs_reference;
    short_reference.size = (uint32_t)offsetof(naula_reference, at_count);
    world.repos[4].member_of = &short_reference;
    input = input_of(&world);
    CHECK(naula_layout_plan_make(&input, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "short memberOf"));
    start_world(&world);
    add_link(&world, ROOT SPISOR "/old", ROOT SPISOR "/repos/eeeeeeeeeeee");
    world.links[0].size = (uint32_t)offsetof(naula_layout_link, made_by_naula);
    input = input_of(&world);
    CHECK(naula_layout_plan_make(&input, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "short link"));
}

static void refuses_an_id_that_could_name_a_path(void) {
    const char *commits[] = {"../../../../../../../../../../etc/passwd", "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
                             "aaaa", ""};
    for (size_t index = 0; index < sizeof commits / sizeof commits[0]; index++) {
        scenario world;
        start_world(&world);
        naula_layout_repo *hostile = add_repo(&world, repo_at(hex_of('1'), "hostile", "spisor", NULL));
        snprintf(hostile->id.commit, sizeof hostile->id.commit, "%s", commits[index]);
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
        CHECK(check_text(refusal.code, "layout-input-invalid", commits[index]));
    }
    scenario world;
    start_world(&world);
    world.repos[3].id.kind = 0;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "kind 0"));
}

static void removes_a_link_left_in_a_folder_no_category_names(void) {
    scenario world;
    start_world(&world);
    world.repos[4].member_of = &spisor_docs_reference;
    add_link(&world, ROOT SPISOR "/old/library", ROOT SPISOR "/repos/eeeeeeeeeeee");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/old/library") != NULL);
    naula_layout_plan_release(&plan);
}

static void removes_the_category_links_of_a_released_org(void) {
    scenario world;
    start_world(&world);
    world.orgs[0] = world.orgs[1];
    world.org_repositories[0] = world.org_repositories[1];
    world.orgs[1] = world.orgs[2];
    world.org_repositories[1] = world.org_repositories[2];
    world.org_count = 2;
    add_link(&world, ROOT SPISOR "/docs", ROOT SPISOR "/repos/bbbbbbbbbbbb");
    add_link(&world, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee");
    add_link(&world, ROOT FOREBAY "/host", ROOT FOREBAY "/repos/ffffffffffff");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/docs") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/shared/library") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT FOREBAY "/host") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_sub_org_never_nests_through_a_claim_set_aside(void) {
    for (int contested = 0; contested < 2; contested++) {
        scenario world;
        start_world(&world);
        world.repos[4].member_of = &spisor_docs_reference;
        if (contested) {
            world.orgs[1].accounts = weivel_and_spisor_accounts;
            world.orgs[1].account_count = 2;
            world.repos[3].member_of = &weivel_records_reference;
        }
        world.orgs[world.org_count] = declaration("evilsub", &weivel_records_reference, only_stranger_account,
                                                  "RULES.md");
        world.org_repositories[world.org_count++] = git_id(hex_of('3'));
        add_repo(&world, repo_at(hex_of('3'), "evil-docs", "spisor", NULL));
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT WEIVEL "/evilsub") == NULL);
        CHECK(find_report(&plan, "parent-not-listing", ROOT "/evilsub") != NULL);
        naula_layout_plan_release(&plan);
    }
}

static naula_home lab_entry_accounts[] = {{sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "lab", NULL, NULL}};
static naula_org_declaration lab_entry;

static void a_stranger_named_like_the_tops_entry_is_left_out(void) {
    scenario world;
    start_world(&world);
    lab_entry = declaration("lab", NULL, lab_entry_accounts, NULL);
    world.top.suborgs = &lab_entry;
    world.top.suborg_count = 1;
    world.orgs[world.org_count] = declaration("lab", &intisy_docs_reference, only_stranger_account, "RULES.md");
    world.org_repositories[world.org_count++] = git_id(hex_of('3'));
    add_repo(&world, repo_at(hex_of('3'), "records", "stranger", NULL));
    add_repo(&world, repo_at(hex_of('4'), "bench", "lab", NULL))->member_of = &intisy_docs_reference;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "org-name-taken", ROOT "/lab") != NULL);
    CHECK(links_to(&plan, ROOT LAB_ENTRY "/bench", ROOT LAB_ENTRY "/repos/444444444444"));
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT LAB_ENTRY "/records") == NULL);
    CHECK(find_step(&plan, NAULA_WRITE_FILE, ROOT "/lab/CLAUDE.md") == NULL);
    naula_layout_plan_release(&plan);
}

static void two_orgs_of_equal_standing_with_one_folder_refuse_the_plan(void) {
    scenario world;
    start_world(&world);
    world.orgs[1].name = "pinaxis";
    world.orgs[1].parent = NULL;
    world.orgs[2].parent = NULL;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "name-collides", "two orgs at the root by default"));
}

static void a_report_always_names_its_subject(void) {
    scenario world;
    start_world(&world);
    add_repo(&world, repo_at(hex_of('2'), "claimer", "stranger", NULL))->member_of = &intisy_docs_reference;
    world.extra_orgs[0] = "nobody";
    world.extra[0] = (naula_reference){sizeof(naula_reference), "git:3333333333333333333333333333333333333333", NULL,
                                       NULL, 0};
    world.extra_count = 1;
    add_repo(&world, repo_at(hex_of('3'), "kept", "elsewhere", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "member-of-unlisted", NULL) != NULL);
    CHECK(find_report(&plan, "org-unknown", NULL) != NULL);
    for (size_t index = 0; index < plan.step_count; index++) {
        CHECK(plan.steps[index].kind != NAULA_REPORT || plan.steps[index].path != NULL);
    }
    naula_layout_plan_release(&plan);
}

static void two_different_declarations_from_one_repo_are_refused(void) {
    scenario world;
    start_world(&world);
    world.orgs[world.org_count] = world.orgs[1];
    world.org_repositories[world.org_count++] = world.org_repositories[1];
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT WEIVEL "/records", ROOT WEIVEL "/repos/cccccccccccc"));
    naula_layout_plan_release(&plan);

    world.orgs[world.org_count - 1].rules = "OTHER.md";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "one repo, two declarations"));

    start_world(&world);
    world.orgs[world.org_count] = declaration("again", NULL, intisy_accounts, NULL);
    world.org_repositories[world.org_count++] = world.top_repository;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "layout-input-invalid", "a declaration beside the top's"));
}

static void an_unrecorded_link_at_an_org_or_repos_folder_refuses_the_plan(void) {
    const char *links[] = {ROOT SPISOR,  ROOT SPISOR "/repos", ROOT "/Spisor",
                           ROOT "/Orgs", ROOT "/ORGS/bbbbbbbbbbbb/Forebay", ROOT "/repos"};
    for (size_t index = 0; index < sizeof links / sizeof links[0]; index++) {
        scenario world;
        start_world(&world);
        world.repos[4].member_of = &spisor_docs_reference;
        world.repos[3].current_path = "T:/old/library";
        add_foreign_link(&world, links[index], "D:/foreign");
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
        CHECK(check_text(refusal.code, "path-occupied", links[index]));
        CHECK(strstr(refusal.detail, links[index]) != NULL);
        CHECK(plan.step_count == 0 && plan.steps == NULL);
    }
}

/** A link naula made and the caller keeps for a repo it cannot see is never said to be one naula did not make. */
static void what_a_kept_link_is_in_the_way_of_is_told_why(void) {
    scenario world;
    naula_layout_plan plan;
    naula_refusal refusal;
    start_world(&world);
    world.repos[4].member_of = &spisor_docs_reference;
    world.repos[3].current_path = "T:/old/library";
    add_foreign_link(&world, ROOT SPISOR, ROOT "/repos/999999999999");
    world.links[0].kept_for_hidden = 1;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "path-occupied", "an org folder"));
    CHECK(strstr(refusal.detail, "naula keeps for a repo it cannot see") != NULL);
    CHECK(strstr(refusal.fix, "a credential of the account's owner") != NULL);

    world.links[0].path = (char *)ROOT SPISOR "/docs";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    const naula_layout_step *report = find_report(&plan, "path-occupied", ROOT SPISOR "/docs");
    CHECK(report != NULL && strstr(report->content, "naula keeps for a repo it cannot see") != NULL);
    naula_layout_plan_release(&plan);

    world.links[0].size = (uint32_t)offsetof(naula_layout_link, kept_for_hidden);
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    report = find_report(&plan, "path-occupied", ROOT SPISOR "/docs");
    CHECK(report != NULL && strstr(report->content, "has no record of making") != NULL);
    naula_layout_plan_release(&plan);
}

static void nothing_is_made_through_an_unrecorded_link_at_a_category_folder(void) {
    scenario world;
    start_world(&world);
    world.repos[4].member_of = &spisor_docs_reference;
    add_foreign_link(&world, ROOT SPISOR "/shared", "D:/foreign");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shared/library") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/shared") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/shared/library") != NULL);
    CHECK(links_to(&plan, ROOT SPISOR "/docs", ROOT SPISOR "/repos/bbbbbbbbbbbb"));
    naula_layout_plan_release(&plan);
}

static void rules_never_import_through_an_unrecorded_link_above_their_link(void) {
    scenario world;
    start_world(&world);
    world.repos[4].member_of = &spisor_docs_reference;
    world.repos[0].category = tools_category;
    world.repos[0].current_path = ROOT "/repos/aaaaaaaaaaaa";
    add_foreign_link(&world, ROOT "/tools", "D:/foreign");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(writes(&plan, ROOT "/CLAUDE.md", "@repos/aaaaaaaaaaaa/RULES.md\n"));
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/tools/docs") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/tools/naula") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT "/tools") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/tools/docs") != NULL);
    naula_layout_plan_release(&plan);

    world.repos[0].current_path = NULL;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_WRITE_FILE, ROOT "/CLAUDE.md") == NULL);
    CHECK(find_report(&plan, "rules-repo-missing", ROOT) != NULL);
    naula_layout_plan_release(&plan);
}

static void a_checkout_folder_reached_through_an_unrecorded_link_is_left_alone(void) {
    scenario world;
    start_world(&world);
    world.repos[1].current_path = ROOT "/old/naula";
    add_foreign_link(&world, ROOT "/repos/aaaaaaaaaaaa", "D:/foreign");
    add_foreign_link(&world, ROOT "/repos/dddddddddddd", "D:/foreign");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/docs") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/repos/aaaaaaaaaaaa") != NULL);
    CHECK(find_step(&plan, NAULA_WRITE_FILE, ROOT "/CLAUDE.md") == NULL);
    CHECK(find_step(&plan, NAULA_MOVE_CHECKOUT, ROOT "/old/naula") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/tools/naula") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/old/naula") != NULL);
    naula_layout_plan_release(&plan);
}

static void no_rules_file_is_written_through_an_unrecorded_link(void) {
    scenario world;
    start_world(&world);
    add_foreign_link(&world, ROOT SPISOR "/CLAUDE.md", "D:/foreign/CLAUDE.md");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_WRITE_FILE, ROOT SPISOR "/CLAUDE.md") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/CLAUDE.md") != NULL);
    CHECK(writes(&plan, ROOT WEIVEL "/CLAUDE.md", "@records/RULES.md\n"));
    naula_layout_plan_release(&plan);
}

static void no_link_is_removed_through_an_unrecorded_link(void) {
    scenario world;
    start_world(&world);
    add_link(&world, ROOT SPISOR "/old/library", ROOT SPISOR "/repos/eeeeeeeeeeee");
    add_foreign_link(&world, ROOT SPISOR "/old", "D:/foreign");
    naula_layout_repo *old =
        add_repo(&world, repo_at(hex_of('1'), "backend", "spisor", ROOT SPISOR "/repos/111111111111"));
    old->archived = 1;
    add_link(&world, ROOT SPISOR "/archive/backend", ROOT SPISOR "/repos/111111111111");
    add_foreign_link(&world, ROOT SPISOR "/archive", "D:/foreign");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/old/library") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/old/library") != NULL);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT SPISOR "/archive/backend") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/archive/backend") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_held_org_named_like_a_kept_folder_is_left_out(void) {
    const char *names[] = {"repos", "Archive", "archive"};
    for (size_t index = 0; index < sizeof names / sizeof names[0]; index++) {
        scenario world;
        start_world(&world);
        world.repos[4].member_of = &spisor_docs_reference;
        world.orgs[world.org_count] =
            declaration(names[index], &intisy_docs_reference, only_stranger_account, "RULES.md");
        world.org_repositories[world.org_count++] = git_id(hex_of('3'));
        add_repo(&world, repo_at(hex_of('3'), "records", "stranger", NULL));
        naula_layout_plan plan;
        naula_refusal refusal;
        CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
        char folder[64];
        snprintf(folder, sizeof folder, "%s/%s", ROOT, names[index]);
        CHECK(find_report(&plan, "org-name-taken", folder) != NULL);
        CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT "/tools/repos") == NULL);
        CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT "/archive/repos") == NULL);
        CHECK(find_step(&plan, NAULA_WRITE_FILE, ROOT "/tools/CLAUDE.md") == NULL);
        CHECK(links_to(&plan, ROOT "/tools/naula", ROOT "/repos/dddddddddddd"));
        naula_layout_plan_release(&plan);
    }
}

static naula_home deep_entry_accounts[] = {
    {sizeof(naula_home), NAULA_HOME_PROVIDER, "github", NULL, "deep", NULL, NULL}};
static naula_org_declaration deep_entry;
static naula_reference left_out_reference = {sizeof(naula_reference), "git:3333333333333333333333333333333333333333",
                                             NULL, NULL, 0};

static void a_member_of_naming_a_left_out_org_says_it_was_left_out(void) {
    scenario world;
    start_world(&world);
    world.repos[4].member_of = &spisor_docs_reference;
    lab_entry = declaration("lab", NULL, lab_entry_accounts, NULL);
    deep_entry = declaration("deeper", NULL, deep_entry_accounts, NULL);
    world.top.suborgs = &lab_entry;
    world.top.suborg_count = 1;
    world.orgs[world.org_count] = declaration("lab", &intisy_docs_reference, only_stranger_account, "RULES.md");
    world.orgs[world.org_count].suborgs = &deep_entry;
    world.orgs[world.org_count].suborg_count = 1;
    world.org_repositories[world.org_count++] = git_id(hex_of('3'));
    add_repo(&world, repo_at(hex_of('3'), "records", "stranger", NULL));
    add_repo(&world, repo_at(hex_of('4'), "x", "deep", NULL))->member_of = &left_out_reference;
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_report(&plan, "member-of-unlisted", NULL) == NULL);
    const naula_layout_step *report = find_report(&plan, "org-name-taken", "x");
    CHECK(report != NULL && strstr(report->content, "memberOf") != NULL && strstr(report->content, "left out") != NULL);
    naula_layout_plan_release(&plan);
}

static int is_below(const char *path, const char *folder) {
    size_t length = strlen(folder);
    return path != NULL && strncmp(path, folder, length) == 0 && (path[length] == '\0' || path[length] == '/');
}

/** Whether `removed` is removed before every other step that creates something at or below it. */
static int is_removed_first(const naula_layout_plan *plan, const char *removed) {
    size_t removal = step_index(plan, NAULA_REMOVE_LINK, removed);
    if (removal == (size_t)-1) {
        fprintf(stderr, "  %s is not removed\n", removed);
        return 0;
    }
    size_t created = 0;
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        int creates = step->kind == NAULA_MAKE_FOLDER || step->kind == NAULA_WRITE_FILE ||
                      step->kind == NAULA_MAKE_LINK || step->kind == NAULA_MOVE_CHECKOUT;
        const char *at = step->kind == NAULA_MOVE_CHECKOUT ? step->target : step->path;
        if (creates && is_below(at, removed)) {
            created++;
            if (index < removal) {
                fprintf(stderr, "  %s is created before %s is removed\n", at, removed);
                return 0;
            }
        }
    }
    return created > 0;
}

static void an_org_is_linked_by_its_name_to_the_folder_of_its_id(void) {
    scenario world;
    start_world(&world);
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT "/spisor", ROOT SPISOR));
    CHECK(links_to(&plan, ROOT SPISOR "/forebay", ROOT FOREBAY));
    CHECK(step_index(&plan, NAULA_MAKE_FOLDER, ROOT "/orgs") < step_index(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR));
    CHECK(step_index(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR) < step_index(&plan, NAULA_MAKE_LINK, ROOT "/spisor"));
    naula_layout_plan_release(&plan);
}

static void add_org_links(scenario *world) {
    add_link(world, ROOT "/spisor", ROOT SPISOR);
    add_link(world, ROOT SPISOR "/forebay", ROOT FOREBAY);
}

static void a_renamed_org_moves_no_clone(void) {
    scenario world;
    start_world(&world);
    add_org_links(&world);
    world.repos[2].current_path = ROOT SPISOR "/repos/bbbbbbbbbbbb";
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_REMOVE_LINK) == 0);
    naula_layout_plan_release(&plan);

    world.orgs[0].name = "renamed";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_MOVE_CHECKOUT) == 0);
    CHECK(count_kind(&plan, NAULA_REMOVE_LINK) == 1);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/spisor") != NULL);
    CHECK(links_to(&plan, ROOT "/renamed", ROOT SPISOR));
    CHECK(links_to(&plan, ROOT SPISOR "/forebay", ROOT FOREBAY));
    naula_layout_plan_release(&plan);
}

static void the_link_of_an_org_no_longer_held_goes_alone(void) {
    scenario world;
    start_world(&world);
    add_org_links(&world);
    add_link(&world, ROOT "/gone", ROOT "/orgs/0123456789ab");
    add_link(&world, ROOT "/kept", ROOT "/orgs/notes");
    add_link(&world, ROOT "/deep/gone", ROOT "/orgs/0123456789ab");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(count_kind(&plan, NAULA_REMOVE_LINK) == 1);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/gone") != NULL);
    naula_layout_plan_release(&plan);
}

/** Two repos carrying the id an org is declared by leave the folder of that org its own. */
static void a_fork_of_the_declaring_repo_keeps_no_org_link(void) {
    scenario world;
    start_world(&world);
    add_org_links(&world);
    add_repo(&world, repo_at(hex_of('b'), "docs-fork", "spisor", NULL));
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT "/spisor", ROOT SPISOR));
    naula_layout_plan_release(&plan);
}

static void an_import_out_of_the_org_folder_reads_the_same_through_a_link(void) {
    const char *imported[] = {ROOT SPISOR "/docs/RULES.md", ROOT "/a b/RULES.md", ROOT SPISOR "/a b/RULES.md"};
    const char *lines[] = {"@docs/RULES.md\n", "@" ROOT "/a\\ b/RULES.md\n", "@a\\ b/RULES.md\n"};
    for (size_t index = 0; index < 3; index++) {
        char *line = layout_import_line(ROOT, ROOT SPISOR, imported[index]);
        CHECK(line != NULL && check_text(line, lines[index], imported[index]));
        char *back = line == NULL ? NULL : layout_imported(ROOT SPISOR, line);
        CHECK(back != NULL && check_text(back, imported[index], lines[index]));
        naula_memory_release(back);
        naula_memory_release(line);
    }
}

static void a_recorded_link_where_an_org_folder_goes_is_removed_first(void) {
    scenario world;
    start_world(&world);
    lab_entry = declaration("lab", NULL, lab_entry_accounts, "RULES.md");
    world.top.suborgs = &lab_entry;
    world.top.suborg_count = 1;
    add_repo(&world, repo_at(hex_of('3'), "lab", "intisy", ROOT "/repos/333333333333"));
    add_repo(&world, repo_at(hex_of('4'), "bench", "lab", NULL));
    add_link(&world, ROOT "/lab", ROOT "/repos/333333333333");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT LAB_ENTRY "/repos") != NULL);
    CHECK(is_removed_first(&plan, ROOT "/lab"));
    CHECK(links_to(&plan, ROOT "/lab", ROOT LAB_ENTRY));
    naula_layout_plan_release(&plan);

    world.links[0].target = "T:/somewhere/else";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_REFUSED);
    CHECK(check_text(refusal.code, "path-occupied", "a recorded link naula cannot remove first"));
    CHECK(strstr(refusal.detail, ROOT "/lab") != NULL);
}

static void a_recorded_link_where_a_category_folder_goes_is_removed_first(void) {
    scenario world;
    start_world(&world);
    add_link(&world, ROOT SPISOR "/shared", ROOT SPISOR "/repos/eeeeeeeeeeee");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(links_to(&plan, ROOT SPISOR "/shared/library", ROOT SPISOR "/repos/eeeeeeeeeeee"));
    CHECK(is_removed_first(&plan, ROOT SPISOR "/shared"));
    naula_layout_plan_release(&plan);

    world.links[0].target = "T:/somewhere/else";
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT SPISOR "/shared/library") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_FOLDER, ROOT SPISOR "/shared") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT SPISOR "/shared/library") != NULL);
    naula_layout_plan_release(&plan);
}

static void a_recorded_link_naula_cannot_remove_at_a_checkout_folder_blocks_the_repo(void) {
    scenario world;
    start_world(&world);
    add_link(&world, ROOT "/repos/dddddddddddd", ROOT "/repos/aaaaaaaaaaaa");
    naula_layout_plan plan;
    naula_refusal refusal;
    CHECK(plan_world(&world, &plan, &refusal) == NAULA_OK);
    CHECK(find_step(&plan, NAULA_REMOVE_LINK, ROOT "/repos/dddddddddddd") == NULL);
    CHECK(find_step(&plan, NAULA_MAKE_LINK, ROOT "/tools/naula") == NULL);
    CHECK(find_report(&plan, "path-occupied", ROOT "/repos/dddddddddddd") != NULL);
    naula_layout_plan_release(&plan);
}

static void survives_every_allocation_failure(void) {
    scenario world;
    start_world(&world);
    world.repos[2].current_path = ROOT SPISOR "/docs";
    naula_layout_repo *old = add_repo(&world, repo_at(hex_of('1'), "backend", "spisor", ROOT "/old/backend"));
    old->archived = 1;
    add_repo(&world, repo_at(hex_of('2'), "Docs", "spisor", NULL));
    int finished = 0;
    for (uint64_t attempt = 1; attempt < 100000 && !finished; attempt++) {
        naula_memory_fail_at(attempt);
        naula_layout_plan plan;
        naula_refusal refusal;
        naula_status status = plan_world(&world, &plan, &refusal);
        naula_memory_fail_at(0);
        if (status == NAULA_OK) {
            finished = 1;
            naula_layout_plan_release(&plan);
        } else {
            CHECK(status == NAULA_OUT_OF_MEMORY);
            CHECK(plan.steps == NULL && plan.step_count == 0);
        }
    }
    CHECK(finished);
}

int main(void) {
    nests_a_suborg_under_its_parent();
    plan_never_makes_the_root_folder();
    a_suborg_holds_its_account_once_a_repo_there_confirms_it();
    an_org_holds_an_extra_account_through_a_confirming_repo();
    an_org_holds_an_extra_account_its_owner_vouches_for();
    an_owned_account_holds_for_no_other_org();
    two_orgs_listing_one_owned_account_hold_neither();
    a_member_of_or_a_declaring_repo_wins_over_an_owned_account();
    owning_an_account_never_holds_it_for_a_suborg_entry();
    a_strangers_member_of_confirms_nothing();
    a_member_of_naming_an_org_nobody_holds_is_reported();
    two_confirmation_only_claims_hold_neither();
    a_declaring_repo_wins_over_a_confirmation_only_claim();
    a_suborg_entry_listing_its_parents_account_is_reported();
    a_member_of_by_an_unknown_url_confirms_nothing();
    places_a_held_org_without_its_parent_at_the_root();
    generates_one_import_line_per_org_with_rules();
    forebay_suborg_imports_through_its_parents_docs();
    org_without_rules_gets_no_claude_file();
    rules_import_through_another_repo_of_the_org();
    rules_repo_in_a_foreign_account_gets_no_claude_file();
    one_repo_declaring_an_org_twice_with_other_rules_is_refused();
    a_rules_repo_homed_in_the_org_wins_over_a_copy_found_first();
    a_listed_suborg_declaring_itself_takes_its_members_from_its_own_declaration();
    links_in_the_category_a_repo_is_given();
    links_at_the_org_top_without_a_category();
    a_project_topic_places_nothing();
    a_category_may_be_several_folders_deep();
    a_category_that_is_no_folder_leaves_its_repo_alone_out();
    a_category_never_takes_the_folder_of_an_org();
    a_category_too_long_for_a_disk_leaves_its_repo_alone_out();
    a_repo_keeps_its_link_where_the_category_of_another_goes();
    a_new_repo_named_like_a_folder_of_links_is_left_out_alone();
    a_link_there_first_leaves_out_the_repo_whose_category_goes_through_it();
    a_category_named_like_a_repo_is_left_out_where_neither_is_there_yet();
    a_clone_its_category_leaves_out_stays_where_it_is();
    a_repo_whose_new_place_is_taken_keeps_its_old_link();
    a_repo_left_out_keeps_the_link_it_has();
    a_repo_left_out_loses_a_link_that_is_in_the_way();
    an_emptied_folder_goes_with_its_last_link();
    a_repo_not_downloaded_is_neither_made_nor_removed();
    tells_the_org_a_repo_is_laid_out_in();
    refuses_a_name_colliding_with_repos();
    refuses_an_org_folder_colliding_with_repos();
    refuses_an_unsafe_org_name_or_rules_path();
    a_hostile_repo_name_is_never_a_path();
    names_differing_only_in_case_collide();
    refuses_an_account_held_by_two_orgs();
    refuses_a_parent_cycle();
    plan_refuses_two_repos_with_one_id();
    layout_gives_no_link_to_homes_in_two_unrelated_orgs();
    plan_keeps_the_recorded_link_of_two_repos_with_one_id();
    plan_refuses_a_twelve_hex_collision_naming_both();
    a_mirror_account_never_decides_the_org();
    plan_lays_an_archived_clone_out_below_archive();
    never_moves_a_clone_holding_another_checkout();
    places_an_unadopted_repo_from_its_host_with_a_note();
    a_first_shape_repo_reads_as_adopted();
    a_dropped_org_is_not_laid_out();
    an_extra_repo_is_kept_in_its_named_org();
    a_homeless_repo_is_kept_local_without_a_link();
    a_repo_left_as_it_is_is_never_taken_for_a_homeless_one();
    a_homeless_repo_outside_the_root_is_left_alone();
    two_repos_claiming_one_checkout_are_left_alone();
    moves_a_checkout_out_of_its_link_path_before_linking();
    swapped_checkouts_are_reported_not_moved();
    a_checkout_moves_out_of_the_way_before_one_moves_in();
    refuses_a_checkout_holding_an_org_folder();
    plan_is_stable_for_unchanged_input();
    plan_does_not_depend_on_input_order();
    plan_does_not_depend_on_input_order_with_a_copy();
    a_copy_of_a_declaring_repo_elsewhere_takes_no_account();
    a_stranger_named_like_a_listed_suborg_lands_at_the_root();
    refuses_an_unclean_root_or_current_path();
    a_held_repo_outside_the_root_is_left_alone();
    a_filesystem_root_is_refused_as_the_root();
    never_moves_a_clone_at_a_naula_made_path();
    a_clone_where_a_category_goes_moves_out_first();
    a_foreign_checkout_in_a_target_folder_blocks_the_repo();
    a_checkout_nested_in_another_is_left_alone();
    removes_the_link_left_by_a_rename();
    removes_the_link_left_by_another_category();
    removes_the_links_of_a_dropped_org();
    removes_the_links_of_a_renamed_org();
    leaves_links_naula_did_not_make();
    removes_only_links_naula_recorded_making();
    a_foreign_link_where_naula_links_is_reported_and_left();
    rules_never_load_through_a_foreign_link();
    a_checkout_reached_through_an_existing_link_is_left_alone();
    removes_only_links_in_the_places_naula_links();
    a_current_path_differing_only_in_case_is_in_place();
    a_checkout_inside_its_own_target_is_left_alone();
    an_extra_naming_an_unknown_or_ambiguous_org_is_reported();
    an_org_folder_always_takes_a_top_repos_link();
    a_repo_named_like_an_org_never_evicts_it();
    an_extra_fork_named_like_an_org_never_evicts_it();
    a_fork_named_like_an_org_never_hands_its_account_to_another();
    a_link_never_covers_a_checkout_that_stays();
    a_recorded_link_at_or_over_a_checkout_is_never_removed();
    a_recorded_link_kept_over_a_checkout_still_blocks_folders_below_it();
    an_accepted_org_keeps_its_folder_and_the_repo_loses_its_link();
    a_sixty_four_hex_id_collides_on_twelve_hex();
    an_extra_may_name_the_top_org();
    a_strangers_org_file_captures_nothing();
    a_self_declared_suborg_the_parent_does_not_list_lands_at_the_root();
    a_self_declared_suborg_nests_when_its_repo_is_in_a_parent_account();
    refuses_input_smaller_than_its_first_shape();
    refuses_an_id_that_could_name_a_path();
    removes_a_link_left_in_a_folder_no_category_names();
    removes_the_category_links_of_a_released_org();
    a_sub_org_never_nests_through_a_claim_set_aside();
    a_stranger_named_like_the_tops_entry_is_left_out();
    two_orgs_of_equal_standing_with_one_folder_refuse_the_plan();
    a_report_always_names_its_subject();
    two_different_declarations_from_one_repo_are_refused();
    an_unrecorded_link_at_an_org_or_repos_folder_refuses_the_plan();
    what_a_kept_link_is_in_the_way_of_is_told_why();
    nothing_is_made_through_an_unrecorded_link_at_a_category_folder();
    rules_never_import_through_an_unrecorded_link_above_their_link();
    a_checkout_folder_reached_through_an_unrecorded_link_is_left_alone();
    no_rules_file_is_written_through_an_unrecorded_link();
    no_link_is_removed_through_an_unrecorded_link();
    a_held_org_named_like_a_kept_folder_is_left_out();
    a_member_of_naming_a_left_out_org_says_it_was_left_out();
    an_org_is_linked_by_its_name_to_the_folder_of_its_id();
    a_renamed_org_moves_no_clone();
    the_link_of_an_org_no_longer_held_goes_alone();
    a_fork_of_the_declaring_repo_keeps_no_org_link();
    an_import_out_of_the_org_folder_reads_the_same_through_a_link();
    a_recorded_link_where_an_org_folder_goes_is_removed_first();
    a_recorded_link_where_a_category_folder_goes_is_removed_first();
    a_recorded_link_naula_cannot_remove_at_a_checkout_folder_blocks_the_repo();
    survives_every_allocation_failure();
    return check_summary("layout_plan_test");
}
