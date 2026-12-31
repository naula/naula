#include "ci_before.h"

#include <stdio.h>
#include <string.h>

#include "ci_disk.h"
#include "ci_git.h"
#include "ci_made.h"
#include "cli.h"
#include "disk.h"
#include "naula/memory.h"

static void hash_bytes(const uint8_t *bytes, size_t length, char hash[DOWNLOAD_SHA256_HEX_SIZE]) {
    download_sha256 running;
    download_sha256_start(&running);
    download_sha256_add(&running, bytes, length);
    download_sha256_hex(&running, hash);
}

static naula_status keep_file(ci_before *before, const char *path, const uint8_t *bytes, size_t length) {
    ci_before_file *grown = naula_memory_reallocate(before->files, (before->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    before->files = grown;
    grown[before->count].path = naula_memory_duplicate_text(path);
    if (grown[before->count].path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    hash_bytes(bytes, length, grown[before->count++].hash);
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

/** Reads one committed file; one that is no plain file is left to what judges the files after the job. */
static naula_status read_file(const char *repository, const ci_job *job, const char *path, ci_before *before,
                              naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    char *whole = cli_join(repository, path);
    naula_status status = whole == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(whole, &kind, &error);
    if (status == NAULA_OK && kind == DISK_FILE) {
        status = disk_file_read(whole, &bytes, &length, &error);
    }
    naula_memory_release(whole);
    if (status == NAULA_REFUSED || status == NAULA_NOT_FOUND) {
        return ci_disk_refuse(path, error, refusal);
    }
    if (status == NAULA_OK && kind == DISK_MISSING && !is_promised(job, path)) {
        naula_refuse_on_one_line(refusal, "ci-file-not-checked-out", "check out every file the job's writes name",
                                 "%.600s is committed and not in the checkout, so it would be taken for a file the job removed",
                                 path);
        return NAULA_REFUSED;
    }
    if (status == NAULA_OK && kind == DISK_FILE) {
        status = keep_file(before, path, bytes, length);
    }
    naula_memory_release(bytes);
    return status;
}

static naula_status read_base(const char *repository, char base[65], naula_refusal *refusal) {
    const char *find[] = {"rev-parse", "--verify", "HEAD^{commit}", NULL};
    naula_run_result found;
    naula_status status = ci_git_answer(repository, find, &found, refusal);
    if (status == NAULA_OK) {
        snprintf(base, 65, "%.*s", (int)strcspn(found.output, "\r\n"), found.output);
        naula_run_result_release(&found);
    }
    return status;
}

static naula_status read_files(const char *repository, const ci_job *job, ci_before *before, naula_refusal *refusal) {
    const char *list[] = {"ls-tree", "-r", "-z", "--name-only", "--full-tree", before->base, NULL};
    naula_run_result listed;
    naula_status status = ci_git_answer(repository, list, &listed, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t at = 0; status == NAULA_OK && at < listed.output_length; at += strlen(listed.output + at) + 1) {
        if (ci_made_is_named(job, listed.output + at)) {
            status = read_file(repository, job, listed.output + at, before, refusal);
        }
    }
    naula_run_result_release(&listed);
    return status;
}

naula_status ci_before_read(const char *repository, const ci_job *job, ci_before *before, naula_refusal *refusal) {
    memset(before, 0, sizeof *before);
    naula_status status = read_base(repository, before->base, refusal);
    return status == NAULA_OK ? read_files(repository, job, before, refusal) : status;
}

int ci_before_held(const ci_before *before, const char *path, const uint8_t *bytes, size_t length) {
    char hash[DOWNLOAD_SHA256_HEX_SIZE];
    for (size_t index = 0; index < before->count; index++) {
        if (strcmp(before->files[index].path, path) == 0) {
            hash_bytes(bytes, length, hash);
            return strcmp(before->files[index].hash, hash) == 0;
        }
    }
    return 0;
}

void ci_before_release(ci_before *before) {
    for (size_t index = 0; index < before->count; index++) {
        naula_memory_release(before->files[index].path);
    }
    naula_memory_release(before->files);
    memset(before, 0, sizeof *before);
}
