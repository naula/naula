#include "ci_shared.h"

#include <string.h>

#include "ci_file.h"
#include "naula/json.h"
#include "naula/memory.h"

#define LARGEST_NUMBER 1000000000

static const member_file SHARED_FILE = {
    "the file", "ci-shared-invalid",
    "remove the member: a shared workflow holds format, inputs and job, an input kind and default, and the job run, writes "
    "and minutes; when it runs, and with which rights, only the repo that uses it says"};

static const char *const ENTRY_FIX =
    "name the workflow's repo by its git id and a place, its full commit and the path of the file in it, for example "
    "{ \"id\": \"git:<root commit>\", \"at\": [\"<provider>:<number>\"], \"commit\": \"<commit>\", \"path\": \"test.json\" }";
static const char *const VALUE_FIX =
    "give each input one whole value of its kind: a text for a word, a list of texts for words or systems, a list of "
    "commands, or a whole number";
static const char *const INPUTS_FIX =
    "name each input with lowercase words joined by single hyphens and give it a kind, for example \"inputs\": { \"task\": { "
    "\"kind\": \"words\", \"default\": [\"test\"] } }";
static const char *const KIND_FIX = "write word, words, commands, systems or number";
static const char *const GIVEN_FIX = "give in with a value for every input that has no default, and for no other name";

typedef struct kind_name {
    const char *name;
    ci_input_kind kind;
} kind_name;

static const kind_name KINDS[] = {{"word", CI_INPUT_WORD},
                                  {"words", CI_INPUT_WORDS},
                                  {"commands", CI_INPUT_COMMANDS},
                                  {"systems", CI_INPUT_SYSTEMS},
                                  {"number", CI_INPUT_NUMBER}};

static int is_whole_repo(const naula_reference *reference) {
    return reference->id != NULL && repo_file_is_org_reference_id(reference->id);
}

naula_status ci_shared_read_entry(const cJSON *json, const member_path *path, ci_shared *shared,
                                  naula_refusal *refusal) {
    static const char *const members[] = {"id", "at", "commit", "path", NULL};
    naula_status status = repo_file_check_members(json, path, members, refusal);
    for (size_t index = 0; status == NAULA_OK && members[index] != NULL; index++) {
        status = repo_file_require(json, path, members[index], ENTRY_FIX, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_reference(json, path, &shared->reference, refusal);
    }
    if (status == NAULA_OK && !is_whole_repo(&shared->reference)) {
        return repo_file_refuse(refusal, path, ENTRY_FIX, "does not name a whole repo by its git id");
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "commit", repo_file_is_commit, ENTRY_FIX, &shared->commit, refusal);
    }
    return status == NAULA_OK
               ? repo_file_read_text(json, path, "path", repo_file_is_relative_path, ENTRY_FIX, &shared->path, refusal)
               : status;
}

void ci_shared_release(ci_shared *shared) {
    naula_memory_release(shared->name);
    repo_file_release_reference(&shared->reference);
    naula_memory_release(shared->commit);
    naula_memory_release(shared->path);
    memset(shared, 0, sizeof *shared);
}

static naula_status check_command(const cJSON *json, const member_path *path, naula_refusal *refusal) {
    ci_command command;
    memset(&command, 0, sizeof command);
    naula_status status = ci_command_read(json, path, NULL, &command, refusal);
    ci_command_release(&command);
    return status;
}

/** Each item of a list a text or a command, whichever of the two are allowed. */
static naula_status check_items(const cJSON *list, const member_path *path, int takes_texts, int takes_commands,
                                naula_refusal *refusal) {
    if (!cJSON_IsArray(list)) {
        return repo_file_refuse(refusal, path, VALUE_FIX, "is not a list");
    }
    naula_status status = NAULA_OK;
    size_t index = 0;
    for (const cJSON *item = list->child; status == NAULA_OK && item != NULL; item = item->next) {
        member_path item_path = member_path_index(path, index++);
        if (takes_texts && cJSON_IsString(item)) {
            continue;
        }
        status = takes_commands ? check_command(item, &item_path, refusal)
                                : repo_file_refuse(refusal, &item_path, VALUE_FIX, "is not a text");
    }
    return status;
}

