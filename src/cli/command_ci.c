#include <stdio.h>
#include <string.h>

#include "ci_graph.h"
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

static naula_status run_named_job(const char *repository, const char *name, ci_source *source, int *exit_code,
                                  naula_refusal *refusal) {
    ci_file file;
    naula_status status = ci_graph_read(repository, &file, refusal);
    if (status == NAULA_OK) {
        ci_run run = {repository, &file, ci_file_job(&file, name), source};
        status = run.job == NULL ? refuse_unknown_job(&file, name, refusal) : ci_run_job(&run, exit_code, refusal);
    }
    ci_file_release(&file);
    return status;
}

static naula_status refuse_without_writer(const char *provider, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-no-writer", "write that host's file by hand and let it call naula ci run <job>",
                             "this naula has no writer for %s", provider);
    return NAULA_REFUSED;
}

static naula_status print_verdict(const char *repository, naula_refusal *refusal) {
    ci_file file;
    naula_status status = ci_graph_read(repository, &file, refusal);
    if (status == NAULA_OK) {
        printf("ci.json is right, jobs: %zu\n", file.job_count);
        fflush(stdout);
    }
    ci_file_release(&file);
    return status;
}

static naula_status write_or_check(const char *repository, ci_action action, ci_source *source,
                                   naula_refusal *refusal) {
    ci_hosts hosts;
    ci_shared_reader reader = ci_source_reader(source);
    memset(&hosts, 0, sizeof hosts);
    naula_status status = action == CI_CHECK ? ci_graph_check(repository, &reader, refusal)
                                             : ci_graph_write(repository, &reader, refusal);
    if (status == NAULA_OK && action == CI_CHECK) {
        status = print_verdict(repository, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_hosts_find(repository, &hosts, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < hosts.count; index++) {
        status = refuse_without_writer(hosts.providers[index], refusal);
    }
    ci_hosts_release(&hosts);
    return status;
}

int cli_command_ci(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("ci", count, values, CLI_ALLOW_REPO | CLI_ALLOW_OFFLINE | CLI_ALLOW_ACCEPT, 1, 2, &arguments)) {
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
    ci_source source;
    ci_source_start(&arguments, repository, &source);
    naula_status status = NAULA_OUT_OF_MEMORY;
    if (repository != NULL) {
        status = is_run ? run_named_job(repository, arguments.positional[1], &source, &exit_code, &refusal)
                        : write_or_check(repository, strcmp(action, "check") == 0 ? CI_CHECK : CI_WRITE, &source,
                                         &refusal);
    }
    ci_source_end(&source);
    naula_memory_release(repository);
    return status == NAULA_OK ? exit_code : cli_refused(status, &refusal);
}
