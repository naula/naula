#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <unistd.h>
#endif

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "fake_cache.h"
#include "fake_forge.h"
#include "naula/memory.h"
#include "naula/resolve.h"
#include "naula/session.h"

#ifndef NAULA_TEST_SCRATCH
#error "NAULA_TEST_SCRATCH names the folder a test may write into"
#endif

#define NAME "lib"
#define ALPHA HOME("alpha")
#define BETA HOME("beta")
#define GAMMA HOME("gamma")
#define GHOST HOME("ghost")
#define LIAR "{\"provider\":\"liar\",\"account\":\"evil\"}"
#define LIAR_NUMBER 7

enum liar_mode { LIAR_HONEST, LIAR_CYCLES, LIAR_CLAIMS_EVERYTHING };

static naula_providers *registry;
static enum liar_mode liar_mode;
static char liar_cycle_at[65];
static char liar_claims_parent_of[65];
static char liar_claims_parent[65];

static const naula_provider *forge(void) {
    return fake_forge_provider();
}

static naula_status liar_lookup(void *context, const char *host, uint64_t number, const char *token,
                                naula_repository *out, naula_refusal *refusal) {
    return forge()->lookup(context, host, number, token, out, refusal);
}

static naula_status liar_find(void *context, const char *host, const char *account, const char *name,
                              const char *token, uint64_t *number, naula_refusal *refusal) {
    return forge()->find(context, host, account, name, token, number, refusal);
}

static naula_status liar_read_file(void *context, const char *host, uint64_t number, const char *ref,
                                   const char *path, const char *token, uint8_t **bytes, size_t *length,
                                   naula_refusal *refusal) {
    return forge()->read_file(context, host, number, ref, path, token, bytes, length, refusal);
}

static naula_status liar_contains(void *context, const char *host, uint64_t number, const char *ref,
                                  const char *commit, const char *token, int *contained, naula_refusal *refusal) {
    if (liar_mode == LIAR_CLAIMS_EVERYTHING) {
        *contained = 1;
        return NAULA_OK;
    }
    return forge()->contains(context, host, number, ref, commit, token, contained, refusal);
}

static naula_status liar_commit(void *context, const char *host, uint64_t number, const char *ref, const char *token,
                                naula_commit *out, naula_refusal *refusal) {
    naula_status status = forge()->commit(context, host, number, ref, token, out, refusal);
    if (liar_mode == LIAR_CYCLES && strcmp(ref, liar_cycle_at) == 0) {
        snprintf(out->id, sizeof out->id, "%s", ref);
        snprintf(out->first_parent, sizeof out->first_parent, "%s", ref);
        out->parent_count = 1;
        return NAULA_OK;
    }
    if (liar_mode == LIAR_CLAIMS_EVERYTHING && strcmp(ref, liar_claims_parent_of) == 0) {
        snprintf(out->id, sizeof out->id, "%s", ref);
        snprintf(out->first_parent, sizeof out->first_parent, "%s", liar_claims_parent);
        out->parent_count = 1;
        return NAULA_OK;
    }
    return status;
}

static naula_status liar_list_repos(void *context, const char *host, const char *account, const char *token,
                                    naula_repository **out, size_t *count, naula_refusal *refusal) {
    return forge()->list_repos(context, host, account, token, out, count, refusal);
}

static naula_status liar_release_index(void *context, const char *host, uint64_t number, const char *tag,
                                       const char *asset, const char *token, naula_release_index *out,
                                       naula_refusal *refusal) {
    return forge()->release_index(context, host, number, tag, asset, token, out, refusal);
}

static naula_provider liar_provider(void) {
    naula_provider liar = *forge();
    liar.word = "liar";
    liar.lookup = liar_lookup;
    liar.find = liar_find;
    liar.read_file = liar_read_file;
    liar.contains = liar_contains;
    liar.commit = liar_commit;
    liar.list_repos = liar_list_repos;
    liar.release_index = liar_release_index;
    return liar;
}

static const char *any_token(void *context, const char *provider, const char *host) {
    (void)context;
    (void)provider;
    (void)host;
    return FAKE_TOKEN;
}

