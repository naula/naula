#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "naula/org_change.h"
#include "naula/run.h"

#if defined(_WIN32)
#include <direct.h>
#define MAKE_FOLDER(path) _mkdir(path)
#else
#include <sys/stat.h>
#define MAKE_FOLDER(path) mkdir(path, 0700)
#endif

#ifndef NAULA_TEST_SCRATCH
#error "NAULA_TEST_SCRATCH names the folder a test may write into"
#endif
#ifndef NAULA_CMAKE
#error "NAULA_CMAKE names the cmake program, which removes a case's folder"
#endif

#define DECLARING_ID "git:1111111111111111111111111111111111111111"
#define OTHER_ID "git:2222222222222222222222222222222222222222"
#define BRANCH "development"
#define TRAILER "Naula-Org: " DECLARING_ID " " BRANCH

/** One case's folders: the declaring repo, a root, the secrets place, and the keys made for it alone. */
typedef struct gate_case {
    char folder[1024];
    char repository[1100];
    char root[1100];
    char secrets[1100];
    char his_key[1100];
    char other_key[1100];
    char applied[65];
} gate_case;

static size_t case_number = 0;

static int run_program(const char *directory, const char *const *arguments, naula_run_result *result) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    memset(result, 0, sizeof *result);
    result->size = sizeof *result;
    static const char *const environment[] = {"GIT_CEILING_DIRECTORIES=" NAULA_TEST_SCRATCH, NULL};
    if (naula_run(arguments, directory, environment, result, &refusal) != NAULA_OK) {
        fprintf(stderr, "cannot run %s: %s\n", arguments[0], refusal.detail);
        check_failures++;
        return 0;
    }
    if (result->exit_code != 0) {
        fprintf(stderr, "%s %s exited %d: %s\n", arguments[0], arguments[1] == NULL ? "" : arguments[1],
                result->exit_code, result->error);
        check_failures++;
        naula_run_result_release(result);
        return 0;
    }
    return 1;
}

static void run_quietly(const char *directory, const char *const *arguments) {
    naula_run_result result;
    if (run_program(directory, arguments, &result)) {
        naula_run_result_release(&result);
    }
}

#define GIT_LIMIT 24

static void git(const char *directory, const char *first, ...) {
    const char *arguments[GIT_LIMIT + 6] = {"git", "-c", "user.name=Gate", "-c", "user.email=gate@example.invalid"};
    size_t count = 5;
    arguments[count++] = first;
    va_list rest;
    va_start(rest, first);
    const char *next = va_arg(rest, const char *);
    while (next != NULL && count < GIT_LIMIT) {
        arguments[count++] = next;
        next = va_arg(rest, const char *);
    }
    va_end(rest);
    arguments[count] = NULL;
    run_quietly(directory, arguments);
}

