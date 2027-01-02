#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "check.h"
#include "ci_file.h"
#include "ci_resolved.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "schema_json.h"
#include "schema_validate.h"

#if !defined(NAULA_CI_SHARED_SCHEMA) || !defined(NAULA_CI_SHARED_DOCUMENTS)
#error "NAULA_CI_SHARED_SCHEMA names schema/ci-shared.schema.json and NAULA_CI_SHARED_DOCUMENTS its documents"
#endif

#define COMMIT "4b825dc642cb6eb9a060e54bf8d69288fbee4904"
#define PIN "0123456789abcdef0123456789abcdef01234567"
#define START                                                                                                      \
    "{\"format\":1,\"naula\":\"" COMMIT "\",\"shared\":{\"page\":{\"id\":\"git:" COMMIT "\",\"at\":["    \
    "{\"url\":\"https://forge.invalid/n/201\",\"number\":\"forge:201\"}],"                                               \
    "\"commit\":\"" PIN "\",\"path\":\"flows/page.json\"}},\"jobs\":{"
#define USE(with) START "\"page\":{\"on\":{\"push\":[\"default\"]},\"use\":\"page\"" with "}}}"

static const char *served;

static naula_status read_served(void *context, const ci_shared *shared, uint8_t **bytes, size_t *length,
                                naula_refusal *refusal) {
    (void)context;
    (void)refusal;
    CHECK(strcmp(shared->path, "flows/page.json") == 0 && strcmp(shared->commit, PIN) == 0);
    *bytes = (uint8_t *)naula_memory_duplicate_text(served);
    *length = strlen(served);
    return *bytes == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status parse(const char *text, ci_file *file, naula_refusal *refusal) {
    const ci_shared_reader reader = {read_served, NULL};
    memset(refusal, 0, sizeof *refusal);
    refusal->size = sizeof *refusal;
    return ci_file_parse((const uint8_t *)text, strlen(text), &reader, file, refusal);
}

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

static void check_document(const cJSON *schema, const cJSON *each) {
    char problem[512] = "";
    char caller[4096];
    ci_file file;
    naula_refusal refusal;
    const char *name = cJSON_GetObjectItemCaseSensitive(each, "name")->valuestring;
    const cJSON *document = cJSON_GetObjectItemCaseSensitive(each, "document");
    const cJSON *with = cJSON_GetObjectItemCaseSensitive(each, "with");
    int accepted = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(each, "accepted"));
    int beyond_schema = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(each, "beyondSchema"));
    char *text = cJSON_PrintUnformatted(document);
    char *given = with == NULL ? NULL : cJSON_PrintUnformatted(with);
    snprintf(caller, sizeof caller, USE("%s%s"), given == NULL ? "" : ",\"with\":", given == NULL ? "" : given);
    served = text;
    int parsed = parse(caller, &file, &refusal) == NAULA_OK;
    ci_file_release(&file);
    if (parsed != accepted) {
        fprintf(stderr, "%s should be %s; the parser says %s\n", name, accepted ? "accepted" : "refused",
                parsed ? "accepted" : refusal.detail);
        check_failures++;
    }
    CHECK(parsed || (refusal.code[0] != '\0' && refusal.fix != NULL));
    schema_verdict verdict = schema_validate(schema, schema, document, problem, sizeof problem);
    if (verdict == SCHEMA_UNSUPPORTED || (verdict == SCHEMA_ACCEPTED) != (accepted || beyond_schema)) {
        fprintf(stderr, "%s: the schema gives %d, %s\n", name, (int)verdict, problem);
        check_failures++;
    }
    cJSON_free(given);
    cJSON_free(text);
}

static void every_document_has_one_verdict(void) {
    cJSON *schema = read_json(NAULA_CI_SHARED_SCHEMA);
    cJSON *documents = read_json(NAULA_CI_SHARED_DOCUMENTS);
    CHECK(schema != NULL && cJSON_GetArraySize(documents) > 0);
    for (const cJSON *each = schema == NULL || documents == NULL ? NULL : documents->child; each != NULL;
         each = each->next) {
        check_document(schema, each);
    }
    cJSON_Delete(documents);
    cJSON_Delete(schema);
}

