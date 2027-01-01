#include "version_files.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "naula/run.h"
#include "repo_file_internal.h"

#define ID_SIZE 65

typedef char object_id[ID_SIZE];

static int compare_ids(const void *left, const void *right) {
    return strcmp(left, right);
}

static const char *line_after(const char *line) {
    const char *end = strchr(line, '\n');
    return end == NULL ? line + strlen(line) : end + 1;
}

static size_t count_lines(const char *text) {
    size_t count = 0;
    for (const char *line = text; *line != '\0'; line = line_after(line)) {
        count++;
    }
    return count;
}

/** Takes the new side of a raw line `:<mode> <mode> <id> <id> <letter>`; 0 for a removal, a submodule or another line. */
static int read_version(const char *line, object_id id) {
    char mode[8];
    return sscanf(line, ":%*6s %6s %*64s %64s", mode, id) == 2 && strcmp(mode, "160000") != 0 &&
           strspn(id, "0") != strlen(id) && repo_file_is_commit(id);
}

static size_t drop_repeated(object_id *ids, size_t count) {
    size_t kept = 0;
    qsort(ids, count, sizeof *ids, compare_ids);
    for (size_t index = 0; index < count; index++) {
        if (kept == 0 || strcmp(ids[kept - 1], ids[index]) != 0) {
            memmove(ids[kept++], ids[index], sizeof *ids);
        }
    }
    return kept;
}

/**
 * @implNote `--full-history` leaves out only a commit whose file is that of one of its parents, and `-m` compares a merge
 * with each, so every version stands on the new side of a line. What `-m` means follows `log.diffMerges`, git 2.32.
 */
static naula_status list_versions(const char *repository, const char *prefix, object_id **ids, size_t *count,
                                  naula_refusal *refusal) {
    char *branches = cli_format("--glob=%s*", prefix);
    if (branches == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"-c", "log.follow=false", "-c", "log.showSignature=false", "-c",
                               "log.diffMerges=separate", "log", "--full-history", "-m", "--root", "--raw",
                               "--no-abbrev", "--no-renames", "--format=", branches, "--", "repo.json", NULL};
    naula_run_result result;
    naula_status status = naula_git_run_without_lazy_fetch(repository, arguments, NULL, 0, NULL, &result, refusal);
    naula_memory_release(branches);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        naula_run_result_release(&result);
        return NAULA_REFUSED;
    }
    *ids = naula_memory_allocate((count_lines(result.output) + 1) * sizeof **ids);
    for (const char *line = result.output; *ids != NULL && *line != '\0'; line = line_after(line)) {
        *count += (size_t)read_version(line, (*ids)[*count]);
    }
    naula_run_result_release(&result);
    if (*ids == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *count = drop_repeated(*ids, *count);
    return NAULA_OK;
}

static naula_status refuse_unclear(naula_refusal *refusal) {
    naula_refuse(refusal, "history-incomplete", "run it again",
                 "git did not say of every version of repo.json whether it is there");
    return NAULA_REFUSED;
}

/** Asks for `ids` from `first` on, as many as one question holds; `*asked` is how many, the missing ones put at `*kept`. */
static naula_status keep_missing(const char *repository, object_id *ids, size_t count, size_t first, size_t *asked,
                                 size_t *kept, naula_refusal *refusal) {
    char text[NAULA_RUN_INPUT_LIMIT];
    size_t length = 0;
    for (*asked = 0; first + *asked < count; (*asked)++) {
        size_t size = strlen(ids[first + *asked]);
        if (length + size + 1 > sizeof text) {
            break;
        }
        memcpy(text + length, ids[first + *asked], size);
        text[length + size] = '\n';
        length += size + 1;
    }
    const char *arguments[] = {"cat-file", "--batch-check", NULL};
    naula_run_result result;
    naula_status status =
        naula_git_run_without_lazy_fetch(repository, arguments, text, length, NULL, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int is_answered = result.exit_code == 0 && count_lines(result.output) == *asked;
    const char *line = result.output;
    for (size_t index = first; is_answered && index < first + *asked; index++, line = line_after(line)) {
        size_t size = strlen(ids[index]);
        is_answered = strncmp(line, ids[index], size) == 0 && line[size] == ' ';
        if (is_answered && strncmp(line + size, " missing", 8) == 0) {
            memmove(ids[(*kept)++], ids[index], sizeof *ids);
        }
    }
    naula_run_result_release(&result);
    return is_answered ? NAULA_OK : refuse_unclear(refusal);
}

naula_status version_files_missing(const char *repository, const char *prefix, char (**ids)[65], size_t *count,
                                   naula_refusal *refusal) {
    size_t listed = 0;
    *ids = NULL;
    *count = 0;
    naula_status status = list_versions(repository, prefix, ids, &listed, refusal);
    size_t asked = 0;
    for (size_t first = 0; status == NAULA_OK && first < listed; first += asked) {
        status = keep_missing(repository, *ids, listed, first, &asked, count, refusal);
    }
    if (status != NAULA_OK) {
        naula_memory_release(*ids);
        *ids = NULL;
        *count = 0;
    }
    return status;
}
