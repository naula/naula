#include "ci_made.h"

#include <stdio.h>
#include <string.h>

#include "ci_disk.h"
#include "ci_git.h"
#include "ci_output.h"
#include "cli.h"
#include "disk.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "repo_file_internal.h"

#define FILES_FOLDER "files"
#define BASE_FILE "base"
#define UNCHANGED_FILE "unchanged"
#define HASH_ARGUMENTS 4
#define BATCH_LIMIT 40
#define BATCH_LENGTH_LIMIT 16000

static naula_status keep_path(ci_made *made, const char *path, naula_refusal *refusal) {
    if (made->count == CI_MADE_COUNT_LIMIT) {
        naula_refuse_on_one_line(refusal, "ci-files-too-large", "have the job make fewer files",
                                 "the job made more than %d files", CI_MADE_COUNT_LIMIT);
        return NAULA_REFUSED;
    }
    ci_made_file *grown = naula_memory_reallocate(made->files, (made->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    made->files = grown;
    grown[made->count].blob = NULL;
    grown[made->count].is_unchanged = 0;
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

static ci_made_file *find_kept(const ci_made *made, const char *path) {
    for (size_t index = 0; index < made->count; index++) {
        if (strcmp(made->files[index].path, path) == 0) {
            return &made->files[index];
        }
    }
    return NULL;
}

/** A star may name nothing; a name without one was promised, and its absence must never remove the file. */
static naula_status check_promised(const ci_made *made, const ci_job *job, naula_refusal *refusal) {
    for (size_t index = 0; index < job->writes.count; index++) {
        const char *entry = job->writes.items[index];
        if (!ci_output_has_star(entry) && find_kept(made, entry) == NULL) {
            naula_refuse_on_one_line(refusal, "ci-output-missing", "see why the job does not make it",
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
        naula_refuse_on_one_line(refusal, "ci-file-not-plain", "have the job make a plain file",
                                 "%s is no plain file", path);
        return NAULA_REFUSED;
    }
    return find_kept(made, path) != NULL ? NAULA_OK : keep_path(made, path, refusal);
}

/** Finds the files with git, ignored ones too: a file left out here would be removed where the files are committed. */
static naula_status list_checkout(const char *repository, const ci_job *job, ci_made *made, naula_refusal *refusal) {
    const char *list[] = {"ls-files", "-z", "--cached", "--others", NULL};
    naula_run_result listed;
    naula_status status = ci_git_answer(repository, list, &listed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t at = 0; status == NAULA_OK && at < listed.output_length; at += strlen(listed.output + at) + 1) {
        if (ci_made_is_named(job, listed.output + at)) {
            status = keep_in_checkout(repository, listed.output + at, made, refusal);
        }
    }
    naula_run_result_release(&listed);
    return status == NAULA_OK ? check_promised(made, job, refusal) : status;
}

/** Takes the ids git printed for the `count` files from `first` on, one a line. */
static naula_status keep_ids(ci_made *made, size_t first, size_t count, const char *printed) {
    for (size_t index = first; index < first + count; index++) {
        size_t length = strcspn(printed, "\r\n");
        made->files[index].blob = cli_format("%.*s", (int)length, printed);
        if (made->files[index].blob == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        printed += length;
        printed += strspn(printed, "\r\n");
    }
    return NAULA_OK;
}

/** Hashes the files from `*first` on, as many as one command line takes, and moves `*first` past them. */
static naula_status hash_batch(const ci_commit_git *git, const char *files, ci_made *made, size_t *first,
                               naula_refusal *refusal) {
    const char *arguments[HASH_ARGUMENTS + BATCH_LIMIT + 1] = {"hash-object", "-w", "--no-filters", "--"};
    char *paths[BATCH_LIMIT];
    size_t count = 0;
    naula_status status = NAULA_OK;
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
        status = ci_commit_git_run(git, arguments, &hashed, refusal);
    }
    if (status == NAULA_OK) {
        status = keep_ids(made, *first, count, hashed.output);
        naula_run_result_release(&hashed);
    }
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(paths[index]);
    }
    *first += count;
    return status;
}

naula_status ci_made_store(const ci_commit_git *git, const char *folder, ci_made *made, naula_refusal *refusal) {
    char *files = cli_join(folder, FILES_FOLDER);
    naula_status status = files == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t first = 0; status == NAULA_OK && first < made->count;) {
        status = hash_batch(git, files, made, &first, refusal);
    }
    naula_memory_release(files);
    return status;
}

static naula_status refuse_size(naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-files-too-large", "have the job make smaller files",
                             "the files of the job are larger than %u bytes together", CI_MADE_BYTE_LIMIT);
    return NAULA_REFUSED;
}

static naula_status copy_file(const char *repository, const char *files, const ci_before *before, ci_made_file *file,
                              size_t *total, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    char *from = cli_join(repository, file->path);
    naula_status status = from == NULL ? NAULA_OUT_OF_MEMORY : disk_file_read(from, &bytes, &length, &error);
    naula_memory_release(from);
    if (status == NAULA_REFUSED || status == NAULA_NOT_FOUND) {
        return ci_disk_refuse(file->path, error, refusal);
    }
    *total += length;
    if (status == NAULA_OK) {
        file->is_unchanged = ci_before_held(before, file->path, bytes, length);
        status = *total > CI_MADE_BYTE_LIMIT ? refuse_size(refusal)
                                             : ci_disk_write(files, file->path, (const char *)bytes, length, refusal);
    }
    naula_memory_release(bytes);
    return status;
}

static naula_status make_new_folder(const char *folder, const char *files, naula_refusal *refusal) {
    if (cli_exists(folder)) {
        naula_refuse_on_one_line(refusal, "ci-files-folder-taken", "name a folder that is not there yet",
                                 "%s is there already", folder);
        return NAULA_REFUSED;
    }
    return cli_make_folders(files, refusal);
}

static naula_status write_base(const char *folder, const char *base, naula_refusal *refusal) {
    char text[66];
    snprintf(text, sizeof text, "%.64s\n", base);
    return ci_disk_write(folder, BASE_FILE, text, strlen(text), refusal);
}

static naula_status write_unchanged(const char *folder, const ci_made *made, naula_refusal *refusal) {
    size_t capacity = 1;
    size_t length = 0;
    for (size_t index = 0; index < made->count; index++) {
        capacity += strlen(made->files[index].path) + 1;
    }
    char *text = naula_memory_allocate(capacity);
    if (text == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    text[0] = '\0';
    for (size_t index = 0; index < made->count; index++) {
        if (made->files[index].is_unchanged) {
            length += (size_t)snprintf(text + length, capacity - length, "%s\n", made->files[index].path);
        }
    }
    naula_status status = ci_disk_write(folder, UNCHANGED_FILE, text, length, refusal);
    naula_memory_release(text);
    return status;
}

naula_status ci_made_hand_over(const char *repository, const ci_job *job, const ci_before *before, const char *folder,
                               naula_refusal *refusal) {
    ci_made made;
    size_t total = 0;
    memset(&made, 0, sizeof made);
    char *files = cli_join(folder, FILES_FOLDER);
    naula_status status = files == NULL ? NAULA_OUT_OF_MEMORY : list_checkout(repository, job, &made, refusal);
    if (status == NAULA_OK) {
        status = make_new_folder(folder, files, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < made.count; index++) {
        status = copy_file(repository, files, before, &made.files[index], &total, refusal);
    }
    if (status == NAULA_OK) {
        status = write_base(folder, before->base, refusal);
    }
    if (status == NAULA_OK) {
        status = write_unchanged(folder, &made, refusal);
    }
    naula_memory_release(files);
    ci_made_release(&made);
    return status;
}

static naula_status refuse_no_hand_over(const char *folder, const ci_job *job, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-files-not-handed-over", "make the folder with naula ci run <job> --files <folder>",
                             "%s does not hold the files of %s", folder, job->name);
    return NAULA_REFUSED;
}

static naula_status read_handed_base(const char *folder, const ci_job *job, ci_made *made, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    char *path = cli_join(folder, BASE_FILE);
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_file_read(path, &bytes, &length, &error);
    if (status == NAULA_OK && length > 0 && bytes[length - 1] == '\n') {
        snprintf(made->base, sizeof made->base, "%.*s", (int)length - 1, (const char *)bytes);
    }
    int is_commit = strlen(made->base) + 1 == length && repo_file_is_commit(made->base);
    naula_memory_release(bytes);
    naula_memory_release(path);
    return is_commit || status == NAULA_OUT_OF_MEMORY ? status : refuse_no_hand_over(folder, job, refusal);
}

naula_status ci_made_refuse_contradiction(const char *path, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-files-contradict", "make the folder again with naula ci run <job> --files <folder>",
                             "the list of unchanged files says \"%.600s\", which the files beside it or the commit contradict",
                             path);
    return NAULA_REFUSED;
}

static naula_status mark_unchanged(ci_made *made, char *text, naula_refusal *refusal) {
    for (char *line = text; *line != '\0';) {
        char *end = strchr(line, '\n');
        char *next = end == NULL ? line + strlen(line) : end + 1;
        if (end != NULL) {
            *end = '\0';
        }
        ci_made_file *file = end == NULL ? NULL : find_kept(made, line);
        if (file == NULL || file->is_unchanged) {
            return ci_made_refuse_contradiction(line, refusal);
        }
        file->is_unchanged = 1;
        line = next;
    }
    return NAULA_OK;
}

static naula_status read_unchanged(const char *folder, const ci_job *job, ci_made *made, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    char *path = cli_join(folder, UNCHANGED_FILE);
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_file_read(path, &bytes, &length, &error);
    naula_memory_release(path);
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : refuse_no_hand_over(folder, job, refusal);
    }
    char *text = cli_format("%.*s", (int)length, (const char *)bytes);
    status = text == NULL ? NAULA_OUT_OF_MEMORY : mark_unchanged(made, text, refusal);
    naula_memory_release(text);
    naula_memory_release(bytes);
    return status;
}

static naula_status keep_handed_over(const ci_job *job, const char *path, ci_made *made, naula_refusal *refusal) {
    if (!ci_made_is_named(job, path) || ci_output_reaches_protected(path)) {
        naula_refuse_on_one_line(refusal, "ci-file-unnamed", "name each file the job makes in its writes",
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
        naula_refuse_on_one_line(refusal, "ci-file-unsafe", "name the job's files with letters, digits, ., _ and - alone",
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
        naula_refuse_on_one_line(refusal, "ci-file-not-plain", "have the job make a plain file",
                                 "%.600s is a link or no plain file", path);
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
    naula_status status = files == NULL ? NAULA_OUT_OF_MEMORY : read_handed_base(folder, job, made, refusal);
    if (status == NAULA_OK) {
        status = list_handed_over(files, job, made, refusal);
    }
    if (status == NAULA_OK) {
        status = read_unchanged(folder, job, made, refusal);
    }
    naula_memory_release(files);
    return status;
}

void ci_made_release(ci_made *made) {
    for (size_t index = 0; index < made->count; index++) {
        naula_memory_release(made->files[index].path);
        naula_memory_release(made->files[index].blob);
    }
    naula_memory_release(made->files);
    memset(made, 0, sizeof *made);
}