static void head_of(const char *repository, char hex[65]) {
    const char *arguments[] = {"git", "rev-parse", "HEAD", NULL};
    naula_run_result result;
    hex[0] = '\0';
    if (run_program(repository, arguments, &result)) {
        snprintf(hex, 65, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
        naula_run_result_release(&result);
    }
}

static void write_text(const char *path, const char *text) {
    FILE *stream = fopen(path, "wb");
    if (stream == NULL) {
        fprintf(stderr, "cannot write %s\n", path);
        check_failures++;
        return;
    }
    fputs(text, stream);
    fclose(stream);
}

static void make_key(const char *path) {
    const char *arguments[] = {"ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "gate-test", "-f", path, NULL};
    run_quietly(NULL, arguments);
}

static void public_key(const char *private_path, char *out, size_t capacity) {
    char path[1200];
    snprintf(path, sizeof path, "%s.pub", private_path);
    FILE *stream = fopen(path, "rb");
    out[0] = '\0';
    if (stream == NULL) {
        fprintf(stderr, "cannot read %s\n", path);
        check_failures++;
        return;
    }
    size_t length = fread(out, 1, capacity - 1, stream);
    out[length] = '\0';
    fclose(stream);
}

static const char *const FIRST_ORG =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":\"github\"}],"
    "\"rules\":\"RULES.md\",\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":\"github\"}]}}}}\n";

/** Writes `repo.json` and commits it on the current branch, signed with `key` when one is given. */
static void commit_org(const gate_case *here, const char *json, const char *key, const char *message) {
    char path[1200];
    snprintf(path, sizeof path, "%s/repo.json", here->repository);
    write_text(path, json);
    git(here->repository, "add", "repo.json", NULL);
    if (key == NULL) {
        git(here->repository, "commit", "-q", "--allow-empty", "-m", message, NULL);
        return;
    }
    char signing[1200];
    snprintf(signing, sizeof signing, "user.signingkey=%s", key);
    git(here->repository, "-c", "gpg.format=ssh", "-c", signing, "commit", "-q", "-S", "--allow-empty", "-m", message,
        NULL);
}

static void signers(const gate_case *here, const char *key) {
    char path[1200];
    snprintf(path, sizeof path, "%s/signers", here->secrets);
    char line[2048] = "";
    if (key != NULL) {
        public_key(key, line, sizeof line);
    }
    write_text(path, line);
#if !defined(_WIN32)
    chmod(path, 0600);
#endif
}

static void record(const gate_case *here, const char *root, const char *commit) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    if (naula_org_applied_record(here->secrets, root, DECLARING_ID, commit, &refusal) != NAULA_OK) {
        fprintf(stderr, "cannot record: %s: %s\n", refusal.code, refusal.detail);
        check_failures++;
    }
}

static void start_case(gate_case *here) {
    memset(here, 0, sizeof *here);
    snprintf(here->folder, sizeof here->folder, "%s/org_change/c%zu", NAULA_TEST_SCRATCH, ++case_number);
    const char *remove[] = {NAULA_CMAKE, "-E", "rm", "-rf", here->folder, NULL};
    run_quietly(NULL, remove);
    char top[1100];
    snprintf(top, sizeof top, "%s/org_change", NAULA_TEST_SCRATCH);
    MAKE_FOLDER(top);
    MAKE_FOLDER(here->folder);
    snprintf(here->repository, sizeof here->repository, "%s/organization", here->folder);
    snprintf(here->root, sizeof here->root, "%s/root", here->folder);
    snprintf(here->secrets, sizeof here->secrets, "%s/secrets", here->folder);
    snprintf(here->his_key, sizeof here->his_key, "%s/his_key", here->folder);
    snprintf(here->other_key, sizeof here->other_key, "%s/other_key", here->folder);
    MAKE_FOLDER(here->root);
    MAKE_FOLDER(here->secrets);
    make_key(here->his_key);
    make_key(here->other_key);
    MAKE_FOLDER(here->repository);
    git(here->repository, "init", "-q", NULL);
    git(here->repository, "symbolic-ref", "HEAD", "refs/heads/" BRANCH, NULL);
    commit_org(here, FIRST_ORG, NULL, "feat(org): declare spisor");
    head_of(here->repository, here->applied);
    signers(here, here->his_key);
    record(here, here->root, here->applied);
}

typedef struct hosts_answer {
    int match;
    int owned;
} hosts_answer;

static int hosts_match(void *context, const naula_org_declaration *applied, const naula_org_declaration *tip) {
    (void)applied;
    (void)tip;
    return ((const hosts_answer *)context)->match;
}

static int account_owned(void *context, const naula_home *account) {
    (void)account;
    return ((const hosts_answer *)context)->owned;
}

static naula_org_change ask_for(const gate_case *here, const char *root, int accepted, hosts_answer *hosts) {
    naula_org_change change;
    memset(&change, 0, sizeof change);
    change.size = sizeof change;
    change.root = root;
    change.hosts_match = hosts == NULL ? NULL : hosts_match;
    change.account_owned = hosts == NULL ? NULL : account_owned;
    change.context = hosts;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    if (naula_org_change_applicable(here->repository, DECLARING_ID, BRANCH, here->secrets, accepted, &change,
                                    &refusal) != NAULA_OK) {
        fprintf(stderr, "the gate refused: %s: %s\n", refusal.code, refusal.detail);
        check_failures++;
        change.outcome = -1;
    }
    return change;
}

static void expect_outcome(const gate_case *here, int accepted, hosts_answer *hosts, int outcome, const char *label) {
    naula_org_change change = ask_for(here, here->root, accepted, hosts);
    if (change.outcome != outcome) {
        fprintf(stderr, "%s: outcome %d where %d was expected (%s)\n", label, change.outcome, outcome,
                change.pending == NULL ? "nothing pending" : change.pending);
        check_failures++;
    }
    CHECK((change.outcome == NAULA_ORG_CHANGE_PENDING) == (change.pending != NULL));
    naula_org_change_release(&change);
}

static const char *const MEMBERS_ADDED =
    "{\"format\":2,\"name\":\"organization\",\"description\":\"spisor's declaring repo\",\"org\":{\"name\":\"spisor\","
    "\"accounts\":[{\"provider\":\"github\"}],\"rules\":\"RULES.md\",\"projects\":{\"shared\":\"What any spisor "
    "application uses.\"},\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":\"github\"}],\"members\":["
    "\"git:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"]}}}}\n";

