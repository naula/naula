#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#include <windows.h>
#include <sys/utime.h>
#else
#include <utime.h>
#endif

#include "cache_internal.h"
#include "check.h"
#include "fake_cache.h"
#include "fake_forge.h"
#include "http_fixture.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "naula/resolve.h"
#include "naula/session.h"
#include "provider_github_hooks.h"
#include "provider_web_hooks.h"
#include "forge_hooks.h"
#include "hooks.h"

#define X256 "5e3d9c4b2a1f0e9d8c7b6a5f4e3d2c1b0a9f8e7d6c5b4a3f2e1d0c9b8a7f6e5d"
#define SSH_URL "ssh://git@example.org/alpha/lib.git"

static naula_providers *registry;
static int number_answer;
static int number_calls;
static uint64_t number_was;
static uint64_t number_becomes;
static uint64_t numbers_asked[8];

static int fake_accept_number(void *context, const char *id, const naula_home *account, uint64_t was,
                              uint64_t becomes) {
    (void)context;
    CHECK(strncmp(id, "git:", 4) == 0 && account->account != NULL);
    if (number_calls < 8) {
        numbers_asked[number_calls] = was;
    }
    number_calls++;
    number_was = was;
    number_becomes = becomes;
    return number_answer;
}

static naula_session *open_session(const char *cache, int offline) {
    naula_session_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.cache_directory = cache;
    options.providers = registry;
    options.token_for = fake_token;
    options.accept_number = fake_accept_number;
    options.offline = offline;
    naula_session *session = NULL;
    CHECK(naula_session_open(&options, &session, NULL) == NAULA_OK);
    return session;
}

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static void start_resolution(naula_resolution *resolution) {
    memset(resolution, 0, sizeof *resolution);
    resolution->size = sizeof *resolution;
}

/** Resolves `id` from up to two places of `at`, the second NULL for one, starting at `trusted` when it is set. */
static naula_status resolve_trusting(naula_session *session, const char *id, const char *first, const char *second,
                                     const char *trusted, naula_resolution *resolution, naula_refusal *refusal) {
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
    reference.id = (char *)id;
    reference.at = places;
    reference.at_count = count;
    start_resolution(resolution);
    *refusal = fresh_refusal();
    naula_status status = naula_resolve(session, &reference, trusted, resolution, refusal);
    for (size_t index = 0; index < count; index++) {
        naula_place_release(&places[index]);
    }
    return status;
}

static naula_status resolve_from(naula_session *session, const char *id, const char *first, const char *second,
                                 naula_resolution *resolution, naula_refusal *refusal) {
    return resolve_trusting(session, id, first, second, NULL, resolution, refusal);
}

static naula_status resolve_once(const char *cache, const char *id, const char *first, const char *second,
                                 naula_resolution *resolution, naula_refusal *refusal) {
    naula_session *session = open_session(cache, 0);
    naula_status status = resolve_from(session, id, first, second, resolution, refusal);
    naula_session_close(session);
    return status;
}

static int same_host(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    return strcmp(left, right) == 0;
}

static const naula_verdict *verdict_for(const naula_resolution *resolution, const char *host, uint64_t number) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_place *home = &resolution->verdicts[index].home;
        if (home->kind == NAULA_HOME_PROVIDER && home->number == number && same_host(home->host, host)) {
            return &resolution->verdicts[index];
        }
    }
    return NULL;
}

static int verdict_is(const naula_resolution *resolution, const char *host, uint64_t number, const char *code,
                      int admitted) {
    const naula_verdict *verdict = verdict_for(resolution, host, number);
    if (verdict == NULL) {
        fprintf(stderr, "no verdict for %s:%llu\n", host == NULL ? "-" : host, (unsigned long long)number);
        return 0;
    }
    if (strcmp(verdict->code, code) != 0 || verdict->admitted != admitted) {
        fprintf(stderr, "verdict for %s:%llu is %s (%d, %s), expected %s (%d)\n", host == NULL ? "-" : host,
                (unsigned long long)number, verdict->code, verdict->admitted, verdict->detail, code, admitted);
        return 0;
    }
    return 1;
}

static int has_home(const naula_resolution *resolution, const char *host, uint64_t number) {
    for (size_t index = 0; index < resolution->home_count; index++) {
        if (resolution->homes[index].number == number && same_host(resolution->homes[index].host, host)) {
            return 1;
        }
    }
    return 0;
}

/** A home serving `file` at the tip of a commit on the root, the one commit every home serving `file` shares. */
static fake_repo *serve(const char *host, uint64_t number, const char *account, const char *name, const char *file) {
    return fake_add_repo(host, number, account, name, fake_grow(file, fake_root(), file));
}

static int logged(const char *text) {
    return strstr(fake_forge_log(), text) != NULL;
}

static void admits_a_single_home_from_at(void) {
    char cache[512];
    char path[1024];
    fake_cache_folder("single", cache, sizeof cache);
    fake_forge_reset();
    fake_repo *home = serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_CURRENT && resolution.home_count == 1 && has_home(&resolution, NULL, 10));
    check_text(resolution.true_tip, home->development, "the true tip");
    check_text(resolution.file.name, "lib", "the true version's file");
    check_text(resolution.repositories[0].account, "alpha", "the home's account");
    CHECK(verdict_is(&resolution, NULL, 10, "admitted", 1));
    CHECK(resolution.cache_problem[0] == '\0');
    CHECK(fake_forge_wrong_tokens() == 0);
    naula_resolution_release(&resolution);
    fake_record_path(cache, X, "forge:10", path, sizeof path);
    char *cached = fake_read_text_file(path);
    CHECK(cached != NULL && strstr(cached, "\"number\":10") != NULL && strstr(cached, "\"alpha\"") != NULL &&
          strstr(cached, home->development) != NULL);
    naula_memory_release(cached);
}

static void rename_keeps_resolving_by_number_and_warns_pending(void) {
    fake_forge_reset();
    serve(NULL, 10, "alpha", "old-lib", fake_repo_file("lib", HOME("alpha"), NULL));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && verdict_is(&resolution, NULL, 10, "rename-pending", 1));
    check_text(resolution.file.name, "lib", "the name the file wants");
    check_text(resolution.repositories[0].name, "old-lib", "the name the host still has");
    naula_resolution_release(&resolution);
}

static void planned_move_follows_old_to_new_and_caches_it(void) {
    char cache[512];
    fake_cache_folder("planned-move", cache, sizeof cache);
    fake_forge_reset();
    const char *moved = fake_repo_file("lib", HOME_AT("new.example", "alpha") "," HOME("alpha"), NULL);
    serve(NULL, 10, "alpha", "lib", moved);
    serve("new.example", 20, "alpha", "lib", moved);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 2 && has_home(&resolution, "new.example", 20));
    naula_resolution_release(&resolution);

    naula_session *offline = open_session(cache, 1);
    fake_forge_forget_log();
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_STALE && has_home(&resolution, "new.example", 20) && resolution.home_count == 2);
    CHECK(fake_forge_log()[0] == '\0');
    naula_resolution_release(&resolution);
    naula_session_close(offline);
}

static void refuses_a_home_whose_number_changed_since_the_cache(void) {
    char cache[512];
    fake_cache_folder("number-changed", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file("lib", HOME("alpha") "," HOME_AT("second.example", "bee"), NULL);
    serve(NULL, 10, "alpha", "lib", both);
    fake_repo *second = serve("second.example", 20, "bee", "lib", both);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 2);
    naula_resolution_release(&resolution);

    second->gone = 1;
    serve("second.example", 21, "bee", "lib", both);
    for (int run = 2; run <= 4; run++) {
        fake_forge_forget_log();
        CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
        if (has_home(&resolution, "second.example", 21) || resolution.home_count != 1) {
            fprintf(stderr, "run %d: the re-registered account's repository 21 became a home\n", run);
            check_failures++;
        }
        CHECK(verdict_is(&resolution, "second.example", 21, "number-changed", 0));
        CHECK(verdict_is(&resolution, "second.example", 20, "dead-skipped", 0));
        CHECK(logged("lookup second.example:20"));
        naula_resolution_release(&resolution);
    }
}

static int first_home_is_hidden(const char *at, naula_status expected) {
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, ID, at, NULL, &resolution, &refusal) == expected);
    CHECK(resolution.verdict_count == 1);
    int hidden = resolution.verdict_count == 1 && resolution.verdicts[0].hidden;
    naula_resolution_release(&resolution);
    return hidden;
}

static void a_home_its_host_answers_not_found_for_is_hidden(void) {
    fake_forge_reset();
    fake_repo *home = serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    CHECK(!first_home_is_hidden("forge:10", NAULA_OK));
    home->gone = 1;
    CHECK(first_home_is_hidden("forge:10", NAULA_NOT_FOUND));
    home->gone = 0;
    home->times_out = 1;
    CHECK(!first_home_is_hidden("forge:10", NAULA_TIMED_OUT));
    CHECK(!first_home_is_hidden("nonesuch:5", NAULA_NOT_FOUND));
}

static void resolve_treats_a_timeout_as_unknown_not_dead(void) {
    char cache[512];
    fake_cache_folder("timeout", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file("lib", HOME("alpha") "," HOME("beta"), NULL);
    fake_repo *original = serve(NULL, 10, "alpha", "lib", both);
    fake_repo *mirror = serve(NULL, 20, "beta", "lib", both);
    original->times_out = 1;
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_TIMED_OUT);
    check_text(refusal.code, "home-unheard", "a home that only times out");
    CHECK(resolution.home_count == 0 && verdict_is(&resolution, NULL, 10, "home-unheard", 0));
    naula_resolution_release(&resolution);

    original->times_out = 0;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    mirror->times_out = 1;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_CURRENT && has_home(&resolution, NULL, 20));
    CHECK(verdict_is(&resolution, NULL, 20, "home-unheard", 1));
    naula_resolution_release(&resolution);

    mirror->times_out = 0;
    original->times_out = 1;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(has_home(&resolution, NULL, 10) && verdict_is(&resolution, NULL, 10, "home-unheard", 1));
    naula_resolution_release(&resolution);
    mirror->times_out = 1;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_STALE && has_home(&resolution, NULL, 10));
    naula_resolution_release(&resolution);
    naula_session *offline = open_session(cache, 1);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_STALE && has_home(&resolution, NULL, 10));
    naula_resolution_release(&resolution);
    naula_session_close(offline);
}