/** A workflow in its real shape: it builds its own program and hands it what the repo says. */
static const char *const PAGE_WORKFLOW =
    "{\"format\":1,\"inputs\":{\"layout\":{\"kind\":\"words\"},\"content\":{\"kind\":\"words\",\"default\":[\"CONTENT.md\"]},"
    "\"page\":{\"kind\":\"words\",\"default\":[\"PAGE.md\"]},\"title\":{\"kind\":\"word\",\"default\":\"none\"},"
    "\"before\":{\"kind\":\"commands\",\"default\":[]},\"systems\":{\"kind\":\"systems\",\"default\":[\"linux-x64\"]},"
    "\"minutes\":{\"kind\":\"number\",\"default\":10},\"jdk\":{\"kind\":\"version\",\"default\":\"17.0.21.1+2\"}},"
    "\"job\":{\"tools\":{\"jdk\":{\"input\":\"jdk\"},\"node\":\"24.23.0\"},\"minutes\":{\"input\":\"minutes\"},\"run\":[{\"input\":\"before\"},"
    "[\"cmake\",\"-S\",{\"source\":\".\"},\"-B\",{\"source\":\"build\"},\"-DCMAKE_BUILD_TYPE=Release\",\"-DPAGE_TESTS=OFF\"],"
    "[\"cmake\",\"--build\",{\"source\":\"build\"},\"-j\",{\"given\":\"processors\"}],"
    "{\"run\":[{\"source\":\"build/page\"},{\"input\":\"layout\"},\"--content\",{\"input\":\"content\"},\"--out\",{\"input\":\"page\"}],"
    "\"env\":{\"TITLE\":{\"input\":\"title\"}},\"systems\":{\"input\":\"systems\"}}],"
    "\"writes\":[{\"input\":\"page\"},\"facts/*.json\"]}}";

static const char *const PAGE_CALLER =
    START "\"page\":{\"on\":{\"push\":[\"default\"],\"schedule\":\"17 5 * * *\",\"manual\":true},\"use\":\"page\",\"with\":{"
          "\"layout\":[\"--wide\",\"a b\"],\"title\":\"x=y\",\"before\":[[\"tool\",\"make\"],{\"run\":[\"tool\"],\"env\":{\"A\":\"b\"}}]}},"
          "\"test\":{\"on\":{\"push\":[\"development\"],\"pull\":true},\"run\":[[\"tool\",\"test\"]]}}}";

static const char *const PAGE_RESOLVED =
    "{\"page\":{\"run\":[[\"tool\",\"make\"],{\"run\":[\"tool\"],\"env\":{\"A\":\"b\"}},"
    "[\"cmake\",\"-S\",{\"source\":\".\"},\"-B\",{\"source\":\"build\"},\"-DCMAKE_BUILD_TYPE=Release\",\"-DPAGE_TESTS=OFF\"],"
    "[\"cmake\",\"--build\",{\"source\":\"build\"},\"-j\",{\"given\":\"processors\"}],"
    "{\"run\":[{\"source\":\"build/page\"},\"--wide\",\"a b\",\"--content\",\"CONTENT.md\",\"--out\",\"PAGE.md\"],"
    "\"env\":{\"TITLE\":\"x=y\"},\"systems\":[\"linux-x64\"]}],\"writes\":[\"PAGE.md\",\"facts/*.json\"],\"minutes\":10,"
    "\"tools\":{\"jdk\":\"17.0.21.1+2\",\"node\":\"24.23.0\"}}}";

static const char *const PAGE_WRITTEN =
    "  \"jobs\": {\n"
    "    \"page\": {\n"
    "      \"run\": [\n"
    "        [\"tool\",\"make\"],\n"
    "        {\"run\":[\"tool\"],\"env\":{\"A\":\"b\"}},\n"
    "        [\"cmake\",\"-S\",{\"source\":\".\"},\"-B\",{\"source\":\"build\"},\"-DCMAKE_BUILD_TYPE=Release\",\"-DPAGE_TESTS=OFF\"],\n"
    "        [\"cmake\",\"--build\",{\"source\":\"build\"},\"-j\",{\"given\":\"processors\"}],\n"
    "        {\"run\":[{\"source\":\"build/page\"},\"--wide\",\"a b\",\"--content\",\"CONTENT.md\",\"--out\",\"PAGE.md\"],"
    "\"env\":{\"TITLE\":\"x=y\"},\"systems\":[\"linux-x64\"]}\n"
    "      ],\n"
    "      \"writes\": [\n"
    "        \"PAGE.md\",\n"
    "        \"facts/*.json\"\n"
    "      ],\n"
    "      \"minutes\": 10,\n"
    "      \"tools\": {\n"
    "        \"jdk\": \"17.0.21.1+2\",\n"
    "        \"node\": \"24.23.0\"\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "}\n";