static const char *const RULES_MOVED =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":\"github\"}],"
    "\"rules\":\"records/RULES.md\",\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":\"github\"}]}}}}\n";

static const char *const HOLD_ADDED =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":\"github\"}],"
    "\"rules\":\"RULES.md\",\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":\"github\"}]}},\"hold\":[{\"id\":"
    "\"git:3333333333333333333333333333333333333333\",\"at\":[\"github:3\"]}]}}\n";

static const char *const ORG_RENAMED =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spiral\",\"accounts\":[{\"provider\":\"github\"}],"
    "\"rules\":\"RULES.md\",\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":\"github\"}]}}}}\n";

static const char *const ACCOUNT_SPELLED =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":\"github\","
    "\"account\":\"spisor-org\"}],\"rules\":\"RULES.md\",\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":"
    "\"github\"}]}}}}\n";

/** spisor renamed while its placement names the account it already had, so the hosts already hold the change. */
static const char *const NAME_ONLY_CHANGED =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spiral\",\"accounts\":[{\"provider\":\"github\","
    "\"account\":\"spisor\"}],\"rules\":\"RULES.md\",\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":"
    "\"github\"}]}}}}\n";

/** NAME_ONLY_CHANGED after ACCOUNT_SPELLED: renamed, keeping the account spelled as github forces it. */
static const char *const SPELLED_NAME_CHANGED =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spiral\",\"accounts\":[{\"provider\":\"github\","
    "\"account\":\"spisor-org\"}],\"rules\":\"RULES.md\",\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":"
    "\"github\"}]}}}}\n";

static const char *const CODEBERG_ADDED =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":\"github\"},"
    "{\"provider\":\"forgejo\",\"host\":\"codeberg.org\"}],\"rules\":\"RULES.md\",\"suborgs\":{\"forebay\":{"
    "\"accounts\":[{\"provider\":\"github\"}]}}}}\n";

static const char *const FOREBAY_INSIDE =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":\"github\"}],"
    "\"rules\":\"RULES.md\",\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":\"github\",\"in\":\"parent\"}]}}}}\n";

static void a_members_change_needs_no_signature(void) {
    gate_case here;
    start_case(&here);
    commit_org(&here, MEMBERS_ADDED, NULL, "chore(org): add a member, a project and a description");
    naula_org_change change = ask_for(&here, here.root, 0, NULL);
    CHECK(change.outcome == NAULA_ORG_CHANGE_UNGATED && change.gated == 0);
    naula_org_change_release(&change);
}

