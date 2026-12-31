#include "ci_clean.h"

#include <string.h>

#include "ci_git.h"
#include "ci_made.h"
#include "cli.h"
#include "naula/memory.h"
#include "repo_file_rules.h"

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

/** As many paths as git is given at once, as it reads them from its input. */
typedef struct path_batch {
    char text[NAULA_RUN_INPUT_LIMIT];
    size_t length;
    size_t count;
} path_batch;

/** `writes` names no longer path, so a batch always holds one. */
_Static_assert(REPO_FILE_PATH_LENGTH_LIMIT < NAULA_RUN_INPUT_LIMIT, "a path has to fit into one input");

/** Fills the batch with the paths from `first` on, each ended by `end`. */
static void fill_batch(const open_files *files, size_t first, char end, path_batch *batch) {
    batch->length = 0;
    batch->count = 0;
    while (first + batch->count < files->count) {
        const char *path = files->items[first + batch->count]->path;
        size_t length = strlen(path);
        if (length >= sizeof batch->text - batch->length) {
            return;
        }
        memcpy(batch->text + batch->length, path, length);
        batch->length += length;
        batch->text[batch->length++] = end;
        batch->count++;
    }
}

/** Keeps, from `left` on, those of the `count` files from `first` on whose id is not the commit's; git printed one a line. */
static void keep_different(open_files *files, size_t first, size_t count, const char *id, size_t *left) {
    for (size_t index = first; index < first + count; index++) {
        const ci_before_file *file = files->items[index];
        size_t length = strcspn(id, "\r\n");
        if (length != strlen(file->blob) || strncmp(id, file->blob, length) != 0) {
            files->items[(*left)++] = file;
        }
        id += length;
        id += strspn(id, "\r\n");
    }
}

/** Hashes the files as `arguments` say and drops those whose id is the commit's. */
static naula_status drop_same(const char *repository, const char *const *arguments, open_files *files,
                              naula_refusal *refusal) {
    path_batch batch;
    size_t left = 0;
    for (size_t first = 0; first < files->count; first += batch.count) {
        naula_run_result hashed;
        fill_batch(files, first, '\n', &batch);
        naula_status status = ci_git_answer_to(repository, arguments, batch.text, batch.length, &hashed, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        keep_different(files, first, batch.count, hashed.output, &left);
        naula_run_result_release(&hashed);
    }
    files->count = left;
    return NAULA_OK;
}

/** The word at `at`, which then stands behind the NUL that ends it, or NULL where the text ends before one. */
static const char *next_word(const naula_run_result *told, size_t *at) {
    const char *word = told->output + *at;
    const char *end = memchr(word, '\0', told->output_length - *at);
    if (end == NULL) {
        return NULL;
    }
    *at = (size_t)(end - told->output) + 1;
    return word;
}

static naula_status refuse_unreadable(const char *command, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-git-unreadable", "check which git is on PATH, then run again",
                             "git %s printed what naula cannot read", command);
    return NAULA_REFUSED;
}

/** The name of the filter in `filter.<name>.<setting>`, and its length, or NULL for any other setting. */
static const char *find_filter_name(const char *setting, size_t *length) {
    const char *name = setting + strlen("filter.");
    if (strncmp(setting, "filter.", strlen("filter.")) != 0) {
        return NULL;
    }
    for (size_t at = strcspn(name, "\n"); at > 0; at--) {
        if (name[at - 1] == '.') {
            *length = at - 1;
            return name;
        }
    }
    return NULL;
}

static naula_status check_filters(const naula_run_result *filters, naula_refusal *refusal) {
    for (size_t at = 0; at < filters->output_length;) {
        size_t length = 0;
        const char *setting = next_word(filters, &at);
        if (setting == NULL || find_filter_name(setting, &length) == NULL) {
            return refuse_unreadable("config", refusal);
        }
    }
    return NAULA_OK;
}

/** Reads the settings that give a filter a program, each `<key>\n<value>` or `<key>` alone and ended by a NUL. */
static naula_status read_filters(const char *repository, naula_run_result *filters, naula_refusal *refusal) {
    const char *ask[] = {"config", "-z", "--get-regexp", "^filter\\..*\\.(clean|process|required)$", NULL};
    naula_status status = ci_git_run(repository, ask, filters, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (filters->exit_code != 0 && filters->exit_code != 1) {
        cli_git_refusal(ask, filters, refusal);
        status = NAULA_REFUSED;
    } else {
        status = check_filters(filters, refusal);
    }
    if (status != NAULA_OK) {
        naula_run_result_release(filters);
    }
    return status;
}

static int is_filter(const naula_run_result *filters, const char *name) {
    for (size_t at = 0; at < filters->output_length;) {
        size_t length = 0;
        const char *setting = next_word(filters, &at);
        const char *named = setting == NULL ? NULL : find_filter_name(setting, &length);
        if (named != NULL && length == strlen(name) && strncmp(named, name, length) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Refuses the first file git gives a filter in what it told, `<path>`, `<attribute>` and `<value>`, each ended by a NUL. */
static naula_status refuse_told(const naula_run_result *told, const naula_run_result *filters, naula_refusal *refusal) {
    for (size_t at = 0; at < told->output_length;) {
        const char *path = next_word(told, &at);
        const char *attribute = path == NULL ? NULL : next_word(told, &at);
        const char *value = attribute == NULL ? NULL : next_word(told, &at);
        if (value == NULL) {
            return refuse_unreadable("check-attr", refusal);
        }
        if (strcmp(attribute, "filter") == 0 && is_filter(filters, value)) {
            naula_refuse_on_one_line(refusal, "ci-file-filtered",
                                     "restore it, or take a file a filter converts out of the job's writes",
                                     "%.600s goes through a filter and is not byte for byte what the commit has", path);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

/**
 * @implNote git prints `unset` for `-filter` and `set` for a bare `filter`, as it does for filters of those names, so the
 * config decides. Every attribute is asked for: git leaves an unspecified one out of that list alone, where asked by its
 * name it prints the word a filter named `unspecified` would have too.
 */
static naula_status refuse_filtered(const char *repository, const open_files *files, naula_refusal *refusal) {
    const char *ask[] = {"check-attr", "-z", "--all", "--stdin", NULL};
    path_batch batch;
    naula_run_result filters;
    if (files->count == 0) {
        return NAULA_OK;
    }
    naula_status status = read_filters(repository, &filters, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t first = 0; status == NAULA_OK && first < files->count; first += batch.count) {
        naula_run_result told;
        fill_batch(files, first, '\0', &batch);
        status = ci_git_answer_to(repository, ask, batch.text, batch.length, &told, refusal);
        if (status == NAULA_OK) {
            status = refuse_told(&told, &filters, refusal);
            naula_run_result_release(&told);
        }
    }
    naula_run_result_release(&filters);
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