static void check_jobs(const char *text, const char *expected) {
    cJSON *json = cJSON_Parse(text);
    char *jobs = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(json, "jobs"));
    check_text(jobs == NULL ? "" : jobs, expected, "the jobs of the resolved form");
    CHECK(cJSON_GetArraySize(json) == 3);
    cJSON_free(jobs);
    cJSON_Delete(json);
}

static void a_workflow_resolves_to_plain_commands(void) {
    ci_file file;
    ci_file again;
    naula_refusal refusal;
    served = PAGE_WORKFLOW;
    memset(&again, 0, sizeof again);
    naula_status status = parse(PAGE_CALLER, &file, &refusal);
    CHECK(status == NAULA_OK);
    if (status != NAULA_OK) {
        fprintf(stderr, "%s\n", refusal.detail);
        return;
    }
    CHECK(ci_file_uses_shared(&file));
    char *text = ci_resolved_text(&file);
    CHECK(text != NULL && strstr(text, file.digest) != NULL);
    check_jobs(text == NULL ? "" : text, PAGE_RESOLVED);
    char start[128];
    snprintf(start, sizeof start, "{\n  \"format\": 1,\n  \"from\": \"%s\",\n", file.digest);
    CHECK(text != NULL && strncmp(text, start, strlen(start)) == 0);
    check_text(text == NULL ? "" : text + strlen(start), PAGE_WRITTEN, "a line for each command");
    CHECK(ci_file_parse((const uint8_t *)PAGE_CALLER, strlen(PAGE_CALLER), NULL, &again, &refusal) == NAULA_OK);
    CHECK(text != NULL && ci_resolved_read((const uint8_t *)text, strlen(text), &again, &refusal) == NAULA_OK);
    char *second = ci_resolved_text(&again);
    CHECK(second != NULL && text != NULL && strcmp(second, text) == 0);
    naula_memory_release(second);
    naula_memory_release(text);
    ci_file_release(&again);
    ci_file_release(&file);
}

static void only_what_the_file_says_changes_its_digest(void) {
    ci_file first;
    ci_file laid_out;
    ci_file other;
    naula_refusal refusal;
    CHECK(ci_file_parse((const uint8_t *)PAGE_CALLER, strlen(PAGE_CALLER), NULL, &first, &refusal) == NAULA_OK);
    cJSON *json = cJSON_Parse(PAGE_CALLER);
    char *text = cJSON_Print(json);
    CHECK(ci_file_parse((const uint8_t *)text, strlen(text), NULL, &laid_out, &refusal) == NAULA_OK);
    char *change = strstr(text, "a b");
    CHECK(change != NULL);
    if (change != NULL) {
        change[0] = 'c';
    }
    CHECK(ci_file_parse((const uint8_t *)text, strlen(text), NULL, &other, &refusal) == NAULA_OK);
    CHECK(strcmp(first.digest, laid_out.digest) == 0 && strcmp(first.digest, other.digest) != 0);
    cJSON_free(text);
    cJSON_Delete(json);
    ci_file_release(&first);
    ci_file_release(&laid_out);
    ci_file_release(&other);
}

static void expect_refusal(const char *workflow, const char *caller, const char *code, const char *detail) {
    ci_file file;
    naula_refusal refusal;
    served = workflow;
    CHECK(parse(caller, &file, &refusal) != NAULA_OK);
    check_text(refusal.code, code, "code");
    if (strstr(refusal.detail, detail) == NULL) {
        fprintf(stderr, "expected \"%s\", got \"%s\"\n", detail, refusal.detail);
        check_failures++;
    }
}

