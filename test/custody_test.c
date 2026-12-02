#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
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
#define MALLORY HOME("mallory")

static naula_providers *registry;
static int rewrite_answer;
static int rewrite_calls;
static char rewrite_was[65];
static char rewrite_becomes[65];

static int fake_accept_rewrite(void *context, const char *id, const char *was, const char *becomes) {
    (void)context;
    CHECK(strcmp(id, ID) == 0);
    rewrite_calls++;
    snprintf(rewrite_was, sizeof rewrite_was, "%s", was);
    snprintf(rewrite_becomes, sizeof rewrite_becomes, "%s", becomes);
    return rewrite_answer;
}

static naula_session *open_session(const char *cache) {
    naula_session_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.cache_directory = cache;
    options.providers = registry;
    options.token_for = fake_token;
    options.accept_rewrite = fake_accept_rewrite;
    naula_session *session = NULL;
    CHECK(naula_session_open(&options, &session, NULL) == NAULA_OK);
    return session;
}

/** Resolves the id from up to two places of `at`, the second NULL for one, in a session of its own. */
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

static const naula_verdict *verdict_for(const naula_resolution *resolution, uint64_t number) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        if (resolution->verdicts[index].home.number == number) {
            return &resolution->verdicts[index];
        }
    }
    return NULL;
}

static int verdict_is(const naula_resolution *resolution, uint64_t number, const char *code, int admitted) {
    const naula_verdict *verdict = verdict_for(resolution, number);
    if (verdict == NULL) {
        fprintf(stderr, "no verdict for forge:%llu\n", (unsigned long long)number);
        return 0;
    }
    if (strcmp(verdict->code, code) != 0 || verdict->admitted != admitted) {
        fprintf(stderr, "verdict for forge:%llu is %s (%d, %s), expected %s (%d)\n", (unsigned long long)number,
                verdict->code, verdict->admitted, verdict->detail, code, admitted);
        return 0;
    }
    return 1;
}

static int has_home(const naula_resolution *resolution, uint64_t number) {
    for (size_t index = 0; index < resolution->home_count; index++) {
        if (resolution->homes[index].number == number) {
            return 1;
        }
    }
    return 0;
}

static int tip_is(const naula_resolution *resolution, const char *commit) {
    if (strcmp(resolution->true_tip, commit) != 0) {
        fprintf(stderr, "the true tip is %s, expected %s\n", resolution->true_tip, commit);
        return 0;
    }
    return 1;
}

static int was_asked(uint64_t number) {
    char line[64];
    snprintf(line, sizeof line, "lookup -:%llu\n", (unsigned long long)number);
    return strstr(fake_forge_log(), line) != NULL;
}

/** Resolves once from `at` and expects an answer; the resolution is released. */
static void resolve_and_expect(const char *cache, const char *first, const char *second, const char *tip) {
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, first, second, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, tip));
    naula_resolution_release(&resolution);
}

static void custody_admits_a_tip_from_a_home_admitted_at_the_version_it_extends(void) {
    char cache[512];
    fake_cache_folder("custody-extends", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, first);
    resolve_and_expect(cache, "forge:1", NULL, first);
    const char *second = fake_grow("second", first, both);
    beta->development = second;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, second));
    CHECK(resolution.state == NAULA_CURRENT);
    CHECK(verdict_is(&resolution, 2, "admitted", 1));
    CHECK(verdict_is(&resolution, 1, "stale", 1));
    CHECK(has_home(&resolution, 1) && has_home(&resolution, 2) && resolution.home_count == 2);
    check_text(resolution.file.name, NAME, "the true version's file");
    naula_resolution_release(&resolution);
    (void)alpha;
}