static void a_rules_change_is_gated_and_local(void) {
    gate_case here;
    start_case(&here);
    commit_org(&here, RULES_MOVED, NULL, "chore(org): move the rules");
    naula_org_change change = ask_for(&here, here.root, 0, NULL);
    CHECK(change.outcome == NAULA_ORG_CHANGE_PENDING && change.gated == NAULA_ORG_GATED_RULES);
    naula_org_change_release(&change);
    expect_outcome(&here, 1, NULL, NAULA_ORG_CHANGE_ACCEPTED, "the accepted rules change");
    commit_org(&here, FIRST_ORG, here.his_key, "chore(org): move the rules back\n\n" TRAILER);
    expect_outcome(&here, 0, NULL, NAULA_ORG_CHANGE_PENDING, "one unsigned rules commit still in the range");
}

static void a_rules_or_hold_change_never_advances_on_matching_hosts(void) {
    hosts_answer hosts = {1, 1};
    gate_case here;
    start_case(&here);
    commit_org(&here, RULES_MOVED, NULL, "chore(org): move the rules");
    expect_outcome(&here, 0, &hosts, NAULA_ORG_CHANGE_PENDING, "a rules change on matching hosts");
    gate_case held;
    start_case(&held);
    commit_org(&held, HOLD_ADDED, NULL, "chore(org): hold another org");
    expect_outcome(&held, 0, &hosts, NAULA_ORG_CHANGE_PENDING, "a hold change on matching hosts");
}

static void hosts_matching_advances_only_when_every_account_is_owned_and_none_added(void) {
    gate_case here;
    start_case(&here);
    commit_org(&here, NAME_ONLY_CHANGED, NULL, "chore(org): rename spisor, keeping its account");
    hosts_answer owned = {1, 1};
    hosts_answer not_owned = {1, 0};
    hosts_answer apart = {0, 1};
    expect_outcome(&here, 0, &owned, NAULA_ORG_CHANGE_HOSTS_MATCH, "matching hosts, every account owned");
    expect_outcome(&here, 0, &not_owned, NAULA_ORG_CHANGE_PENDING, "matching hosts, an account not owned");
    expect_outcome(&here, 0, &apart, NAULA_ORG_CHANGE_PENDING, "hosts that do not match");
    gate_case added;
    start_case(&added);
    commit_org(&added, CODEBERG_ADDED, NULL, "chore(org): add a codeberg placement");
    naula_org_change change = ask_for(&added, added.root, 0, &owned);
    CHECK(change.outcome == NAULA_ORG_CHANGE_PENDING && change.account_added);
    naula_org_change_release(&change);
}

/**
 * A placement whose account changes names an account the applied state lacks: it waits for his signature or an
 * acceptance however well the hosts match, so an unsigned edit never steers his credentials into another account.
 */
static void a_changed_account_on_a_kept_placement_waits_on_matching_hosts(void) {
    hosts_answer owned = {1, 1};
    const char *const changes[] = {ACCOUNT_SPELLED, ORG_RENAMED};
    for (size_t index = 0; index < 2; index++) {
        gate_case here;
        start_case(&here);
        commit_org(&here, changes[index], NULL, "chore(org): change an account");
        naula_org_change change = ask_for(&here, here.root, 0, &owned);
        CHECK(change.outcome == NAULA_ORG_CHANGE_PENDING && change.account_added);
        naula_org_change_release(&change);
    }
}

static void a_change_whose_hosts_already_match_advances_without_prompt(void) {
    gate_case here;
    start_case(&here);
    commit_org(&here, NAME_ONLY_CHANGED, NULL, "chore(org): rename spisor, keeping its account");
    hosts_answer hosts = {1, 1};
    naula_org_change change = ask_for(&here, here.root, 0, &hosts);
    CHECK(change.outcome == NAULA_ORG_CHANGE_HOSTS_MATCH && change.pending == NULL);
    CHECK(change.gated == (NAULA_ORG_GATED_NAME | NAULA_ORG_GATED_ACCOUNTS));
    naula_org_change_release(&change);
}

