#include <string.h>

#include "cli.h"
#include "naula/memory.h"

static const char *const UNKNOWN_FIX = "name one the dependency lists, or leave it out of nested";

void cli_nested_release(naula_repo_file **files, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_repo_file_release(files[index]);
        naula_memory_release(files[index]);
    }
    naula_memory_release(files);
}

static naula_status refuse_unread(const naula_dependency *dependency, const char *why, naula_refusal *refusal) {
    naula_refuse(refusal, "nested-unread", "pin it at a commit whose repo.json naula reads, or write the nested entries out",
                 "%s names nested dependencies, and %s", cli_dependency_label(dependency), why);
    return NAULA_REFUSED;
}

/** The file of `dependency` as its pinned commit holds it, read from a home custody admits. */
static naula_status read_at_commit(cli_context *context, const naula_dependency *dependency, naula_repo_file *file,
                                   naula_refusal *refusal) {
    if (dependency->reference.id == NULL) {
        return refuse_unread(dependency, "a dependency named by url has no home naula reads its file from", refusal);
    }
    naula_resolution resolution;
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = cli_resolve_trusting(context, &dependency->reference, dependency->commit, &resolution, refusal);
    const naula_repository *serving = status == NAULA_OK ? cli_serving_repository(&resolution) : NULL;
    if (status == NAULA_OK && serving == NULL) {
        status = refuse_unread(dependency, "no home serving its true tip answered", refusal);
    }
    if (status == NAULA_OK) {
        status = cli_history_check_commit(context->history, serving->clone_url, dependency->commit, dependency->reference.id,
                                          refusal);
    }
    if (status == NAULA_OK) {
        status = cli_read_home_file(context, &resolution.homes[cli_serving_home(&resolution)], dependency->commit, &bytes,
                                    &length, refusal);
        status = status == NAULA_NOT_FOUND ? refuse_unread(dependency, "its commit carries no repo.json", refusal) : status;
    }
    naula_resolution_release(&resolution);
    if (status == NAULA_OK) {
        naula_refusal parsed = cli_fresh_refusal();
        file->size = sizeof *file;
        status = naula_repo_file_parse(bytes, length, file, &parsed);
        if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
            status = refuse_unread(dependency, "its repo.json at its commit is not one naula reads", refusal);
        }
    }
    naula_memory_release(bytes);
    return status;
}

/** Where `entry` is checked out below the repo listing it: its `path`, or `siblings/` and its own import name. */
static naula_status placement_of(cli_context *context, const naula_dependency *entry, char **place,
                                 naula_refusal *refusal) {
    if (entry->path != NULL) {
        *place = naula_memory_duplicate_text(entry->path);
        return *place == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_repo_file file;
    memset(&file, 0, sizeof file);
    naula_status status = read_at_commit(context, entry, &file, refusal);
    if (status == NAULA_OK) {
        *place = cli_format("siblings/%s", naula_repo_file_import_name(&file));
        status = *place == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_repo_file_release(&file);
    return status;
}

static const char *last_segment(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash == NULL ? path : slash + 1;
}

static int names(const char *name, size_t length, const char *place) {
    const char *folder = last_segment(place);
    return strlen(folder) == length && strncmp(folder, name, length) == 0;
}

/** Adds `, <folder>` to the names the refusal lists. */
static naula_status add_known(char **known, const char *place) {
    char *longer = cli_format("%s%s%s", *known == NULL ? "" : *known, *known == NULL ? "" : ", ", last_segment(place));
    naula_memory_release(*known);
    *known = longer;
    return longer == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status find_in(cli_context *context, const naula_dependency *dependency, const naula_repo_file *file,
                            const char *name, size_t length, const naula_dependency **found, char **place,
                            naula_refusal *refusal) {
    char *known = NULL;
    naula_status status = NAULA_OK;
    *found = NULL;
    for (size_t index = 0; status == NAULA_OK && *found == NULL && index < file->dependency_count; index++) {
        char *candidate = NULL;
        status = placement_of(context, &file->dependencies[index], &candidate, refusal);
        if (status == NAULA_OK && names(name, length, candidate)) {
            *found = &file->dependencies[index];
            *place = candidate;
            candidate = NULL;
        } else if (status == NAULA_OK) {
            status = add_known(&known, candidate);
        }
        naula_memory_release(candidate);
    }
    if (status == NAULA_OK && *found == NULL) {
        naula_refuse(refusal, "nested-unknown", UNKNOWN_FIX, "%s lists no dependency %.*s at its commit; it lists %s",
                     cli_dependency_label(dependency), (int)length, name, known == NULL ? "none" : known);
        status = NAULA_REFUSED;
    }
    naula_memory_release(known);
    return status;
}

static naula_status hold_file(cli_context *context, const naula_dependency *dependency, naula_repo_file ***files,
                              size_t *count, naula_repo_file **held, naula_refusal *refusal) {
    naula_repo_file **grown = naula_memory_reallocate(*files, (*count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *files = grown;
    *held = naula_memory_allocate(sizeof **held);
    if (*held == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(*held, 0, sizeof **held);
    (*held)->size = sizeof **held;
    grown[(*count)++] = *held;
    return read_at_commit(context, dependency, *held, refusal);
}

naula_status cli_nested_find(cli_context *context, const naula_dependency *dependency, const char *name,
                             naula_repo_file ***files, size_t *count, const naula_dependency **found, char **place,
                             naula_refusal *refusal) {
    const naula_dependency *owner = dependency;
    naula_status status = NAULA_OK;
    *place = naula_memory_duplicate_text("");
    *found = NULL;
    for (const char *segment = name; status == NAULA_OK && segment != NULL;) {
        size_t length = strcspn(segment, "/");
        naula_repo_file *file = NULL;
        char *below = NULL;
        status = *place == NULL ? NAULA_OUT_OF_MEMORY : hold_file(context, owner, files, count, &file, refusal);
        if (status == NAULA_OK) {
            status = find_in(context, owner, file, segment, length, found, &below, refusal);
        }
        if (status == NAULA_OK) {
            char *longer = (*place)[0] == '\0' ? naula_memory_duplicate_text(below) : cli_join(*place, below);
            naula_memory_release(*place);
            *place = longer;
            status = longer == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
        naula_memory_release(below);
        owner = *found;
        segment = segment[length] == '\0' ? NULL : segment + length + 1;
    }
    if (status != NAULA_OK) {
        naula_memory_release(*place);
        *place = NULL;
        *found = NULL;
    }
    return status;
}