static void a_copy_extending_the_true_tip_with_a_commit_listing_itself_is_a_copy(void) {
    char cache[512];
    fake_cache_folder("custody-copy-extends", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA, NULL));
    const char *forged = fake_grow("forged", first, fake_repo_file(NAME, ALPHA "," MALLORY, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_add_repo(NULL, 9, "mallory", NAME, forged);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:9", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    CHECK(verdict_is(&resolution, 9, "copy-of", 0));
    CHECK(verdict_is(&resolution, 1, "admitted", 1));
    CHECK(!has_home(&resolution, 9));
    naula_resolution_release(&resolution);
}

static void a_copy_listing_the_original_is_a_copy(void) {
    char cache[512];
    fake_cache_folder("custody-copy-lists", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA, NULL));
    const char *own = fake_grow("own", first, fake_repo_file(NAME, ALPHA, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_add_repo(NULL, 9, "mallory", NAME, own);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:9", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    CHECK(verdict_is(&resolution, 9, "copy-of", 0));
    naula_resolution_release(&resolution);
}

static void a_stale_home_is_reported_and_still_serves_its_commits(void) {
    char cache[512];
    fake_cache_folder("custody-stale", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    const char *second = fake_grow("second", first, both);
    fake_add_repo(NULL, 1, "alpha", NAME, second);
    fake_add_repo(NULL, 2, "beta", NAME, first);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:2", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, second));
    CHECK(verdict_is(&resolution, 2, "stale", 1));
    CHECK(has_home(&resolution, 2));
    naula_resolution_release(&resolution);
}

static void homes_diverged_stops_at_the_merge_base(void) {
    char cache[512];
    fake_cache_folder("custody-diverged", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, first);
    resolve_and_expect(cache, "forge:1", NULL, first);
    const char *shared = fake_grow("shared", first, both);
    alpha->development = fake_grow("alpha-only", shared, both);
    beta->development = fake_grow("beta-only", shared, both);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, shared));
    CHECK(verdict_is(&resolution, 1, "homes-diverged", 1));
    CHECK(verdict_is(&resolution, 2, "homes-diverged", 1));
    const naula_verdict *verdict = verdict_for(&resolution, 1);
    CHECK(verdict != NULL && strstr(verdict->detail, "merge") != NULL &&
          strstr(verdict->detail, beta->development) != NULL);
    naula_resolution_release(&resolution);
}

static void a_home_added_by_a_version_is_admitted_from_that_version(void) {
    char cache[512];
    fake_cache_folder("custody-added", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA, NULL));
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *second = fake_grow("second", first, both);
    const char *third = fake_grow("third", second, both);
    fake_add_repo(NULL, 1, "alpha", NAME, second);
    fake_add_repo(NULL, 2, "beta", NAME, third);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, third));
    CHECK(verdict_is(&resolution, 2, "admitted", 1));
    CHECK(verdict_is(&resolution, 1, "stale", 1));
    naula_resolution_release(&resolution);
}

static void a_home_dropped_by_a_version_stops_counting(void) {
    char cache[512];
    fake_cache_folder("custody-dropped", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    const char *second = fake_grow("second", first, fake_repo_file(NAME, ALPHA, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, second);
    fake_add_repo(NULL, 2, "beta", NAME, fake_grow("readd", second, both));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, second));
    CHECK(verdict_is(&resolution, 2, "copy-of", 0));
    CHECK(!has_home(&resolution, 2));
    naula_resolution_release(&resolution);
}

static void admission_is_by_number_so_a_transfer_keeps_it(void) {
    char cache[512];
    fake_cache_folder("custody-transfer", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA "," BETA, NULL));
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *moved = fake_add_repo(NULL, 2, "beta", NAME, first);
    resolve_and_expect(cache, "forge:1", NULL, first);
    const char *second = fake_grow("second", first, fake_repo_file(NAME, ALPHA "," GAMMA, NULL));
    moved->account = "gamma";
    moved->development = second;
    alpha->development = second;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, second));
    CHECK(verdict_is(&resolution, 2, "admitted", 1));
    naula_resolution_release(&resolution);
}

static void cache_keeps_the_true_tip_and_never_moves_it_back(void) {
    char cache[512];
    fake_cache_folder("custody-never-back", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    const char *second = fake_grow("second", first, both);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, second);
    fake_add_repo(NULL, 2, "beta", NAME, first);
    resolve_and_expect(cache, "forge:2", NULL, second);
    alpha->times_out = 1;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:2", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, second));
    CHECK(resolution.state == NAULA_STALE);
    naula_resolution_release(&resolution);
    alpha->times_out = 0;
    resolve_and_expect(cache, "forge:2", NULL, second);
}

