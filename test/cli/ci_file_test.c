#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "check.h"
#include "ci_file.h"
#include "ci_output.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "schema_json.h"
#include "schema_validate.h"

#if !defined(NAULA_CI_SCHEMA) || !defined(NAULA_CI_DOCUMENTS)
#error "NAULA_CI_SCHEMA names schema/ci.schema.json and NAULA_CI_DOCUMENTS the documents both readers judge"
#endif

#define COMMIT "4b825dc642cb6eb9a060e54bf8d69288fbee4904"
#define WHOLE_FILE                                                                                                \
    "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{"                                                          \
    "\"page\":{\"on\":{\"push\":[\"default\"],\"schedule\":\"17 5 * * *\",\"manual\":true},"                      \
    "\"run\":[[\"tool\",\"make\",\"a page\"],{\"run\":[\"other\"],\"env\":{\"MODE\":\"fast=1\",\"X\":\"\"}," \
    "\"systems\":[\"linux-x64\"]}],"                                                                           \
    "\"writes\":[\"PAGE.md\",\"page/*.svg\"]},"                                                                   \
    "\"test\":{\"on\":{\"push\":[\"development\"],\"pull\":true,\"tag\":true}," \
    "\"run\":[[\"tool\",\"test\"]],\"tools\":{\"node\":\"24.23.0\",\"jdk\":\"21.0.13.1+2\"}}}}"

static cJSON *read_json(const char *path) {
    FILE *stream = fopen(path, "rb");
    if (stream == NULL) {
        return NULL;
    }
    fseek(stream, 0, SEEK_END);
    long size = ftell(stream);
    fseek(stream, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    size_t length = bytes == NULL ? 0 : fread(bytes, 1, (size_t)size, stream);
    cJSON *json = bytes == NULL ? NULL : schema_json_read(bytes, length);
    free(bytes);
    fclose(stream);
    return json;
}

static naula_status parse(const char *text, ci_file *file, naula_refusal *refusal) {
    memset(refusal, 0, sizeof *refusal);
    refusal->size = sizeof *refusal;
    return ci_file_parse((const uint8_t *)text, strlen(text), NULL, file, refusal);
}

/** Takes a value of each kind the documents give, so each is judged as `naula ci write` judges it. */
static naula_status read_workflow(void *context, const ci_shared *shared, uint8_t **bytes, size_t *length,
                                  naula_refusal *refusal) {
    static const char workflow[] =
        "{\"format\":1,\"inputs\":{\"title\":{\"kind\":\"word\",\"default\":\"a\"},\"files\":{\"kind\":\"words\",\"default\":[]},"
        "\"before\":{\"kind\":\"commands\",\"default\":[]},\"minutes\":{\"kind\":\"number\",\"default\":5},"
        "\"none\":{\"kind\":\"words\",\"default\":[]}},\"job\":{\"run\":[[\"tool\"]]}}";
    (void)context;
    (void)shared;
    (void)refusal;
    *bytes = (uint8_t *)naula_memory_duplicate_text(workflow);
    *length = sizeof workflow - 1;
    return *bytes == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static void check_document(const cJSON *schema, const char *name, const char *text, int accepted, int beyond_schema) {
    char problem[512] = "";
    ci_file file;
    naula_refusal refusal = {sizeof refusal, "", "", NULL};
    const ci_shared_reader reader = {read_workflow, NULL};
    int parsed = ci_file_parse((const uint8_t *)text, strlen(text), &reader, &file, &refusal) == NAULA_OK;
    ci_file_release(&file);
    if (parsed != accepted) {
        fprintf(stderr, "%s should be %s; the parser says %s\n", name, accepted ? "accepted" : "refused",
                parsed ? "accepted" : refusal.detail);
        check_failures++;
    }
    CHECK(parsed || (refusal.code[0] != '\0' && refusal.fix != NULL));
    cJSON *document = schema_json_read(text, strlen(text));
    schema_verdict verdict = schema_validate(schema, schema, document, problem, sizeof problem);
    cJSON_Delete(document);
    if (verdict == SCHEMA_UNSUPPORTED || (verdict == SCHEMA_ACCEPTED) != (accepted || beyond_schema)) {
        fprintf(stderr, "%s: the schema gives %d, %s\n", name, (int)verdict, problem);
        check_failures++;
    }
}

/** A document marked `beyondSchema` is refused by the parser for something no schema can state. */
static void every_document_has_one_verdict(const cJSON *schema, const cJSON *documents) {
    CHECK(cJSON_GetArraySize(documents) > 0);
    for (const cJSON *each = documents->child; each != NULL; each = each->next) {
        const cJSON *written = cJSON_GetObjectItemCaseSensitive(each, "text");
        char *text = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(each, "document"));
        check_document(schema, cJSON_GetObjectItemCaseSensitive(each, "name")->valuestring,
                       written == NULL ? text : written->valuestring,
                       cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(each, "accepted")),
                       cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(each, "beyondSchema")));
        cJSON_free(text);
    }
}

