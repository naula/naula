#include "commit_index.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "repo_file_internal.h"

#define ID_SIZE 65
#define NONE SIZE_MAX

/** One content of `repo.json`; `bytes` is NULL until read, and stays so for an object that is no file. */
typedef struct file_version {
    char blob[ID_SIZE];
    uint8_t *bytes;
    size_t length;
} file_version;

typedef struct indexed_commit {
    char id[ID_SIZE];
    char first_parent[ID_SIZE];
    size_t parent_count;
    int states_version;
    size_t version;
} indexed_commit;

struct commit_index {
    char *repository;
    char *references;
    indexed_commit *commits;
    size_t count;
    size_t *slots;
    size_t slot_count;
    file_version *versions;
    size_t version_count;
    int has_versions;
};

/** The ids are hashes already, so their first digits spread them. */
static size_t slot_of(const commit_index *index, const char *id) {
    size_t hash = 0;
    for (size_t digit = 0; digit < 12 && id[digit] != '\0'; digit++) {
        hash = hash * 31u + (unsigned char)id[digit];
    }
    return hash & (index->slot_count - 1);
}

static size_t position_of(const commit_index *index, const char *id) {
    for (size_t slot = slot_of(index, id);; slot = (slot + 1) & (index->slot_count - 1)) {
        size_t position = index->slots[slot];
        if (position == NONE || strcmp(index->commits[position].id, id) == 0) {
            return position;
        }
    }
}

static naula_status fill_slots(commit_index *index) {
    index->slot_count = 64;
    while (index->slot_count < index->count * 2) {
        index->slot_count *= 2;
    }
    index->slots = naula_memory_allocate(index->slot_count * sizeof *index->slots);
    if (index->slots == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t slot = 0; slot < index->slot_count; slot++) {
        index->slots[slot] = NONE;
    }
    for (size_t position = 0; position < index->count; position++) {
        size_t slot = slot_of(index, index->commits[position].id);
        while (index->slots[slot] != NONE) {
            slot = (slot + 1) & (index->slot_count - 1);
        }
        index->slots[slot] = position;
    }
    return NAULA_OK;
}