#define WORDS_INPUT "{\"format\":1,\"inputs\":{\"task\":{\"kind\":\"words\"}},\"job\":{\"run\":[[\"tool\",{\"input\":\"task\"}]]"

static void a_refusal_names_the_file_it_is_about(void) {
    expect_refusal("[", USE(""), "ci-shared-invalid", "page (flows/page.json at 0123456789ab): the file");
    expect_refusal(WORDS_INPUT ",\"on\":{\"push\":[\"default\"]}}}", USE(",\"with\":{\"task\":[]}"), "ci-shared-invalid",
                   "page (flows/page.json at 0123456789ab): job: \"on\"");
    expect_refusal(WORDS_INPUT "}}", USE(""), "ci-file-invalid", "jobs.page.with: gives no value for task");
    expect_refusal(WORDS_INPUT "}}", USE(",\"with\":{\"task\":[\"a\",[\"b\"]]}"), "ci-file-invalid", "jobs.page.with.task[1]");
    expect_refusal(WORDS_INPUT "}}", USE(",\"with\":{\"task\":[\"a\"],\"tsak\":[\"b\"]}"), "ci-file-invalid",
                   "tsak is no input");
}

/** What a workflow writes is judged where it is used, against triggers and names only the caller knows. */
static void a_workflow_is_held_to_the_rules_of_a_job(void) {
    static const char *const writer = "{\"format\":1,\"job\":{\"run\":[[\"tool\"]],\"writes\":[\"PAGE.md\"]}}";
    expect_refusal(writer, START "\"page\":{\"on\":{\"pull\":true},\"use\":\"page\"}}}", "ci-shared-invalid", "pull request");
    expect_refusal(writer,
                   START "\"page\":{\"on\":{\"manual\":true},\"use\":\"page\"},"
                         "\"page-commit\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]}}}",
                   "ci-file-invalid", "page-commit");
}

/** Reads `resolved`, its `%s` the digest of `caller`; refused with `code`, or read where that is NULL. */
static void expect_unread_for(const char *caller, const char *resolved, const char *code) {
    ci_file file;
    char text[1024];
    naula_refusal refusal = {sizeof refusal, "", "", NULL};
    CHECK(ci_file_parse((const uint8_t *)caller, strlen(caller), NULL, &file, &refusal) == NAULA_OK);
    const char *digest = strstr(resolved, "%s");
    size_t before = digest == NULL ? strlen(resolved) : (size_t)(digest - resolved);
    snprintf(text, sizeof text, "%.*s%s%s", (int)before, resolved, digest == NULL ? "" : file.digest,
             digest == NULL ? "" : digest + 2);
    naula_status status = ci_resolved_read((const uint8_t *)text, strlen(text), &file, &refusal);
    CHECK((status == NAULA_OK) == (code == NULL));
    check_text(refusal.code, code == NULL ? "" : code, resolved);
    ci_file_release(&file);
}

static void expect_unread(const char *resolved, const char *code) {
    expect_unread_for(PAGE_CALLER, resolved, code);
}