static void a_merge_with_the_true_tip_as_second_parent_is_admitted(void) {
    char cache[512];
    fake_cache_folder("custody-merge", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *base = fake_grow("base", fake_root(), both);
    const char *upstream = fake_grow("upstream", base, both);
    fake_add_repo(NULL, 1, "alpha", NAME, upstream);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, upstream);
    resolve_and_expect(cache, "forge:1", NULL, upstream);
    const char *local = fake_grow("local", base, both);
    const char *pulled = fake_merge("pulled", local, upstream, both);
    beta->development = pulled;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, pulled));
    CHECK(verdict_is(&resolution, 2, "admitted", 1));
    naula_resolution_release(&resolution);
}

/** A pull merge on a home whose own line forked from V's second-parent side: its base is not on V's first parents. */
static void a_pull_merge_whose_base_is_on_the_true_tips_second_parent_is_admitted(void) {
    char cache[512];
    fake_cache_folder("custody-merge-second-side", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    const char *main_line = fake_grow("main-line", first, both);
    const char *side = fake_grow("side", first, both);
    const char *merged = fake_merge("merged", main_line, side, both);
    fake_add_repo(NULL, 1, "alpha", NAME, merged);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, merged);
    resolve_and_expect(cache, "forge:1", NULL, merged);
    const char *on_side = fake_grow("on-side", side, both);
    const char *pulled = fake_merge("pulled", on_side, merged, both);
    beta->development = pulled;
    resolve_and_expect(cache, "forge:1", NULL, pulled);
}

static void a_dropped_home_never_publishes_past_the_drop_even_to_a_reader_pinned_before_it(void) {
    char cache[512];
    char pinned[512];
    fake_cache_folder("custody-pinned-before-drop", cache, sizeof cache);
    fake_cache_folder("custody-pinned-before-drop-unheard", pinned, sizeof pinned);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, first);
    resolve_and_expect(cache, "forge:1", NULL, first);
    resolve_and_expect(pinned, "forge:1", NULL, first);
    const char *drop = fake_grow("drop", first, fake_repo_file(NAME, ALPHA, NULL));
    alpha->development = drop;
    beta->development = fake_grow("past-the-drop", drop, both);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, drop));
    CHECK(verdict_is(&resolution, 2, "copy-of", 0));
    naula_resolution_release(&resolution);
    alpha->times_out = 1;
    CHECK(resolve_at(pinned, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    CHECK(verdict_is(&resolution, 2, "copy-of", 0));
    naula_resolution_release(&resolution);
}

static void a_stated_home_counts_only_when_its_number_serves_the_repo(void) {
    char cache[512];
    fake_cache_folder("custody-serves", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA "," GAMMA, NULL));
    const char *elsewhere = fake_grow("elsewhere-root", NULL, fake_repo_file(NAME, GAMMA, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_add_repo(NULL, 3, "gamma", NAME, elsewhere);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    CHECK(!has_home(&resolution, 3) && has_home(&resolution, 1));
    CHECK(verdict_is(&resolution, 3, "not-in-history", 0));
    naula_resolution_release(&resolution);
}

static void a_home_becomes_known_only_when_a_version_states_it(void) {
    char cache[512];
    fake_cache_folder("custody-known-by-version", cache, sizeof cache);
    fake_forge_reset();
    const char *placed = fake_declaring_file(NAME, "tree", ALPHA "," BETA);
    const char *first = fake_grow("first", fake_root(), placed);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, fake_grow("beta-ahead", first, placed));
    resolve_and_expect(cache, "forge:1", NULL, first);
    CHECK(!was_asked(2));
    const char *stated = fake_grow("stated", first, fake_repo_file(NAME, ALPHA "," BETA, NULL));
    alpha->development = stated;
    const char *later = fake_grow("later", stated, fake_repo_file(NAME, ALPHA "," BETA, NULL));
    beta->development = later;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, later));
    CHECK(verdict_is(&resolution, 2, "admitted", 1));
    naula_resolution_release(&resolution);
}

static void placements_never_make_a_home_known(void) {
    char cache[512];
    fake_cache_folder("custody-placements", cache, sizeof cache);
    fake_forge_reset();
    const char *placed = fake_declaring_file(NAME, "tree", ALPHA "," BETA);
    const char *first = fake_grow("first", fake_root(), placed);
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_add_repo(NULL, 2, "beta", NAME, fake_grow("placed-ahead", first, placed));
    fake_forge_forget_log();
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    CHECK(verdict_for(&resolution, 2) == NULL && !has_home(&resolution, 2));
    CHECK(!was_asked(2));
    naula_resolution_release(&resolution);
}

