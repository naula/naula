#include "ci_graph.h"

#include <stdio.h>
#include <string.h>

#include "ci_resolved.h"
#include "cli.h"
#include "disk.h"
#include "naula/memory.h"

static const char *const WRITE_FIX = "run naula ci write and commit the file";

static naula_status refuse(const char *code, const char *detail, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, code, WRITE_FIX, "%s", detail);
    return NAULA_REFUSED;
}

/** The file's bytes, NULL where there is none. */
static naula_status read_written(const char *repository, uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    char *path = cli_join(repository, CI_RESOLVED_NAME);
    *bytes = NULL;
    *length = 0;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, bytes, length, refusal);
    naula_memory_release(path);
    return status == NAULA_NOT_FOUND ? NAULA_OK : status;
}

static naula_status refuse_missing(naula_refusal *refusal) {
    return refuse("ci-resolved-missing",
                  "a job uses a shared workflow, and there is no " CI_RESOLVED_NAME ", which says what it runs", refusal);
}

static naula_status read_resolved(const char *repository, const char *digest, ci_file *file, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = read_written(repository, &bytes, &length, refusal);
    if (status == NAULA_OK && bytes == NULL) {
        return refuse_missing(refusal);
    }
    if (status == NAULA_OK) {
        status = ci_file_parse_resolved(bytes, length, file, refusal);
    }
    naula_memory_release(bytes);
    if (status == NAULA_OK && strcmp(file->digest, digest) != 0) {
        ci_file_release(file);
        return refuse("ci-resolved-stale", "ci.json has changed since " CI_RESOLVED_NAME " was made from it", refusal);
    }
    return status;
}

naula_status ci_graph_read(const char *repository, ci_file *file, naula_refusal *refusal) {
    naula_status status = ci_file_read(repository, NULL, file, refusal);
    if (status != NAULA_OK || !ci_file_uses_shared(file)) {
        return status;
    }
    char digest[CI_DIGEST_SIZE];
    memcpy(digest, file->digest, sizeof digest);
    ci_file_release(file);
    return read_resolved(repository, digest, file, refusal);
}

/** What the resolved form should say, NULL where no job needs one. */
static naula_status resolve(const char *repository, const ci_shared_reader *reader, char **text,
                            naula_refusal *refusal) {
    ci_file file;
    *text = NULL;
    naula_status status = ci_file_read(repository, reader, &file, refusal);
    if (status == NAULA_OK && ci_file_uses_shared(&file)) {
        *text = ci_resolved_text(&file);
        status = *text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    ci_file_release(&file);
    return status;
}

static int is_same_text(const char *text, const uint8_t *bytes, size_t length) {
    for (size_t index = 0; index < length; index++) {
        if (bytes[index] == '\r') {
            continue;
        }
        if (*text == '\0' || (uint8_t)*text != bytes[index]) {
            return 0;
        }
        text++;
    }
    return *text == '\0';
}

static naula_status put_in_place(const char *repository, const char *text, int is_there, naula_refusal *refusal) {
    unsigned long error = 0;
    if (text == NULL && !is_there) {
        return NAULA_OK;
    }
    naula_status status = text == NULL ? disk_file_remove(repository, CI_RESOLVED_NAME, DISK_FOR_NAULA_FILE, &error)
                                       : disk_file_replace(repository, CI_RESOLVED_NAME, (const uint8_t *)text,
                                                           strlen(text), DISK_FOR_NAULA_FILE, &error);
    if (status == NAULA_OK && text == NULL) {
        fputs("removed ci.resolved.json\n", stdout);
    } else if (status == NAULA_OK) {
        fputs("wrote ci.resolved.json\n", stdout);
    }
    fflush(stdout);
    if (status == NAULA_REFUSED) {
        char why[256];
        disk_error_text(error, why, sizeof why);
        naula_refuse_on_one_line(refusal, "ci-resolved-unwritable", "check the file can be written", "cannot change %s/%s: %s",
                                 repository, CI_RESOLVED_NAME, why);
    }
    return status;
}

naula_status ci_graph_write(const char *repository, const ci_shared_reader *reader, naula_refusal *refusal) {
    char *text = NULL;
    uint8_t *written = NULL;
    size_t length = 0;
    naula_status status = resolve(repository, reader, &text, refusal);
    if (status == NAULA_OK) {
        status = read_written(repository, &written, &length, refusal);
    }
    if (status == NAULA_OK) {
        status = put_in_place(repository, text, written != NULL, refusal);
    }
    naula_memory_release(written);
    naula_memory_release(text);
    return status;
}

naula_status ci_graph_check(const char *repository, const ci_shared_reader *reader, naula_refusal *refusal) {
    char *text = NULL;
    uint8_t *written = NULL;
    size_t length = 0;
    naula_status status = resolve(repository, reader, &text, refusal);
    if (status == NAULA_OK) {
        status = read_written(repository, &written, &length, refusal);
    }
    if (status == NAULA_OK && text != NULL && written == NULL) {
        status = refuse_missing(refusal);
    } else if (status == NAULA_OK && text == NULL && written != NULL) {
        status = refuse("ci-resolved-unneeded", "no job uses a shared workflow, so nothing runs from " CI_RESOLVED_NAME,
                        refusal);
    } else if (status == NAULA_OK && text != NULL && !is_same_text(text, written, length)) {
        status = refuse("ci-resolved-differs",
                        CI_RESOLVED_NAME " is not what ci.json and its shared workflows give, so other commands would run",
                        refusal);
    }
    naula_memory_release(written);
    naula_memory_release(text);
    return status;
}
