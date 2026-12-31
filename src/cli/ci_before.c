#include "ci_before.h"

#include <stdio.h>
#include <string.h>

#include "ci_changes.h"
#include "ci_clean.h"
#include "ci_disk.h"
#include "ci_git.h"
#include "ci_made.h"
#include "cli.h"
#include "disk.h"
#include "naula/memory.h"

/** How the modes of a plain file start, 100644 and 100755, and no other does. */
#define PLAIN_MODES "100"

static void hash_bytes(const uint8_t *bytes, size_t length, char hash[DOWNLOAD_SHA256_HEX_SIZE]) {
    download_sha256 running;
    download_sha256_start(&running);
    download_sha256_add(&running, bytes, length);
    download_sha256_hex(&running, hash);
}

/** Keeps a file by its line of git's, `<mode> <type> <id>\t<path>`. */
static naula_status keep_file(ci_before *before, const char *line, const char *path) {
    ci_before_file *grown = naula_memory_reallocate(before->files, (before->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    before->files = grown;
    ci_before_file *file = &grown[before->count];
    memset(file, 0, sizeof *file);
    file->path = naula_memory_duplicate_text(path);
    if (file->path == NULL || sscanf(line, "%*s %*s %64s", file->blob) != 1) {
        naula_memory_release(file->path);
        return NAULA_OUT_OF_MEMORY;
    }
    before->count++;
    return NAULA_OK;
}

static int is_promised(const ci_job *job, const char *path) {
    for (size_t index = 0; index < job->writes.count; index++) {
        if (strcmp(job->writes.items[index], path) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status refuse_missing(const char *path, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, "ci-file-not-checked-out", "check out every file the job's writes name",
                             "%.600s is committed and not in the checkout, so it would be taken for a file the job removed",
                             path);
    return NAULA_REFUSED;
}

/** A link and a submodule are left to what judges the files after the job, where they are as the commit has them. */
static naula_status read_file(const char *repository, const ci_job *job, int is_plain, ci_before_file *file,
                              naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    char *whole = cli_join(repository, file->path);
    naula_status status = whole == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(whole, &kind, &error);
    if (status == NAULA_OK && kind == DISK_FILE) {
        status = disk_file_read(whole, &bytes, &length, &error);
    }
    naula_memory_release(whole);
    if (status == NAULA_REFUSED || status == NAULA_NOT_FOUND) {
        return ci_disk_refuse(file->path, error, refusal);
    }
    if (status == NAULA_OK && kind == DISK_MISSING && !is_promised(job, file->path)) {
        return refuse_missing(file->path, refusal);
    }
    if (status == NAULA_OK && is_plain && kind != DISK_FILE && kind != DISK_MISSING) {
        return ci_clean_refuse(file->path, refusal);
    }
    if (status == NAULA_OK && kind == DISK_FILE) {
        hash_bytes(bytes, length, file->hash);
    }
    naula_memory_release(bytes);
    return status;
}

static naula_status read_exit_code(const char *repository, const char *const *arguments, int *exit_code,
                                   naula_refusal *refusal) {
    naula_run_result asked;
    naula_status status = ci_git_run(repository, arguments, &asked, refusal);
    if (status == NAULA_OK) {
        *exit_code = asked.exit_code;
        naula_run_result_release(&asked);
    }
    return status;
}

/** Only a HEAD that names a branch which is not there yet has no commit: any other one names a commit that is lost. */
static naula_status refuse_unread_head(const char *repository, naula_refusal *refusal) {
    const char *branch[] = {"symbolic-ref", "--quiet", "HEAD", NULL};
    const char *id[] = {"rev-parse", "--verify", "--quiet", "HEAD", NULL};
    int branch_code = 0;
    int id_code = 0;
    naula_status status = read_exit_code(repository, branch, &branch_code, refusal);
    if (status == NAULA_OK) {
        status = read_exit_code(repository, id, &id_code, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (branch_code == 0 && id_code != 0) {
        naula_refuse_on_one_line(refusal, "ci-no-commit",
                                 "commit what the job starts from, or restore the branch if its file was lost, then run again",
                                 "%s has no commit yet, and the job's files are handed over with the one it started from",
                                 repository);
    } else {
        naula_refuse_on_one_line(refusal, "ci-commit-missing", "restore the repo's git folder, or clone it anew",
                                 "%s is damaged: its HEAD leads to no commit git can read", repository);
    }
    return NAULA_REFUSED;
}

static naula_status read_base(const char *repository, char base[65], naula_refusal *refusal) {
    const char *find[] = {"rev-parse", "--verify", "--quiet", "HEAD^{commit}", NULL};
    naula_run_result found;
    naula_status status = ci_git_run(repository, find, &found, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (found.exit_code == 0) {
        snprintf(base, 65, "%.*s", (int)strcspn(found.output, "\r\n"), found.output);
    } else if (found.exit_code == 1) {
        status = refuse_unread_head(repository, refusal);
    } else {
        cli_git_refusal(find, &found, refusal);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&found);
    return status;
}

static naula_status read_files(const char *repository, const ci_job *job, ci_before *before, naula_refusal *refusal) {
    const char *list[] = {"ls-tree", "-r", "-z", "--full-tree", before->base, NULL};
    naula_run_result listed;
    naula_status status = ci_git_answer(repository, list, &listed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t at = 0; status == NAULA_OK && at < listed.output_length; at += strlen(listed.output + at) + 1) {
        const char *path = strchr(listed.output + at, '\t');
        if (path != NULL && ci_made_is_named(job, path + 1)) {
            int is_plain = strncmp(listed.output + at, PLAIN_MODES, strlen(PLAIN_MODES)) == 0;
            status = keep_file(before, listed.output + at, path + 1);
            if (status == NAULA_OK) {
                status = read_file(repository, job, is_plain, &before->files[before->count - 1], refusal);
            }
        }
    }
    naula_run_result_release(&listed);
    return status;
}

naula_status ci_before_read(const char *repository, const ci_job *job, ci_before *before, naula_refusal *refusal) {
    memset(before, 0, sizeof *before);
    naula_status status = ci_changes_refuse_below_the_top(repository, refusal);
    if (status == NAULA_OK) {
        status = read_base(repository, before->base, refusal);
    }
    if (status == NAULA_OK) {
        status = read_files(repository, job, before, refusal);
    }
    return status == NAULA_OK ? ci_clean_check(repository, job, before, refusal) : status;
}

const ci_before_file *ci_before_find(const ci_before *before, const char *path) {
    for (size_t index = 0; index < before->count; index++) {
        if (strcmp(before->files[index].path, path) == 0) {
            return &before->files[index];
        }
    }
    return NULL;
}

int ci_before_held(const ci_before *before, const char *path, const uint8_t *bytes, size_t length) {
    char hash[DOWNLOAD_SHA256_HEX_SIZE];
    const ci_before_file *file = ci_before_find(before, path);
    if (file == NULL) {
        return 0;
    }
    hash_bytes(bytes, length, hash);
    return strcmp(file->hash, hash) == 0;
}

void ci_before_release(ci_before *before) {
    for (size_t index = 0; index < before->count; index++) {
        naula_memory_release(before->files[index].path);
    }
    naula_memory_release(before->files);
    memset(before, 0, sizeof *before);
}