static void a_known_home_an_org_drops_stays_admitted_until_the_repo_drops_it(void) {
    char cache[512];
    fake_cache_folder("custody-org-drops", cache, sizeof cache);
    fake_forge_reset();
    const char *unstated = fake_repo_file(NAME, NULL, NULL);
    const char *first = fake_grow("first", fake_root(), unstated);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, first);
    const char *declarer = fake_grow("declarer", NULL, fake_declaring_file("organization", "tree", ALPHA));
    fake_add_repo(NULL, 5, "alpha", "organization", declarer);
    resolve_and_expect(cache, "forge:1", "forge:2", first);
    const char *second = fake_grow("second", first, unstated);
    beta->development = second;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, second));
    CHECK(verdict_is(&resolution, 2, "admitted", 1));
    naula_resolution_release(&resolution);
    const char *third = fake_grow("third", second, fake_repo_file(NAME, ALPHA, NULL));
    alpha->development = third;
    beta->development = fake_grow("fourth", third, unstated);
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, third));
    CHECK(verdict_is(&resolution, 2, "copy-of", 0));
    naula_resolution_release(&resolution);
}

static void side_branches_merged_in_are_not_walked(void) {
    char cache[512];
    fake_cache_folder("custody-side-branch", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, first);
    resolve_and_expect(cache, "forge:1", NULL, first);
    const char *side = fake_grow("side", first, fake_repo_file(NAME, ALPHA, NULL));
    const char *main_line = fake_grow("main-line", first, both);
    const char *merged = fake_merge("merged", main_line, side, both);
    beta->development = merged;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, merged));
    naula_resolution_release(&resolution);
}

static void a_dropped_home_stays_dropped_when_a_later_version_states_no_homes(void) {
    char cache[512];
    fake_cache_folder("custody-sticky-drop", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA "," BETA, NULL));
    const char *drop = fake_grow("drop", first, fake_repo_file(NAME, ALPHA, NULL));
    const char *unstated = fake_repo_file(NAME, NULL, NULL);
    const char *later = fake_grow("later", drop, unstated);
    fake_add_repo(NULL, 1, "alpha", NAME, later);
    fake_add_repo(NULL, 2, "beta", NAME, fake_grow("beta-past", later, unstated));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, later));
    CHECK(verdict_is(&resolution, 2, "copy-of", 0));
    naula_resolution_release(&resolution);
}

static void neither_at_nor_cache_readmits_a_dropped_home(void) {
    char cache[512];
    fake_cache_folder("custody-no-readmit", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, first);
    resolve_and_expect(cache, "forge:1", "forge:2", first);
    const char *drop = fake_grow("drop", first, fake_repo_file(NAME, ALPHA, NULL));
    alpha->development = drop;
    beta->development = drop;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, drop));
    CHECK(verdict_is(&resolution, 2, "copy-of", 0));
    CHECK(!has_home(&resolution, 2));
    naula_resolution_release(&resolution);
    beta->development = fake_grow("beta-on", drop, both);
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, drop));
    naula_resolution_release(&resolution);
}

static void a_dropped_home_cannot_bypass_its_drop_with_a_merge_whose_first_parent_predates_it(void) {
    char cache[512];
    fake_cache_folder("custody-bypass", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    const char *drop = fake_grow("drop", first, fake_repo_file(NAME, ALPHA, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, drop);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, drop);
    resolve_and_expect(cache, "forge:1", "forge:2", drop);
    const char *before = fake_grow("before-drop", first, both);
    beta->development = fake_merge("bypass", before, drop, both);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, drop));
    CHECK(verdict_is(&resolution, 2, "copy-of", 0));
    naula_resolution_release(&resolution);
}