naula_status ci_shared_check_values(const cJSON *with, const member_path *path, naula_refusal *refusal) {
    naula_status status = repo_file_check_members(with, path, NULL, refusal);
    if (status == NAULA_OK && with->child == NULL) {
        return repo_file_refuse(refusal, path, VALUE_FIX, "gives no value");
    }
    for (const cJSON *value = with->child; status == NAULA_OK && value != NULL; value = value->next) {
        member_path value_path = member_path_child(path, value->string);
        if (!ci_is_name(value->string)) {
            return repo_file_refuse(refusal, path, INPUTS_FIX, "\"%.200s\" is no name of an input", value->string);
        }
        if (!cJSON_IsString(value) && !cJSON_IsNumber(value)) {
            status = check_items(value, &value_path, 1, 1, refusal);
        }
    }
    return status;
}

static naula_status check_systems(const cJSON *json, const member_path *path, naula_refusal *refusal) {
    ci_texts systems = {NULL, 0};
    naula_status status = ci_systems_read(json, path, NULL, &systems, refusal);
    ci_texts_release(&systems);
    return status;
}

static naula_status check_kind(const ci_input *input, naula_refusal *refusal) {
    switch (input->kind) {
    case CI_INPUT_WORDS:
        return check_items(input->value, &input->path, 1, 0, refusal);
    case CI_INPUT_COMMANDS:
        return check_items(input->value, &input->path, 0, 1, refusal);
    case CI_INPUT_SYSTEMS:
        return check_systems(input->value, &input->path, refusal);
    case CI_INPUT_NUMBER:
        return ci_is_whole_number(input->value, 0, LARGEST_NUMBER)
                   ? NAULA_OK
                   : repo_file_refuse(refusal, &input->path, VALUE_FIX, "is not a whole number");
    case CI_INPUT_WORD:
        break;
    }
    return cJSON_IsString(input->value) ? NAULA_OK
                                        : repo_file_refuse(refusal, &input->path, VALUE_FIX, "is not a text");
}

static naula_status read_kind(const cJSON *json, const member_path *path, ci_input *input, naula_refusal *refusal) {
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(json, "kind");
    for (size_t index = 0; cJSON_IsString(kind) && index < sizeof KINDS / sizeof KINDS[0]; index++) {
        if (strcmp(kind->valuestring, KINDS[index].name) == 0) {
            input->kind = KINDS[index].kind;
            return NAULA_OK;
        }
    }
    member_path kind_path = member_path_child(path, "kind");
    return repo_file_refuse(refusal, &kind_path, KIND_FIX, "is no kind of input this naula knows");
}

/** The default is judged even where a value is given, so a wrong one is not found by the first repo that needs it. */
static naula_status read_input(const cJSON *json, const member_path *path, const cJSON *with,
                               const member_path *with_path, ci_input *input, naula_refusal *refusal) {
    static const char *const members[] = {"kind", "default", NULL};
    const cJSON *given = cJSON_GetObjectItemCaseSensitive(with, json->string);
    naula_status status = repo_file_check_members(json, path, members, refusal);
    if (status == NAULA_OK) {
        status = read_kind(json, path, input, refusal);
    }
    input->name = json->string;
    input->value = cJSON_GetObjectItemCaseSensitive(json, "default");
    input->path = member_path_child(path, "default");
    if (status == NAULA_OK && input->value != NULL) {
        status = check_kind(input, refusal);
    }
    if (status == NAULA_OK && given != NULL) {
        input->value = given;
        input->path = member_path_child(with_path, json->string);
        status = check_kind(input, refusal);
    }
    if (status == NAULA_OK && input->value == NULL) {
        return repo_file_refuse(refusal, with_path, GIVEN_FIX, "gives no value for %s, which has no default",
                                json->string);
    }
    return status;
}

