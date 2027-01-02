#ifndef NAULA_CI_COMMAND_H
#define NAULA_CI_COMMAND_H

#include "ci_texts.h"

typedef enum ci_word_kind {
    CI_WORD_TEXT,
    /** The path `text` in the checkout of the shared workflow the job uses. */
    CI_WORD_SOURCE,
    /** The machine's number of processors. */
    CI_WORD_PROCESSORS,
    /** What the host's settings, or here the environment, hold under the name `text`. */
    CI_WORD_SETTING
} ci_word_kind;

typedef struct ci_word {
    ci_word_kind kind;
    char *text;
} ci_word;

/**
 * One command of a job: its words, the variables it sees beside those every command does, as `NAME=value`, and the
 * systems it runs on, none for every one of the job.
 */
typedef struct ci_command {
    ci_word *words;
    size_t word_count;
    ci_texts variables;
    ci_texts systems;
} ci_command;

/** Reads a list of words, or an object with `run`, `env` and `systems`, into the zeroed `command`. */
naula_status ci_command_read(const cJSON *json, const member_path *path, const ci_scope *scope, ci_command *command,
                             naula_refusal *refusal);

/** Reads the list of the systems a command or a job runs on. */
naula_status ci_systems_read(const cJSON *json, const member_path *path, const ci_scope *scope, ci_texts *systems,
                             naula_refusal *refusal);

void ci_command_release(ci_command *command);

/** The system naula itself was built for, as `linux-x64`. */
const char *ci_system_here(void);

/** The variable that brings naula the setting of the name behind it. */
#define CI_SETTING_PREFIX "NAULA_SETTING_"

int ci_command_runs_on(const ci_command *command, const char *system);

/** Whether `variable`, as `NAME=value`, sets `name`, which Windows takes in any case of letters. */
int ci_variable_is(const char *variable, const char *name);

extern const char *const CI_RUN_FIX;

#endif
