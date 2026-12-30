#include <stdio.h>
#include <string.h>

#include "ci_before.h"
#include "ci_commit.h"
#include "ci_file.h"
#include "ci_host_files.h"
#include "ci_hosts.h"
#include "ci_made.h"
#include "ci_run.h"
#include "cli.h"
#include "naula/memory.h"

typedef enum ci_action { CI_RUN, CI_COMMIT, CI_WRITE, CI_CHECK, CI_UNKNOWN } ci_action;

static naula_status refuse_unknown_job(const ci_file *file, const char *name, naula_refusal *refusal) {
    char known[512] = "";
    for (size_t index = 0; index < file->job_count; index++) {
        size_t used = strlen(known);
        snprintf(known + used, sizeof known - used, "%s%s", index == 0 ? "" : ", ", file->jobs[index].name);
    }
    naula_refuse(refusal, "ci-job-unknown", "name one of the jobs ci.json holds", "ci.json has no job %.200s, only %s",
                 name, known);
    return NAULA_REFUSED;
}

static naula_status run_and_hand_over(const char *repository, const ci_job *job, const char *folder, int *exit_code,
                                      naula_refusal *refusal) {
    ci_before before;
    if (folder == NULL || job->writes.count == 0) {
        return ci_run_job(repository, job, exit_code, refusal);
    }
    naula_status status = ci_before_read(repository, job, &before, refusal);
    if (status == NAULA_OK) {
        status = ci_run_job(repository, job, exit_code, refusal);
    }
    if (status == NAULA_OK && *exit_code == 0) {
        status = ci_made_hand_over(repository, job, &before, folder, refusal);
    }
    ci_before_release(&before);
    return status;
}

static naula_status act_on_job(const char *repository, ci_action action, const cli_arguments *arguments, int *exit_code,
                               naula_refusal *refusal) {
    ci_file file;
    const char *name = arguments->positional[1];
    char *folder = arguments->files == NULL ? NULL : cli_absolute_path(arguments->files);
    if (arguments->files != NULL && folder == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = ci_file_read(repository, &file, refusal);
    const ci_job *job = status == NAULA_OK ? ci_file_job(&file, name) : NULL;
    if (status == NAULA_OK && job == NULL) {
        status = refuse_unknown_job(&file, name, refusal);
    } else if (status == NAULA_OK) {
        status = action == CI_COMMIT ? ci_commit_job(repository, job, folder, refusal)
                                     : run_and_hand_over(repository, job, folder, exit_code, refusal);
    }
    ci_file_release(&file);
    naula_memory_release(folder);
    return status;
}

static naula_status write_or_check(const char *repository, ci_action action, naula_refusal *refusal) {
    ci_file file;
    ci_hosts hosts;
    memset(&hosts, 0, sizeof hosts);
    naula_status status = ci_file_read(repository, &file, refusal);
    if (status == NAULA_OK && action == CI_CHECK) {
        printf("ci.json is right, jobs: %zu\n", file.job_count);
        fflush(stdout);
    }
    if (status == NAULA_OK) {
        status = ci_hosts_find(repository, &hosts, refusal);
    }
    if (status == NAULA_OK) {
        status = action == CI_CHECK ? ci_host_files_check(repository, &file, &hosts, refusal)
                                    : ci_host_files_write(repository, &file, &hosts, refusal);
    }
    ci_hosts_release(&hosts);
    ci_file_release(&file);
    return status;
}

static ci_action read_action(const char *word) {
    static const char *const words[] = {"run", "commit", "write", "check"};
    for (size_t index = 0; index < sizeof words / sizeof words[0]; index++) {
        if (strcmp(word, words[index]) == 0) {
            return (ci_action)index;
        }
    }
    return CI_UNKNOWN;
}

int cli_command_ci(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("ci", count, values, CLI_ALLOW_REPO | CLI_ALLOW_FILES, 1, 2, &arguments)) {
        return CLI_USAGE;
    }
    ci_action action = read_action(arguments.positional[0]);
    int takes_job = action == CI_RUN || action == CI_COMMIT;
    if (action == CI_UNKNOWN) {
        return cli_usage_error("ci", "takes run, commit, write or check");
    }
    if (takes_job && arguments.positional_count != 2) {
        return cli_usage_error("ci", "run and commit take the name of one job");
    }
    if (action == CI_COMMIT && arguments.files == NULL) {
        return cli_usage_error("ci", "commit takes --files with the folder naula ci run --files made");
    }
    if (!takes_job && (arguments.positional_count != 1 || arguments.files != NULL)) {
        return cli_usage_error("ci", "write and check take no job and no --files");
    }
    naula_refusal refusal = cli_fresh_refusal();
    int exit_code = CLI_DONE;
    char *repository = cli_repository(&arguments);
    naula_status status = NAULA_OUT_OF_MEMORY;
    if (repository != NULL) {
        status = takes_job ? act_on_job(repository, action, &arguments, &exit_code, &refusal)
                           : write_or_check(repository, action, &refusal);
    }
    naula_memory_release(repository);
    return status == NAULA_OK ? exit_code : cli_refused(status, &refusal);
}