static naula_status read_inputs(const cJSON *inputs, const member_path *path, const cJSON *with,
                                const member_path *with_path, ci_scope *scope, naula_refusal *refusal) {
    naula_status status = repo_file_check_members(inputs, path, NULL, refusal);
    if (status != NAULA_OK || inputs->child == NULL) {
        return status == NAULA_OK ? repo_file_refuse(refusal, path, INPUTS_FIX, "names no input") : status;
    }
    scope->inputs = repo_file_allocate_array((size_t)cJSON_GetArraySize(inputs), sizeof *scope->inputs);
    if (scope->inputs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (const cJSON *input = inputs->child; status == NAULA_OK && input != NULL; input = input->next) {
        member_path input_path = member_path_child(path, input->string);
        if (!ci_is_name(input->string)) {
            return repo_file_refuse(refusal, path, INPUTS_FIX, "\"%.200s\" is no name of an input", input->string);
        }
        status = read_input(input, &input_path, with, with_path, &scope->inputs[scope->count++], refusal);
    }
    return status;
}

static naula_status refuse_undeclared(const cJSON *with, const member_path *with_path, const cJSON *inputs,
                                      naula_refusal *refusal) {
    for (const cJSON *value = with == NULL ? NULL : with->child; value != NULL; value = value->next) {
        if (cJSON_GetObjectItemCaseSensitive(inputs, value->string) == NULL) {
            return repo_file_refuse(refusal, with_path, GIVEN_FIX, "%.200s is no input of the shared workflow",
                                    value->string);
        }
    }
    return NAULA_OK;
}

static naula_status read_root(const cJSON *json, const cJSON *with, const member_path *with_path, ci_scope *scope,
                              ci_job *job, naula_refusal *refusal) {
    static const char *const members[] = {"format", "inputs", "job", NULL};
    static const char *const job_members[] = {"run", "writes", "minutes", NULL};
    const cJSON *inputs = cJSON_GetObjectItemCaseSensitive(json, "inputs");
    const cJSON *work = cJSON_GetObjectItemCaseSensitive(json, "job");
    member_path root = member_path_root_of(&SHARED_FILE);
    member_path inputs_path = member_path_child(&root, "inputs");
    member_path job_path = member_path_child(&root, "job");
    naula_status status = ci_file_judge_format(json, &root, refusal);
    if (status == NAULA_OK) {
        status = repo_file_check_members(json, &root, members, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_require(json, &root, "job", CI_RUN_FIX, refusal);
    }
    if (status == NAULA_OK && inputs != NULL) {
        status = read_inputs(inputs, &inputs_path, with, with_path, scope, refusal);
    }
    if (status == NAULA_OK) {
        status = refuse_undeclared(with, with_path, inputs, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_check_members(work, &job_path, job_members, refusal);
    }
    return status == NAULA_OK ? ci_job_read_work(work, &job_path, scope, job, refusal) : status;
}

/** Puts the file a refusal is about before its detail, which names a member alone. */
static naula_status name_the_file(const ci_shared *shared, naula_status status, naula_refusal *refusal) {
    char detail[sizeof refusal->detail];
    if (status == NAULA_REFUSED && strcmp(refusal->code, SHARED_FILE.refusal_code) == 0) {
        memcpy(detail, refusal->detail, sizeof detail);
        naula_refuse_on_one_line(refusal, SHARED_FILE.refusal_code, refusal->fix, "%s (%.200s at %.12s): %s", shared->name,
                                 shared->path, shared->commit, detail);
    }
    return status;
}

static naula_status parse(const uint8_t *bytes, size_t length, cJSON **json, naula_refusal *refusal) {
    const char *reason = NULL;
    naula_status status = naula_json_parse(bytes, length, json, &reason);
    if (status == NAULA_MALFORMED) {
        naula_refuse_on_one_line(refusal, SHARED_FILE.refusal_code, "write a shared workflow as one JSON object in UTF-8", "the file %s",
                                 reason);
        return NAULA_REFUSED;
    }
    return status;
}

naula_status ci_shared_read_work(const ci_shared *shared, const ci_shared_reader *reader, const cJSON *with,
                                 const member_path *with_path, ci_job *job, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    cJSON *json = NULL;
    ci_scope scope = {shared->name, NULL, 0};
    naula_status status = reader->read(reader->context, shared, &bytes, &length, refusal);
    if (status == NAULA_OK) {
        status = parse(bytes, length, &json, refusal);
    }
    if (status == NAULA_OK) {
        status = read_root(json, with, with_path, &scope, job, refusal);
    }
    naula_memory_release(scope.inputs);
    cJSON_Delete(json);
    naula_memory_release(bytes);
    return name_the_file(shared, status, refusal);
}