static naula_session *open_session(const char *cache) {
    naula_session_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.cache_directory = cache;
    options.providers = registry;
    options.token_for = any_token;
    naula_session *session = NULL;
    CHECK(naula_session_open(&options, &session, NULL) == NAULA_OK);
    return session;
}

static naula_status resolve_at(const char *cache, const char *first, const char *second,
                               naula_resolution *resolution, naula_refusal *refusal) {
    naula_place places[2];
    const char *texts[2] = {first, second};
    size_t count = 0;
    for (size_t index = 0; index < 2 && texts[index] != NULL; index++) {
        memset(&places[index], 0, sizeof places[index]);
        places[index].size = sizeof places[index];
        CHECK(naula_place_parse(texts[index], &places[index], NULL) == NAULA_OK);
        count++;
    }
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = ID;
    reference.at = places;
    reference.at_count = count;
    memset(resolution, 0, sizeof *resolution);
    resolution->size = sizeof *resolution;
    memset(refusal, 0, sizeof *refusal);
    refusal->size = sizeof *refusal;
    naula_session *session = open_session(cache);
    naula_status status = naula_resolve(session, &reference, NULL, resolution, refusal);
    naula_session_close(session);
    for (size_t index = 0; index < count; index++) {
        naula_place_release(&places[index]);
    }
    return status;
}

static int tip_is(const naula_resolution *resolution, const char *commit) {
    if (strcmp(resolution->true_tip, commit) != 0) {
        fprintf(stderr, "the true tip is %s, expected %s\n", resolution->true_tip, commit);
        return 0;
    }
    return 1;
}

static size_t count_lines_starting(const char *log, const char *prefix) {
    size_t count = 0;
    size_t length = strlen(prefix);
    for (const char *line = log; line != NULL && *line != '\0';) {
        if (strncmp(line, prefix, length) == 0) {
            count++;
        }
        line = strchr(line, '\n');
        line = line == NULL ? NULL : line + 1;
    }
    return count;
}

#if !defined(_WIN32)
static const char *running = "";

static void on_alarm(int signal_number) {
    (void)signal_number;
    fprintf(stderr, "FAIL: %s did not finish within 20 seconds: an attacker-controlled walk does not end\n", running);
    _exit(1);
}

static void bounded(const char *name) {
    running = name;
    signal(SIGALRM, on_alarm);
    alarm(20);
}

static void unbounded(void) {
    alarm(0);
}
#else
static void bounded(const char *name) {
    (void)name;
}

static void unbounded(void) {
}
#endif

/**
 * Spec 5.3 and A2: a drop is sticky. Beta, known to this consumer through `at`, is dropped. A later true version adds
 * gamma, which naula has not created yet. The move-pending rule must not pair the dropped beta with the not-yet-made
 * gamma, and beta must never publish again; here it publishes a version that names a ghost account to stay pending.
 */
static void a_dropped_home_is_never_readmitted_as_move_pending(void) {
    char cache[512];
    fake_cache_folder("attack-pending-readmit", cache, sizeof cache);
    fake_forge_reset();
    liar_mode = LIAR_HONEST;
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA "," BETA, NULL));
    const char *drop = fake_grow("drop", first, fake_repo_file(NAME, ALPHA, NULL));
    const char *add = fake_grow("add-gamma", drop, fake_repo_file(NAME, ALPHA "," GAMMA, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, add);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, drop);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, add));
    naula_resolution_release(&resolution);
    const char *evil = fake_grow("evil", add, fake_repo_file(NAME, ALPHA "," GHOST, NULL));
    beta->development = evil;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, add));
    naula_resolution_release(&resolution);
}

