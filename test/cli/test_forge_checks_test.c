#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cli.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "naula/run.h"

#define WHOLE "1111111111111111111111111111111111111111"
#define OTHER "2222222222222222222222222222222222222222"
#define THIRD "3333333333333333333333333333333333333333"
#define FORGE NAULA_TEST_SCRATCH "/checks_forge.json"
#define CHECK_OF(workflow, state) \
    "{\"workflow\":\"" workflow "\",\"branch\":\"development\",\"event\":\"push\",\"state\":\"" state "\"}"

static const naula_provider *provider;

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static naula_status read_at(uint64_t number, const char *commit, naula_check **checks, size_t *count,
                            naula_refusal *refusal) {
    *refusal = fresh_refusal();
    return provider->read_checks(provider->context, NULL, number, commit, NULL, checks, count, refusal);
}

/** Reads the commit once and expects its one check in this state; the check's number is answered. */
static uint64_t expect_state(uint64_t number, const char *commit, naula_check_state state, const char *label) {
    naula_check *checks = NULL;
    size_t count = 0;
    naula_refusal refusal;
    CHECK(read_at(number, commit, &checks, &count, &refusal) == NAULA_OK);
    if (count != 1 || checks[0].state != state) {
        fprintf(stderr, "%s: expected one check in state %d, got %zu in %d\n", label, (int)state, count,
                count == 0 ? -1 : (int)checks[0].state);
        check_failures++;
    }
    uint64_t answered = count == 0 ? 0 : checks[0].number;
    naula_check_list_release(checks, count);
    return answered;
}

static void a_commits_answers_follow_one_another_and_the_last_repeats(void) {
    expect_state(1, WHOLE, NAULA_CHECK_RUNNING, "the first read");
    expect_state(1, OTHER, NAULA_CHECK_UNCLAIMED, "another commit, under the star");
    expect_state(1, WHOLE, NAULA_CHECK_PASSED, "the second read");
    expect_state(1, WHOLE, NAULA_CHECK_PASSED, "the last answer again");
    expect_state(1, OTHER, NAULA_CHECK_SKIPPED, "the other commit's own second read");
    expect_state(1, THIRD, NAULA_CHECK_UNCLAIMED, "a third commit starts at the first answer");
}

static void a_rerun_is_logged_and_passes_one_answer_over(void) {
    uint64_t check = expect_state(2, WHOLE, NAULA_CHECK_FAILED, "before the rerun");
    naula_refusal refusal = fresh_refusal();
    CHECK(check != 0);
    CHECK(provider->rerun(provider->context, NULL, 2, check, "token", &refusal) == NAULA_OK);
    naula_check *checks = NULL;
    size_t count = 0;
    CHECK(read_at(2, WHOLE, &checks, &count, &refusal) == NAULA_OK && count == 1);
    CHECK(count == 1 && checks[0].state == NAULA_CHECK_PASSED && checks[0].attempt == 2 && checks[0].number == check);
    naula_check_list_release(checks, count);
    uint8_t *bytes = NULL;
    size_t length = 0;
    cJSON *written = NULL;
    const char *reason = NULL;
    CHECK(cli_read_file(FORGE, &bytes, &length, &refusal) == NAULA_OK &&
          naula_json_parse(bytes, length, &written, &reason) == NAULA_OK);
    const cJSON *entry = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(written, "log"), 0);
    char expected[64];
    snprintf(expected, sizeof expected, "rerun 2 %llu", (unsigned long long)check);
    check_text(cJSON_GetStringValue(entry), expected, "the log");
    cJSON_Delete(written);
    naula_memory_release(bytes);
    CHECK(provider->rerun(provider->context, NULL, 2, 424242, "token", &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "not_permitted", "a check the repo does not have");
}

static void a_check_is_answered_as_it_was_described(void) {
    naula_check *checks = NULL;
    size_t count = 0;
    naula_refusal refusal;
    CHECK(read_at(3, WHOLE, &checks, &count, &refusal) == NAULA_OK && count == 2);
    if (count == 2) {
        check_text(checks[0].workflow, ".github/workflows/test.yml", "the workflow");
        check_text(checks[0].branch, "main", "the branch");
        CHECK(!checks[0].is_push && checks[0].number != 0 && checks[0].url != NULL);
        check_text(checks[1].workflow, "Vercel", "another reporter");
        CHECK(checks[1].is_push && checks[1].number == 0 && checks[1].branch == NULL);
    }
    naula_check_list_release(checks, count);
}

