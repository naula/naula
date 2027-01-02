#include "ci_run.h"

#include <stdio.h>
#include <string.h>

#include "ci_changes.h"
#include "ci_environment.h"
#include "ci_git.h"
#include "ci_output.h"
#include "ci_tool_place.h"
#include "cli.h"
#include "disk.h"
#include "naula/memory.h"
#include "naula/run.h"
#include "parallel.h"

static void print_word(FILE *file, const char *word) {
    int is_quoted = word[0] == '\0' || strpbrk(word, " \t\r\n\"") != NULL;
    cli_print_plain_format(file, is_quoted ? " \"%s\"" : " %s", word);
}

static void print_words(FILE *file, const ci_texts *words) {
    for (size_t index = 0; index < words->count; index++) {
        print_word(file, words->items[index]);
    }
}

static void print_command(const ci_command *command, const ci_texts *words) {
    fputs("run:", stdout);
    print_words(stdout, &command->variables);
    print_words(stdout, words);
    fputs("\n", stdout);
    fflush(stdout);
}

/** Says how the command ended; a crash on Windows is a number below 0, known by its digits in hex. */
static void print_failure(const ci_job *job, const ci_texts *words, int exit_code) {
    fputs("naula: ", stderr);
    cli_print_plain_format(stderr, exit_code < 0 ? "%s ended with 0x%08X:" : "%s ended with %d:", job->name, exit_code);
    print_words(stderr, words);
    fputs("\n", stderr);
}

static naula_status expand_source(const ci_run *run, const ci_word *word, char **text, naula_refusal *refusal) {
    const char *folder = NULL;
    naula_status status = ci_source_folder(run->source, ci_file_shared(run->file, run->job->uses), &folder, refusal);
    if (status == NAULA_OK) {
        *text = strcmp(word->text, ".") == 0 ? naula_memory_duplicate_text(folder) : cli_join(folder, word->text);
    }
    return status;
}

static naula_status expand_setting(const ci_run *run, const char *name, char **text, naula_refusal *refusal) {
    char *variable = cli_format(CI_SETTING_PREFIX "%s", name);
    char *value = variable == NULL ? NULL : cli_environment(variable);
    int is_set = value != NULL && value[0] != '\0';
    if (variable != NULL && !is_set) {
        naula_refuse_on_one_line(refusal, "ci-setting-missing",
                                 "set it in the settings of the repo or its org on the host, or here as the variable "
                                 CI_SETTING_PREFIX "<name>",
                                 "%s asks for the setting %s, which has no value", run->job->name, name);
    }
    naula_status status = variable == NULL ? NAULA_OUT_OF_MEMORY : is_set ? NAULA_OK : NAULA_REFUSED;
    if (is_set) {
        *text = value;
    } else {
        naula_memory_release(value);
    }
    naula_memory_release(variable);
    return status;
}

/** The words as the program gets them, for the caller to release whatever this answers. */
static naula_status expand_words(const ci_run *run, const ci_command *command, ci_texts *words,
                                 naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    memset(words, 0, sizeof *words);
    for (size_t index = 0; status == NAULA_OK && index < command->word_count; index++) {
        const ci_word *word = &command->words[index];
        char *text = NULL;
        if (word->kind == CI_WORD_SOURCE) {
            status = expand_source(run, word, &text, refusal);
        } else if (word->kind == CI_WORD_SETTING) {
            status = expand_setting(run, word->text, &text, refusal);
        } else if (word->kind == CI_WORD_PROCESSORS) {
            text = cli_format("%zu", cli_processor_count());
        } else {
            text = naula_memory_duplicate_text(word->text);
        }
        if (status == NAULA_OK) {
            status = ci_texts_append(words, text);
        }
    }
    return status;
}

