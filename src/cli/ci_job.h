#ifndef NAULA_CI_JOB_H
#define NAULA_CI_JOB_H

#include "ci_command.h"

/** A branch is named by its role alone; which branch that is on a host is not the file's to say. */
typedef struct ci_triggers {
    int push_default;
    int push_development;
    int push_any;
    int pull;
    int tag;
    int manual;
    char *schedule;
} ci_triggers;

#define CI_LOGIN_VARIABLE "NAULA_CI_LOGIN"

typedef struct ci_job {
    char *name;
    ci_triggers on;
    /** What a host runs the job on, one machine each; none for linux-x64 alone. Here it runs on any. */
    ci_texts systems;
    /** The jobs that have to end well in the same run before a host starts this one. */
    ci_texts needs;
    /** The jobs as whose checks the commit this one makes is marked on the host, once each judged what is in it. */
    ci_texts marks;
    /** Whether naula places the dependencies of repo.json in `siblings/` before the first command. */
    int has_siblings;
    /** Whether its commands read the repo's whole history, which a host leaves out unless told. */
    int has_history;
    /** Whether its commands get the host's login, one that can only read, as the variable CI_LOGIN_VARIABLE. */
    int reads_with_login;
    /** Whether it is naula's own check of a change, which a host gives the whole history, its place and a login. */
    int checks;
    /** Whether it merges the development branch into the default one, which ci_promote does on a host. */
    int promotes;
    ci_command *commands;
    size_t command_count;
    ci_texts writes;
    /** The tools naula places before the first command, each as `<name>=<exact version>`. */
    ci_texts tools;
    /** The settings its commands ask for, each once. */
    ci_texts settings;
    /** How long a host lets the job run, 0 where the file leaves that to the host. */
    int minutes;
    /** The shared workflow the job is, NULL for one ci.json describes itself. */
    char *uses;
} ci_job;

/** Reads the members `on`, `systems`, `needs`, `siblings`, `history`, `login` and `marks`. The caller has judged which members `json` may have, here and below. */
naula_status ci_job_read_triggers(const cJSON *json, const member_path *path, ci_job *job, naula_refusal *refusal);

/** Reads `run`, `writes`, `minutes` and `tools`, and judges the files against what no job may write and the triggers read before. */
naula_status ci_job_read_work(const cJSON *json, const member_path *path, const ci_scope *scope, ci_job *job,
                              naula_refusal *refusal);

/** What starts `job` and not `needed`, as ci.json writes it; NULL where all that starts `job` starts `needed` too. */
const char *ci_job_start_lacking(const ci_job *job, const ci_job *needed);

int ci_is_whole_number(const cJSON *json, double lowest, double highest);

void ci_job_release(ci_job *job);

#endif