static void skips_a_dead_stated_home_and_reports_it(void) {
    char cache[512];
    fake_cache_folder("dead-listed", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file("lib", HOME("alpha") "," HOME_AT("second.example", "delta"), NULL);
    serve(NULL, 10, "alpha", "lib", both);
    fake_repo *second = serve("second.example", 20, "delta", "lib", both);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 2);
    naula_resolution_release(&resolution);

    second->gone = 1;
    for (int run = 0; run < 2; run++) {
        fake_forge_forget_log();
        CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
        CHECK(resolution.state == NAULA_CURRENT && resolution.home_count == 1 && has_home(&resolution, NULL, 10));
        CHECK(verdict_is(&resolution, "second.example", 20, "dead-skipped", 0));
        CHECK(logged("lookup second.example:20"));
        naula_resolution_release(&resolution);
    }

    CHECK(resolve_once(NULL, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && has_home(&resolution, NULL, 10));
    int found = 0;
    for (size_t index = 0; index < resolution.verdict_count; index++) {
        const naula_verdict *verdict = &resolution.verdicts[index];
        if (verdict->home.number == 0 && verdict->home.host != NULL) {
            found = 1;
            check_text(verdict->code, "unverifiable", "a stated home missing by name and never seen by number");
        }
    }
    CHECK(found);
    naula_resolution_release(&resolution);
}

static void an_unknown_provider_names_its_fix_apart_from_its_detail(void) {
    fake_forge_reset();
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, ID, "nonesuch:5", NULL, &resolution, &refusal) == NAULA_NOT_FOUND);
    check_text(refusal.code, "dead-skipped", "an at on an unknown provider");
    check_text(refusal.fix, NAULA_UNKNOWN_PROVIDER_FIX, "its fix");
    CHECK(strstr(refusal.detail, NAULA_UNKNOWN_PROVIDER_FIX) == NULL && strstr(refusal.detail, "nonesuch") != NULL);
    naula_resolution_release(&resolution);

    serve(NULL, 10, "alpha", "lib",
          fake_repo_file("lib", HOME("alpha") ",{\"provider\":\"nonesuch\",\"account\":\"x\"}", NULL));
    CHECK(resolve_once(NULL, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    int found = 0;
    for (size_t index = 0; index < resolution.verdict_count; index++) {
        const naula_verdict *verdict = &resolution.verdicts[index];
        if (verdict->home.provider != NULL && strcmp(verdict->home.provider, "nonesuch") == 0) {
            found = 1;
            check_text(verdict->code, "dead-skipped", "a stated home on an unknown provider");
            CHECK(strstr(verdict->detail, NAULA_UNKNOWN_PROVIDER_FIX) == NULL);
        }
    }
    CHECK(found);
    naula_resolution_release(&resolution);
}

static void ssh_home_is_unverifiable_never_admitted(void) {
    fake_forge_reset();
    serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha") ",{\"url\":\"" SSH_URL "\"}", NULL));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && has_home(&resolution, NULL, 10));
    int found = 0;
    for (size_t index = 0; index < resolution.verdict_count; index++) {
        const naula_verdict *verdict = &resolution.verdicts[index];
        if (verdict->home.kind == NAULA_HOME_URL) {
            found = 1;
            CHECK(verdict->admitted == 0 && strcmp(verdict->code, "unverifiable") == 0);
            check_text(verdict->home.url, SSH_URL, "the ssh home");
        }
    }
    CHECK(found);
    naula_resolution_release(&resolution);

    CHECK(resolve_once(NULL, ID, SSH_URL, NULL, &resolution, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "unverifiable", "an ssh home alone");
    CHECK(resolution.home_count == 0);
    naula_resolution_release(&resolution);
}

static void answers_stale_from_cache_offline(void) {
    char cache[512];
    fake_cache_folder("stale", cache, sizeof cache);
    fake_forge_reset();
    fake_repo *home = serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);

    naula_session *offline = open_session(cache, 1);
    fake_forge_forget_log();
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_STALE && resolution.home_count == 1 && has_home(&resolution, NULL, 10));
    check_text(resolution.true_tip, home->development, "the cached true tip");
    CHECK(resolution.file.name == NULL && fake_forge_log()[0] == '\0');
    naula_resolution_release(&resolution);
    naula_session_close(offline);

    char empty[512];
    fake_cache_folder("stale-empty", empty, sizeof empty);
    offline = open_session(empty, 1);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_UNREACHABLE);
    check_text(refusal.code, "unresolvable", "offline with nothing cached");
    naula_resolution_release(&resolution);
    naula_session_close(offline);
}

static void fork_exception_admits_a_stated_non_root_id(void) {
    fake_forge_reset();
    const char *own = fake_grow("own-first", fake_root(), NULL);
    char own_id[80];
    snprintf(own_id, sizeof own_id, "git:%s", own);
    fake_add_repo(NULL, 10, "alpha", "inventree",
                  fake_grow("stated", own, fake_repo_file("inventree", HOME("alpha"), own_id)));
    fake_add_repo(NULL, 20, "beta", "shelf", fake_grow("unstated", own, fake_repo_file("shelf", HOME("beta"), NULL)));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, own_id, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && verdict_is(&resolution, NULL, 10, "admitted", 1));
    naula_resolution_release(&resolution);

    CHECK(resolve_once(NULL, own_id, "forge:20", NULL, &resolution, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "not-in-history", "a non-root commit not stated");
    naula_resolution_release(&resolution);
}

static void sha256_id_resolves(void) {
    char cache[512];
    char path[1024];
    fake_cache_folder("sha256", cache, sizeof cache);
    fake_forge_reset();
    const char *file = fake_repo_file("lib", HOME("alpha"), NULL);
    fake_add_repo(NULL, 10, "alpha", "lib", fake_grow("wide", fake_root_of(X256), file));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, "git:" X256, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && strlen(resolution.true_tip) == 64);
    naula_resolution_release(&resolution);
    fake_record_path(cache, X256, "forge:10", path, sizeof path);
    char *cached = fake_read_text_file(path);
    CHECK(cached != NULL && strstr(cached, "git:" X256) != NULL);
    naula_memory_release(cached);
}

static void reads_the_default_branch_without_development(void) {
    fake_forge_reset();
    fake_repo *repo = fake_add_repo(NULL, 10, "alpha", "lib", NULL);
    repo->main_tip = fake_grow("on-main", fake_root(), fake_repo_file("lib", HOME("alpha"), NULL));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1);
    CHECK(logged("commit -:10 main"));
    naula_resolution_release(&resolution);

    repo->main_tip = fake_grow("unadopted", fake_root(), NULL);
    CHECK(resolve_once(NULL, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && resolution.file.name == NULL);
    naula_resolution_release(&resolution);
}

static void refuses_a_local_id_and_a_url_reference(void) {
    fake_forge_reset();
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, "local:tools", "forge:10", NULL, &resolution, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "unresolvable", "a local id");
    naula_resolution_release(&resolution);

    naula_session *session = open_session(NULL, 0);
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.url = "https://example.org/alpha/lib.git";
    start_resolution(&resolution);
    refusal = fresh_refusal();
    CHECK(naula_resolve(session, &reference, NULL, &resolution, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "unverifiable", "a url reference");
    naula_resolution_release(&resolution);
    naula_session_close(session);
    CHECK(fake_forge_log()[0] == '\0');
}

static void a_cache_that_fails_to_parse_is_absent_and_reported(void) {
    char cache[512];
    char path[1024];
    fake_cache_folder("broken-cache", cache, sizeof cache);
    fake_forge_reset();
    serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    fake_record_path(cache, X, "forge:10", path, sizeof path);
    fake_write_text_file(path, "{\"id\":\"" ID "\",\"tip\":\"" X "\",\"homes\":[{\"provider\":");

    naula_session *offline = open_session(cache, 1);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_UNREACHABLE);
    CHECK(resolution.cache_problem[0] != '\0');
    naula_resolution_release(&resolution);

    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.cache_problem[0] != '\0' && resolution.home_count == 1);
    naula_resolution_release(&resolution);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_STALE && resolution.cache_problem[0] == '\0');
    naula_resolution_release(&resolution);

    fake_write_text_file(path, "{\"at\":[\"forge:10\"],\"id\":\"" ID "\",\"homes\":[{\"state\":\"admitted\","
                               "\"provider\":\"forge\",\"account\":\"alpha\",\"number\":10,\"seen\":1}]}");
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_UNREACHABLE);
    CHECK(strstr(resolution.cache_problem, "true tip") != NULL);
    naula_resolution_release(&resolution);
    naula_session_close(offline);
}

static void session_refuses_options_smaller_than_their_first_shape(void) {
    naula_session_options options;
    memset(&options, 0, sizeof options);
    options.size = 8;
    naula_session *session = NULL;
    CHECK(naula_session_open(&options, &session, NULL) == NAULA_REFUSED && session == NULL);
}

