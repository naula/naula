#include "ci_graph.h"

#include <stdio.h>
#include <string.h>

#include "ci_place.h"
#include "ci_resolved.h"
#include "cli.h"
#include "disk.h"
#include "naula/memory.h"

static const char *const WRITE_FIX = "run naula ci write and commit the file";

static naula_status refuse(const char *code, const char *detail, naula_refusal *refusal) {
    naula_refuse_on_one_line(refusal, code, WRITE_FIX, "%s", detail);
    return NAULA_REFUSED;
}

/** The resolved form stands beside the ci.json it was made from; the caller releases `name`. */
static naula_status name_resolved(const char *repository, char **name, naula_refusal *refusal) {
    const char *folder = NULL;
    naula_status status = ci_place_find(repository, &folder, refusal);
    *name = status == NAULA_OK ? cli_format("%s" CI_RESOLVED_NAME, folder) : NULL;
    return status == NAULA_OK && *name == NULL ? NAULA_OUT_OF_MEMORY : status;
}

/** The file's bytes, NULL where there is none. */
static naula_status read_written(const char *repository, uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    char *name = NULL;
    *bytes = NULL;
    *length = 0;
    naula_status status = name_resolved(repository, &name, refusal);
    char *path = status == NAULA_OK ? cli_join(repository, name) : NULL;
    if (status == NAULA_OK) {
        status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, bytes, length, refusal);
    }
    naula_memory_release(path);
    naula_memory_release(name);
    return status == NAULA_NOT_FOUND ? NAULA_OK : status;
}

static naula_status refuse_missing(naula_refusal *refusal) {
    return refuse("ci-resolved-missing",
                  "a job uses a shared workflow, and there is no " CI_RESOLVED_NAME ", which says what it runs", refusal);
}

naula_status ci_graph_read(const char *repository, ci_file *file, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = ci_file_read(repository, NULL, file, refusal);
    if (status != NAULA_OK || !ci_file_uses_shared(file)) {
        return status;
    }
    status = read_written(repository, &bytes, &length, refusal);
    if (status == NAULA_OK) {
        status = bytes == NULL ? refuse_missing(refusal) : ci_resolved_read(bytes, length, file, refusal);
    }
    naula_memory_release(bytes);
    return status;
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
    char *name = NULL;
    naula_status status = name_resolved(repository, &name, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = text == NULL ? disk_file_remove(repository, name, DISK_FOR_NAULA_FILE, &error)
                          : disk_file_replace(repository, name, (const uint8_t *)text, strlen(text),
                                              DISK_FOR_NAULA_FILE, &error);
    if (status == NAULA_OK) {
        cli_print_plain_format(stdout, "%s %s", text == NULL ? "removed" : "wrote", name);
        fputs("\n", stdout);
    }
    fflush(stdout);
    if (status == NAULA_REFUSED) {
        char why[256];
        disk_error_text(error, why, sizeof why);
        naula_refuse_on_one_line(refusal, "ci-resolved-unwritable", "check the file can be written", "cannot change %s/%s: %s",
                                 repository, name, why);
    }
    naula_memory_release(name);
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
