#include "ci_host_files.h"

#include <stdio.h>
#include <string.h>

#include "ci_disk.h"
#include "ci_output.h"
#include "ci_run.h"
#include "cli.h"
#include "disk.h"
#include "naula/memory.h"
#include "naula/provider.h"

typedef naula_status (*file_action)(const char *repository, const naula_ci_file *file, naula_refusal *refusal);

/** What a host's file says of a job and of those that run with it for a mark. */
typedef struct job_wants {
    int has_tools;
    int has_source;
    int has_history;
} job_wants;

static job_wants wants_of(const ci_file *file, const ci_job *job) {
    const ci_run run = {NULL, file, job, NULL};
    job_wants wants = {0, 0, job->checks};
    for (size_t index = 0; index < ci_run_part_count(&run); index++) {
        const ci_job *part = ci_run_part(&run, index).job;
        wants.has_tools = wants.has_tools || part->tools.count > 0;
        wants.has_source = wants.has_source || ci_job_has_source(part);
        wants.has_history = wants.has_history || part->has_history;
    }
    return wants;
}

static naula_status make_graph(const ci_file *file, naula_ci_job **jobs, naula_ci_graph *graph) {
    *jobs = naula_memory_allocate(file->job_count * sizeof **jobs);
    if (*jobs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < file->job_count; index++) {
        const ci_job *job = &file->jobs[index];
        const job_wants wants = wants_of(file, job);
        (*jobs)[index] = (naula_ci_job){.name = job->name,
                                        .push_default = job->on.push_default,
                                        .push_development = job->on.push_development,
                                        .push_any = job->on.push_any,
                                        .pull = job->on.pull,
                                        .tag = job->on.tag,
                                        .manual = job->on.manual,
                                        .schedule = job->on.schedule,
                                        .writes = job->writes.count > 0,
                                        .minutes = job->minutes,
                                        .systems = (const char *const *)job->systems.items,
                                        .system_count = job->systems.count,
                                        .needs = (const char *const *)job->needs.items,
                                        .need_count = job->needs.count,
                                        .checks = job->checks,
                                        .promotes = job->promotes,
                                        .fetches = job->has_siblings || (wants.has_tools && wants.has_source),
                                        .has_history = wants.has_history,
                                        .reads_with_login = job->reads_with_login,
                                        .settings = (const char *const *)job->settings.items,
                                        .setting_count = job->settings.count,
                                        .marks = (const char *const *)job->marks.items,
                                        .mark_count = job->marks.count,
                                        .asks_a_home = wants.has_source};
    }
    *graph = (naula_ci_graph){file->naula, *jobs, file->job_count};
    return NAULA_OK;
}

static const naula_provider *find_writer(const char *word) {
    for (size_t index = 0; naula_provider_built_in(index) != NULL; index++) {
        const naula_provider *provider = naula_provider_built_in(index);
        if (strcmp(provider->word, word) == 0 && naula_provider_writes_ci(provider)) {
            return provider;
        }
    }
    return NULL;
}

