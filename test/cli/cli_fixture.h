#ifndef NAULA_CLI_FIXTURE_H
#define NAULA_CLI_FIXTURE_H

#include <stddef.h>

#include "naula/run.h"

#ifndef NAULA_TEST_SCRATCH
#error "NAULA_TEST_SCRATCH names the folder a test may write into"
#endif

/**
 * Every fixture git stops looking for a repository at the scratch folder: a case folder whose own repo is missing or
 * half removed would otherwise reach the repository the build folder sits in and commit the fixture there.
 */
#define FIXTURE_GIT_CEILING "GIT_CEILING_DIRECTORIES=" NAULA_TEST_SCRATCH

/**
 * A run holds a credential that sees every repo unless its case says otherwise; NO_CREDENTIAL makes it an anonymous one.
 */
#define FIXTURE_CREDENTIAL "NAULA_TEST_FORGE_TOKEN=fixture"
#define NO_CREDENTIAL "NAULA_TEST_FORGE_TOKEN="

/** A place of the forge's repo `number` as a compact file writes it, and as naula writes it on a line. */
#define AT(number) "{\"url\":\"https://forge.invalid/n/" number "\",\"number\":\"forge:" number "\"}"
#define AT_LINE(number) "{ \"url\": \"https://forge.invalid/n/" number "\", \"number\": \"forge:" number "\" }"

#define TEXT_SIZE 4096
#define FORGE_LIMIT 32
#define ADDRESS_LIMIT 4
#define CHECKS_SIZE 2048
#define CASE_VARIABLES 9

typedef struct forge_repo {
    unsigned number;
    char account[32];
    char name[64];
    char path[1024];
    char topics[128];
    int archived;
    int timed_out;
    int gone;
    int forbidden;
    int contents_forbidden;
    int refuse_rename;
    int refuse_transfer;
    unsigned topics_shown_for_reads;
    unsigned fork_parent;
    int is_private;
    /** The repo's `checks` object as test_forge.c describes it, empty for a repo without any. */
    char checks[CHECKS_SIZE];
    /** The members that tell the repo's facts as test_forge.c reads them, each followed by a comma, before those each states. */
    char facts[256];
    int checks_forbidden;
    int refuse_rerun;
    /** The address the forge answers for the repo, empty for `https://forge.invalid/n/<number>`. */
    char address[128];
} forge_repo;

/** A repository of the case that answers at an address no number of the forge has now. */
typedef struct forge_address {
    char address[128];
    char path[1024];
} forge_address;

/** What the forge answers `account_role` for an account: owner, member, none, absent, timed_out, rate_limited or forbidden. */
typedef struct forge_role {
    char account[32];
    char role[16];
} forge_role;

/** Everything one case builds under its own folder, and the fake forge it serves to the naula program. */
typedef struct test_case {
    char folder[1024];
    forge_repo repos[FORGE_LIMIT];
    forge_address addresses[ADDRESS_LIMIT];
    size_t address_count;
    size_t repo_count;
    forge_role roles[8];
    size_t role_count;
    unsigned clock;
    naula_run_result last;
    const char *environment[CASE_VARIABLES];
    /** Has each home fetched when it is asked for, never several at a time. */
    int fetches_alone;
    char log[TEXT_SIZE * 2];
} test_case;

extern test_case here;

/** Which case of the driver runs, numbering its folder `<scratch>/c<n>`. */
extern size_t case_number;

void path_in(char *out, const char *relative);
int run_in(const char *directory, const char *const *arguments, const char *const *environment,
           naula_run_result *result);
void git(const char *directory, const char *first, ...);
void revision(const char *repository, const char *name, char hex[65]);
void root_commit(const char *repository, char hex[65]);
void write_text(const char *path, const char *text);
int exists(const char *path);
int is_link(const char *path);
void start_case(void);
void make_repo(const char *folder, const char *const *files);
void commit_file(const char *folder, const char *name, const char *text);
void serve(unsigned number, const char *account, const char *name, const char *folder, const char *topics);
void write_forge(void);
/** Sets what the forge answers for `account`, over an earlier answer; one never set is owned where it holds a repo. */
void set_role(const char *account, const char *role);
forge_repo *find_served(unsigned number);
forge_repo *served(unsigned number);
void read_forge(void);
size_t log_holds(const char *entry);
/** Runs the command, with `--yes` where it would ask, unless it is a dry run or the case sets NAULA_TEST_ANSWER. */
int naula(const char *first, ...);
/** `naula init`, then `naula sync` of the root it made, whose output `here.last` holds; init alone where that fails. */
int init_and_sync(const char *root, const char *home);
/** Runs `arguments[0]`, another program of naula's, with the case's forge and cache as naula() does. */
int run_program(const char *const *arguments);
void expect_exit(int code, int expected, const char *label);
void expect_output(const char *text, int wanted, const char *label);
void app_file(char *out, const char *name, const char *account, const char *extra);
void make_orgs(char alpha_root[65], char beta_app_root[65], char gamma_root[65]);
void init_root(char *root);

/** Puts `rules`, the elements of a JSON array, into the root's file as its only folder rules. */
void set_folder_rules(const char *root, const char *rules);
void expect_path(const char *root, const char *relative, int wanted_link, const char *label);
void expect_absent(const char *root, const char *relative, const char *label);
void checkout_of(const char *hex, char *relative, const char *org);
void remove_folder(const char *path);
void make_folder(const char *path);
void bare_clone(const char *from, const char *to);
void forge_url(const char *folder, char *url);
void read_text(const char *path, char *out, size_t capacity);
void expect_text(const char *text, const char *wanted, int present, const char *label);
void homes_file(char *out, const char *name, const char *first, const char *second, const char *extra);
void make_alpha_docs(const char *mirror_account);
/**
 * Gives the case a git configuration of its own in place of the one all cases share, in the first two entries of
 * `here.environment`.
 */
void configure_git(const char *text);
void expect_same_branch(const char *left, const char *right, int same, const char *label);

/** The checks that failed inside the fixture, which counts them apart from the driver; add them before the summary. */
int fixture_check_failures(void);

#endif
