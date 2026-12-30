#include "ci_made.h"

#include <stdio.h>
#include <string.h>

#include "ci_disk.h"
#include "ci_output.h"
#include "cli.h"
#include "disk.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "repo_file_internal.h"

#define FILES_FOLDER "files"
#define JOB_FILE "job"
#define HASH_ARGUMENTS 4
#define BATCH_LIMIT 40
#define BATCH_LENGTH_LIMIT 16000

static naula_status keep_path(ci_made *made, const char *path, naula_refusal *refusal) {
    if (made->count == CI_MADE_COUNT_LIMIT) {
        naula_refuse(refusal, "ci-files-too-large", "have the job make fewer files",
                     "the job made more than %d files", CI_MADE_COUNT_LIMIT);
        return NAULA_REFUSED;
    }
    ci_made_file *grown = naula_memory_reallocate(made->files, (made->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    made->files = grown;
    grown[made->count].blob = NULL;
    grown[made->count].text_blob = NULL;
    grown[made->count].path = naula_memory_duplicate_text(path);
    return grown[made->count].path == NULL ? NAULA_OUT_OF_MEMORY : (made->count++, NAULA_OK);
}

int ci_made_is_named(const ci_job *job, const char *path) {
    for (size_t index = 0; index < job->writes.count; index++) {
        if (ci_output_names(job->writes.items[index], path)) {
            return 1;
        }
    }
    return 0;
}

static int is_kept(const ci_made *made, const char *path) {
    for (size_t index = 0; index < made->count; index++) {
        if (strcmp(made->files[index].path, path) == 0) {
            return 1;
        }
    }
    return 0;
}

/** A star may name nothing; a name without one was promised, and its absence must never remove the file. */
static naula_status check_promised(const ci_made *made, const ci_job *job, naula_refusal *refusal) {
    for (size_t index = 0; index < job->writes.count; index++) {
        const char *entry = job->writes.items[index];
        if (!ci_output_has_star(entry) && !is_kept(made, entry)) {
            naula_refuse(refusal, "ci-output-missing", "see why the job does not make it",
                         "writes names %s, and no such file is there to commit", entry);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static naula_status keep_in_checkout(const char *repository, const char *path, ci_made *made, naula_refusal *refusal) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    naula_status status = cli_refuse_links_below(repository, path, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *whole = cli_join(repository, path);
    status = whole == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(whole, &kind, &error);
    naula_memory_release(whole);
    if (status == NAULA_OUT_OF_MEMORY || kind == DISK_MISSING || kind == DISK_FOLDER) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    if (kind != DISK_FILE) {
        naula_refuse(refusal, "ci-file-not-plain", "have the job make a plain file", "%s is no plain file", path);
        return NAULA_REFUSED;
    }
    return is_kept(made, path) ? NAULA_OK : keep_path(made, path, refusal);
}

static naula_status expand(const char *repository, const char *before, const char *entry, ci_made *made,
                           naula_refusal *refusal);

/** Goes on with `name` for the first name of `entry`, below `before`, "" for the top or a path that ends with a slash. */
static naula_status enter(const char *repository, const char *before, const char *name, const char *entry, ci_made *made,
                          naula_refusal *refusal) {
    const char *slash = strchr(entry, '/');
    char *path = cli_format("%s%s%s", before, name, slash == NULL ? "" : "/");
    naula_status status = path == NULL    ? NAULA_OUT_OF_MEMORY
                          : slash == NULL ? keep_in_checkout(repository, path, made, refusal)
                                          : expand(repository, path, slash + 1, made, refusal);
    naula_memory_release(path);
    return status;
}

/** Keeps every file below `before` that `entry` names. */
static naula_status expand(const char *repository, const char *before, const char *entry, ci_made *made,
                           naula_refusal *refusal) {
    char **names = NULL;
    size_t count = 0;
    char *name = cli_format("%.*s", (int)strcspn(entry, "/"), entry);
    char *folder = cli_format("%s/%s", repository, before);
    naula_status status = name == NULL || folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK && !ci_output_has_star(name)) {
        status = enter(repository, before, name, entry, made, refusal);
    } else if (status == NAULA_OK) {
        status = ci_disk_names(folder, &names, &count, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        if (ci_output_names(name, names[index])) {
            status = enter(repository, before, names[index], entry, made, refusal);
        }
    }
    disk_names_release(names, count);
    naula_memory_release(folder);
    naula_memory_release(name);
    return status;
}

static naula_status list_checkout(const char *repository, const ci_job *job, ci_made *made, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < job->writes.count; index++) {
        status = expand(repository, "", job->writes.items[index], made, refusal);
    }
    return status == NAULA_OK ? check_promised(made, job, refusal) : status;
}

naula_status ci_made_read_base(const char *repository, char base[65], naula_refusal *refusal) {
    const char *find[] = {"rev-parse", "--verify", "HEAD^{commit}", NULL};
    naula_run_result found;
    naula_status status = cli_git(repository, find, &found, refusal);
    if (status == NAULA_OK) {
        snprintf(base, 65, "%.*s", (int)strcspn(found.output, "\r\n"), found.output);
        naula_run_result_release(&found);
    }
    return status;
}

/** Takes the ids git printed for the `count` files from `first` on, one a line. */
static naula_status keep_ids(ci_made *made, size_t first, size_t count, int is_text, const char *printed) {
    for (size_t index = first; index < first + count; index++) {
        size_t length = strcspn(printed, "\r\n");
        char *id = cli_format("%.*s", (int)length, printed);
        if (id == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        *(is_text ? &made->files[index].text_blob : &made->files[index].blob) = id;
        printed += length;
        printed += strspn(printed, "\r\n");
    }
    return NAULA_OK;
}

/** Hashes the files from `*first` on, as many as one command line takes, and moves `*first` past them. */
static naula_status hash_batch(const ci_git *git, const char *files, ci_made *made, int is_text, size_t *first,
                               naula_refusal *refusal) {
    static const char *const as_bytes[HASH_ARGUMENTS] = {"hash-object", "-w", "--no-filters", "--"};
    static const char *const as_text[HASH_ARGUMENTS] = {"-c", "core.autocrlf=input", "hash-object", "--"};
    const char *arguments[HASH_ARGUMENTS + BATCH_LIMIT + 1];
    char *paths[BATCH_LIMIT];
    size_t count = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; index < HASH_ARGUMENTS; index++) {
        arguments[index] = is_text ? as_text[index] : as_bytes[index];
    }
    for (size_t length = 0; count < BATCH_LIMIT && *first + count < made->count && length < BATCH_LENGTH_LIMIT; count++) {
        paths[count] = cli_join(files, made->files[*first + count].path);
        if (paths[count] == NULL) {
            status = NAULA_OUT_OF_MEMORY;
            break;
        }
        length += strlen(paths[count]) + 3;
        arguments[HASH_ARGUMENTS + count] = paths[count];
    }
    arguments[HASH_ARGUMENTS + count] = NULL;
    naula_run_result hashed = {0};
    if (status == NAULA_OK) {
        status = ci_git_run(git, arguments, NULL, &hashed, refusal);
    }
    if (status == NAULA_OK) {
        status = keep_ids(made, *first, count, is_text, hashed.output);
        naula_run_result_release(&hashed);
    }
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(paths[index]);
    }
    *first += count;
    return status;
}

naula_status ci_made_store(const ci_git *git, const char *folder, ci_made *made, naula_refusal *refusal) {
    char *files = cli_join(folder, FILES_FOLDER);
    naula_status status = files == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (int is_text = 0; is_text <= 1; is_text++) {
        for (size_t first = 0; status == NAULA_OK && first < made->count;) {
            status = hash_batch(git, files, made, is_text, &first, refusal);
        }
    }
    naula_memory_release(files);
    return status;
}

static naula_status refuse_size(naula_refusal *refusal) {
    naula_refuse(refusal, "ci-files-too-large", "have the job make smaller files",
                 "the files of the job are larger than %u bytes together", CI_MADE_BYTE_LIMIT);
    return NAULA_REFUSED;
}

static naula_status copy_file(const char *repository, const char *files, const char *path, size_t *total,
                              naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    char *from = cli_join(repository, path);
    naula_status status = from == NULL ? NAULA_OUT_OF_MEMORY : disk_file_read(from, &bytes, &length, &error);
    naula_memory_release(from);
    if (status == NAULA_REFUSED || status == NAULA_NOT_FOUND) {
        return ci_disk_refuse(path, error, refusal);
    }
    *total += length;
    if (status == NAULA_OK) {
        status = *total > CI_MADE_BYTE_LIMIT ? refuse_size(refusal) : ci_disk_write(files, path, (const char *)bytes, length, refusal);
    }
    naula_memory_release(bytes);
    return status;
}

static naula_status make_new_folder(const char *folder, const char *files, naula_refusal *refusal) {
    if (cli_exists(folder)) {
        naula_refuse(refusal, "ci-files-folder-taken", "name a folder that is not there yet", "%s is there already", folder);
        return NAULA_REFUSED;
    }
    return cli_make_folders(files, refusal);
}

static naula_status write_job_file(const char *folder, const ci_job *job, const ci_made *made, naula_refusal *refusal) {
    char *text = cli_format("%s %s\n", job->name, made->base);
    naula_status status = text == NULL ? NAULA_OUT_OF_MEMORY
                                       : ci_disk_write(folder, JOB_FILE, text, strlen(text), refusal);
    naula_memory_release(text);
    return status;
}

naula_status ci_made_hand_over(const char *repository, const ci_job *job, const char *base, const char *folder,
                               naula_refusal *refusal) {
    ci_made made;
    size_t total = 0;
    memset(&made, 0, sizeof made);
    snprintf(made.base, sizeof made.base, "%s", base);
    char *files = cli_join(folder, FILES_FOLDER);
    naula_status status = files == NULL ? NAULA_OUT_OF_MEMORY : list_checkout(repository, job, &made, refusal);
    if (status == NAULA_OK) {
        status = make_new_folder(folder, files, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < made.count; index++) {
        status = copy_file(repository, files, made.files[index].path, &total, refusal);
    }
    if (status == NAULA_OK) {
        status = write_job_file(folder, job, &made, refusal);
    }
    naula_memory_release(files);
    ci_made_release(&made);
    return status;
}

static naula_status refuse_no_hand_over(const char *folder, const ci_job *job, naula_refusal *refusal) {
    naula_refuse(refusal, "ci-files-not-handed-over", "make the folder with naula ci run <job> --files <folder>",
                 "%s does not hold the files of %s", folder, job->name);
    return NAULA_REFUSED;
}

/** The job file is the only one at the top, so the size of that folder's own files is its size, read before the file is. */
static naula_status read_job_file(const char *folder, const ci_job *job, ci_made *made, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    uint64_t size = 0;
    unsigned long error = 0;
    char *path = cli_join(folder, JOB_FILE);
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_folder_bytes(folder, &size);
    if (status == NAULA_OK) {
        status = size > CI_JOB_NAME_LIMIT + sizeof made->base + 1 ? NAULA_REFUSED
                                                                   : disk_file_read(path, &bytes, &length, &error);
    }
    char *text = status == NAULA_OK ? cli_format("%.*s", (int)length, (const char *)bytes) : NULL;
    naula_memory_release(bytes);
    naula_memory_release(path);
    if (status == NAULA_OUT_OF_MEMORY || (status == NAULA_OK && text == NULL)) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t name_length = strlen(job->name);
    if (text != NULL && strncmp(text, job->name, name_length) == 0 && text[name_length] == ' ') {
        const char *base = text + name_length + 1;
        snprintf(made->base, sizeof made->base, "%.*s", (int)strcspn(base, "\n"), base);
    }
    naula_memory_release(text);
    return repo_file_is_commit(made->base) ? NAULA_OK : refuse_no_hand_over(folder, job, refusal);
}

static naula_status keep_handed_over(const ci_job *job, const char *path, ci_made *made, naula_refusal *refusal) {
    if (!ci_made_is_named(job, path) || ci_output_reaches_protected(path)) {
        naula_refuse(refusal, "ci-file-unnamed", "name each file the job makes in its writes",
                     "the files of %s hold %.600s, which its writes does not name", job->name, path);
        return NAULA_REFUSED;
    }
    return keep_path(made, path, refusal);
}

typedef struct handed_folder {
    const char *root;
    const ci_job *job;
    ci_made *made;
    uint64_t bytes;
} handed_folder;

static naula_status walk(handed_folder *handed, const char *below, naula_refusal *refusal);

static naula_status take_entry(handed_folder *handed, const char *path, naula_refusal *refusal) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    if (!ci_output_is_plain_path(path)) {
        naula_refuse(refusal, "ci-file-unsafe", "name the job's files with letters, digits, ., _ and - alone",
                     "the files of %s hold \"%.600s\", which another file system could read as another file",
                     handed->job->name, path);
        return NAULA_REFUSED;
    }
    char *whole = cli_join(handed->root, path);
    naula_status status = whole == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(whole, &kind, &error);
    naula_memory_release(whole);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (kind == DISK_FOLDER) {
        return walk(handed, path, refusal);
    }
    if (kind != DISK_FILE) {
        naula_refuse(refusal, "ci-file-not-plain", "have the job make a plain file", "%.600s is a link or no plain file",
                     path);
        return NAULA_REFUSED;
    }
    return keep_handed_over(handed->job, path, handed->made, refusal);
}

/** Takes everything in the folder `below`, "" for the top. A path is judged before it is entered, which bounds the depth. */
static naula_status walk(handed_folder *handed, const char *below, naula_refusal *refusal) {
    char **names = NULL;
    size_t count = 0;
    uint64_t bytes = 0;
    unsigned long error = 0;
    char *folder = below[0] == '\0' ? naula_memory_duplicate_text(handed->root) : cli_join(handed->root, below);
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : cli_folder_bytes(folder, &bytes);
    handed->bytes += bytes;
    if (status == NAULA_OK && handed->bytes > CI_MADE_BYTE_LIMIT) {
        status = refuse_size(refusal);
    } else if (status == NAULA_OK) {
        status = disk_names(folder, &names, &count, &error);
        status = status == NAULA_REFUSED || status == NAULA_NOT_FOUND ? ci_disk_refuse(folder, error, refusal) : status;
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        char *path = below[0] == '\0' ? naula_memory_duplicate_text(names[index]) : cli_format("%s/%s", below, names[index]);
        status = path == NULL ? NAULA_OUT_OF_MEMORY : take_entry(handed, path, refusal);
        naula_memory_release(path);
    }
    disk_names_release(names, count);
    naula_memory_release(folder);
    return status;
}

/** `files` is gone when a host's store keeps no empty folder, and a link there would lead out of what was handed on. */
static naula_status list_handed_over(const char *files, const ci_job *job, ci_made *made, naula_refusal *refusal) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    handed_folder handed = {files, job, made, 0};
    naula_status status = disk_kind_of(files, &kind, &error);
    if (status == NAULA_OK && kind == DISK_FOLDER) {
        status = walk(&handed, "", refusal);
    } else if (status == NAULA_REFUSED || (status == NAULA_OK && kind != DISK_MISSING)) {
        return refuse_no_hand_over(files, job, refusal);
    }
    return status == NAULA_OK ? check_promised(made, job, refusal) : status;
}

naula_status ci_made_handed_over(const ci_job *job, const char *folder, ci_made *made, naula_refusal *refusal) {
    memset(made, 0, sizeof *made);
    char *files = cli_join(folder, FILES_FOLDER);
    naula_status status = files == NULL ? NAULA_OUT_OF_MEMORY : read_job_file(folder, job, made, refusal);
    if (status == NAULA_OK) {
        status = list_handed_over(files, job, made, refusal);
    }
    naula_memory_release(files);
    return status;
}

void ci_made_release(ci_made *made) {
    for (size_t index = 0; index < made->count; index++) {
        naula_memory_release(made->files[index].path);
        naula_memory_release(made->files[index].blob);
        naula_memory_release(made->files[index].text_blob);
    }
    naula_memory_release(made->files);
    memset(made, 0, sizeof *made);
}