static void a_version_never_admits_the_home_that_publishes_it(void) {
    char cache[512];
    fake_cache_folder("custody-self-admit", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_add_repo(NULL, 2, "beta", NAME, fake_grow("self", first, fake_repo_file(NAME, ALPHA "," BETA, NULL)));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    CHECK(verdict_is(&resolution, 2, "copy-of", 0));
    naula_resolution_release(&resolution);
}

static void on_an_empty_cache_only_at_homes_advance(void) {
    char cache[512];
    char other[512];
    fake_cache_folder("custody-empty-cache", cache, sizeof cache);
    fake_cache_folder("custody-empty-cache-elsewhere", other, sizeof other);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    const char *ahead = fake_grow("ahead", first, fake_repo_file(NAME, ALPHA "," BETA, NULL));
    fake_add_repo(NULL, 2, "beta", NAME, ahead);
    resolve_and_expect(other, "forge:2", NULL, ahead);
    fake_forge_forget_log();
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    CHECK(!was_asked(2) && verdict_for(&resolution, 2) == NULL);
    naula_resolution_release(&resolution);
}

static void a_rewrite_every_live_home_serves_asks_accept_rewrite(void) {
    char cache[512];
    fake_cache_folder("custody-rewrite", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    const char *second = fake_grow("second", first, both);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, second);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, second);
    resolve_and_expect(cache, "forge:1", NULL, second);
    const char *rewritten = fake_grow("rewritten", first, both);
    alpha->development = rewritten;
    beta->development = rewritten;
    rewrite_answer = 1;
    rewrite_calls = 0;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, rewritten));
    CHECK(rewrite_calls == 1 && strcmp(rewrite_was, second) == 0 && strcmp(rewrite_becomes, rewritten) == 0);
    naula_resolution_release(&resolution);
    rewrite_calls = 0;
    resolve_and_expect(cache, "forge:1", NULL, rewritten);
    CHECK(rewrite_calls == 0);
}

static void a_refused_rewrite_fails_closed(void) {
    char cache[512];
    fake_cache_folder("custody-rewrite-refused", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file(NAME, ALPHA "," BETA, NULL);
    const char *first = fake_grow("first", fake_root(), both);
    const char *second = fake_grow("second", first, both);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, second);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, second);
    resolve_and_expect(cache, "forge:1", NULL, second);
    const char *rewritten = fake_grow("rewritten", first, both);
    alpha->development = rewritten;
    beta->development = rewritten;
    rewrite_answer = 0;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "history-rewritten", "a refused rewrite");
    CHECK(resolution.home_count == 0);
    naula_resolution_release(&resolution);
    alpha->development = second;
    resolve_and_expect(cache, "forge:1", NULL, second);
}

static void a_pending_move_keeps_its_home_admitted_until_it_lands(void) {
    char cache[512];
    fake_cache_folder("custody-pending-move", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA "," BETA, NULL));
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *moving = fake_add_repo(NULL, 2, "beta", NAME, first);
    resolve_and_expect(cache, "forge:1", NULL, first);
    const char *asks = fake_grow("asks", first, fake_repo_file(NAME, ALPHA "," GAMMA, NULL));
    alpha->development = asks;
    moving->development = asks;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, asks));
    CHECK(verdict_is(&resolution, 2, "move-pending", 1));
    naula_resolution_release(&resolution);
    const char *after = fake_grow("after", asks, fake_repo_file(NAME, ALPHA "," GAMMA, NULL));
    moving->development = after;
    resolve_and_expect(cache, "forge:1", NULL, after);
    moving->account = "gamma";
    alpha->development = after;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(verdict_is(&resolution, 2, "admitted", 1));
    naula_resolution_release(&resolution);
}

/**
 * naula's own shape: no version before the adoption states `homes`, and the adopting version names only `gamma`,
 * where no repo exists yet. The home the reader reached through its own `at` pairs with it, `move-pending`, for a
 * reader meeting the repo first at that tip and for one whose record holds the tip before it.
 */
static void a_first_homes_version_moving_to_a_new_account_keeps_the_at_home_pending(void) {
    char cache[512];
    char fresh[512];
    fake_cache_folder("custody-first-move", cache, sizeof cache);
    fake_cache_folder("custody-first-move-fresh", fresh, sizeof fresh);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), "{\"format\":1,\"importName\":\"lib\"}\n");
    fake_repo *moving = fake_add_repo(NULL, 1, "alpha", NAME, first);
    resolve_and_expect(cache, "forge:1", NULL, first);
    const char *adopts = fake_grow("adopts", first, fake_repo_file(NAME, GAMMA, NULL));
    moving->development = adopts;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, adopts));
    CHECK(verdict_is(&resolution, 1, "move-pending", 1));
    naula_resolution_release(&resolution);
    CHECK(resolve_at(fresh, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, adopts));
    CHECK(verdict_is(&resolution, 1, "move-pending", 1));
    const naula_verdict *moving_verdict = verdict_for(&resolution, 1);
    CHECK(moving_verdict != NULL && strcmp(moving_verdict->moves_to, "gamma") == 0);
    naula_resolution_release(&resolution);
}