/** A home whose provider answers a commit as its own first parent must not hang custody (CI, the installer). */
static void a_home_answering_a_first_parent_cycle_cannot_hang_custody(void) {
    char cache[512];
    fake_cache_folder("attack-cycle", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," LIAR, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    const char *looping = fake_grow("looping", first, both);
    const char *tip = fake_grow("on-loop", looping, both);
    fake_add_repo(NULL, LIAR_NUMBER, "evil", NAME, tip);
    snprintf(liar_cycle_at, sizeof liar_cycle_at, "%s", looping);
    liar_mode = LIAR_CYCLES;
    naula_resolution resolution;
    naula_refusal refusal;
    bounded("a_home_answering_a_first_parent_cycle_cannot_hang_custody");
    naula_status status = resolve_at(cache, "forge:1", NULL, &resolution, &refusal);
    unbounded();
    if (status == NAULA_OK) {
        CHECK(tip_is(&resolution, first));
        naula_resolution_release(&resolution);
    }
    liar_mode = LIAR_HONEST;
}

/**
 * An admitted home whose provider claims its tip holds the true tip, and that the true tip's first parent is its tip,
 * must not make a commit of another history (another root) the true tip without `accept_rewrite`.
 */
static void a_home_lying_about_contains_cannot_install_another_history(void) {
    char cache[512];
    fake_cache_folder("attack-lying-contains", cache, sizeof cache);
    fake_forge_reset();
    liar_mode = LIAR_HONEST;
    const char *both = fake_repo_file(NAME, ALPHA "," LIAR, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *liar = fake_add_repo(NULL, LIAR_NUMBER, "evil", NAME, first);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    naula_resolution_release(&resolution);
    const char *alien_root = fake_root_of("0123456789abcdef0123456789abcdef01234567");
    const char *alien = fake_grow("alien", alien_root, both);
    liar->development = alien;
    snprintf(liar_claims_parent_of, sizeof liar_claims_parent_of, "%s", first);
    snprintf(liar_claims_parent, sizeof liar_claims_parent, "%s", alien);
    liar_mode = LIAR_CLAIMS_EVERYTHING;
    naula_status status = resolve_at(cache, "forge:1", NULL, &resolution, &refusal);
    liar_mode = LIAR_HONEST;
    if (status == NAULA_OK) {
        CHECK(tip_is(&resolution, first));
        naula_resolution_release(&resolution);
    }
}

/**
 * The installer reads history one request per commit, uncapped (choice 2). A repo that never states `homes` (every
 * repo once 17c derives them) is walked to its root on every resolve, so a 9,203-commit repo costs about 18,000
 * requests per resolve against GitHub's 5,000 an hour. A resolve with nothing new must cost a bounded number.
 */
static void a_resolve_with_nothing_new_is_not_a_walk_to_the_root(void) {
    char cache[512];
    fake_cache_folder("attack-walk-cost", cache, sizeof cache);
    fake_forge_reset();
    liar_mode = LIAR_HONEST;
    const char *unstated = fake_repo_file(NAME, NULL, NULL);
    const char *tip = fake_grow("c0", fake_root(), unstated);
    char label[32];
    for (int index = 1; index < 200; index++) {
        snprintf(label, sizeof label, "c%d", index);
        tip = fake_grow(label, tip, unstated);
    }
    fake_add_repo(NULL, 1, "alpha", NAME, tip);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    fake_forge_forget_log();
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, tip));
    naula_resolution_release(&resolution);
    size_t commits = count_lines_starting(fake_forge_log(), "commit ");
    size_t reads = count_lines_starting(fake_forge_log(), "read ");
    if (commits + reads > 40) {
        fprintf(stderr, "a resolve with nothing new made %zu commit and %zu file requests over 200 commits\n",
                commits, reads);
    }
    CHECK(commits + reads <= 40);
}

static int verdict_is(const naula_resolution *resolution, uint64_t number, const char *code, int admitted) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        if (verdict->home.number == number) {
            if (strcmp(verdict->code, code) != 0 || verdict->admitted != admitted) {
                fprintf(stderr, "verdict for %llu is %s (%d, %s), expected %s (%d)\n", (unsigned long long)number,
                        verdict->code, verdict->admitted, verdict->detail, code, admitted);
                return 0;
            }
            return 1;
        }
    }
    fprintf(stderr, "no verdict for %llu\n", (unsigned long long)number);
    return 0;
}

/**
 * A pending move lasts as long as the person takes to accept it, and every commit on the working branch meanwhile
 * carries the stated `homes` (the whole file is copied forward). Nine ordinary commits must not cost the moving home
 * its admission: the depth-8 cap on the previous-version recursion must not decide it.
 */