static const char base64_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void base64(const char *text, char *out, size_t size) {
    size_t length = strlen(text);
    size_t written = 0;
    for (size_t index = 0; index < length && written + 5 < size; index += 3) {
        uint32_t group = (uint32_t)(unsigned char)text[index] << 16;
        if (index + 1 < length) {
            group |= (uint32_t)(unsigned char)text[index + 1] << 8;
        }
        if (index + 2 < length) {
            group |= (uint32_t)(unsigned char)text[index + 2];
        }
        out[written++] = base64_alphabet[(group >> 18) & 63];
        out[written++] = base64_alphabet[(group >> 12) & 63];
        out[written++] = index + 1 < length ? base64_alphabet[(group >> 6) & 63] : '=';
        out[written++] = index + 2 < length ? base64_alphabet[group & 63] : '=';
    }
    out[written] = '\0';
}

/** What GitHub serves for one repository whose development branch is one commit on the root. */
typedef struct github_home {
    char repository_route[64];
    char tip_route[96];
    char tip_commit_route[128];
    char contents_route[160];
    char compare_route[200];
    char root_route[128];
    char repository[512];
    char tip[192];
    char contents[1024];
} github_home;

static void github_home_fill(github_home *home, unsigned number, const char *account, unsigned parent,
                             const char *tip, const char *file) {
    char encoded[768];
    char parent_member[64] = "";
    if (parent != 0) {
        snprintf(parent_member, sizeof parent_member, ",\"parent\":{\"id\":%u}", parent);
    }
    snprintf(home->repository_route, sizeof home->repository_route, "/repositories/%u", number);
    snprintf(home->tip_route, sizeof home->tip_route, "/repositories/%u/commits/development", number);
    snprintf(home->tip_commit_route, sizeof home->tip_commit_route, "/repositories/%u/commits/%s", number, tip);
    snprintf(home->contents_route, sizeof home->contents_route, "/repositories/%u/contents/repo.json?ref=%s", number,
             tip);
    snprintf(home->compare_route, sizeof home->compare_route, "/repositories/%u/compare/%s...%s?per_page=1", number,
             X, tip);
    snprintf(home->root_route, sizeof home->root_route, "/repositories/%u/commits/%s", number, X);
    snprintf(home->repository, sizeof home->repository,
             "{\"id\":%u,\"name\":\"lib\",\"owner\":{\"login\":\"%s\"},\"default_branch\":\"main\","
             "\"archived\":false%s}",
             number, account, parent_member);
    snprintf(home->tip, sizeof home->tip, "{\"sha\":\"%s\",\"parents\":[{\"sha\":\"" X "\"}]}", tip);
    base64(file, encoded, sizeof encoded);
    snprintf(home->contents, sizeof home->contents, "{\"type\":\"file\",\"encoding\":\"base64\",\"content\":\"%s\"}",
             encoded);
}

static http_route route(const char *path, const char *body) {
    http_route made;
    memset(&made, 0, sizeof made);
    made.path = path;
    made.status = 200;
    made.body = body;
    made.body_length = strlen(body);
    made.declared_length = HTTP_ROUTE_BODY_LENGTH;
    return made;
}

static size_t github_routes(const github_home *home, http_route *routes) {
    static const char *const ahead = "{\"status\":\"ahead\"}";
    static const char *const root = "{\"sha\":\"" X "\",\"parents\":[]}";
    routes[0] = route(home->repository_route, home->repository);
    routes[1] = route(home->tip_route, home->tip);
    routes[2] = route(home->contents_route, home->contents);
    routes[3] = route(home->compare_route, ahead);
    routes[4] = route(home->root_route, root);
    routes[5] = route(home->tip_commit_route, home->tip);
    return 6;
}

static http_fixture *serve_http(const http_route *routes, size_t count, int web) {
    http_fixture *server = http_fixture_start(routes, count);
    CHECK(server != NULL);
    if (server != NULL) {
        char root[64];
        snprintf(root, sizeof root, "http://127.0.0.1:%u", (unsigned)http_fixture_port(server));
        if (web) {
            naula_web_use_root(root);
        } else {
            naula_github_use_api_root(root);
        }
    }
    return server;
}

static void refuses_a_github_fork_whose_parent_serves_the_id(void) {
    static github_home original;
    static github_home fork;
    fake_forge_reset();
    github_home_fill(&original, 1001, "octo", 0, "1111111111111111111111111111111111111111",
                     fake_repo_file("lib", "{\"provider\":\"github\",\"account\":\"octo\"}", NULL));
    github_home_fill(&fork, 2002, "mallory", 1001, "2222222222222222222222222222222222222222",
                     fake_repo_file("lib", "{\"provider\":\"github\",\"account\":\"mallory\"}", NULL));
    http_route routes[12];
    size_t count = github_routes(&original, routes);
    count += github_routes(&fork, routes + count);
    http_fixture *server = serve_http(routes, count, 0);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, ID, "github:2002", NULL, &resolution, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "copy-of", "a fork whose parent serves the id");
    CHECK(strstr(refusal.detail, "github:1001") != NULL);
    CHECK(resolution.home_count == 0);
    naula_resolution_release(&resolution);

    CHECK(resolve_once(NULL, ID, "github:1001", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && resolution.homes[0].number == 1001);
    if (resolution.home_count == 1) {
        check_text(resolution.repositories[0].account, "octo", "the original through GitHub");
    }
    naula_resolution_release(&resolution);
    naula_github_use_api_root(NULL);
    naula_memory_release(http_fixture_stop(server));
}

static void a_web_home_the_version_states_is_admitted(void) {
    static const char *const document = "{\"id\":\"" ID "\",\"homes\":[{\"provider\":\"web\",\"domain\":\"naula.dev\"}]}";
    fake_forge_reset();
    serve(NULL, 10, "alpha", "lib",
          fake_repo_file("lib", HOME("alpha") ",{\"provider\":\"web\",\"domain\":\"naula.dev\"}", NULL));
    http_route routes[1] = {route("/.well-known/repo-identity/" X ".json", document)};
    http_fixture *server = serve_http(routes, 1, 1);
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 2);
    int found = 0;
    for (size_t index = 0; index < resolution.verdict_count; index++) {
        const naula_verdict *verdict = &resolution.verdicts[index];
        if (verdict->home.kind == NAULA_HOME_WEB) {
            found = 1;
            if (verdict->admitted != 1 || strcmp(verdict->code, "admitted") != 0) {
                fprintf(stderr, "the web home answered %s (%d): %s\n", verdict->code, verdict->admitted,
                        verdict->detail);
                check_failures++;
            }
        }
    }
    CHECK(found);
    naula_resolution_release(&resolution);

    CHECK(resolve_once(NULL, ID, "web:naula.dev", NULL, &resolution, &refusal) == NAULA_REFUSED);
    CHECK(resolution.home_count == 0);
    naula_resolution_release(&resolution);
    naula_web_use_root(NULL);
    naula_memory_release(http_fixture_stop(server));
}

/** A record of `count` homes; the first is ADMITTED when `first_admitted`, every other is `state`. */
static void write_record_of(const char *path, const char *tip, int count, int first_admitted, const char *state) {
    static char record[32768];
    size_t used = (size_t)snprintf(record, sizeof record,
                                   "{\"at\":[\"forge:10\"],\"id\":\"" ID "\",\"tip\":\"%s\",\"stated\":\"%s\","
                                   "\"line\":\"%s\",\"root\":\"" X "\",\"homes\":[",
                                   tip, tip, tip);
    for (int index = 0; index < count; index++) {
        used += (size_t)snprintf(record + used, sizeof record - used,
                                 "%s{\"state\":\"%s\",\"provider\":\"forge\",\"account\":\"a%d\",\"number\":%d,"
                                 "\"seen\":%d}",
                                 index == 0 ? "" : ",", index == 0 && first_admitted ? "admitted" : state, index,
                                 1000 + index, 1 + index);
    }
    snprintf(record + used, sizeof record - used, "]}");
    fake_write_text_file(path, record);
}

static void the_written_record_is_always_readable(void) {
    char cache[512];
    char path[1024];
    fake_cache_folder("full-record", cache, sizeof cache);
    fake_record_path(cache, X, "forge:10", path, sizeof path);
    fake_forge_reset();
    fake_repo *home = serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    write_record_of(path, home->development, 64, 1, "admitted");
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.cache_problem[0] == '\0');
    naula_resolution_release(&resolution);
    naula_session *offline = open_session(cache, 1);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_STALE && has_home(&resolution, NULL, 10));
    CHECK(resolution.cache_problem[0] == '\0');
    naula_resolution_release(&resolution);

    fake_forge_reset();
    const char *both = fake_repo_file("lib", HOME("alpha") "," HOME("beta"), NULL);
    home = serve(NULL, 10, "alpha", "lib", both);
    serve(NULL, 20, "beta", "lib", both);
    write_record_of(path, home->development, 64, 0, "guard");
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 2 && resolution.cache_problem[0] == '\0');
    naula_resolution_release(&resolution);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.cache_problem[0] == '\0' && resolution.home_count == 2);
    naula_resolution_release(&resolution);
    naula_session_close(offline);
}

static void anchor_of(const char *const *texts, size_t count, char anchor[NAULA_CACHE_ANCHOR_SIZE]) {
    naula_place places[4];
    for (size_t index = 0; index < count; index++) {
        memset(&places[index], 0, sizeof places[index]);
        places[index].size = sizeof places[index];
        CHECK(naula_place_parse(texts[index], &places[index], NULL) == NAULA_OK);
    }
    CHECK(naula_cache_anchor(places, count, anchor) == NAULA_OK);
    for (size_t index = 0; index < count; index++) {
        naula_place_release(&places[index]);
    }
}

