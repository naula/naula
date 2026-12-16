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

/** One content of `repo.json`, by its blob; `bytes` is NULL until read. */
typedef struct file_version {
    char blob[ID_SIZE];
    uint8_t *bytes;
    size_t length;
} file_version;

/** What is known of a commit's file: FILE_UNSURE leaves the question to git itself. */
typedef enum file_state { FILE_UNASKED = 0, FILE_NONE = 1, FILE_KNOWN = 2, FILE_UNSURE = 3 } file_state;

typedef struct indexed_commit {
    char id[ID_SIZE];
    char first_parent[ID_SIZE];
    size_t parent_count;
    file_state state;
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
    naula_status status =
        naula_git_run_without_lazy_fetch(index->repository, arguments, NULL, 0, NULL, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        naula_run_result_release(&result);
        return NAULA_REFUSED;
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
static size_t version_of(commit_index *index, const char *blob, size_t length) {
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
    file_version *added = &grown[index->version_count];
    memset(added, 0, sizeof *added);
    snprintf(added->blob, ID_SIZE, "%s", blob);
    added->length = length;
    return index->version_count++;
}

/** The commits one question asks of, in its order. */
typedef struct file_question {
    char text[NAULA_RUN_INPUT_LIMIT];
    size_t length;
    size_t asked[NAULA_RUN_INPUT_LIMIT / 40];
    size_t count;
} file_question;

/** Asks of `position` and the commits listed after it, which a walk back through the history comes to next. */
static void fill_question(const commit_index *index, size_t position, file_question *question) {
    question->length = 0;
    question->count = 0;
    for (; position < index->count; position++) {
        char line[ID_SIZE + 16];
        int length = snprintf(line, sizeof line, "%s:repo.json\n", index->commits[position].id);
        if (index->commits[position].state != FILE_UNASKED) {
            continue;
        }
        if (question->length + (size_t)length > sizeof question->text) {
            return;
        }
        memcpy(question->text + question->length, line, (size_t)length);
        question->length += (size_t)length;
        question->asked[question->count++] = position;
    }
}

/**
 * Takes the answer to one line of the question: `<id> blob <size>`, or the line itself and `missing`. Whatever else a
 * repo holds under that name, a tag or a folder, stays unsure.
 */
static naula_status take_answer(commit_index *index, indexed_commit *commit, const char *line) {
    char blob[ID_SIZE];
    char expected[ID_SIZE + 32];
    size_t line_length = strcspn(line, "\r\n");
    commit->state = FILE_UNSURE;
    snprintf(expected, sizeof expected, "%s:repo.json missing", commit->id);
    if (strlen(expected) == line_length && strncmp(line, expected, line_length) == 0) {
        commit->state = FILE_NONE;
        return NAULA_OK;
    }
    size_t id_length = copy_id(blob, line);
    if (strncmp(line + id_length, " blob ", 6) != 0 || !repo_file_is_commit(blob)) {
        return NAULA_OK;
    }
    commit->version = version_of(index, blob, (size_t)strtoull(line + id_length + 6, NULL, 10));
    if (commit->version == NONE) {
        return NAULA_OUT_OF_MEMORY;
    }
    commit->state = FILE_KNOWN;
    return NAULA_OK;
}

static naula_status ask_files(commit_index *index, size_t position, naula_refusal *refusal) {
    const char *arguments[] = {"cat-file", "--batch-check", NULL};
    file_question question;
    fill_question(index, position, &question);
    naula_run_result result;
    naula_status status = naula_git_run_without_lazy_fetch(index->repository, arguments, question.text, question.length,
                                                           NULL, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int is_whole = result.exit_code == 0 && count_lines(result.output) == question.count;
    const char *line = result.output;
    for (size_t each = 0; status == NAULA_OK && each < question.count; each++) {
        indexed_commit *commit = &index->commits[question.asked[each]];
        if (is_whole) {
            status = take_answer(index, commit, line);
            line = line_after(line);
        } else {
            commit->state = FILE_UNSURE;
        }
    }
    naula_run_result_release(&result);
    return status;
}

/**
 * Takes the content of `version` from `*cursor` on, where git must say exactly the blob and size it said before.
 *
 * @implNote What follows a header is bytes a stranger wrote, which may look like a header themselves: an answer is never
 * searched for, only taken where the one before it ends.
 */
static naula_status take_content(file_version *version, const char **cursor, const char *end, int *taken) {
    char header[ID_SIZE + 32];
    int length = snprintf(header, sizeof header, "%s blob %zu\n", version->blob, version->length);
    size_t left = (size_t)(end - *cursor);
    *taken = left > (size_t)length && left - (size_t)length > version->length &&
             memcmp(*cursor, header, (size_t)length) == 0 && (*cursor)[(size_t)length + version->length] == '\n';
    if (!*taken) {
        return NAULA_OK;
    }
    version->bytes = naula_memory_allocate(version->length + 1);
    if (version->bytes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memcpy(version->bytes, *cursor + length, version->length);
    version->bytes[version->length] = '\0';
    *cursor += (size_t)length + version->length + 1;
    return NAULA_OK;
}

#define CONTENT_BYTES_ASKED (1024u * 1024u)

/** Reads `first` and as many of the versions after it as one question and CONTENT_BYTES_ASKED hold. */
static naula_status read_contents(commit_index *index, size_t first, naula_refusal *refusal) {
    char text[NAULA_RUN_INPUT_LIMIT];
    size_t length = 0;
    size_t bytes = 0;
    size_t asked = 0;
    for (; first + asked < index->version_count; asked++) {
        const file_version *version = &index->versions[first + asked];
        size_t size = strlen(version->blob) + 1;
        int is_too_much = asked > 0 && (version->bytes != NULL || version->length > CONTENT_BYTES_ASKED - bytes);
        if (is_too_much || length + size > sizeof text) {
            break;
        }
        memcpy(text + length, version->blob, size - 1);
        text[length + size - 1] = '\n';
        length += size;
        bytes = version->length > CONTENT_BYTES_ASKED - bytes ? CONTENT_BYTES_ASKED : bytes + version->length;
    }
    const char *arguments[] = {"cat-file", "--batch", NULL};
    naula_run_result result;
    naula_status status =
        naula_git_run_without_lazy_fetch(index->repository, arguments, text, length, NULL, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const char *cursor = result.output;
    int taken = result.exit_code == 0;
    for (size_t each = 0; status == NAULA_OK && taken && each < asked; each++) {
        status = take_content(&index->versions[first + each], &cursor, result.output + result.output_length, &taken);
    }
    naula_run_result_release(&result);
    return status;
}

naula_status commit_index_file(commit_index *index, const char *id, int *known, uint8_t **bytes, size_t *length,
                               naula_refusal *refusal) {
    *known = 0;
    *bytes = NULL;
    *length = 0;
    size_t position = position_of(index, id);
    if (position == NONE) {
        return NAULA_OK;
    }
    indexed_commit *commit = &index->commits[position];
    naula_status status = commit->state == FILE_UNASKED ? ask_files(index, position, refusal) : NAULA_OK;
    if (status == NAULA_OK && commit->state == FILE_KNOWN && index->versions[commit->version].bytes == NULL) {
        status = read_contents(index, commit->version, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (commit->state != FILE_KNOWN) {
        *known = commit->state == FILE_NONE;
        return NAULA_OK;
    }
    const file_version *version = &index->versions[commit->version];
    if (version->bytes == NULL) {
        return NAULA_OK;
    }
    *bytes = naula_memory_allocate(version->length + 1);
    if (*bytes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memcpy(*bytes, version->bytes, version->length + 1);
    *length = version->length;
    *known = 1;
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