static void a_file_is_read_as_written(void) {
    ci_file file;
    naula_refusal refusal;
    CHECK(parse(WHOLE_FILE, &file, &refusal) == NAULA_OK);
    CHECK(file.job_count == 2);
    check_text(file.naula, COMMIT, "naula");
    const ci_job *page = file.job_count == 2 ? ci_file_job(&file, "page") : NULL;
    const ci_job *test = file.job_count == 2 ? ci_file_job(&file, "test") : NULL;
    CHECK(page != NULL && test != NULL && ci_file_job(&file, "pages") == NULL);
    if (page == NULL || test == NULL) {
        return;
    }
    CHECK(page->on.push_default && !page->on.push_development && !page->on.pull && !page->on.tag && page->on.manual);
    CHECK(!test->on.push_default && test->on.push_development && test->on.pull && test->on.tag && !test->on.manual);
    check_text(page->on.schedule, "17 5 * * *", "schedule");
    CHECK(test->on.schedule == NULL && test->writes.count == 0);
    CHECK(page->command_count == 2 && page->commands[0].word_count == 3);
    check_text(page->commands[0].words[2].text, "a page", "a word");
    check_text(page->commands[1].words[0].text, "other", "the second command");
    CHECK(page->commands[0].variables.count == 0 && page->commands[0].systems.count == 0);
    CHECK(page->commands[1].variables.count == 2 && page->commands[1].systems.count == 1);
    check_text(page->commands[1].variables.items[0], "MODE=fast=1", "a variable");
    check_text(page->commands[1].systems.items[0], "linux-x64", "a system");
    CHECK(ci_command_runs_on(&page->commands[0], "macos-arm64") && ci_command_runs_on(&page->commands[1], "linux-x64") &&
          !ci_command_runs_on(&page->commands[1], "macos-arm64"));
    CHECK(page->writes.count == 2);
    check_text(page->writes.items[1], "page/*.svg", "an output");
    ci_file_release(&file);
}

static void expect_refusal(const char *text, const char *code, const char *detail, const char *fix) {
    ci_file file;
    naula_refusal refusal;
    CHECK(parse(text, &file, &refusal) != NAULA_OK);
    check_text(refusal.code, code, "code");
    if (strstr(refusal.detail, detail) == NULL || refusal.fix == NULL || strstr(refusal.fix, fix) == NULL) {
        fprintf(stderr, "expected \"%s\" with \"%s\", got \"%s\" with \"%s\"\n", detail, fix, refusal.detail,
                refusal.fix == NULL ? "" : refusal.fix);
        check_failures++;
    }
}

#define JOB_START "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},"

/** Each job needs all before it, which gives more ways from the last to the first than could ever be walked. */
static void many_jobs_that_need_each_other_are_judged_at_once(void) {
    static char text[65536];
    size_t length = (size_t)snprintf(text, sizeof text, "{\"format\":1,\"naula\":\"" COMMIT "\",\"jobs\":{");
    for (int job = 0; job < 60; job++) {
        length += (size_t)snprintf(text + length, sizeof text - length, "%s\"j%d\":{\"on\":{\"manual\":true},\"run\":[[\"a\"]]",
                                   job == 0 ? "" : ",", job);
        for (int need = 0; need < job; need++) {
            length += (size_t)snprintf(text + length, sizeof text - length, "%s\"j%d\"%s", need == 0 ? ",\"needs\":[" : ",", need,
                                       need == job - 1 ? "]" : "");
        }
        length += (size_t)snprintf(text + length, sizeof text - length, "}");
    }
    snprintf(text + length, sizeof text - length, "}}");
    ci_file file;
    naula_refusal refusal;
    CHECK(parse(text, &file, &refusal) == NAULA_OK);
    ci_file_release(&file);
}

