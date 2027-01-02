#include "ci_job.h"

#include <string.h>

#include "ci_output.h"
#include "ci_schedule.h"
#include "ci_tools.h"
#include "naula/memory.h"

#define DEFAULT_ROLE "default"
#define DEVELOPMENT_ROLE "development"
#define ANY_ROLE "any"
#define LONGEST_MINUTES 7200

static const char *const ON_FIX = "say what starts the job with at least one of push, pull, tag, schedule and manual";
static const char *const SWITCH_FIX = "write true, or leave it out";
static const char *const PUSH_FIX = "list \"default\", \"development\" or both, or \"any\" alone, never a branch's own name";
static const char *const SCHEDULE_FIX =
    "write minute, hour, day of the month, month and day of the week (0 is Sunday) in numbers and UTC, for example "
    "\"17 5 * * *\"";
static const char *const WRITES_FIX =
    "list each file once by its path in the repo, for example \"page/*.svg\", where * stands for any characters of one "
    "name";
static const char *const PROTECTED_FIX =
    "name the files one by one, none of them ci.json, ci.resolved.json, repo.json, below .naula or .git or where a git host reads its "
    "CI from, which say what runs";
static const char *const PULL_FIX = "take pull out, or give the pull request a job of its own without writes";
static const char *const ONE_SYSTEM_FIX = "name one system, or give what runs on the others a job of its own without writes";
static const char *const NEEDS_FIX = "list each job that has to end well first once, by its name in jobs";
static const char *const MARKS_FIX = "list each job whose check the commit has to carry once, by its name in jobs";
static const char *const MINUTES_FIX = "write how many minutes the job may run, a whole number from 1 to 7200";

static const char *const LOGIN_FIX = "write \"read\", or leave it out";

static int is_login(const char *text) {
    return strcmp(text, "read") == 0;
}

static int is_push_role(const char *text) {
    return strcmp(text, DEFAULT_ROLE) == 0 || strcmp(text, DEVELOPMENT_ROLE) == 0 || strcmp(text, ANY_ROLE) == 0;
}

static naula_status read_switch(const cJSON *on, const member_path *path, const char *name, int *is_on,
                                naula_refusal *refusal) {
    const cJSON *member = cJSON_GetObjectItemCaseSensitive(on, name);
    if (member != NULL && !cJSON_IsTrue(member)) {
        member_path switch_path = member_path_child(path, name);
        return repo_file_refuse(refusal, &switch_path, SWITCH_FIX, "is not true");
    }
    *is_on = member != NULL;
    return NAULA_OK;
}

static naula_status read_push(const cJSON *on, const member_path *path, ci_triggers *triggers, naula_refusal *refusal) {
    const ci_text_rule rule = {is_push_role, PUSH_FIX, 1, 0, 0};
    ci_texts named = {NULL, 0};
    naula_status status = ci_texts_read_member(on, path, "push", &rule, NULL, &named, refusal);
    triggers->push_default = ci_texts_hold(&named, DEFAULT_ROLE);
    triggers->push_development = ci_texts_hold(&named, DEVELOPMENT_ROLE);
    triggers->push_any = ci_texts_hold(&named, ANY_ROLE);
    size_t count = named.count;
    ci_texts_release(&named);
    if (status == NAULA_OK && triggers->push_any && count > 1) {
        member_path push = member_path_child(path, "push");
        return repo_file_refuse(refusal, &push, PUSH_FIX, "names a branch beside \"any\", which is every one");
    }
    return status;
}

static naula_status read_triggers(const cJSON *on, const member_path *path, ci_triggers *triggers,
                                  naula_refusal *refusal) {
    static const char *const members[] = {"push", "pull", "tag", "schedule", "manual", NULL};
    naula_status status = repo_file_check_members(on, path, members, refusal);
    if (status == NAULA_OK && on->child == NULL) {
        return repo_file_refuse(refusal, path, ON_FIX, "names nothing that starts the job");
    }
    if (status == NAULA_OK) {
        status = read_push(on, path, triggers, refusal);
    }
    if (status == NAULA_OK) {
        status = read_switch(on, path, "pull", &triggers->pull, refusal);
    }
    if (status == NAULA_OK) {
        status = read_switch(on, path, "tag", &triggers->tag, refusal);
    }
    if (status == NAULA_OK) {
        status = read_switch(on, path, "manual", &triggers->manual, refusal);
    }
    if (status == NAULA_OK) {
        status = repo_file_read_text(on, path, "schedule", ci_schedule_is_valid, SCHEDULE_FIX, &triggers->schedule,
                                     refusal);
    }
    return status;
}