static void the_anchor_is_the_sorted_places_hashed(void) {
    static const char *const listed[3] = {"github:1222336612", "web:naula.dev", "gitea@git.example.com:12"};
    static const char *const reordered[3] = {"web:naula.dev", "gitea@git.example.com:12", "github:1222336612"};
    static const char *const one[1] = {"forge:10"};
    char anchor[NAULA_CACHE_ANCHOR_SIZE];
    anchor_of(listed, 3, anchor);
    check_text(anchor, "ca6e43e082b3e59c206ff2cb54cee7a4ecc279fc403bdcc4fcc343d2fc52760e",
               "sha256 of the sorted places joined by newlines");
    anchor_of(reordered, 3, anchor);
    check_text(anchor, "ca6e43e082b3e59c206ff2cb54cee7a4ecc279fc403bdcc4fcc343d2fc52760e",
               "the order of at does not change the anchor");
    anchor_of(one, 1, anchor);
    check_text(anchor, "9e602b6f27a80f1e8c1dc1b3a84d6e173e1f480d501a96767167267d0f50e5ae", "one place");
}

/** 64 copies under accounts m0 to m63, each serving one file that lists all of them. */
static void serve_sixty_four_copies(void) {
    static char list[4096];
    static char accounts[64][8];
    size_t used = 0;
    for (int index = 0; index < 64; index++) {
        snprintf(accounts[index], sizeof accounts[index], "m%d", index);
        used += (size_t)snprintf(list + used, sizeof list - used, "%s{\"provider\":\"forge\",\"account\":\"%s\"}",
                                 index == 0 ? "" : ",", accounts[index]);
    }
    const char *copies = fake_repo_file("lib", list, NULL);
    for (int index = 0; index < 64; index++) {
        serve(NULL, (uint64_t)(100 + index), accounts[index], "lib", copies);
    }
}

static void another_consumers_first_contact_never_shapes_this_answer(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("first-contact-stale", cache, sizeof cache);
    fake_forge_reset();
    fake_repo *original = serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    serve(NULL, 66, "mallory", "lib", fake_repo_file("lib", HOME("mallory"), NULL));
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    CHECK(resolve_once(cache, ID, "forge:66", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    original->times_out = 1;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_STALE && has_home(&resolution, NULL, 10) && !has_home(&resolution, NULL, 66));
    naula_resolution_release(&resolution);
    original->times_out = 0;
    naula_session *offline = open_session(cache, 1);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(has_home(&resolution, NULL, 10) && !has_home(&resolution, NULL, 66));
    naula_resolution_release(&resolution);
    naula_session_close(offline);

    fake_cache_folder("first-contact-guards", cache, sizeof cache);
    fake_forge_reset();
    const char *genuine = fake_repo_file("lib", HOME("bee") "," HOME("alpha"), NULL);
    serve(NULL, 10, "alpha", "lib", genuine);
    fake_repo *bee = serve(NULL, 20, "bee", "lib", genuine);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    serve_sixty_four_copies();
    CHECK(resolve_once(cache, ID, "forge:100", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    bee->gone = 1;
    serve(NULL, 21, "bee", "lib", genuine);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    if (has_home(&resolution, NULL, 21)) {
        fprintf(stderr, "another consumer's 64 homes evicted the guard, and the re-registered bee/lib became a home\n");
        check_failures++;
    }
    CHECK(verdict_is(&resolution, NULL, 21, "number-changed", 0));
    naula_resolution_release(&resolution);
}

static void expect_one_record(const char *label, const char *const *left, size_t left_count, const char *const *right,
                              size_t right_count) {
    char one[NAULA_CACHE_ANCHOR_SIZE];
    char two[NAULA_CACHE_ANCHOR_SIZE];
    anchor_of(left, left_count, one);
    anchor_of(right, right_count, two);
    if (strcmp(one, two) != 0) {
        fprintf(stderr, "%s: %s and %s are two records for one at\n", label, one, two);
        check_failures++;
    }
}

static void places_naming_one_home_share_one_record(void) {
    static const char *const bare[1] = {"github:7"};
    static const char *const hosted[1] = {"github@github.com:7"};
    static const char *const hosted_upper[1] = {"github@GitHub.com:7"};
    static const char *const zeros[1] = {"github:007"};
    static const char *const upper_domain[1] = {"web:Naula.dev"};
    static const char *const lower_domain[1] = {"web:naula.dev"};
    static const char *const upper_host[1] = {"gitea@Git.Example.com:12"};
    static const char *const lower_host[1] = {"gitea@git.example.com:12"};
    static const char *const twice[2] = {"github:7", "github:7"};
    static const char *const forward[2] = {"github:7", "github:8"};
    static const char *const backward[2] = {"github:8", "github@github.com:7"};
    char anchor[NAULA_CACHE_ANCHOR_SIZE];
    expect_one_record("github with and without its host", bare, 1, hosted, 1);
    expect_one_record("github's host in another case", bare, 1, hosted_upper, 1);
    expect_one_record("leading zeros", bare, 1, zeros, 1);
    expect_one_record("domain case", upper_domain, 1, lower_domain, 1);
    expect_one_record("host case", upper_host, 1, lower_host, 1);
    expect_one_record("a duplicate place", bare, 1, twice, 2);
    expect_one_record("order and a written host", forward, 2, backward, 2);
    anchor_of(bare, 1, anchor);
    check_text(anchor, "2a47f80988756f901c09a18fc3fe67263fe52b6ed0eaac9012e26bdacb426c47", "github:7");
    anchor_of(forward, 2, anchor);
    check_text(anchor, "686548fde7ce4158a664b2c83df5127a842b41aa82bc79af4c082f507e05d752", "github:7 and github:8");
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    CHECK(naula_place_parse("web:a\nb", &place, NULL) != NAULA_OK);
    naula_place_release(&place);
}

static void an_address_never_changes_the_record(void) {
    static const char *const text[1] = {"github:7"};
    char bare[NAULA_CACHE_ANCHOR_SIZE];
    char addressed[NAULA_CACHE_ANCHOR_SIZE];
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    anchor_of(text, 1, bare);
    CHECK(naula_place_parse(text[0], &place, NULL) == NAULA_OK);
    place.url = naula_memory_duplicate_text("https://github.com/intisy/one.git");
    CHECK(naula_cache_anchor(&place, 1, addressed) == NAULA_OK);
    check_text(addressed, bare, "a number with its address");
    naula_memory_release(place.url);
    place.url = naula_memory_duplicate_text("https://github.com/intisy/two.git");
    CHECK(naula_cache_anchor(&place, 1, addressed) == NAULA_OK);
    check_text(addressed, bare, "and with another one");
    naula_place_release(&place);
}

static void an_edited_at_keeps_its_lineage(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("at-changes", cache, sizeof cache);
    fake_forge_reset();
    const char *genuine = fake_repo_file("lib", HOME("bee") "," HOME("alpha") "," HOME("gamma"), NULL);
    serve(NULL, 10, "alpha", "lib", genuine);
    fake_repo *bee = serve(NULL, 20, "bee", "lib", genuine);
    serve(NULL, 30, "gamma", "lib", genuine);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    bee->gone = 1;
    serve(NULL, 21, "bee", "lib", genuine);
    CHECK(resolve_once(cache, ID, "forge:10", "forge:30", &resolution, &refusal) == NAULA_OK);
    if (has_home(&resolution, NULL, 21)) {
        fprintf(stderr, "a new at lost the guard for bee, and its re-registered repository 21 became a home\n");
        check_failures++;
    }
    CHECK(verdict_is(&resolution, NULL, 21, "number-changed", 0));
    CHECK(has_home(&resolution, NULL, 30));
    naula_resolution_release(&resolution);
}

static void a_first_contact_elsewhere_never_accepts_a_number_here(int bee_first) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder(bee_first ? "laundered-bee-first" : "laundered", cache, sizeof cache);
    fake_forge_reset();
    const char *genuine = bee_first ? fake_repo_file("lib", HOME("bee") "," HOME("alpha"), NULL)
                                    : fake_repo_file("lib", HOME("alpha") "," HOME("bee"), NULL);
    serve(NULL, 10, "alpha", "lib", genuine);
    fake_repo *bee = serve(NULL, 20, "bee", "lib", genuine);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    bee->gone = 1;
    serve(NULL, 21, "bee", "lib", genuine);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(!has_home(&resolution, NULL, 21));
    naula_resolution_release(&resolution);
    resolve_once(cache, ID, "forge:21", NULL, &resolution, &refusal);
    naula_resolution_release(&resolution);
    resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal);
    if (has_home(&resolution, NULL, 21)) {
        fprintf(stderr, "another consumer's first contact on 21 made this consumer accept it\n");
        check_failures++;
    }
    CHECK(verdict_is(&resolution, NULL, 21, "number-changed", 0));
    naula_resolution_release(&resolution);
}

static void a_copys_homes_never_evict_what_protects_an_edited_at(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("evicted", cache, sizeof cache);
    fake_forge_reset();
    const char *genuine = fake_repo_file("lib", HOME("alpha") "," HOME("bee") "," HOME("gamma"), NULL);
    serve(NULL, 10, "alpha", "lib", genuine);
    fake_repo *bee = serve(NULL, 20, "bee", "lib", genuine);
    serve(NULL, 30, "gamma", "lib", genuine);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    serve_sixty_four_copies();
    resolve_once(cache, ID, "forge:100", NULL, &resolution, &refusal);
    naula_resolution_release(&resolution);
    bee->gone = 1;
    serve(NULL, 21, "bee", "lib", genuine);
    resolve_once(cache, ID, "forge:10", "forge:30", &resolution, &refusal);
    if (has_home(&resolution, NULL, 21)) {
        fprintf(stderr, "a copy's 64 homes evicted the number that protects an edited at\n");
        check_failures++;
    }
    CHECK(verdict_is(&resolution, NULL, 21, "number-changed", 0));
    naula_resolution_release(&resolution);
}

/** The record guards bee at 20 and still holds a former mirror (40); a new `at` names the mirror first or second. */
static void a_refusal_never_lifts_a_lineage_guard_whatever_the_order(void) {
    for (int order = 0; order < 2; order++) {
        char cache[512];
        char name[32];
        naula_resolution resolution;
        naula_refusal refusal;
        snprintf(name, sizeof name, "former-mirror-%d", order);
        fake_cache_folder(name, cache, sizeof cache);
        fake_forge_reset();
        const char *with_mirror = fake_repo_file("lib", HOME("bee") "," HOME("alpha") "," HOME("mirror"), NULL);
        fake_repo *alpha = serve(NULL, 10, "alpha", "lib", with_mirror);
        fake_repo *bee = serve(NULL, 20, "bee", "lib", with_mirror);
        serve(NULL, 40, "mirror", "lib", with_mirror);
        CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
        naula_resolution_release(&resolution);
        const char *without = fake_repo_file("lib", HOME("bee") "," HOME("alpha"), NULL);
        alpha->development = fake_grow("without", alpha->development, without);
        bee->development = alpha->development;
        CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
        naula_resolution_release(&resolution);
        bee->gone = 1;
        fake_add_repo(NULL, 21, "bee", "lib", alpha->development);
        if (order == 0) {
            resolve_once(cache, ID, "forge:10", "forge:40", &resolution, &refusal);
        } else {
            resolve_once(cache, ID, "forge:40", "forge:10", &resolution, &refusal);
        }
        if (has_home(&resolution, NULL, 21)) {
            fprintf(stderr, "order %d: a refused former mirror lifted the guard, and 21 became a home\n", order);
            check_failures++;
        }
        naula_resolution_release(&resolution);
    }
}

/**
 * A victim's record holds bee at 20; bee is deleted and re-registered holding `replacement`; an install with
 * at=[replacement, 30] makes first contact with it. The victim's edited at=[10, 30] then has a lineage that disagrees
 * on bee's number. `genuine_lists_bee` 0 drops bee from the genuine homes for the first runs.
 */
static void a_disagreeing_lineage(const char *name, uint64_t replacement, int genuine_lists_bee, char *cache,
                                  size_t size, fake_repo **alpha, fake_repo **gamma) {
    naula_resolution resolution;
    naula_refusal refusal;
    char install[32];
    fake_cache_folder(name, cache, size);
    fake_forge_reset();
    const char *genuine = fake_repo_file("lib", HOME("alpha") "," HOME("bee") "," HOME("gamma"), NULL);
    *alpha = serve(NULL, 10, "alpha", "lib", genuine);
    fake_repo *bee = serve(NULL, 20, "bee", "lib", genuine);
    *gamma = serve(NULL, 30, "gamma", "lib", genuine);
    number_answer = 0;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    bee->gone = 1;
    serve(NULL, replacement, "bee", "lib", genuine);
    snprintf(install, sizeof install, "forge:%llu", (unsigned long long)replacement);
    resolve_once(cache, ID, install, "forge:30", &resolution, &refusal);
    naula_resolution_release(&resolution);
    if (!genuine_lists_bee) {
        const char *dropped = fake_repo_file("lib", HOME("alpha") "," HOME("gamma"), NULL);
        (*alpha)->development = fake_grow("dropped-bee", (*alpha)->development, dropped);
        (*gamma)->development = (*alpha)->development;
    }
    number_calls = 0;
}

static void expect_number_asked(const char *label, naula_status status, const naula_resolution *resolution,
                                uint64_t replacement, int calls) {
    const naula_verdict *disputed = NULL;
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        if (strcmp(resolution->verdicts[index].code, "number-disputed") == 0) {
            disputed = &resolution->verdicts[index];
        }
    }
    if (has_home(resolution, NULL, replacement) || status != NAULA_OK || number_calls != calls || number_was != 20 ||
        number_becomes != replacement || disputed == NULL) {
        fprintf(stderr, "%s: answered %d, %d questions (was %llu becomes %llu), %s, %s\n", label, (int)status,
                number_calls, (unsigned long long)number_was, (unsigned long long)number_becomes,
                has_home(resolution, NULL, replacement) ? "the re-registered bee is a home" : "bee refused",
                disputed == NULL ? "no home marked number-disputed" : "bee marked number-disputed");
        check_failures++;
    }
}