/**
 * alpha and beta are admitted at `first`; beta alone serves a version naming only an empty gamma. A version may move
 * its publisher only, and that version pairs gamma with alpha, so beta's version is not taken.
 */
static void an_admitted_home_moves_only_itself(void) {
    char cache[512];
    fake_cache_folder("custody-moves-only-itself", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), fake_repo_file(NAME, ALPHA "," BETA, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", NAME, first);
    resolve_and_expect(cache, "forge:1", NULL, first);
    beta->development = fake_grow("hijack", first, fake_repo_file(NAME, GAMMA, NULL));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    CHECK(verdict_is(&resolution, 2, "copy-of", 0));
    CHECK(verdict_is(&resolution, 1, "admitted", 1));
    const naula_verdict *alpha_verdict = verdict_for(&resolution, 1);
    CHECK(alpha_verdict != NULL && alpha_verdict->moves_to[0] == 0);
    naula_resolution_release(&resolution);
}

/** The original named in `at` cannot be heard, the copy publishes an adoption naming empty gamma: nothing pairs. */
static void an_unheard_at_home_keeps_a_copy_from_pairing(void) {
    char cache[512];
    fake_cache_folder("custody-unheard-at-home", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), "{\"format\":1,\"importName\":\"lib\"}\n");
    fake_repo *original = fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_repo *copy = fake_add_repo(NULL, 9, "mallory", NAME, first);
    resolve_and_expect(cache, "forge:1", "forge:9", first);
    copy->development = fake_grow("adopts", first, fake_repo_file(NAME, GAMMA, NULL));
    original->times_out = 1;
    naula_resolution resolution;
    naula_refusal refusal;
    resolve_at(cache, "forge:1", "forge:9", &resolution, &refusal);
    CHECK(!has_home(&resolution, 9));
    const naula_verdict *copied = verdict_for(&resolution, 9);
    CHECK(copied == NULL || strcmp(copied->code, "move-pending") != 0);
    naula_resolution_release(&resolution);
}

/** The transfer lands: the stated account serves the repo, so it is admitted as stated and the pairing ends. */
static void a_first_homes_move_ends_once_the_transfer_lands(void) {
    char cache[512];
    fake_cache_folder("custody-first-move-lands", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), "{\"format\":1,\"importName\":\"lib\"}\n");
    const char *adopts = fake_grow("adopts", first, fake_repo_file(NAME, GAMMA, NULL));
    fake_repo *moving = fake_add_repo(NULL, 1, "alpha", NAME, adopts);
    resolve_and_expect(cache, "forge:1", NULL, adopts);
    moving->account = "gamma";
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, adopts));
    CHECK(verdict_is(&resolution, 1, "admitted", 1));
    naula_resolution_release(&resolution);
}

/**
 * A copy the reader also named in `at` adopts on top of the original's history and names `gamma`, an account it does
 * not hold: it stays a copy, and the move is never paired with the original's home, which never asked for it.
 */
static void a_copy_adopting_and_naming_an_account_it_does_not_hold_is_a_copy(void) {
    char cache[512];
    fake_cache_folder("custody-first-move-copy", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), "{\"format\":1,\"importName\":\"lib\"}\n");
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    resolve_and_expect(cache, "forge:1", NULL, first);
    const char *adopts = fake_grow("adopts", first, fake_repo_file(NAME, GAMMA, NULL));
    fake_add_repo(NULL, 9, "mallory", NAME, adopts);
    naula_resolution resolution;
    naula_refusal refusal;
    resolve_at(cache, "forge:1", "forge:9", &resolution, &refusal);
    CHECK(verdict_is(&resolution, 9, "copy-of", 0));
    CHECK(!has_home(&resolution, 9));
    const naula_verdict *original = verdict_for(&resolution, 1);
    CHECK(original == NULL || strcmp(original->code, "move-pending") != 0);
    CHECK(!has_home(&resolution, 1) || strcmp(resolution.true_tip, first) == 0);
    naula_resolution_release(&resolution);
}