static void a_refusal_names_the_member_and_the_fix(void) {
    expect_refusal("{\"format\":1", "ci-file-not-json", "ci.json", "one JSON object");
    expect_refusal("{\"format\":2,\"stages\":[]}", "ci-file-invalid", "format: is not 1", "newer naula");
    expect_refusal(JOB_START "\"run\":[\"tool make\"]}}}", "ci-file-invalid", "jobs.page.run[0]", "[\"tool\", \"make\"]");
    expect_refusal(JOB_START "\"run\":[[\"a\"]],\"stage\":\"b\"}}}", "ci-file-invalid", "jobs.page: \"stage\"", "ci.json");
    expect_refusal(JOB_START "\"run\":[[\"a\"]],\"needs\":[\"b\"]}}}", "ci-file-invalid", "jobs.page.needs[0]: \"b\" is no job", "other jobs");
    expect_refusal(JOB_START "\"run\":[[\"a\"]],\"needs\":[\"page\"]}}}", "ci-file-invalid", "jobs.page.needs: leads back to page", "waits");
    expect_refusal(JOB_START "\"run\":[[\"a\"]],\"writes\":[\"A.md\",\"*.json\"]}}}", "ci-file-invalid",
                   "jobs.page.writes[1]", "one by one");
    expect_refusal(JOB_START "\"run\":[[\"a\"]],\"writes\":[\"ci.resolved.json\"]}}}", "ci-file-invalid",
                   "jobs.page.writes[0]", "");
}

static void every_failed_allocation_is_answered(void) {
    ci_file file;
    naula_refusal refusal;
    uint64_t before = naula_memory_live_blocks();
    naula_memory_fail_at(0);
    CHECK(parse(WHOLE_FILE, &file, &refusal) == NAULA_OK);
    uint64_t attempts = naula_memory_attempts();
    ci_file_release(&file);
    CHECK(attempts > 0 && naula_memory_live_blocks() == before);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        naula_memory_fail_at(attempt);
        CHECK(parse(WHOLE_FILE, &file, &refusal) == NAULA_OUT_OF_MEMORY);
        naula_memory_fail_at(0);
        CHECK(naula_memory_live_blocks() == before);
    }
}

static void a_star_stays_inside_one_name(void) {
    CHECK(ci_output_names("page/*.svg", "page/a.svg"));
    CHECK(ci_output_names("page/*.svg", "page/.svg"));
    CHECK(ci_output_names("page/*.svg", "page/a-b.svg.svg"));
    CHECK(!ci_output_names("page/*.svg", "page/a b.svg"));
    CHECK(ci_output_names("*/a*c/*", "x/abcabc/y"));
    CHECK(ci_output_names("PAGE.md", "PAGE.md"));
    CHECK(!ci_output_names("PAGE.md", "page.md"));
    CHECK(!ci_output_names("page/*.svg", "page/below/a.svg"));
    CHECK(!ci_output_names("page/*", "page"));
    CHECK(!ci_output_names("*", "page/a.svg"));
    CHECK(!ci_output_names("page/*.svg", "page/a.svgz"));
    CHECK(!ci_output_names("*/a*c/*", "x/abcab/y"));
}

int main(void) {
    naula_json_use_allocator();
    cJSON *schema = read_json(NAULA_CI_SCHEMA);
    cJSON *documents = read_json(NAULA_CI_DOCUMENTS);
    if (schema == NULL || documents == NULL) {
        fprintf(stderr, "cannot read the schema and its documents\n");
        return 1;
    }
    every_document_has_one_verdict(schema, documents);
    a_file_is_read_as_written();
    a_refusal_names_the_member_and_the_fix();
    a_star_stays_inside_one_name();
    many_jobs_that_need_each_other_are_judged_at_once();
    cJSON_Delete(documents);
    cJSON_Delete(schema);
    every_failed_allocation_is_answered();
    return check_summary("ci_file_test");
}