static naula_status append_command(const cJSON *json, const member_path *path, const ci_scope *scope, ci_job *job,
                                   naula_refusal *refusal) {
    ci_command *grown = naula_memory_reallocate(job->commands, (job->command_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    job->commands = grown;
    ci_command *command = &grown[job->command_count++];
    memset(command, 0, sizeof *command);
    return ci_command_read(json, path, scope, command, refusal);
}

static naula_status append_plain_commands(const ci_input *input, ci_job *job, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    size_t index = 0;
    for (const cJSON *command = input->value->child; status == NAULA_OK && command != NULL; command = command->next) {
        member_path command_path = member_path_index(&input->path, index++);
        status = append_command(command, &command_path, NULL, job, refusal);
    }
    return status;
}

/** One command, or all those the input in its place stands for, which are plain. */
static naula_status read_command(const cJSON *json, const member_path *path, const ci_scope *scope, ci_job *job,
                                 naula_refusal *refusal) {
    const ci_input *input = NULL;
    naula_status status = ci_scope_find(scope, json, path, CI_INPUT_COMMANDS, &input, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    return input == NULL ? append_command(json, path, scope, job, refusal)
                         : append_plain_commands(input, job, refusal);
}

static naula_status append_commands(const cJSON *list, const member_path *path, const ci_scope *scope, ci_job *job,
                                    naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    size_t index = 0;
    for (const cJSON *command = list->child; status == NAULA_OK && command != NULL; command = command->next) {
        member_path command_path = member_path_index(path, index++);
        status = read_command(command, &command_path, scope, job, refusal);
    }
    return status;
}

static naula_status read_commands(const cJSON *run, const member_path *path, const ci_scope *scope, ci_job *job,
                                  naula_refusal *refusal) {
    const ci_input *input = NULL;
    naula_status status = ci_scope_find(scope, run, path, CI_INPUT_COMMANDS, &input, refusal);
    if (status == NAULA_OK && input != NULL) {
        status = append_plain_commands(input, job, refusal);
    } else if (status == NAULA_OK && cJSON_IsArray(run)) {
        status = append_commands(run, path, scope, job, refusal);
    }
    return status == NAULA_OK && job->command_count == 0
               ? repo_file_refuse(refusal, path, CI_RUN_FIX, "is not a list of commands")
               : status;
}

static naula_status read_minutes(const cJSON *json, const member_path *path, const ci_scope *scope, ci_job *job,
                                 naula_refusal *refusal) {
    const cJSON *minutes = cJSON_GetObjectItemCaseSensitive(json, "minutes");
    const ci_input *input = NULL;
    member_path minutes_path = member_path_child(path, "minutes");
    naula_status status = ci_scope_find(scope, minutes, &minutes_path, CI_INPUT_NUMBER, &input, refusal);
    if (status != NAULA_OK || minutes == NULL) {
        return status;
    }
    const cJSON *number = input == NULL ? minutes : input->value;
    if (!ci_is_whole_number(number, 1, LONGEST_MINUTES)) {
        return repo_file_refuse(refusal, &minutes_path, MINUTES_FIX, "is no whole number from 1 to %d", LONGEST_MINUTES);
    }
    job->minutes = (int)number->valuedouble;
    return NAULA_OK;
}

int ci_is_whole_number(const cJSON *json, double lowest, double highest) {
    return cJSON_IsNumber(json) && json->valuedouble >= lowest && json->valuedouble <= highest &&
           json->valuedouble == (double)(long)json->valuedouble;
}

static naula_status judge_outputs(const ci_job *job, const member_path *path, naula_refusal *refusal) {
    member_path writes = member_path_child(path, "writes");
    for (size_t index = 0; index < job->writes.count; index++) {
        if (ci_output_reaches_protected(job->writes.items[index])) {
            member_path entry = member_path_index(&writes, index);
            return repo_file_refuse(refusal, &entry, PROTECTED_FIX, "\"%.200s\" could name a file no job may write",
                                    job->writes.items[index]);
        }
    }
    if (job->writes.count > 0 && job->on.pull) {
        return repo_file_refuse(refusal, path, PULL_FIX, "writes files and runs on a pull request, whose code is a stranger's");
    }
    if (job->writes.count > 0 && job->systems.count > 1) {
        return repo_file_refuse(refusal, path, ONE_SYSTEM_FIX,
                                "writes files on %zu systems, and only one machine's can be committed", job->systems.count);
    }
    return NAULA_OK;
}

naula_status ci_job_read_triggers(const cJSON *json, const member_path *path, ci_job *job, naula_refusal *refusal) {
    const ci_text_rule needs = {ci_is_name, NEEDS_FIX, 1, 0, 0};
    const ci_text_rule marks = {ci_is_name, MARKS_FIX, 1, 0, 0};
    member_path on = member_path_child(path, "on");
    naula_status status = repo_file_require(json, path, "on", ON_FIX, refusal);
    if (status == NAULA_OK) {
        status = read_triggers(cJSON_GetObjectItemCaseSensitive(json, "on"), &on, &job->on, refusal);
    }
    const cJSON *systems = cJSON_GetObjectItemCaseSensitive(json, "systems");
    if (status == NAULA_OK && systems != NULL) {
        member_path systems_path = member_path_child(path, "systems");
        status = ci_systems_read(systems, &systems_path, NULL, &job->systems, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_texts_read_member(json, path, "needs", &needs, NULL, &job->needs, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_texts_read_member(json, path, "marks", &marks, NULL, &job->marks, refusal);
    }
    if (status == NAULA_OK) {
        status = read_switch(json, path, "siblings", &job->has_siblings, refusal);
    }
    if (status == NAULA_OK) {
        status = read_switch(json, path, "history", &job->has_history, refusal);
    }
    char *login = NULL;
    if (status == NAULA_OK) {
        status = repo_file_read_text(json, path, "login", is_login, LOGIN_FIX, &login, refusal);
    }
    job->reads_with_login = login != NULL;
    naula_memory_release(login);
    return status;
}

const char *ci_job_start_lacking(const ci_job *job, const ci_job *needed) {
    const ci_triggers *on = &job->on;
    const ci_triggers *there = &needed->on;
    if (on->push_any && !there->push_any) {
        return "a push to any branch";
    }
    if (on->push_default && !there->push_default && !there->push_any) {
        return "a push to the default branch";
    }
    if (on->push_development && !there->push_development && !there->push_any) {
        return "a push to development";
    }
    if (on->schedule != NULL && (there->schedule == NULL || strcmp(on->schedule, there->schedule) != 0)) {
        return "its schedule";
    }
    return on->pull && !there->pull       ? "a pull request"
           : on->tag && !there->tag       ? "a tag"
           : on->manual && !there->manual ? "a person"
                                          : NULL;
}

static naula_status collect_settings(ci_job *job) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; index < job->command_count; index++) {
        const ci_command *command = &job->commands[index];
        for (size_t word = 0; status == NAULA_OK && word < command->word_count; word++) {
            const ci_word *asked = &command->words[word];
            if (asked->kind == CI_WORD_SETTING && !ci_texts_hold(&job->settings, asked->text)) {
                status = ci_texts_append(&job->settings, naula_memory_duplicate_text(asked->text));
            }
        }
    }
    return status;
}

naula_status ci_job_read_work(const cJSON *json, const member_path *path, const ci_scope *scope, ci_job *job,
                              naula_refusal *refusal) {
    const ci_text_rule writes = {ci_output_is_valid, WRITES_FIX, 1, CI_INPUT_WORDS, CI_INPUT_WORD | CI_INPUT_WORDS};
    member_path run = member_path_child(path, "run");
    naula_status status = repo_file_require(json, path, "run", CI_RUN_FIX, refusal);
    if (status == NAULA_OK) {
        status = read_commands(cJSON_GetObjectItemCaseSensitive(json, "run"), &run, scope, job, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_texts_read_member(json, path, "writes", &writes, scope, &job->writes, refusal);
    }
    if (status == NAULA_OK) {
        status = read_minutes(json, path, scope, job, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_tools_read(json, path, scope, &job->systems, &job->tools, refusal);
    }
    if (status == NAULA_OK) {
        status = collect_settings(job);
    }
    return status == NAULA_OK ? judge_outputs(job, path, refusal) : status;
}

void ci_job_release(ci_job *job) {
    naula_memory_release(job->name);
    naula_memory_release(job->on.schedule);
    for (size_t index = 0; index < job->command_count; index++) {
        ci_command_release(&job->commands[index]);
    }
    naula_memory_release(job->commands);
    naula_memory_release(job->uses);
    ci_texts_release(&job->writes);
    ci_texts_release(&job->systems);
    ci_texts_release(&job->needs);
    ci_texts_release(&job->marks);
    ci_texts_release(&job->tools);
    ci_texts_release(&job->settings);
}