static void a_lineage_that_disagrees_on_a_number_asks(void) {
    char cache[512];
    fake_repo *alpha = NULL;
    fake_repo *gamma = NULL;
    naula_resolution resolution;
    naula_refusal refusal;
    static const uint64_t replacements[2] = {21, 3};
    static const char *const names[2] = {"asked-newer", "asked-older"};
    for (int scenario = 0; scenario < 2; scenario++) {
        a_disagreeing_lineage(names[scenario], replacements[scenario], 1, cache, sizeof cache, &alpha, &gamma);
        for (int run = 1; run <= 2; run++) {
            naula_status status = resolve_once(cache, ID, "forge:10", "forge:30", &resolution, &refusal);
            expect_number_asked(names[scenario], status, &resolution, replacements[scenario], run);
            naula_resolution_release(&resolution);
        }
    }

    a_disagreeing_lineage("asked-accepted", 21, 1, cache, sizeof cache, &alpha, &gamma);
    number_answer = 1;
    CHECK(resolve_once(cache, ID, "forge:10", "forge:30", &resolution, &refusal) == NAULA_OK);
    CHECK(has_home(&resolution, NULL, 21) && number_calls == 1);
    naula_resolution_release(&resolution);
    number_answer = 0;
    CHECK(resolve_once(cache, ID, "forge:10", "forge:30", &resolution, &refusal) == NAULA_OK);
    CHECK(has_home(&resolution, NULL, 21) && number_calls == 1);
    naula_resolution_release(&resolution);
}

static void a_record_never_forgets_a_number_its_lineage_disputes(void) {
    char cache[512];
    fake_repo *alpha = NULL;
    fake_repo *gamma = NULL;
    naula_resolution resolution;
    naula_refusal refusal;
    a_disagreeing_lineage("dispute-kept", 21, 0, cache, sizeof cache, &alpha, &gamma);
    CHECK(resolve_once(cache, ID, "forge:10", "forge:30", &resolution, &refusal) == NAULA_OK);
    CHECK(!has_home(&resolution, NULL, 21) && strstr(resolution.cache_problem, "until a number is accepted") != NULL);
    naula_resolution_release(&resolution);
    const char *relisted = fake_repo_file("lib", HOME("alpha") "," HOME("bee") "," HOME("gamma"), NULL);
    alpha->development = fake_grow("relisted", alpha->development, relisted);
    gamma->development = alpha->development;
    number_calls = 0;
    naula_status status = resolve_once(cache, ID, "forge:10", "forge:30", &resolution, &refusal);
    expect_number_asked("a dispute kept until bee is listed again", status, &resolution, 21, 1);
    naula_resolution_release(&resolution);
}

static void reregister_bee(const char *cache, fake_repo **bee, uint64_t number, const char *genuine) {
    naula_resolution resolution;
    naula_refusal refusal;
    char install[32];
    (*bee)->gone = 1;
    *bee = serve(NULL, number, "bee", "lib", genuine);
    snprintf(install, sizeof install, "forge:%llu", (unsigned long long)number);
    number_answer = 1;
    CHECK(resolve_once(cache, ID, install, "forge:30", &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    number_answer = 0;
}

static void a_lineage_with_several_numbers_asks_about_each(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("asked-each", cache, sizeof cache);
    fake_forge_reset();
    const char *genuine = fake_repo_file("lib", HOME("alpha") "," HOME("bee") "," HOME("gamma"), NULL);
    serve(NULL, 10, "alpha", "lib", genuine);
    fake_repo *bee = serve(NULL, 20, "bee", "lib", genuine);
    serve(NULL, 30, "gamma", "lib", genuine);
    number_answer = 0;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    reregister_bee(cache, &bee, 21, genuine);
    reregister_bee(cache, &bee, 22, genuine);

    number_calls = 0;
    memset(numbers_asked, 0, sizeof numbers_asked);
    naula_status status = resolve_once(cache, ID, "forge:10", "forge:30", &resolution, &refusal);
    int asked_twenty = numbers_asked[0] == 20 || numbers_asked[1] == 20;
    int asked_twenty_one = numbers_asked[0] == 21 || numbers_asked[1] == 21;
    if (status != NAULA_OK || number_calls != 2 || !asked_twenty || !asked_twenty_one || number_becomes != 22 ||
        has_home(&resolution, NULL, 22)) {
        fprintf(stderr, "several lineage numbers: answered %d, %d questions (%llu, %llu)\n", (int)status, number_calls,
                (unsigned long long)numbers_asked[0], (unsigned long long)numbers_asked[1]);
        check_failures++;
    }
    naula_resolution_release(&resolution);
}

static void a_long_cache_folder_keeps_the_cause_of_a_cache_problem(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("long-", cache, sizeof cache);
    CHECK(strlen(cache) < 200);
    size_t length = strlen(cache);
    while (length < 200) {
        cache[length++] = 'x';
    }
    cache[length] = '\0';
    fake_write_text_file(cache, "a file where the cache folder should be");
    fake_forge_reset();
    serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    const char *problem = resolution.cache_problem;
    if (strstr(problem, "could not be written") == NULL || strstr(problem, "identities/" X "-") == NULL ||
        strstr(problem, cache) != NULL) {
        fprintf(stderr, "a long cache folder: the cache problem reads \"%s\"\n", problem);
        check_failures++;
    }
    naula_resolution_release(&resolution);
    remove(cache);
}

static void a_record_for_another_at_is_ignored_and_kept(void) {
    char cache[512];
    char path[1024];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("foreign-record", cache, sizeof cache);
    fake_record_path(cache, X, "forge:10", path, sizeof path);
    fake_forge_reset();
    serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    static const char *const foreign =
        "{\"at\":[\"forge:66\"],\"id\":\"" ID "\",\"tip\":\"" X "\",\"stated\":\"\","
        "\"homes\":[{\"state\":\"admitted\",\"provider\":"
        "\"forge\",\"account\":\"mallory\",\"number\":66,\"seen\":1}]}";
    fake_write_text_file(path, foreign);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(strstr(resolution.cache_problem, "another at") != NULL && !has_home(&resolution, NULL, 66));
    naula_resolution_release(&resolution);
    char *kept = fake_read_text_file(path);
    check_text(kept, foreign, "a record for another at is never overwritten");
    naula_memory_release(kept);
    naula_session *offline = open_session(cache, 1);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_UNREACHABLE);
    CHECK(!has_home(&resolution, NULL, 66));
    naula_resolution_release(&resolution);
    naula_session_close(offline);
}

static void one_run_of_404s_never_demotes_an_admitted_home(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("one-bad-run", cache, sizeof cache);
    fake_forge_reset();
    const char *moved = fake_repo_file("lib", HOME_AT("new.example", "alpha") "," HOME("alpha"), NULL);
    fake_repo *old_home = serve(NULL, 10, "alpha", "lib", moved);
    fake_repo *new_home = serve("new.example", 20, "alpha", "lib", moved);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    old_home->gone = 1;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(has_home(&resolution, "new.example", 20));
    naula_resolution_release(&resolution);
    new_home->gone = 1;
    resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal);
    CHECK(!has_home(&resolution, "new.example", 20) || resolution.state == NAULA_STALE);
    naula_resolution_release(&resolution);
    new_home->gone = 0;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    if (!has_home(&resolution, "new.example", 20)) {
        fprintf(stderr, "one run of 404s ended the consumer's only way to its repository\n");
        check_failures++;
    }
    naula_resolution_release(&resolution);
}