static void an_applied_state_not_an_ancestor_of_the_tip_waits(void) {
    gate_case here;
    start_case(&here);
    git(here.repository, "checkout", "-q", "--orphan", "rewritten", NULL);
    commit_org(&here, FIRST_ORG, NULL, "feat(org): declare spisor again");
    git(here.repository, "branch", "-q", "-f", BRANCH, "rewritten", NULL);
    expect_outcome(&here, 0, NULL, NAULA_ORG_CHANGE_PENDING, "a rewritten history");
    expect_outcome(&here, 1, NULL, NAULA_ORG_CHANGE_ACCEPTED, "a rewritten history, accepted");
    gate_case fresh;
    start_case(&fresh);
    char other_root[1200];
    snprintf(other_root, sizeof other_root, "%s/never-initialised", fresh.folder);
    naula_org_change change = ask_for(&fresh, other_root, 0, NULL);
    CHECK(change.outcome == NAULA_ORG_CHANGE_PENDING && change.applied[0] == '\0');
    naula_org_change_release(&change);
}

static void a_signed_change_laundered_through_an_unsigned_merge_waits(void) {
    gate_case here;
    start_case(&here);
    git(here.repository, "checkout", "-q", "-b", "side", NULL);
    commit_org(&here, CODEBERG_ADDED, here.his_key, "chore(org): add a codeberg placement\n\n" TRAILER);
    git(here.repository, "checkout", "-q", BRANCH, NULL);
    commit_org(&here, MEMBERS_ADDED, NULL, "chore(org): add a member");
    git(here.repository, "merge", "-q", "--no-ff", "--no-edit", "-X", "theirs", "side", NULL);
    expect_outcome(&here, 0, NULL, NAULA_ORG_CHANGE_PENDING, "an unsigned merge carrying a signed change");
    gate_case direct;
    start_case(&direct);
    commit_org(&direct, CODEBERG_ADDED, direct.his_key, "chore(org): add a codeberg placement\n\n" TRAILER);
    expect_outcome(&direct, 0, NULL, NAULA_ORG_CHANGE_SIGNED, "the same signed change on the branch itself");
}

static void a_signed_change_replayed_from_another_repo_is_refused(void) {
    gate_case here;
    start_case(&here);
    commit_org(&here, CODEBERG_ADDED, here.his_key,
               "chore(org): add a codeberg placement\n\nNaula-Org: " OTHER_ID " " BRANCH);
    expect_outcome(&here, 0, NULL, NAULA_ORG_CHANGE_PENDING, "a trailer naming another declaring repo");
    gate_case branch;
    start_case(&branch);
    commit_org(&branch, CODEBERG_ADDED, branch.his_key,
               "chore(org): add a codeberg placement\n\nNaula-Org: " DECLARING_ID " main");
    expect_outcome(&branch, 0, NULL, NAULA_ORG_CHANGE_PENDING, "a trailer naming another branch");
    gate_case bare;
    start_case(&bare);
    commit_org(&bare, CODEBERG_ADDED, bare.his_key, "chore(org): add a codeberg placement");
    expect_outcome(&bare, 0, NULL, NAULA_ORG_CHANGE_PENDING, "a signed change with no trailer");
}

static void signers_are_never_read_from_a_root_a_repo_or_a_fetch(void) {
    gate_case here;
    start_case(&here);
    signers(&here, NULL);
    char key[2048];
    public_key(here.his_key, key, sizeof key);
    char path[1200];
    snprintf(path, sizeof path, "%s/signers", here.root);
    write_text(path, key);
    snprintf(path, sizeof path, "%s/naula", here.root);
    MAKE_FOLDER(path);
    snprintf(path, sizeof path, "%s/naula/signers", here.root);
    write_text(path, key);
    snprintf(path, sizeof path, "%s/signers", here.repository);
    write_text(path, key);
    git(here.repository, "add", "signers", NULL);
    snprintf(path, sizeof path, "%s/.git/naula-signers", here.repository);
    write_text(path, key);
    commit_org(&here, CODEBERG_ADDED, here.his_key, "chore(org): add a codeberg placement\n\n" TRAILER);
    expect_outcome(&here, 0, NULL, NAULA_ORG_CHANGE_PENDING, "an empty signers list is fully manual");
    signers(&here, here.his_key);
    expect_outcome(&here, 0, NULL, NAULA_ORG_CHANGE_SIGNED, "his key in the secrets place");
}

