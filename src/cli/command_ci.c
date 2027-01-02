#include <stdio.h>
#include <string.h>

#include "ci_before.h"
#include "ci_commit.h"
#include "ci_graph.h"
#include "ci_host_files.h"
#include "ci_hosts.h"
#include "ci_made.h"
#include "ci_promote.h"
#include "ci_run.h"
#include "ci_tool_place.h"
#include "cli.h"
#include "naula/memory.h"

typedef enum ci_action { CI_FETCH, CI_RUN, CI_COMMIT, CI_PROMOTE, CI_WRITE, CI_CHECK, CI_UNKNOWN } ci_action;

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

static naula_status run_and_hand_over(const ci_run *run, const char *folder, int *exit_code, naula_refusal *refusal) {
    ci_before before;
    if (run->job->promotes) {
        naula_refuse_on_one_line(refusal, "ci-job-pushes", "push to development, where the host runs it after its tests",
                                 "%s promotes what was tested there, and ci run pushes nothing", run->job->name);
        return NAULA_REFUSED;
    }
    if (folder == NULL || run->job->writes.count == 0) {
        return ci_run_job(run, exit_code, refusal);
    }
    naula_status status = ci_before_read(run->repository, run->job, &before, refusal);
    if (status == NAULA_OK) {
        status = ci_run_job(run, exit_code, refusal);
    }
    if (status == NAULA_OK && *exit_code == 0) {
        status = ci_made_hand_over(run->repository, run->job, &before, folder, refusal);
    }
    ci_before_release(&before);
    return status;
}

/** It says itself why it ends with another code than 0. */
static int place_siblings(const ci_run *run, const cli_arguments *arguments) {
    char repo[] = "--repo";
    char offline[] = "--offline";
    char *values[] = {repo, (char *)run->repository, arguments->offline ? offline : NULL, NULL};
    int code = run->job->has_siblings ? cli_command_siblings(arguments->offline ? 3 : 2, values) : CLI_DONE;
    fflush(stdout);
    return code;
}

static int asks_for_tools(const ci_run *run) {
    for (size_t index = 0; index < ci_run_part_count(run); index++) {
        if (ci_run_part(run, index).job->tools.count > 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status place_tools(const ci_run *run, int is_offline, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < ci_run_part_count(run); index++) {
        ci_texts placed = {NULL, 0};
        status = ci_tools_place(&ci_run_part(run, index).job->tools, is_offline, &placed, refusal);
        ci_texts_release(&placed);
    }
    return status;
}

static naula_status fetch(const ci_run *run, const cli_arguments *arguments, int *exit_code, naula_refusal *refusal) {
    if (!run->job->has_siblings && !asks_for_tools(run)) {
        naula_refuse_on_one_line(refusal, "ci-nothing-to-fetch", "give it \"siblings\": true or tools, or run it as it is",
                                 "%s asks for no dependencies and no tools", run->job->name);
        return NAULA_REFUSED;
    }
    *exit_code = place_siblings(run, arguments);
    return *exit_code == CLI_DONE ? place_tools(run, arguments->offline, refusal) : NAULA_OK;
}

static naula_status place_and_run(const ci_run *run, const cli_arguments *arguments, const char *folder, int *exit_code,
                                  naula_refusal *refusal) {
    *exit_code = place_siblings(run, arguments);
    return *exit_code == CLI_DONE ? run_and_hand_over(run, folder, exit_code, refusal) : NAULA_OK;
}

static naula_status act_on_job(const char *repository, ci_action action, const cli_arguments *arguments, ci_source *source,
                               int *exit_code, naula_refusal *refusal) {
    ci_file file;
    const char *name = arguments->positional[1];
    char *folder = arguments->files == NULL ? NULL : cli_absolute_path(arguments->files);
    if (arguments->files != NULL && folder == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = ci_graph_read(repository, &file, refusal);
    if (status == NAULA_OK) {
        ci_run run = {repository, &file, ci_file_job(&file, name), source};
        status = run.job == NULL        ? refuse_unknown_job(&file, name, refusal)
                 : action == CI_COMMIT  ? ci_commit_job(repository, run.job, folder, refusal)
                 : action == CI_PROMOTE ? ci_promote(repository, &file, run.job, folder, refusal)
                 : action == CI_FETCH   ? fetch(&run, arguments, exit_code, refusal)
                                        : place_and_run(&run, arguments, folder, exit_code, refusal);
    }
    ci_file_release(&file);
    naula_memory_release(folder);
    return status;
}

static naula_status visit_host_files(const char *repository, ci_action action, naula_refusal *refusal) {
    ci_file file;
    ci_hosts hosts;
    memset(&hosts, 0, sizeof hosts);
    naula_status status = ci_graph_read(repository, &file, refusal);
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

static naula_status write_or_check(const char *repository, ci_action action, ci_source *source,
                                   naula_refusal *refusal) {
    ci_shared_reader reader = ci_source_reader(source);
    naula_status status = action == CI_CHECK ? ci_graph_check(repository, &reader, refusal)
                                             : ci_graph_write(repository, &reader, refusal);
    return status == NAULA_OK ? visit_host_files(repository, action, refusal) : status;
}

static ci_action read_action(const char *word) {
    static const char *const words[] = {"fetch", "run", "commit", "promote", "write", "check"};
    for (size_t index = 0; index < sizeof words / sizeof words[0]; index++) {
        if (strcmp(word, words[index]) == 0) {
            return (ci_action)index;
        }
    }
    return CI_UNKNOWN;
}

int cli_command_ci(int count, char **values) {
    cli_arguments arguments;
    unsigned allowed = CLI_ALLOW_REPO | CLI_ALLOW_FILES | CLI_ALLOW_OFFLINE | CLI_ALLOW_ACCEPT;
    if (!cli_parse_arguments("ci", count, values, allowed, 1, 2, &arguments)) {
        return CLI_USAGE;
    }
    ci_action action = read_action(arguments.positional[0]);
    int takes_job = action == CI_FETCH || action == CI_RUN || action == CI_COMMIT || action == CI_PROMOTE;
    if (action == CI_UNKNOWN) {
        return cli_usage_error("ci", "takes fetch, run, commit, promote, write or check");
    }
    if (takes_job && arguments.positional_count != 2) {
        return cli_usage_error("ci", "fetch, run, commit and promote take the name of one job");
    }
    if (action == CI_COMMIT && arguments.files == NULL) {
        return cli_usage_error("ci", "commit takes --files with the folder naula ci run --files made");
    }
    if (action == CI_FETCH && arguments.files != NULL) {
        return cli_usage_error("ci", "fetch takes no --files");
    }
    if (action == CI_PROMOTE && arguments.files == NULL) {
        return cli_usage_error("ci", "promote takes --files with a folder naula may work in");
    }
    if (!takes_job && (arguments.positional_count != 1 || arguments.files != NULL)) {
        return cli_usage_error("ci", "write and check take no job and no --files");
    }
    naula_refusal refusal = cli_fresh_refusal();
    int exit_code = CLI_DONE;
    char *repository = cli_repository(&arguments);
    ci_source source;
    ci_source_start(&arguments, repository, &source);
    naula_status status = NAULA_OUT_OF_MEMORY;
    if (repository != NULL) {
        status = takes_job ? act_on_job(repository, action, &arguments, &source, &exit_code, &refusal)
                           : write_or_check(repository, action, &source, &refusal);
    }
    ci_source_end(&source);
    naula_memory_release(repository);
    return status == NAULA_OK ? exit_code : cli_refused(status, &refusal);
}