static int is_listed(const naula_ci_file *files, size_t count, const char *path) {
    for (size_t index = 0; index < count; index++) {
        if (strcmp(files[index].path, path) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status refuse_left(const char *path, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-file-left", "remove it, or rename it if you wrote it by hand",
                             "%s is named like a file naula writes, and no job of ci.json makes it", path);
    return NAULA_REFUSED;
}

/** Every name in the folder of the pattern `made`, whose length with its last slash is `length`. */
static naula_status read_folder_of(const char *repository, const char *made, int *length, char ***names, size_t *count,
                                   naula_refusal *refusal) {
    const char *slash = strrchr(made, '/');
    *length = slash == NULL ? 0 : (int)(slash + 1 - made);
    char *folder = cli_format("%s/%.*s", repository, *length, made);
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : ci_disk_names(folder, names, count, refusal);
    naula_memory_release(folder);
    return status;
}

/** Looks for a file no job makes any more, which the host would still run. */
static naula_status check_none_left(const char *repository, const char *made, const naula_ci_file *files, size_t count,
                                    naula_refusal *refusal) {
    char **names = NULL;
    size_t name_count = 0;
    int length = 0;
    naula_status status = read_folder_of(repository, made, &length, &names, &name_count, refusal);
    for (size_t index = 0; status == NAULA_OK && index < name_count; index++) {
        char *path = cli_format("%.*s%s", length, made, names[index]);
        if (path == NULL) {
            status = NAULA_OUT_OF_MEMORY;
        } else if (ci_output_names(made, path) && !is_listed(files, count, path)) {
            status = refuse_left(path, refusal);
        }
        naula_memory_release(path);
    }
    disk_names_release(names, name_count);
    return status;
}

/** Says in one line which files beside its own the host reads too, whose rights ci.json says nothing of. */
static naula_status print_not_judged(const char *repository, const char *made, naula_refusal *refusal) {
    char **names = NULL;
    size_t count = 0;
    size_t shown = 0;
    int length = 0;
    naula_status status = read_folder_of(repository, made, &length, &names, &count, refusal);
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        if (!ci_output_names(made + length, names[index])) {
            cli_print_plain_format(stdout, "%s%s", shown++ == 0 ? "not judged, since ci.json does not make them: " : ", ",
                                   names[index]);
        }
    }
    if (shown > 0) {
        fputs("\n", stdout);
    }
    disk_names_release(names, count);
    return status;
}

static naula_status write_file(const char *repository, const naula_ci_file *file, naula_refusal *refusal) {
    naula_status status = ci_disk_write(repository, file->path, file->bytes, file->length, refusal);
    if (status == NAULA_OK) {
        cli_print_plain_format(stdout, "wrote %s", file->path);
        fputs("\n", stdout);
    }
    return status;
}

/** A checkout of Windows may have put a carriage return before every line feed; a made file holds none. */
static int is_made_text(const naula_ci_file *file, const uint8_t *bytes, size_t length) {
    size_t made = 0;
    for (size_t at = 0; at < length; at++) {
        int is_line_end = bytes[at] == '\r' && at + 1 < length && bytes[at + 1] == '\n';
        if (!is_line_end && (made == file->length || (uint8_t)file->bytes[made++] != bytes[at])) {
            return 0;
        }
    }
    return made == file->length;
}

static naula_status check_file(const char *repository, const naula_ci_file *file, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    char *path = cli_join(repository, file->path);
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_file_read(path, &bytes, &length, &error);
    int is_same = status == NAULA_OK && is_made_text(file, bytes, length);
    naula_memory_release(bytes);
    naula_memory_release(path);
    if (is_same || status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    naula_refuse_on_one_line(refusal, "ci-file-stale", "run naula ci write and commit what it wrote",
                             status == NAULA_OK ? "%s is not what naula ci write makes of ci.json"
                                                : "%s is missing or no plain file",
                             file->path);
    return NAULA_REFUSED;
}

/** Makes the files of one host and, with an `act`, does that to each. */
static naula_status visit_host(const char *repository, const naula_ci_graph *graph, const char *word, file_action act,
                               naula_refusal *refusal) {
    const naula_provider *writer = find_writer(word);
    naula_ci_file *files = NULL;
    size_t count = 0;
    if (writer == NULL) {
        naula_refuse_on_one_line(refusal, "ci-no-writer", "write that host's file by hand and let it call naula ci run <job>",
                                 "this naula has no writer for %s", word);
        return NAULA_REFUSED;
    }
    naula_status status = writer->ci_files(graph, &files, &count, refusal);
    if (status == NAULA_OK && act == NULL) {
        status = check_none_left(repository, writer->ci_made, files, count, refusal);
    }
    for (size_t index = 0; act != NULL && status == NAULA_OK && index < count; index++) {
        status = act(repository, &files[index], refusal);
    }
    if (status == NAULA_OK && act == check_file) {
        status = print_not_judged(repository, writer->ci_made, refusal);
    }
    naula_ci_file_list_release(files, count);
    return status;
}

/** Visits every host twice, the first time only to refuse, so nothing is written for one where another is refused. */
static naula_status visit_hosts(const char *repository, const ci_file *file, const ci_hosts *hosts, file_action act,
                                naula_refusal *refusal) {
    naula_ci_graph graph;
    naula_ci_job *jobs = NULL;
    naula_status status = make_graph(file, &jobs, &graph);
    for (size_t index = 0; status == NAULA_OK && index < 2 * hosts->count; index++) {
        status = visit_host(repository, &graph, hosts->providers[index % hosts->count],
                            index < hosts->count ? NULL : act, refusal);
    }
    naula_memory_release(jobs);
    return status;
}

naula_status ci_host_files_write(const char *repository, const ci_file *file, const ci_hosts *hosts,
                                 naula_refusal *refusal) {
    return visit_hosts(repository, file, hosts, write_file, refusal);
}

naula_status ci_host_files_check(const char *repository, const ci_file *file, const ci_hosts *hosts,
                                 naula_refusal *refusal) {
    return visit_hosts(repository, file, hosts, check_file, refusal);
}