static void the_users_git_configuration_never_widens_the_signers(void) {
    gate_case here;
    start_case(&here);
    char key[2048];
    public_key(here.other_key, key, sizeof key);
    char line[2200];
    snprintf(line, sizeof line, "naula-signer namespaces=\"git\" %s", key);
    char widened[1200];
    snprintf(widened, sizeof widened, "%s/widened-signers", here.folder);
    write_text(widened, line);
    git(here.repository, "config", "gpg.ssh.allowedSignersFile", widened, NULL);
    const char *global = getenv("GIT_CONFIG_GLOBAL");
    CHECK(global != NULL);
    if (global != NULL) {
        char text[1400];
        snprintf(text, sizeof text, "[gpg \"ssh\"]\n\tallowedSignersFile = %s\n", widened);
        write_text(global, text);
    }
    commit_org(&here, CODEBERG_ADDED, here.other_key, "chore(org): add a codeberg placement\n\n" TRAILER);
    expect_outcome(&here, 0, NULL, NAULA_ORG_CHANGE_PENDING, "a key only the user's configuration lists");
    if (global != NULL) {
        write_text(global, "");
    }
    git(here.repository, "config", "--unset", "gpg.ssh.allowedSignersFile", NULL);
}

static void applied_state_lives_only_in_the_secrets_place(void) {
    gate_case here;
    start_case(&here);
    commit_org(&here, CODEBERG_ADDED, NULL, "chore(org): add a codeberg placement");
    char tip[65];
    head_of(here.repository, tip);
    char path[1200];
    snprintf(path, sizeof path, "%s/applied", here.root);
    write_text(path, tip);
    snprintf(path, sizeof path, "%s/.git/naula-applied", here.repository);
    write_text(path, tip);
    naula_org_change change = ask_for(&here, here.root, 0, NULL);
    CHECK(change.outcome == NAULA_ORG_CHANGE_PENDING);
    check_text(change.applied, here.applied, "the applied state read from the secrets place");
    check_text(change.tip, tip, "the true tip");
    naula_org_change_release(&change);
    record(&here, here.root, tip);
    expect_outcome(&here, 0, NULL, NAULA_ORG_CHANGE_CURRENT, "the recorded tip");
    const char *status[] = {"git", "status", "--porcelain", "--untracked-files=all", NULL};
    naula_run_result result;
    if (run_program(here.repository, status, &result)) {
        CHECK(result.output_length == 0);
        naula_run_result_release(&result);
    }
}

static void a_second_machine_converges_on_signature_or_matching_hosts(void) {
    gate_case first;
    start_case(&first);
    gate_case second = first;
    snprintf(second.root, sizeof second.root, "%s/second-root", first.folder);
    snprintf(second.secrets, sizeof second.secrets, "%s/second-secrets", first.folder);
    MAKE_FOLDER(second.root);
    MAKE_FOLDER(second.secrets);
    signers(&second, second.his_key);
    record(&second, second.root, second.applied);
    commit_org(&first, ACCOUNT_SPELLED, first.his_key, "chore(org): spell the account\n\n" TRAILER);
    expect_outcome(&first, 0, NULL, NAULA_ORG_CHANGE_SIGNED, "the first machine, by signature");
    expect_outcome(&second, 0, NULL, NAULA_ORG_CHANGE_SIGNED, "the second machine, by signature");
    char tip[65];
    head_of(first.repository, tip);
    record(&first, first.root, tip);
    record(&second, second.root, tip);
    commit_org(&first, SPELLED_NAME_CHANGED, NULL, "chore(org): rename spisor, keeping its account");
    expect_outcome(&first, 1, NULL, NAULA_ORG_CHANGE_ACCEPTED, "the first machine accepts and writes");
    hosts_answer hosts = {1, 1};
    expect_outcome(&second, 0, &hosts, NAULA_ORG_CHANGE_HOSTS_MATCH, "the second machine finds the hosts written");
}