static void what_cannot_be_read_is_never_an_empty_answer(void) {
    naula_check *checks = NULL;
    size_t count = 9;
    naula_refusal refusal;
    CHECK(read_at(4, WHOLE, &checks, &count, &refusal) == NAULA_OK && count == 0 && checks == NULL);
    CHECK(read_at(5, WHOLE, &checks, &count, &refusal) == NAULA_REFUSED && count == 0);
    check_text(refusal.code, "forbidden", "checks_forbidden");
    CHECK(read_at(6, WHOLE, &checks, &count, &refusal) == NAULA_MALFORMED && count == 0);
    CHECK(read_at(3, "1111111", &checks, &count, &refusal) == NAULA_REFUSED && count == 0);
    check_text(refusal.code, "invalid_request", "a shortened commit, which every real host is spared");
    CHECK(read_at(99, WHOLE, &checks, &count, &refusal) == NAULA_NOT_FOUND && count == 0);
}

static void the_position_outlives_the_program(const char *program) {
    const char *arguments[] = {program, "second", NULL};
    naula_run_result result;
    naula_refusal refusal = fresh_refusal();
    naula_status status = naula_run(arguments, NULL, NULL, &result, &refusal);
    CHECK(status == NAULA_OK && result.exit_code == 0);
    if (status == NAULA_OK) {
        fprintf(stderr, "%s", result.error == NULL ? "" : result.error);
        naula_run_result_release(&result);
    }
}

static void describe_the_forge(void) {
    remove(FORGE ".checks");
    FILE *file = fopen(FORGE, "wb");
    CHECK(file != NULL);
    if (file == NULL) {
        return;
    }
    fputs("{\"repos\":["
          "{\"number\":1,\"account\":\"a\",\"name\":\"one\",\"path\":\"/one\",\"checks\":{"
          "\"" WHOLE "\":[[" CHECK_OF("w", "running") "],[" CHECK_OF("w", "passed") "]],"
          "\"*\":[[" CHECK_OF("w", "unclaimed") "],[" CHECK_OF("w", "skipped") "]]}},"
          "{\"number\":2,\"account\":\"a\",\"name\":\"two\",\"path\":\"/two\",\"checks\":{"
          "\"*\":[[" CHECK_OF("w", "failed") "],[" CHECK_OF("w", "failed") "],[" CHECK_OF("w", "passed") "]]}},",
          file);
    fputs("{\"number\":3,\"account\":\"a\",\"name\":\"three\",\"path\":\"/three\",\"checks\":{\"*\":[["
          "{\"workflow\":\".github/workflows/test.yml\",\"branch\":\"main\",\"event\":\"schedule\",\"state\":\"passed\"},"
          "{\"workflow\":\"Vercel\",\"event\":\"push\",\"state\":\"passed\",\"number\":0}]]}},"
          "{\"number\":4,\"account\":\"a\",\"name\":\"four\",\"path\":\"/four\"},"
          "{\"number\":5,\"account\":\"a\",\"name\":\"five\",\"path\":\"/five\",\"checks_forbidden\":true},"
          "{\"number\":6,\"account\":\"a\",\"name\":\"six\",\"path\":\"/six\",\"checks\":{\"*\":[["
          CHECK_OF("w", "green") "]]}}],\"log\":[]}",
          file);
    fclose(file);
}

int main(int count, char **arguments) {
    naula_json_use_allocator();
    int is_second = count > 1;
    if (!is_second) {
        describe_the_forge();
    }
    naula_providers *providers = NULL;
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_providers_open(&providers) == NAULA_OK);
    CHECK(cli_test_forge_register(providers, &refusal) == NAULA_OK);
    provider = naula_providers_find(providers, "forge", &refusal);
    CHECK(provider != NULL);
    if (provider != NULL && is_second) {
        expect_state(1, THIRD, NAULA_CHECK_SKIPPED, "the third commit's second read, from another program");
    } else if (provider != NULL) {
        a_commits_answers_follow_one_another_and_the_last_repeats();
        a_rerun_is_logged_and_passes_one_answer_over();
        a_check_is_answered_as_it_was_described();
        what_cannot_be_read_is_never_an_empty_answer();
        the_position_outlives_the_program(arguments[0]);
    }
    naula_providers_close(providers);
    return check_summary("test_forge_checks_test");
}
