#include "ci_clean.h"

#include <string.h>

#include "ci_git.h"
#include "ci_made.h"
#include "naula/memory.h"

/** Files whose bytes have not yet been found to be those of the commit. */
typedef struct open_files {
    const ci_before_file **items;
    size_t count;
} open_files;

naula_status ci_clean_refuse(const char *path, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-file-changed-before", "commit it, or restore or remove it, then run again",
                             "%.600s is not as the commit has it, so its change would be taken for the job's", path);
    return NAULA_REFUSED;
}

/** Refuses the first path of a list of git's that `writes` names, but for those of `known`, which may be NULL. */
static naula_status refuse_named(const char *repository, const char *const *list, const ci_job *job,
                                 const ci_before *known, naula_refusal *refusal) {
    naula_run_result listed;
    naula_status status = ci_git_answer(repository, list, &listed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t at = 0; status == NAULA_OK && at < listed.output_length; at += strlen(listed.output + at) + 1) {
        const char *path = listed.output + at;
        if (ci_made_is_named(job, path) && (known == NULL || ci_before_find(known, path) == NULL)) {
            status = ci_clean_refuse(path, refusal);
        }
    }
    naula_run_result_release(&listed);
    return status;
}

/** The paths, each ended by `end`, as git reads them from its input. */
static char *join_paths(const open_files *files, char end, size_t *length) {
    size_t capacity = 1;
    for (size_t index = 0; index < files->count; index++) {
        capacity += strlen(files->items[index]->path) + 1;
    }
    char *joined = naula_memory_allocate(capacity);
    *length = 0;
    for (size_t index = 0; joined != NULL && index < files->count; index++) {
        size_t path_length = strlen(files->items[index]->path);
        memcpy(joined + *length, files->items[index]->path, path_length);
        *length += path_length;
        joined[(*length)++] = end;
    }
    return joined;
}

static naula_status ask_of(const char *repository, const char *const *arguments, const open_files *files, char end,
                           naula_run_result *result, naula_refusal *refusal) {
    size_t length = 0;
    char *paths = join_paths(files, end, &length);
    if (paths == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = ci_git_answer_to(repository, arguments, paths, length, result, refusal);
    naula_memory_release(paths);
    return status;
}

/** Hashes the files as `arguments` say and drops those whose id is the commit's. */
static naula_status drop_same(const char *repository, const char *const *arguments, open_files *files,
                              naula_refusal *refusal) {
    naula_run_result hashed;
    if (files->count == 0) {
        return NAULA_OK;
    }
    naula_status status = ask_of(repository, arguments, files, '\n', &hashed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t left = 0;
    const char *id = hashed.output;
    for (size_t index = 0; index < files->count; index++) {
        const ci_before_file *file = files->items[index];
        size_t length = strcspn(id, "\r\n");
        if (length != strlen(file->blob) || strncmp(id, file->blob, length) != 0) {
            files->items[left++] = file;
        }
        id += length;
        id += strspn(id, "\r\n");
    }
    files->count = left;
    naula_run_result_release(&hashed);
    return NAULA_OK;
}

/**
 * @implNote Every attribute is asked for: git leaves an unset one out of that list alone, where asked by its name it prints
 * the word a filter named `unspecified` would have too.
 */
static naula_status refuse_filtered(const char *repository, const open_files *files, naula_refusal *refusal) {
    const char *ask[] = {"check-attr", "-z", "--all", "--stdin", NULL};
    naula_run_result told;
    if (files->count == 0) {
        return NAULA_OK;
    }
    naula_status status = ask_of(repository, ask, files, '\0', &told, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t at = 0; status == NAULA_OK && at < told.output_length;) {
        const char *path = told.output + at;
        const char *attribute = path + strlen(path) + 1;
        if (strcmp(attribute, "filter") == 0) {
            naula_refuse_on_one_line(refusal, "ci-file-filtered",
                                     "restore it, or take a file a filter converts out of the job's writes",
                                     "%.600s goes through a filter and is not byte for byte what the commit has", path);
            status = NAULA_REFUSED;
        }
        const char *value = attribute + strlen(attribute) + 1;
        at = (size_t)(value - told.output) + strlen(value) + 1;
    }
    naula_run_result_release(&told);
    return status;
}

static naula_status compare_bytes(const char *repository, const ci_before *before, naula_refusal *refusal) {
    const char *as_they_are[] = {"hash-object", "--no-filters", "--stdin-paths", NULL};
    const char *as_committed[] = {"hash-object", "--stdin-paths", NULL};
    open_files files = {naula_memory_allocate((before->count + 1) * sizeof *files.items), 0};
    if (files.items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < before->count; index++) {
        if (before->files[index].hash[0] != '\0') {
            files.items[files.count++] = &before->files[index];
        }
    }
    naula_status status = drop_same(repository, as_they_are, &files, refusal);
    if (status == NAULA_OK) {
        status = refuse_filtered(repository, &files, refusal);
    }
    if (status == NAULA_OK) {
        status = drop_same(repository, as_committed, &files, refusal);
    }
    if (status == NAULA_OK && files.count > 0) {
        status = ci_clean_refuse(files.items[0]->path, refusal);
    }
    naula_memory_release(files.items);
    return status;
}

naula_status ci_clean_check(const char *repository, const ci_job *job, const ci_before *before, naula_refusal *refusal) {
    const char *present[] = {"ls-files", "-z", "--cached", "--others", NULL};
    const char *staged[] = {"diff-index", "--cached", "-z", "--name-only", "--no-renames", before->base, NULL};
    naula_status status = refuse_named(repository, present, job, before, refusal);
    if (status == NAULA_OK) {
        status = refuse_named(repository, staged, job, NULL, refusal);
    }
    return status == NAULA_OK ? compare_bytes(repository, before, refusal) : status;
}