static void a_new_placement_applies_only_on_signature_or_acceptance(void) {
    hosts_answer hosts = {1, 1};
    gate_case here;
    start_case(&here);
    commit_org(&here, FOREBAY_INSIDE, NULL, "chore(org): place forebay inside spisor");
    naula_org_change change = ask_for(&here, here.root, 0, &hosts);
    CHECK(change.outcome == NAULA_ORG_CHANGE_PENDING && change.gated == NAULA_ORG_GATED_ACCOUNTS &&
          change.account_added);
    naula_org_change_release(&change);
    expect_outcome(&here, 1, &hosts, NAULA_ORG_CHANGE_ACCEPTED, "the new placement, accepted");
    gate_case signed_case;
    start_case(&signed_case);
    commit_org(&signed_case, FOREBAY_INSIDE, signed_case.his_key, "chore(org): place forebay inside\n\n" TRAILER);
    expect_outcome(&signed_case, 0, NULL, NAULA_ORG_CHANGE_SIGNED, "the new placement, signed");
}

static const char *const VISIBILITY_PUBLIC =
    "{\"format\":2,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":\"github\"}],"
    "\"rules\":\"RULES.md\",\"visibility\":\"public\",\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":"
    "\"github\"}]}}}}\n";

static void a_visibility_change_is_gated(void) {
    gate_case here;
    start_case(&here);
    commit_org(&here, VISIBILITY_PUBLIC, NULL, "chore(org): create repos public");
    hosts_answer hosts = {1, 1};
    naula_org_change change = ask_for(&here, here.root, 0, &hosts);
    CHECK(change.outcome == NAULA_ORG_CHANGE_PENDING && change.gated == NAULA_ORG_GATED_VISIBILITY);
    naula_org_change_release(&change);
}

static void signers_others_may_read_are_refused(void) {
#if !defined(_WIN32)
    gate_case here;
    start_case(&here);
    commit_org(&here, CODEBERG_ADDED, here.his_key, "chore(org): add a codeberg placement\n\n" TRAILER);
    char path[1200];
    snprintf(path, sizeof path, "%s/signers", here.secrets);
    chmod(path, 0644);
    naula_org_change change;
    memset(&change, 0, sizeof change);
    change.size = sizeof change;
    change.root = here.root;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    CHECK(naula_org_change_applicable(here.repository, DECLARING_ID, BRANCH, here.secrets, 0, &change, &refusal) ==
          NAULA_REFUSED);
    check_text(refusal.code, "secrets-place-unsafe", "a signers list others may read");
    naula_org_change_release(&change);
#endif
}

int main(void) {
    a_members_change_needs_no_signature();
    a_rules_change_is_gated_and_local();
    a_rules_or_hold_change_never_advances_on_matching_hosts();
    hosts_matching_advances_only_when_every_account_is_owned_and_none_added();
    a_changed_account_on_a_kept_placement_waits_on_matching_hosts();
    a_change_whose_hosts_already_match_advances_without_prompt();
    an_applied_state_not_an_ancestor_of_the_tip_waits();
    a_signed_change_laundered_through_an_unsigned_merge_waits();
    a_signed_change_replayed_from_another_repo_is_refused();
    signers_are_never_read_from_a_root_a_repo_or_a_fetch();
    the_users_git_configuration_never_widens_the_signers();
    applied_state_lives_only_in_the_secrets_place();
    a_second_machine_converges_on_signature_or_matching_hosts();
    a_new_placement_applies_only_on_signature_or_acceptance();
    a_visibility_change_is_gated();
    signers_others_may_read_are_refused();
    return check_summary("org_change_test");
}