static void a_relative_cache_folder_is_refused(void) {
    naula_session_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.cache_directory = "relative/cache";
    naula_session *session = NULL;
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_session_open(&options, &session, &refusal) == NAULA_REFUSED && session == NULL);
    check_text(refusal.code, "invalid_options", "a relative cache folder");
}

#if defined(_WIN32)
static void windows_cache_folders_in_every_form(void) {
    char base[512];
    char deep[2048];
    wchar_t wide[4096];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("forms", base, sizeof base);
    CreateDirectoryA(base, NULL);
    snprintf(deep, sizeof deep, "%s", base);
    for (int level = 0; level < 6; level++) {
        size_t length = strlen(deep);
        snprintf(deep + length, sizeof deep - length, "/%s", "a-folder-name-that-is-forty-characters-x");
        int written = swprintf(wide, sizeof wide / sizeof wide[0], L"\\\\?\\%hs", deep);
        for (int index = 4; written > 0 && wide[index] != L'\0'; index++) {
            wide[index] = wide[index] == L'/' ? L'\\' : wide[index];
        }
        CreateDirectoryW(wide, NULL);
    }
    fake_forge_reset();
    serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    CHECK(resolve_once(deep, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.cache_problem[0] == '\0');
    naula_resolution_release(&resolution);
    naula_session *offline = open_session(deep, 1);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_STALE);
    naula_resolution_release(&resolution);
    naula_session_close(offline);

    char prefixed[1024];
    snprintf(prefixed, sizeof prefixed, "\\\\?\\%s", base);
    for (char *at = prefixed + 4; *at != '\0'; at++) {
        *at = *at == '/' ? '\\' : *at;
    }
    CHECK(resolve_once(prefixed, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    if (resolution.cache_problem[0] != '\0') {
        fprintf(stderr, "a cache folder written with the long path prefix was not written: %s\n",
                resolution.cache_problem);
        check_failures++;
    }
    naula_resolution_release(&resolution);
    offline = open_session(prefixed, 1);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    naula_session_close(offline);
}
#endif

static void a_number_that_answered_gone_is_asked_again(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("asked-again", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file("lib", HOME("beta") "," HOME("alpha"), NULL);
    fake_repo *original = serve(NULL, 10, "alpha", "lib", both);
    serve(NULL, 20, "beta", "lib", both);
    CHECK(resolve_once(cache, ID, "forge:20", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    original->gone = 1;
    CHECK(resolve_once(cache, ID, "forge:20", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(verdict_is(&resolution, NULL, 10, "dead-skipped", 0));
    naula_resolution_release(&resolution);

    original->gone = 0;
    fake_forge_forget_log();
    CHECK(resolve_once(cache, ID, "forge:20", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(logged("lookup -:10") && resolution.home_count == 2);
    naula_resolution_release(&resolution);

    original->gone = 1;
    CHECK(resolve_once(cache, ID, "forge:20", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    serve(NULL, 11, "alpha", "lib", both);
    CHECK(resolve_once(cache, ID, "forge:20", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(!has_home(&resolution, NULL, 11) && verdict_is(&resolution, NULL, 11, "number-changed", 0));
    naula_resolution_release(&resolution);
}

static void a_dead_at_starts_from_the_new_home_the_record_keeps(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("dead-at", cache, sizeof cache);
    fake_forge_reset();
    const char *moved = fake_repo_file("lib", HOME_AT("new.example", "alpha") "," HOME("alpha"), NULL);
    fake_repo *old_home = serve(NULL, 10, "alpha", "lib", moved);
    serve("new.example", 20, "alpha", "lib", moved);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    old_home->gone = 1;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && has_home(&resolution, "new.example", 20));
    naula_resolution_release(&resolution);
    naula_session *offline = open_session(cache, 1);
    CHECK(resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && has_home(&resolution, "new.example", 20));
    naula_resolution_release(&resolution);
    naula_session_close(offline);
}

static void set_written_time(const char *path, time_t when) {
#if defined(_WIN32)
    struct _utimbuf times = {when, when};
    CHECK(_utime(path, &times) == 0);
#else
    struct utimbuf times = {when, when};
    CHECK(utime(path, &times) == 0);
#endif
}

static int file_exists(const char *path) {
    FILE *file = fake_open_file(path, "rb");
    if (file != NULL) {
        fclose(file);
    }
    return file != NULL;
}

static void a_record_past_max_path_is_written(void) {
    char name[220];
    char cache[1024];
    memset(name, 'l', 200);
    name[200] = '\0';
    fake_cache_folder(name, cache, sizeof cache);
    fake_forge_reset();
    const char *file = fake_repo_file("lib", HOME("alpha"), NULL);
    fake_add_repo(NULL, 10, "alpha", "lib", fake_grow("deep", fake_root_of(X256), file));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, "git:" X256, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    if (resolution.cache_problem[0] != '\0') {
        fprintf(stderr, "a record %zu characters deep was not written: %s\n", strlen(cache) + 96,
                resolution.cache_problem);
        check_failures++;
    }
    naula_resolution_release(&resolution);
    naula_session *offline = open_session(cache, 1);
    CHECK(resolve_from(offline, "git:" X256, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.state == NAULA_STALE && resolution.home_count == 1);
    naula_resolution_release(&resolution);
    naula_session_close(offline);
}

static void a_writer_removes_temporary_files_left_behind(void) {
    char cache[512];
    char old_temporary[1024];
    char new_temporary[1024];
    fake_cache_folder("temporaries", cache, sizeof cache);
    fake_forge_reset();
    serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    fake_record_path(cache, X, "forge:10", old_temporary, sizeof old_temporary);
    fake_record_path(cache, X, "forge:10", new_temporary, sizeof new_temporary);
    strcat(old_temporary, ".1.1.tmp");
    strcat(new_temporary, ".2.2.tmp");
    fake_write_text_file(old_temporary, "{");
    fake_write_text_file(new_temporary, "{");
    set_written_time(old_temporary, time(NULL) - 7200);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    CHECK(!file_exists(old_temporary));
    CHECK(file_exists(new_temporary));
    fake_remove_file(new_temporary);
}

static naula_status resolve_counted(naula_session *session, const naula_reference *reference,
                                    naula_resolution *resolution, uint64_t fail_at) {
    naula_refusal refusal = fresh_refusal();
    start_resolution(resolution);
    naula_memory_fail_at(fail_at);
    return naula_resolve(session, reference, NULL, resolution, &refusal);
}

/** Fails every allocation one resolution makes, once each, after two runs that settle what the cache holds. */
static void fails_cleanly(naula_session *session, const char *first, const char *second, naula_status expected,
                          const char *label) {
    naula_place places[2];
    const char *texts[2] = {first, second};
    size_t place_count = second == NULL ? 1 : 2;
    for (size_t index = 0; index < place_count; index++) {
        memset(&places[index], 0, sizeof places[index]);
        places[index].size = sizeof places[index];
        CHECK(naula_place_parse(texts[index], &places[index], NULL) == NAULA_OK);
    }
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = ID;
    reference.at = places;
    reference.at_count = place_count;
    naula_resolution resolution;
    resolve_counted(session, &reference, &resolution, 0);
    naula_resolution_release(&resolution);
    naula_status settled = resolve_counted(session, &reference, &resolution, 0);
    uint64_t attempts = naula_memory_attempts();
    if (settled != expected) {
        fprintf(stderr, "%s: answered %d, expected %d\n", label, (int)settled, (int)expected);
        check_failures++;
    }
    naula_resolution_release(&resolution);
    CHECK(attempts > 0);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        naula_status status = resolve_counted(session, &reference, &resolution, attempt);
        naula_memory_fail_at(0);
        if (status != NAULA_OUT_OF_MEMORY || resolution.homes != NULL || resolution.verdicts != NULL ||
            resolution.file.name != NULL || resolution.repositories != NULL) {
            fprintf(stderr, "%s: failing allocation %llu answered %d\n", label, (unsigned long long)attempt,
                    (int)status);
            check_failures++;
        }
        naula_resolution_release(&resolution);
    }
    for (size_t index = 0; index < place_count; index++) {
        naula_place_release(&places[index]);
    }
}

static void fails_cleanly_in_a_session(const char *cache, int offline, const char *first, naula_status expected,
                                       const char *label) {
    naula_session *session = open_session(cache, offline);
    fails_cleanly(session, first, NULL, expected, label);
    naula_session_close(session);
}

static void out_of_memory_on_the_cache_paths(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;

    fake_cache_folder("oom-stale", cache, sizeof cache);
    fake_forge_reset();
    fake_repo *home = serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    home->times_out = 1;
    fails_cleanly_in_a_session(cache, 0, "forge:10", NAULA_OK, "stale while a home times out");
    fails_cleanly_in_a_session(cache, 1, "forge:10", NAULA_OK, "stale offline");

    fake_cache_folder("oom-number-changed", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file("lib", HOME("alpha") "," HOME_AT("second.example", "bee"), NULL);
    serve(NULL, 10, "alpha", "lib", both);
    fake_repo *second = serve("second.example", 20, "bee", "lib", both);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    second->gone = 1;
    serve("second.example", 21, "bee", "lib", both);
    fails_cleanly_in_a_session(cache, 0, "forge:10", NAULA_OK, "a number changed since the cache");

    fake_cache_folder("oom-at-changes", cache, sizeof cache);
    fake_forge_reset();
    const char *genuine = fake_repo_file("lib", HOME("bee") "," HOME("alpha") "," HOME("gamma"), NULL);
    serve(NULL, 10, "alpha", "lib", genuine);
    fake_repo *bee = serve(NULL, 20, "bee", "lib", genuine);
    serve(NULL, 30, "gamma", "lib", genuine);
    CHECK(resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    bee->gone = 1;
    serve(NULL, 21, "bee", "lib", genuine);
    naula_session *session = open_session(cache, 0);
    fails_cleanly(session, "forge:10", "forge:30", NAULA_OK, "a new at read through its lineage");
    naula_session_close(session);
}

static void out_of_memory_on_the_custody_and_fork_paths(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_forge_reset();
    fake_repo *original = serve(NULL, 1, "root", "lib", fake_repo_file("lib", HOME("root"), NULL));
    fake_repo *fork = serve(NULL, 2, "fork", "lib", fake_repo_file("lib", HOME("fork"), NULL));
    fork->fork_parent = original->number;
    fails_cleanly_in_a_session(NULL, 0, "forge:2", NAULA_REFUSED, "a fork whose parent serves the id");

    fake_cache_folder("oom-custody", cache, sizeof cache);
    fake_forge_reset();
    const char *both = fake_repo_file("lib", HOME("alpha") "," HOME("beta"), NULL);
    const char *first = fake_grow("first", fake_root(), both);
    fake_repo *alpha = fake_add_repo(NULL, 1, "alpha", "lib", first);
    fake_repo *beta = fake_add_repo(NULL, 2, "beta", "lib", first);
    CHECK(resolve_once(cache, ID, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
    const char *drop = fake_grow("drop", first, fake_repo_file("lib", HOME("alpha"), NULL));
    alpha->development = fake_merge("merged", fake_grow("local", first, both), drop,
                                    fake_repo_file("lib", HOME("alpha"), NULL));
    beta->development = fake_grow("past", drop, both);
    fails_cleanly_in_a_session(cache, 0, "forge:1", NAULA_OK, "custody past a drop and a merge");
}

static void out_of_memory_is_answered_at_every_allocation(void) {
    char cache[512];
    fake_forge_reset();
    const char *both =
        fake_repo_file("lib", HOME("alpha") "," HOME_AT("second.example", "beta") ",{\"url\":\"" SSH_URL "\"}", NULL);
    serve(NULL, 10, "alpha", "old-lib", both);
    serve("second.example", 20, "beta", "lib", both);
    fails_cleanly_in_a_session(NULL, 0, "forge:10", NAULA_OK, "without a cache");
    fake_cache_folder("out-of-memory", cache, sizeof cache);
    fails_cleanly_in_a_session(cache, 0, "forge:10", NAULA_OK, "with a cache");
    out_of_memory_on_the_cache_paths();
    out_of_memory_on_the_custody_and_fork_paths();

    naula_session_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.cache_directory = cache;
    naula_memory_fail_at(0);
    naula_session *session = NULL;
    CHECK(naula_session_open(&options, &session, NULL) == NAULA_OK);
    uint64_t attempts = naula_memory_attempts();
    naula_session_close(session);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        session = NULL;
        naula_memory_fail_at(attempt);
        naula_status status = naula_session_open(&options, &session, NULL);
        naula_memory_fail_at(0);
        CHECK(status == NAULA_OUT_OF_MEMORY && session == NULL);
        naula_session_close(session);
    }
}

static void expect_start(const char *label, naula_status status, const naula_resolution *resolution,
                         naula_trust_start expected) {
    if (status != NAULA_OK || resolution->trust_start != (uint32_t)expected) {
        fprintf(stderr, "%s: answered %d, trust started at %s, expected %s\n", label, (int)status,
                naula_trust_start_text(resolution->trust_start), naula_trust_start_text(expected));
        check_failures++;
    }
}

static void says_where_trust_started(void) {
    char cache[512];
    naula_resolution resolution;
    naula_refusal refusal;
    fake_cache_folder("trust-start", cache, sizeof cache);
    fake_forge_reset();
    const char *genuine = fake_repo_file("lib", HOME("alpha") "," HOME("gamma"), NULL);
    fake_repo *alpha = serve(NULL, 10, "alpha", "lib", genuine);
    serve(NULL, 30, "gamma", "lib", genuine);

    naula_status status = resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal);
    expect_start("an at with no record and no lineage", status, &resolution, NAULA_START_FIRST_CONTACT);
    naula_resolution_release(&resolution);

    status = resolve_once(cache, ID, "forge:10", NULL, &resolution, &refusal);
    expect_start("an at with its own record", status, &resolution, NAULA_START_RECORD);
    naula_resolution_release(&resolution);

    status = resolve_once(cache, ID, "forge:10", "forge:30", &resolution, &refusal);
    expect_start("an edited at with a record to grow from", status, &resolution, NAULA_START_LINEAGE);
    naula_resolution_release(&resolution);

    naula_session *offline = open_session(cache, 1);
    status = resolve_from(offline, ID, "forge:10", NULL, &resolution, &refusal);
    CHECK(resolution.state == NAULA_STALE);
    expect_start("a stale answer from the record", status, &resolution, NAULA_START_RECORD);
    naula_resolution_release(&resolution);
    naula_session_close(offline);

    naula_session *session = open_session(NULL, 0);
    status = resolve_trusting(session, ID, "forge:10", NULL, alpha->development, &resolution, &refusal);
    expect_start("a trusted commit a home holds", status, &resolution, NAULA_START_TRUSTED);
    naula_resolution_release(&resolution);
    status = resolve_trusting(session, ID, "forge:10", NULL, X256, &resolution, &refusal);
    expect_start("a trusted commit no home holds", status, &resolution, NAULA_START_FIRST_CONTACT);
    naula_resolution_release(&resolution);
    naula_session_close(session);

    check_text(naula_trust_start_text(NAULA_START_NONE), "none", "no start");
    check_text(naula_trust_start_text(NAULA_START_FIRST_CONTACT), "first-contact", "the spec's word");
}

/** A caller holding the first shape is answered within it: nothing past `cache_problem` is written. */
static void a_first_shape_resolution_is_never_written_past(void) {
    fake_forge_reset();
    serve(NULL, 10, "alpha", "lib", fake_repo_file("lib", HOME("alpha"), NULL));
    size_t first = offsetof(naula_resolution, cache_problem) + sizeof ((naula_resolution *)0)->cache_problem;
    size_t guard = sizeof(naula_resolution) - first + 64;
    unsigned char *block = malloc(first + guard);
    CHECK(block != NULL);
    if (block == NULL) {
        return;
    }
    memset(block, 0xAB, first + guard);
    naula_resolution *resolution = (naula_resolution *)block;
    resolution->size = (uint32_t)first;
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    CHECK(naula_place_parse("forge:10", &place, NULL) == NAULA_OK);
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = ID;
    reference.at = &place;
    reference.at_count = 1;
    naula_refusal refusal = fresh_refusal();
    naula_session *session = open_session(NULL, 0);
    CHECK(naula_resolve(session, &reference, NULL, resolution, &refusal) == NAULA_OK);
    naula_session_close(session);
    naula_place_release(&place);
    naula_resolution_release(resolution);
    size_t written = 0;
    for (size_t index = first; index < first + guard; index++) {
        written += block[index] != 0xAB;
    }
    if (written != 0) {
        fprintf(stderr, "a first-shape resolution had %zu bytes written past its end\n", written);
        check_failures++;
    }
    free(block);
}

/** The repo `lib` of account alpha at forge:1, and the commit its version is, in a fresh forge. */
static const char *serve_lib_in_alpha(void) {
    fake_forge_reset();
    const char *first = fake_grow("lib-first", fake_root(), fake_repo_file("lib", NULL, NULL));
    fake_add_repo(NULL, 1, "alpha", "lib", first);
    return first;
}

static void expect_contested(const char *cache, const char *first, const char *second, uint64_t rival,
                             const char *label) {
    naula_resolution resolution;
    naula_refusal refusal;
    naula_status status = resolve_once(cache, ID, first, second, &resolution, &refusal);
    if (status != NAULA_REFUSED || strcmp(refusal.code, "id-contested") != 0) {
        fprintf(stderr, "%s: answered %d %s: %s\n", label, (int)status, refusal.code, refusal.detail);
        check_failures++;
    }
    CHECK(resolution.home_count == 0);
    CHECK(verdict_is(&resolution, NULL, 1, "id-contested", 0));
    CHECK(verdict_is(&resolution, NULL, rival, "id-contested", 0));
    naula_resolution_release(&resolution);
}

/** The record of `lib`'s own `at` in `cache`, as a consumer of forge:1 alone leaves it. */
static void record_lib(const char *cache) {
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(cache, ID, "forge:1", NULL, &resolution, &refusal) == NAULA_OK);
    naula_resolution_release(&resolution);
}

/**
 * The live proof's C (records/2026-12-04-naula-live-proof.md, finding 2): a second repo of the same account serving
 * the history as it is. One account holds one repo of an id, so it is contested, never a rename pending.
 */
static void a_second_repo_of_one_account_serving_the_id_is_contested(void) {
    char cache[512];
    fake_cache_folder("contested-copy", cache, sizeof cache);
    const char *first = serve_lib_in_alpha();
    fake_add_repo(NULL, 3, "alpha", "lib-copy", first);
    expect_contested(NULL, "forge:3", NULL, 3, "the copy alone at first contact");
    expect_contested(NULL, "forge:1", "forge:3", 3, "the repo and the copy at first contact");
    record_lib(cache);
    expect_contested(cache, "forge:3", NULL, 3, "the copy alone beside the root's cache");
    expect_contested(cache, "forge:1", "forge:3", 3, "the repo and the copy from its lineage");
    fake_add_repo(NULL, 4, "alpha", "lib-copy-two", first);
    const char *texts[3] = {"forge:1", "forge:3", "forge:4"};
    naula_place places[3];
    for (size_t index = 0; index < 3; index++) {
        memset(&places[index], 0, sizeof places[index]);
        places[index].size = sizeof places[index];
        CHECK(naula_place_parse(texts[index], &places[index], NULL) == NAULA_OK);
    }
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = ID;
    reference.at = places;
    reference.at_count = 3;
    naula_resolution resolution;
    start_resolution(&resolution);
    naula_refusal refusal = fresh_refusal();
    naula_session *session = open_session(NULL, 0);
    CHECK(naula_resolve(session, &reference, NULL, &resolution, &refusal) == NAULA_REFUSED);
    naula_session_close(session);
    for (size_t index = 0; index < 3; index++) {
        naula_place_release(&places[index]);
    }
    CHECK(verdict_is(&resolution, NULL, 1, "id-contested", 0));
    CHECK(verdict_is(&resolution, NULL, 3, "id-contested", 0));
    CHECK(verdict_is(&resolution, NULL, 4, "id-contested", 0));
    naula_resolution_release(&resolution);
}

/**
 * The live proof's E (finding 3, H1 inside one account): a copy in the repo's own account serving its history plus a
 * commit renaming the repo to itself. Lineage never follows it to that commit.
 */
static void a_copy_extending_the_history_in_one_account_is_never_followed(void) {
    char cache[512];
    fake_cache_folder("contested-extends", cache, sizeof cache);
    const char *first = serve_lib_in_alpha();
    fake_add_repo(NULL, 5, "alpha", "lib-e", fake_grow("lib-e-names-itself", first, fake_repo_file("lib-e", NULL, NULL)));
    expect_contested(NULL, "forge:1", "forge:5", 5, "the repo and the extending copy at first contact");
    expect_contested(NULL, "forge:5", "forge:1", 5, "the extending copy named first");
    record_lib(cache);
    expect_contested(cache, "forge:1", "forge:5", 5, "the repo and the extending copy from its lineage");
}

/** A genuine rename is one number whose name changed: a free new name, or one an unrelated repo holds, stays pending. */
static void a_rename_beside_an_unrelated_repo_of_its_new_name_stays_pending(void) {
    fake_forge_reset();
    serve(NULL, 10, "alpha", "old-lib", fake_repo_file("lib", HOME("alpha"), NULL));
    const char *other_root = fake_root_of("fedcba9876543210fedcba9876543210fedcba98");
    fake_add_repo(NULL, 11, "alpha", "lib", fake_grow("unrelated", other_root, fake_repo_file("lib", NULL, NULL)));
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_once(NULL, ID, "forge:10", NULL, &resolution, &refusal) == NAULA_OK);
    CHECK(resolution.home_count == 1 && verdict_is(&resolution, NULL, 10, "rename-pending", 1));
    naula_resolution_release(&resolution);
}

/** The installer's history over the providers (src/history_provider.c), which a test widens with `root`. */
void naula_history_over_providers(naula_session *session, naula_history *history);

static naula_status root_answer;
static const char *root_answered;

static naula_status answer_root(void *context, const naula_place *home, const char *ref, char root[65],
                                naula_refusal *refusal) {
    (void)context;
    (void)home;
    (void)ref;
    if (root_answer != NAULA_OK) {
        naula_refuse(refusal, "timed_out", "try again", "the root read too slowly");
        return root_answer;
    }
    snprintf(root, 65, "%s", root_answered);
    return NAULA_OK;
}

/** Resolves the id from forge:1 at first contact with a history whose `root` answers `status` and `answered`. */
static naula_status resolve_with_root(naula_status status, const char *answered, naula_resolution *resolution,
                                      naula_refusal *refusal) {
    naula_session *base = open_session(NULL, 0);
    naula_history history;
    naula_history_over_providers(base, &history);
    history.root = answer_root;
    root_answer = status;
    root_answered = answered;
    naula_session_options options;
    memset(&options, 0, sizeof options);
    options.size = sizeof options;
    options.providers = registry;
    options.token_for = fake_token;
    options.history = &history;
    naula_session *session = NULL;
    CHECK(naula_session_open(&options, &session, NULL) == NAULA_OK);
    naula_status answered_status = resolve_from(session, ID, "forge:1", NULL, resolution, refusal);
    naula_session_close(session);
    naula_session_close(base);
    return answered_status;
}

/**
 * The review of 17h: a history that answers the first-parent root decides first contact by it. A root that differs
 * is `not-in-history`; a read that times out is unheard, never taken for another history.
 */
static void first_contact_weighs_the_root_a_history_answers(void) {
    serve_lib_in_alpha();
    naula_resolution resolution;
    naula_refusal refusal;
    CHECK(resolve_with_root(NAULA_OK, X, &resolution, &refusal) == NAULA_OK);
    CHECK(verdict_is(&resolution, NULL, 1, "admitted", 1));
    naula_resolution_release(&resolution);
    CHECK(resolve_with_root(NAULA_OK, "fedcba9876543210fedcba9876543210fedcba98", &resolution, &refusal) ==
          NAULA_REFUSED);
    CHECK(verdict_is(&resolution, NULL, 1, "not-in-history", 0));
    naula_resolution_release(&resolution);
    CHECK(resolve_with_root(NAULA_TIMED_OUT, NULL, &resolution, &refusal) == NAULA_TIMED_OUT);
    CHECK(verdict_is(&resolution, NULL, 1, "home-unheard", 0));
    naula_resolution_release(&resolution);
}

int main(void) {
    naula_json_use_allocator();
    download_allow_plain_http(1);
    CHECK(naula_providers_open(&registry) == NAULA_OK);
    CHECK(naula_providers_register(registry, fake_forge_provider(), NULL) == NAULA_OK);
    admits_a_single_home_from_at();
    rename_keeps_resolving_by_number_and_warns_pending();
    a_second_repo_of_one_account_serving_the_id_is_contested();
    a_copy_extending_the_history_in_one_account_is_never_followed();
    a_rename_beside_an_unrelated_repo_of_its_new_name_stays_pending();
    first_contact_weighs_the_root_a_history_answers();
    planned_move_follows_old_to_new_and_caches_it();
    refuses_a_home_whose_number_changed_since_the_cache();
    a_home_its_host_answers_not_found_for_is_hidden();
    resolve_treats_a_timeout_as_unknown_not_dead();
    skips_a_dead_stated_home_and_reports_it();
    an_unknown_provider_names_its_fix_apart_from_its_detail();
    ssh_home_is_unverifiable_never_admitted();
    answers_stale_from_cache_offline();
    fork_exception_admits_a_stated_non_root_id();
    sha256_id_resolves();
    reads_the_default_branch_without_development();
    refuses_a_local_id_and_a_url_reference();
    a_cache_that_fails_to_parse_is_absent_and_reported();
    session_refuses_options_smaller_than_their_first_shape();
    refuses_a_github_fork_whose_parent_serves_the_id();
    a_web_home_the_version_states_is_admitted();
    the_written_record_is_always_readable();
    a_writer_removes_temporary_files_left_behind();
    a_record_past_max_path_is_written();
    the_anchor_is_the_sorted_places_hashed();
    another_consumers_first_contact_never_shapes_this_answer();
    a_number_that_answered_gone_is_asked_again();
    a_dead_at_starts_from_the_new_home_the_record_keeps();
    places_naming_one_home_share_one_record();
    an_address_never_changes_the_record();
    an_edited_at_keeps_its_lineage();
    says_where_trust_started();
    a_first_shape_resolution_is_never_written_past();
    a_first_contact_elsewhere_never_accepts_a_number_here(0);
    a_first_contact_elsewhere_never_accepts_a_number_here(1);
    a_copys_homes_never_evict_what_protects_an_edited_at();
    a_refusal_never_lifts_a_lineage_guard_whatever_the_order();
    a_lineage_that_disagrees_on_a_number_asks();
    a_record_never_forgets_a_number_its_lineage_disputes();
    a_lineage_with_several_numbers_asks_about_each();
    a_long_cache_folder_keeps_the_cause_of_a_cache_problem();
    a_record_for_another_at_is_ignored_and_kept();
    one_run_of_404s_never_demotes_an_admitted_home();
    a_relative_cache_folder_is_refused();
#if defined(_WIN32)
    windows_cache_folders_in_every_form();
#endif
    out_of_memory_is_answered_at_every_allocation();
    naula_providers_close(registry);
    return check_summary("resolve_test");
}