/** `%s` stands for the digest of the ci.json, whose job `page` uses a workflow and whose job `test` does not. */
static void a_resolved_form_holds_no_more_than_naula_writes(void) {
    static const char *const wrong[] = {
        "{\"format\":1,\"jobs\":{\"page\":{\"run\":[[\"tool\"]]}}}",
        "{\"format\":2,\"from\":\"%s\",\"jobs\":{\"page\":{\"run\":[[\"tool\"]]}}}",
        "{\"format\":1,\"from\":\"%s\"}",
        "{\"format\":1,\"from\":\"%s\",\"jobs\":[]}",
        "{\"format\":1,\"from\":\"%s\",\"jobs\":{}}",
        "{\"format\":1,\"from\":\"%s\",\"naula\":\"" COMMIT "\",\"jobs\":{\"page\":{\"run\":[[\"tool\"]]}}}",
        "{\"format\":1,\"from\":\"%s\",\"shared\":{},\"jobs\":{\"page\":{\"run\":[[\"tool\"]]}}}",
        "{\"format\":1,\"from\":\"%s\",\"jobs\":{\"page\":{\"run\":[[\"tool\"]]},\"test\":{\"run\":[[\"tool\"]]}}}",
        "{\"format\":1,\"from\":\"%s\",\"jobs\":{\"page\":{\"run\":[[\"tool\"]]},\"other\":{\"run\":[[\"tool\"]]}}}",
        "{\"format\":1,\"from\":\"%s\",\"jobs\":{\"page\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]}}}",
        "{\"format\":1,\"from\":\"%s\",\"jobs\":{\"page\":{\"run\":[[\"tool\",{\"source\":\"b\",\"shared\":\"page\"}]]}}}",
        "{\"format\":1,\"from\":\"%s\",\"jobs\":{\"page\":{\"run\":[[\"tool\",{\"input\":\"b\"}]]}}}",
        "{\"format\":1,\"from\":\"%s\",\"jobs\":{\"page\":{\"run\":[[\"tool\"]],\"writes\":[\"ci.json\"]}}}",
        "<<<<<<< ours\n"};
    expect_unread("{\"format\":1,\"from\":\"%s\",\"jobs\":{\"page\":{\"run\":[[\"tool\"]]}}}", NULL);
    expect_unread("{\"format\":1,\"from\":\"" COMMIT "\",\"jobs\":{\"other\":1}}", "ci-resolved-stale");
    for (size_t index = 0; index < sizeof wrong / sizeof wrong[0]; index++) {
        expect_unread(wrong[index], "ci-resolved-invalid");
    }
}

/** What a job with `use` writes is known from the resolved form alone, so its rules are kept there too. */
static void a_resolved_form_is_held_to_the_rules_of_a_job(void) {
    static const char *const writer = "{\"format\":1,\"from\":\"%s\",\"jobs\":{\"page\":{\"run\":[[\"tool\"]],\"writes\":[\"A.md\"]}}}";
    expect_unread_for(START "\"page\":{\"on\":{\"pull\":true},\"use\":\"page\"}}}", writer, "ci-resolved-invalid");
    expect_unread_for(START "\"page\":{\"on\":{\"manual\":true},\"use\":\"page\"},"
                            "\"page-commit\":{\"on\":{\"manual\":true},\"run\":[[\"tool\"]]}}}",
                      writer, "ci-resolved-invalid");
}

static int resolves(void) {
    ci_file file;
    naula_refusal refusal;
    char *text = NULL;
    naula_status status = parse(PAGE_CALLER, &file, &refusal);
    if (status == NAULA_OK) {
        text = ci_resolved_text(&file);
    }
    CHECK(status == NAULA_OK || status == NAULA_OUT_OF_MEMORY);
    ci_file_release(&file);
    status = text == NULL ? NAULA_OUT_OF_MEMORY
                          : ci_file_parse((const uint8_t *)PAGE_CALLER, strlen(PAGE_CALLER), NULL, &file, &refusal);
    if (status == NAULA_OK) {
        status = ci_resolved_read((const uint8_t *)text, strlen(text), &file, &refusal);
    }
    CHECK(status == NAULA_OK || status == NAULA_OUT_OF_MEMORY);
    ci_file_release(&file);
    naula_memory_release(text);
    return status == NAULA_OK;
}

static void every_failed_allocation_is_answered(void) {
    served = PAGE_WORKFLOW;
    uint64_t before = naula_memory_live_blocks();
    naula_memory_fail_at(0);
    CHECK(resolves());
    uint64_t attempts = naula_memory_attempts();
    CHECK(attempts > 0 && naula_memory_live_blocks() == before);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        naula_memory_fail_at(attempt);
        CHECK(!resolves());
        naula_memory_fail_at(0);
        CHECK(naula_memory_live_blocks() == before);
    }
}

int main(void) {
    naula_json_use_allocator();
    every_document_has_one_verdict();
    a_workflow_resolves_to_plain_commands();
    only_what_the_file_says_changes_its_digest();
    a_refusal_names_the_file_it_is_about();
    a_workflow_is_held_to_the_rules_of_a_job();
    a_resolved_form_holds_no_more_than_naula_writes();
    a_resolved_form_is_held_to_the_rules_of_a_job();
    every_failed_allocation_is_answered();
    return check_summary("ci_shared_test");
}