/** A stated account that already holds another repo of that name is no pending move, so nothing pairs with it. */
static void a_stated_account_serving_another_repo_is_no_pending_move(void) {
    char cache[512];
    fake_cache_folder("custody-first-move-taken", cache, sizeof cache);
    fake_forge_reset();
    const char *first = fake_grow("first", fake_root(), "{\"format\":1,\"importName\":\"lib\"}\n");
    const char *adopts = fake_grow("adopts", first, fake_repo_file(NAME, GAMMA, NULL));
    fake_add_repo(NULL, 1, "alpha", NAME, adopts);
    fake_add_repo(NULL, 5, "gamma", NAME, fake_grow("other", NULL, fake_repo_file(NAME, GAMMA, NULL)));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", NULL, &resolution, &refusal) != NAULA_OK || !has_home(&resolution, 1));
    naula_resolution_release(&resolution);
}

static void an_unaccepted_org_rename_leaves_every_derived_home_where_it_is(void) {
    char cache[512];
    fake_cache_folder("custody-org-rename", cache, sizeof cache);
    fake_forge_reset();
    const char *unstated = fake_repo_file(NAME, NULL, NULL);
    const char *first = fake_grow("first", fake_root(), unstated);
    fake_add_repo(NULL, 1, "alpha", NAME, first);
    fake_add_repo(NULL, 2, "beta", NAME, first);
    const char *declared = fake_grow("declared", NULL, fake_declaring_file("organization", "tree", ALPHA "," BETA));
    fake_repo *declarer = fake_add_repo(NULL, 5, "alpha", "organization", declared);
    resolve_and_expect(cache, "forge:1", "forge:2", first);
    declarer->development = fake_grow("renamed", declared, fake_declaring_file("organization", "grove", GAMMA));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_at(cache, "forge:1", "forge:2", &resolution, &refusal) == NAULA_OK);
    CHECK(tip_is(&resolution, first));
    CHECK(has_home(&resolution, 1) && has_home(&resolution, 2) && resolution.home_count == 2);
    naula_resolution_release(&resolution);
}

int main(void) {
    CHECK(naula_providers_open(&registry) == NAULA_OK);
    CHECK(naula_providers_register(registry, fake_forge_provider(), NULL) == NAULA_OK);
    custody_admits_a_tip_from_a_home_admitted_at_the_version_it_extends();
    a_copy_extending_the_true_tip_with_a_commit_listing_itself_is_a_copy();
    a_copy_listing_the_original_is_a_copy();
    a_stale_home_is_reported_and_still_serves_its_commits();
    homes_diverged_stops_at_the_merge_base();
    a_home_added_by_a_version_is_admitted_from_that_version();
    a_home_dropped_by_a_version_stops_counting();
    admission_is_by_number_so_a_transfer_keeps_it();
    cache_keeps_the_true_tip_and_never_moves_it_back();
    a_merge_with_the_true_tip_as_second_parent_is_admitted();
    a_pull_merge_whose_base_is_on_the_true_tips_second_parent_is_admitted();
    a_dropped_home_never_publishes_past_the_drop_even_to_a_reader_pinned_before_it();
    a_stated_home_counts_only_when_its_number_serves_the_repo();
    a_home_becomes_known_only_when_a_version_states_it();
    placements_never_make_a_home_known();
    a_known_home_an_org_drops_stays_admitted_until_the_repo_drops_it();
    side_branches_merged_in_are_not_walked();
    a_dropped_home_stays_dropped_when_a_later_version_states_no_homes();
    neither_at_nor_cache_readmits_a_dropped_home();
    a_dropped_home_cannot_bypass_its_drop_with_a_merge_whose_first_parent_predates_it();
    a_version_never_admits_the_home_that_publishes_it();
    on_an_empty_cache_only_at_homes_advance();
    a_rewrite_every_live_home_serves_asks_accept_rewrite();
    a_refused_rewrite_fails_closed();
    a_pending_move_keeps_its_home_admitted_until_it_lands();
    a_first_homes_version_moving_to_a_new_account_keeps_the_at_home_pending();
    a_first_homes_move_ends_once_the_transfer_lands();
    an_admitted_home_moves_only_itself();
    an_unheard_at_home_keeps_a_copy_from_pairing();
    a_copy_adopting_and_naming_an_account_it_does_not_hold_is_a_copy();
    a_stated_account_serving_another_repo_is_no_pending_move();
    an_unaccepted_org_rename_leaves_every_derived_home_where_it_is();
    naula_providers_close(registry);
    return check_summary("custody_test");
}