/** A source is named as it is written, since nothing is fetched for a command that does not run. */
static void print_skipped(const ci_command *command) {
    fputs("skip:", stdout);
    for (size_t index = 0; index < command->word_count; index++) {
        const char *text = command->words[index].text;
        print_word(stdout, text == NULL ? "<processors>" : text);
    }
    fputs(", which runs only on", stdout);
    print_words(stdout, &command->systems);
    fputs("\n", stdout);
}

static int is_path_from_the_repo(const char *program) {
    int is_absolute = program[0] == '/' || program[0] == '\\' || (program[0] != '\0' && program[1] == ':');
    return !is_absolute && strpbrk(program, "/\\") != NULL;
}

/**
 * What a command's first word starts: `naula` is this very program, so a job runs with the naula ci.json pins and needs none
 * on PATH. A program named by a path is the repo's own, so it is given whole: Windows would look for it from naula's folder,
 * not from the one the program starts in. NULL when memory ran out or this program cannot be told.
 */
static char *find_program(const char *repository, const char *named) {
    if (strcmp(named, "naula") == 0) {
        return cli_own_program();
    }
    return is_path_from_the_repo(named) ? cli_join(repository, named) : naula_memory_duplicate_text(named);
}

static naula_status start_program(const char *repository, const ci_texts *words, const ci_texts *environment,
                                  int *exit_code, naula_refusal *refusal) {
    char *named = words->items[0];
    char *whole = find_program(repository, named);
    if (whole == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    words->items[0] = whole;
    naula_status status = naula_run_shown((const char *const *)words->items, repository,
                                          (const char *const *)environment->items, exit_code, refusal);
    words->items[0] = named;
    naula_memory_release(whole);
    return status;
}

static naula_status run_command(const ci_run *run, const ci_command *command, const ci_texts *placed, int *exit_code,
                                naula_refusal *refusal) {
    ci_texts environment = {NULL, 0};
    ci_texts words;
    naula_status status = expand_words(run, command, &words, refusal);
    if (status == NAULA_OK) {
        print_command(command, &words);
        status = ci_environment_build(placed, &command->variables, &environment);
    }
    if (status == NAULA_OK) {
        status = start_program(run->repository, &words, &environment, exit_code, refusal);
    }
    if (status == NAULA_OK && *exit_code != 0) {
        print_failure(run->job, &words, *exit_code);
    }
    ci_texts_release(&environment);
    ci_texts_release(&words);
    return status;
}

/** A job of which nothing runs here would end as one that went well. */
static naula_status refuse_idle_job(const ci_job *job, naula_refusal *refusal) {
    for (size_t index = 0; index < job->command_count; index++) {
        if (ci_command_runs_on(&job->commands[index], ci_system_here())) {
            return NAULA_OK;
        }
    }
    naula_refuse_on_one_line(refusal, "ci-nothing-runs-here", "run it on one of the systems its commands name",
                             "no command of %s runs on %s", job->name, ci_system_here());
    return NAULA_REFUSED;
}

/** A program that reads a history cut off takes its oldest commit for the first one, and judges by that. */
static naula_status refuse_cut_history(const ci_run *run, naula_refusal *refusal) {
    const char *arguments[] = {"rev-parse", "--is-shallow-repository", NULL};
    naula_run_result result;
    if (!run->job->has_history) {
        return NAULA_OK;
    }
    naula_status status = ci_git_answer(run->repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (strncmp(result.output, "true", 4) == 0) {
        naula_refuse_on_one_line(refusal, "ci-history-cut", "run git fetch --unshallow",
                                 "%s reads the whole history, and this clone holds a part of it", run->job->name);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

/** Fetches every source the job will ask for: once one of its commands ran, git may do what that command set up. */
static naula_status fetch_sources(const ci_run *run, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < run->job->command_count; index++) {
        const ci_command *command = &run->job->commands[index];
        if (ci_command_runs_on(command, ci_system_here())) {
            ci_texts words;
            status = expand_words(run, command, &words, refusal);
            ci_texts_release(&words);
        }
    }
    return status;
}

int ci_job_has_source(const ci_job *job) {
    for (size_t index = 0; index < job->command_count; index++) {
        for (size_t word = 0; word < job->commands[index].word_count; word++) {
            if (job->commands[index].words[word].kind == CI_WORD_SOURCE) {
                return 1;
            }
        }
    }
    return 0;
}

static naula_status run_commands(const ci_run *run, const ci_texts *placed, int *exit_code, naula_refusal *refusal) {
    const ci_job *job = run->job;
    naula_status status = NAULA_OK;
    *exit_code = 0;
    for (size_t index = 0; status == NAULA_OK && *exit_code == 0 && index < job->command_count; index++) {
        const ci_command *command = &job->commands[index];
        if (ci_command_runs_on(command, ci_system_here())) {
            status = run_command(run, command, placed, exit_code, refusal);
        } else {
            print_skipped(command);
        }
    }
    return status;
}

static int is_named(const ci_texts *writes, const char *path) {
    for (size_t index = 0; index < writes->count; index++) {
        if (ci_output_names(writes->items[index], path)) {
            return 1;
        }
    }
    return 0;
}

static naula_status refuse_unnamed(const ci_job *job, const char *paths, size_t length, naula_refusal *refusal) {
    const char *first = NULL;
    size_t others = 0;
    for (const char *path = paths; path < paths + length; path += strlen(path) + 1) {
        if (!is_named(&job->writes, path)) {
            others += first != NULL;
            first = first == NULL ? path : first;
        }
    }
    if (first == NULL) {
        return NAULA_OK;
    }
    char more[32] = "";
    if (others > 0) {
        snprintf(more, sizeof more, " and %zu more", others);
    }
    naula_refuse_on_one_line(refusal, "ci-output-unnamed",
                             "name each file the job makes in its writes, or have the job remove it, or let .gitignore name it",
                             "%s changed %.600s%s, which its writes does not name", job->name, first, more);
    return NAULA_REFUSED;
}

/** Refuses anything but a plain file at `path`; one that is gone only where it `must_exist`. */
static naula_status check_plain_file(const char *repository, const char *path, int must_exist, naula_refusal *refusal) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    naula_status status = cli_refuse_links_below(repository, path, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *whole = cli_join(repository, path);
    status = whole == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(whole, &kind, &error);
    naula_memory_release(whole);
    if (status == NAULA_OUT_OF_MEMORY || kind == DISK_FILE || (kind == DISK_MISSING && !must_exist)) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    if (kind == DISK_MISSING) {
        naula_refuse_on_one_line(refusal, "ci-output-missing", "have the job make it, or take it out of writes",
                                 "writes names %s, and the job left no such file", path);
    } else {
        naula_refuse_on_one_line(refusal, "ci-output-not-a-file", "name the files in it, for example with /* behind it",
                                 "%s is a folder or no plain file", path);
    }
    return NAULA_REFUSED;
}

static naula_status check_changed(const char *repository, const char *paths, size_t length, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (const char *path = paths; status == NAULA_OK && path < paths + length; path += strlen(path) + 1) {
        status = check_plain_file(repository, path, 0, refusal);
    }
    return status;
}

static naula_status check_named(const ci_changes *changes, const ci_job *job, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < job->writes.count; index++) {
        const char *entry = job->writes.items[index];
        if (ci_output_has_star(entry)) {
            continue;
        }
        status = check_plain_file(changes->repository, entry, 1, refusal);
        if (status == NAULA_OK && ci_changes_ignored(changes, entry)) {
            naula_refuse_on_one_line(refusal, "ci-output-ignored", "take it out of .gitignore, or out of writes",
                                     "git ignores %s, which writes names, so it would never be committed", entry);
            status = NAULA_REFUSED;
        }
    }
    return status;
}

static void print_outputs(const char *paths, size_t length) {
    for (const char *path = paths; path < paths + length; path += strlen(path) + 1) {
        fputs("wrote ", stdout);
        cli_print_plain(stdout, path, strlen(path));
        fputs("\n", stdout);
    }
    if (length == 0) {
        fputs("the job changed no file\n", stdout);
    }
    fputs("nothing is committed: naula ci run only runs the job\n", stdout);
}

static naula_status judge_outputs(ci_changes *changes, const ci_job *job, naula_refusal *refusal) {
    char *paths = NULL;
    size_t length = 0;
    naula_status status = ci_changes_paths(changes, &paths, &length, refusal);
    if (status == NAULA_OK) {
        status = refuse_unnamed(job, paths, length, refusal);
    }
    if (status == NAULA_OK) {
        status = check_changed(changes->repository, paths, length, refusal);
    }
    if (status == NAULA_OK) {
        status = check_named(changes, job, refusal);
    }
    if (status == NAULA_OK) {
        print_outputs(paths, length);
    }
    naula_memory_release(paths);
    return status;
}

size_t ci_run_part_count(const ci_run *run) {
    return 1 + (run->job->writes.count > 0 ? run->job->marks.count : 0);
}

ci_run ci_run_part(const ci_run *run, size_t index) {
    ci_run part = *run;
    part.job = index == 0 ? run->job : ci_file_job(run->file, run->job->marks.items[index - 1]);
    return part;
}

/** Without one from a host the commands get none, and a program of a host's own uses the login the person has there. */
static naula_status place_login(const ci_job *job, ci_texts *placed) {
    char *login = job->reads_with_login ? cli_environment(CI_LOGIN_VARIABLE) : NULL;
    naula_status status = login == NULL || login[0] == '\0'
                              ? NAULA_OK
                              : ci_texts_append(placed, cli_format(CI_LOGIN_VARIABLE "=%s", login));
    naula_memory_release(login);
    return status;
}

static naula_status prepare(const ci_run *run, ci_texts *placed, naula_refusal *refusal) {
    naula_status status = refuse_idle_job(run->job, refusal);
    if (status == NAULA_OK) {
        status = refuse_cut_history(run, refusal);
    }
    if (status == NAULA_OK) {
        status = fetch_sources(run, refusal);
    }
    if (status == NAULA_OK) {
        status = ci_tools_place(&run->job->tools, run->source->arguments->offline, placed, refusal);
    }
    return status == NAULA_OK ? place_login(run->job, placed) : status;
}

static naula_status run_parts(const ci_run *run, const ci_texts *placed, int *exit_code, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    *exit_code = 0;
    for (size_t index = 0; status == NAULA_OK && *exit_code == 0 && index < ci_run_part_count(run); index++) {
        ci_run part = ci_run_part(run, index);
        status = run_commands(&part, &placed[index], exit_code, refusal);
    }
    return status;
}

static naula_status run_and_judge(const ci_run *run, const ci_texts *placed, int *exit_code, naula_refusal *refusal) {
    ci_changes changes;
    naula_status status = ci_changes_start(run->repository, &changes, refusal);
    if (status == NAULA_OK) {
        status = run_parts(run, placed, exit_code, refusal);
    }
    if (status == NAULA_OK && *exit_code == 0) {
        status = judge_outputs(&changes, run->job, refusal);
    }
    ci_changes_end(&changes);
    return status;
}

naula_status ci_run_job(const ci_run *run, int *exit_code, naula_refusal *refusal) {
    size_t count = ci_run_part_count(run);
    ci_texts *placed = naula_memory_allocate(count * sizeof *placed);
    if (placed == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(placed, 0, count * sizeof *placed);
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        ci_run part = ci_run_part(run, index);
        status = prepare(&part, &placed[index], refusal);
    }
    if (status == NAULA_OK) {
        status = run->job->writes.count == 0 ? run_parts(run, placed, exit_code, refusal)
                                             : run_and_judge(run, placed, exit_code, refusal);
    }
    for (size_t index = 0; index < count; index++) {
        ci_texts_release(&placed[index]);
    }
    naula_memory_release(placed);
    return status;
}
