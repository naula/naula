#ifndef NAULA_CI_COMMAND_H
#define NAULA_CI_COMMAND_H

#include "ci_texts.h"

/**
 * One command of a job: its words, the variables it sees beside those every command does, as `NAME=value`, and the
 * systems it runs on, none for every one of the job.
 */
typedef struct ci_command {
    ci_texts words;
    ci_texts variables;
    ci_texts systems;
} ci_command;

/** Reads a list of words, or an object with `run`, `env` and `systems`, into the zeroed `command`. */
naula_status ci_command_read(const cJSON *json, const member_path *path, ci_command *command, naula_refusal *refusal);

void ci_command_release(ci_command *command);

/** The system naula itself was built for, as `linux-x64`. */
const char *ci_system_here(void);

int ci_command_runs_on(const ci_command *command, const char *system);

/** Whether `variable`, as `NAME=value`, sets `name`, which Windows takes in any case of letters. */
int ci_variable_is(const char *variable, const char *name);

extern const char *const CI_RUN_FIX;

#endif
