#include <stdio.h>
#include <string.h>

#include "ci_file.h"
#include "ci_hosts.h"
#include "ci_run.h"
#include "cli.h"
#include "naula/memory.h"

typedef enum ci_action { CI_WRITE, CI_CHECK } ci_action;

static naula_status refuse_unknown_job(const ci_file *file, const char *name, naula_refusal *refusal) {
    char known[512] = "";
    for (size_t index = 0; index < file->job_count; index++) {
        size_t used = strlen(known);
        snprintf(known + used, sizeof known - used, "%s%s", index == 0 ? "" : ", ", file->jobs[index].name);
    }
    naula_refuse_on_one_line(refusal, "ci-job-unknown", "name one of the jobs ci.json holds", "ci.json has no job %.200s, only %s",
                             name, known);
    return NAULA_REFUSED;
}

static naula_status run_named_job(const char *repository, const char *name, int *exit_code, naula_refusal *refusal) {
    ci_file file;
    naula_status status = ci_file_read(repository, &file, refusal);
    if (status == NAULA_OK) {
        const ci_job *job = ci_file_job(&file, name);
        status = job == NULL ? refuse_unknown_job(&file, name, refusal)
                             : ci_run_job(repository, job, exit_code, refusal);
    }
    ci_file_release(&file);
    return status;
}

static naula_status refuse_without_writer(const char *provider, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-no-writer", "write that host's file by hand and let it call naula ci run <job>",
                             "this naula has no writer for %s", provider);
    return NAULA_REFUSED;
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
    for (size_t index = 0; status == NAULA_OK && index < hosts.count; index++) {
        status = refuse_without_writer(hosts.providers[index], refusal);
    }
    ci_hosts_release(&hosts);
    ci_file_release(&file);
    return status;
}

int cli_command_ci(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("ci", count, values, CLI_ALLOW_REPO, 1, 2, &arguments)) {
        return CLI_USAGE;
    }
    const char *action = arguments.positional[0];
    int is_run = strcmp(action, "run") == 0;
    if (!is_run && strcmp(action, "write") != 0 && strcmp(action, "check") != 0) {
        return cli_usage_error("ci", "takes run, write or check");
    }
    if (is_run && arguments.positional_count != 2) {
        return cli_usage_error("ci", "run takes the name of one job");
    }
    if (!is_run && arguments.positional_count != 1) {
        return cli_usage_error("ci", "write and check take no job");
    }
    naula_refusal refusal = cli_fresh_refusal();
    int exit_code = CLI_DONE;
    char *repository = cli_repository(&arguments);
    naula_status status = NAULA_OUT_OF_MEMORY;
    if (repository != NULL) {
        status = is_run ? run_named_job(repository, arguments.positional[1], &exit_code, &refusal)
                        : write_or_check(repository, strcmp(action, "check") == 0 ? CI_CHECK : CI_WRITE, &refusal);
    }
    naula_memory_release(repository);
    return status == NAULA_OK ? exit_code : cli_refused(status, &refusal);
}