static void a_pending_move_survives_nine_commits_before_it_lands(void) {
    char cache[512];
    fake_cache_folder("attack-pending-depth", cache, sizeof cache);
    fake_forge_reset();
    liar_mode = LIAR_HONEST;
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA "," BETA, NULL));
    const char *asking = fake_repo_file(NAME, ALPHA "," GAMMA, NULL);
    const char *tip = fake_grow("asks", first, asking);
    char label[32];
    for (int index = 0; index < 9; index++) {
        snprintf(label, sizeof label, "while-pending-%d", index);
        tip = fake_grow(label, tip, asking);
    }
    fake_add_repo(NULL, 1, "alpha", NAME, tip);
    fake_add_repo(NULL, 2, "beta", NAME, tip);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, tip));
    CHECK(verdict_is(&resolution, 2, "move-pending", 1));
    naula_resolution_release(&resolution);
}

/**
 * The residual the implementer flagged. V's history merged a second root R (as spisor/platform/libs did). An admitted
 * home publishes T whose first parent is a commit of R's line that V holds, and whose second parent is V. T holds X,
 * and X is a root, but T's first-parent root is R: the repo's derived id would flip from X to R.
 */
static void a_successor_whose_first_parent_line_leads_to_another_root_is_refused(void) {
    char cache[512];
    fake_cache_folder("attack-second-root", cache, sizeof cache);
    fake_forge_reset();
    liar_mode = LIAR_HONEST;
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *x_line = fake_grow("x-line", fake_root(), both);
    const char *other_root = fake_root_of("fedcba9876543210fedcba9876543210fedcba98");
    const char *r_line = fake_grow("r-line", other_root, both);
    const char *merged = fake_merge("merge-r-in", x_line, r_line, both);
    fake_add_repo(NULL, 1, "alpha", NAME, merged);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, merged);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, merged));
    naula_resolution_release(&resolution);
    beta->development = fake_merge("flip-root", r_line, merged, both);
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, merged));
    naula_resolution_release(&resolution);
}

/**
 * First contact verifies the tip's first-parent root by walking to it, one request per commit. The installer reaches
 * GitHub anonymously at 60 requests an hour, or 5,000 with a token, so a 9,203-commit repo cannot be added at all.
 * First contact must cost a bounded number of requests, as the one `contains` and one `commit` of X it cost before.
 */
static void first_contact_is_not_a_walk_to_the_root(void) {
    char cache[512];
    fake_cache_folder("attack-first-contact-cost", cache, sizeof cache);
    fake_forge_reset();
    liar_mode = LIAR_HONEST;
    const char *file = fake_repo_file(NAME, ALPHA, NULL);
    const char *tip = fake_grow("f0", fake_root(), file);
    char label[32];
    for (int index = 1; index < 200; index++) {
        snprintf(label, sizeof label, "f%d", index);
        tip = fake_grow(label, tip, file);
    }
    fake_add_repo(NULL, 1, "alpha", NAME, tip);
    fake_forge_forget_log();
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, tip));
    naula_resolution_release(&resolution);
    size_t requests = count_lines_starting(fake_forge_log(), "commit ") +
                      count_lines_starting(fake_forge_log(), "contains ") +
                      count_lines_starting(fake_forge_log(), "read ");
    if (requests > 40) {
        fprintf(stderr, "first contact over 200 commits made %zu history requests\n", requests);
    }
    CHECK(requests <= 40);
}

int main(void) {
    CHECK(naula_providers_open(&registry) == NAULA_OK);
    CHECK(naula_providers_register(registry, fake_forge_provider(), NULL) == NAULA_OK);
    naula_provider liar = liar_provider();
    CHECK(naula_providers_register(registry, &liar, NULL) == NAULA_OK);
    a_dropped_home_is_never_readmitted_as_move_pending();
    a_home_lying_about_contains_cannot_install_another_history();
    a_resolve_with_nothing_new_is_not_a_walk_to_the_root();
    a_home_answering_a_first_parent_cycle_cannot_hang_custody();
    a_pending_move_survives_nine_commits_before_it_lands();
    a_successor_whose_first_parent_line_leads_to_another_root_is_refused();
    first_contact_is_not_a_walk_to_the_root();
    naula_providers_close(registry);
    return check_summary("custody_attack_test");
}