/** Copies the id at `text`, which ends at a space or the end of the line; answers how long it is. */
static size_t copy_id(char id[ID_SIZE], const char *text) {
    size_t length = strcspn(text, " \t\r\n");
    snprintf(id, ID_SIZE, "%.*s", (int)(length < ID_SIZE ? length : ID_SIZE - 1), text);
    return length;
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

/** A line `<commit> <parent>...` of `git rev-list --parents`. */
static void read_parents(indexed_commit *commit, const char *line) {
    memset(commit, 0, sizeof *commit);
    commit->version = NONE;
    const char *cursor = line + copy_id(commit->id, line);
    while (*cursor == ' ') {
        char parent[ID_SIZE];
        cursor += 1 + copy_id(parent, cursor + 1);
        if (commit->parent_count++ == 0) {
            memcpy(commit->first_parent, parent, sizeof parent);
        }
    }
}

static naula_status read_commits(commit_index *index, naula_refusal *refusal) {
    const char *arguments[] = {"rev-list", "--parents", index->references, NULL};
    naula_run_result result;
    naula_status status = cli_git(index->repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    index->commits = naula_memory_allocate((count_lines(result.output) + 1) * sizeof *index->commits);
    for (const char *line = result.output; index->commits != NULL && *line != '\0'; line = line_after(line)) {
        read_parents(&index->commits[index->count++], line);
    }
    naula_run_result_release(&result);
    return index->commits == NULL ? NAULA_OUT_OF_MEMORY : fill_slots(index);
}

naula_status commit_index_load(const char *repository, const char *prefix, commit_index **loaded,
                               naula_refusal *refusal) {
    *loaded = NULL;
    commit_index *index = naula_memory_allocate(sizeof *index);
    if (index == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(index, 0, sizeof *index);
    index->repository = naula_memory_duplicate_text(repository);
    index->references = cli_format("--glob=%s*", prefix);
    naula_status status = index->repository == NULL || index->references == NULL ? NAULA_OUT_OF_MEMORY
                                                                                 : read_commits(index, refusal);
    if (status != NAULA_OK) {
        commit_index_release(index);
        return status;
    }
    *loaded = index;
    return NAULA_OK;
}

int commit_index_find(const commit_index *index, const char *id, naula_commit *commit) {
    size_t position = position_of(index, id);
    if (position == NONE) {
        return 0;
    }
    const indexed_commit *found = &index->commits[position];
    memcpy(commit->id, found->id, sizeof commit->id);
    memcpy(commit->first_parent, found->first_parent, sizeof commit->first_parent);
    commit->parent_count = found->parent_count;
    return 1;
}

/** The version of the blob `blob`, added when it is new; NONE when memory ran out. */
static size_t version_of(commit_index *index, const char *blob) {
    for (size_t version = index->version_count; version > 0; version--) {
        if (strcmp(index->versions[version - 1].blob, blob) == 0) {
            return version - 1;
        }
    }
    file_version *grown = naula_memory_reallocate(index->versions, (index->version_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NONE;
    }
    index->versions = grown;
    memset(&grown[index->version_count], 0, sizeof *grown);
    snprintf(grown[index->version_count].blob, ID_SIZE, "%s", blob);
    return index->version_count++;
}

static int is_no_object(const char *blob) {
    return blob[strspn(blob, "0")] == '\0';
}

/**
 * A line `:<old mode> <new mode> <old blob> <new blob> <status>\trepo.json`. A merge has one for each parent it differs
 * from, and the new blob is its own in every one.
 */
static naula_status read_change(commit_index *index, indexed_commit *commit, const char *line) {
    const char *path = strchr(line, '\t');
    char blob[ID_SIZE];
    const char *cursor = line;
    for (size_t field = 0; field < 3 && cursor != NULL; field++) {
        cursor = strchr(cursor, ' ');
        cursor = cursor == NULL ? NULL : cursor + 1;
    }
    if (cursor == NULL || path == NULL || strcspn(path + 1, "\r\n") != strlen("repo.json") ||
        strncmp(path + 1, "repo.json", strlen("repo.json")) != 0) {
        return NAULA_OK;
    }
    copy_id(blob, cursor);
    commit->states_version = 1;
    commit->version = is_no_object(blob) ? NONE : version_of(index, blob);
    return commit->version == NONE && !is_no_object(blob) ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/**
 * Finds which version each commit that changed the file holds.
 *
 * @implNote `--sparse` with `--full-history` shows every commit, where git otherwise leaves out a merge that matches one of
 * its parents; its file would then be taken for its first parent's when it is another's.
 */
static naula_status find_changes(commit_index *index, naula_refusal *refusal) {
    const char *arguments[] = {"-c", "log.showRoot=true", "log", "--full-history", "--sparse", "-m", "--raw", "--no-abbrev",
                               "--no-renames", "--no-ext-diff", "--no-show-signature", "--no-color", "--format=%H",
                               index->references, "--", "repo.json", NULL};
    naula_run_result result;
    naula_status status = cli_git(index->repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    indexed_commit *commit = NULL;
    for (const char *line = result.output; status == NAULA_OK && *line != '\0'; line = line_after(line)) {
        if (line[0] == ':' && commit != NULL) {
            status = read_change(index, commit, line);
        } else if (line[0] != ':' && line[0] != '\r' && line[0] != '\n') {
            char id[ID_SIZE];
            copy_id(id, line);
            size_t position = position_of(index, id);
            commit = position == NONE ? NULL : &index->commits[position];
        }
    }
    naula_run_result_release(&result);
    return status;
}

static file_version *version_named(commit_index *index, const char *blob) {
    for (size_t version = 0; version < index->version_count; version++) {
        if (strcmp(index->versions[version].blob, blob) == 0) {
            return &index->versions[version];
        }
    }
    return NULL;
}

/** Takes the answers of `git cat-file --batch`: `<id> blob <size>`, the bytes and a newline, or one line for no file. */
static naula_status take_contents(commit_index *index, const naula_run_result *result) {
    const char *end = result->output + result->output_length;
    for (const char *cursor = result->output; cursor < end;) {
        char blob[ID_SIZE];
        const char *kind = cursor + copy_id(blob, cursor);
        const char *content = line_after(cursor);
        int is_file = strncmp(kind, " blob ", 6) == 0;
        int is_object = is_file || strncmp(kind, " tree ", 6) == 0 || strncmp(kind, " commit ", 8) == 0;
        size_t length = is_object ? (size_t)strtoull(strchr(kind + 1, ' '), NULL, 10) : 0;
        if (is_object && (size_t)(end - content) < length + 1) {
            return NAULA_REFUSED;
        }
        file_version *version = is_file ? version_named(index, blob) : NULL;
        if (version != NULL && version->bytes == NULL) {
            version->bytes = naula_memory_allocate(length + 1);
            if (version->bytes == NULL) {
                return NAULA_OUT_OF_MEMORY;
            }
            memcpy(version->bytes, content, length);
            version->bytes[length] = '\0';
            version->length = length;
        }
        cursor = is_object ? content + length + 1 : content;
    }
    return NAULA_OK;
}

/** Reads as many versions from `*next` on as one question holds. */
static naula_status read_contents(commit_index *index, size_t *next, naula_refusal *refusal) {
    char question[NAULA_RUN_INPUT_LIMIT];
    size_t length = 0;
    for (; *next < index->version_count; ++*next) {
        size_t size = strlen(index->versions[*next].blob);
        if (length + size + 1 > sizeof question) {
            break;
        }
        memcpy(question + length, index->versions[*next].blob, size);
        question[length + size] = '\n';
        length += size + 1;
    }
    const char *arguments[] = {"cat-file", "--batch", NULL};
    naula_run_result result;
    naula_status status = naula_git_run(index->repository, arguments, question, length, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = result.exit_code == 0 ? take_contents(index, &result) : NAULA_REFUSED;
    if (status == NAULA_REFUSED) {
        naula_refuse(refusal, "git-failed", "run naula again", "git cat-file could not read the versions of repo.json: %.300s",
                     result.error);
    }
    naula_run_result_release(&result);
    return status;
}

static naula_status read_versions(commit_index *index, naula_refusal *refusal) {
    if (index->has_versions) {
        return NAULA_OK;
    }
    naula_status status = find_changes(index, refusal);
    for (size_t next = 0; status == NAULA_OK && next < index->version_count;) {
        status = read_contents(index, &next, refusal);
    }
    index->has_versions = status == NAULA_OK;
    return status;
}

/** Follows first parents to the commit that last changed the file, and leaves its answer on every commit passed. */
static size_t settle_version(commit_index *index, size_t position) {
    size_t from = position;
    while (!index->commits[from].states_version && index->commits[from].parent_count > 0) {
        size_t parent = position_of(index, index->commits[from].first_parent);
        if (parent == NONE) {
            break;
        }
        from = parent;
    }
    size_t version = index->commits[from].version;
    while (position != from) {
        size_t parent = position_of(index, index->commits[position].first_parent);
        index->commits[position].version = version;
        index->commits[position].states_version = 1;
        position = parent;
    }
    return version;
}

naula_status commit_index_file(commit_index *index, const char *id, uint8_t **bytes, size_t *length,
                               naula_refusal *refusal) {
    *bytes = NULL;
    *length = 0;
    naula_status status = read_versions(index, refusal);
    size_t position = status == NAULA_OK ? position_of(index, id) : NONE;
    size_t found = position == NONE ? NONE : settle_version(index, position);
    if (found == NONE || index->versions[found].bytes == NULL) {
        return status;
    }
    const file_version *version = &index->versions[found];
    *bytes = naula_memory_allocate(version->length + 1);
    if (*bytes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memcpy(*bytes, version->bytes, version->length + 1);
    *length = version->length;
    return NAULA_OK;
}

void commit_index_release(commit_index *index) {
    if (index == NULL) {
        return;
    }
    for (size_t version = 0; version < index->version_count; version++) {
        naula_memory_release(index->versions[version].bytes);
    }
    naula_memory_release(index->versions);
    naula_memory_release(index->slots);
    naula_memory_release(index->commits);
    naula_memory_release(index->references);
    naula_memory_release(index->repository);
    naula_memory_release(index);
}
