#include "nested.h"

#include <string.h>

#include "naula/memory.h"

static const char *const UNKNOWN_FIX = "name one the dependency lists, or leave it out of nested";

/** One dependency's file at its pinned commit, or why it could not be read, kept so no name asks again. */
struct nested_file {
    char *key;
    naula_status status;
    naula_refusal refusal;
    naula_repo_file file;
};

void nested_files_release(nested_files *files) {
    for (size_t index = 0; index < files->count; index++) {
        naula_memory_release(files->items[index]->key);
        naula_repo_file_release(&files->items[index]->file);
        naula_memory_release(files->items[index]);
    }
    naula_memory_release(files->items);
    memset(files, 0, sizeof *files);
}

int nested_is_copied(const naula_dependency *dependency) {
    return dependency->path != NULL && strstr(dependency->path, "/siblings/") != NULL;
}

static naula_status parse(const uint8_t *bytes, size_t length, const naula_dependency *dependency, naula_repo_file *file,
                          naula_refusal *refusal) {
    naula_refusal parsed = cli_fresh_refusal();
    file->size = sizeof *file;
    naula_status status = naula_repo_file_parse(bytes, length, file, &parsed);
    if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    naula_refuse(refusal, "nested-unread", "pin it at a commit whose repo.json naula reads, or write its entries out",
                 "the repo.json of %s at its commit is not one naula reads: %.300s", cli_dependency_label(dependency),
                 parsed.detail);
    return NAULA_REFUSED;
}

/** The file in the checkout at `checkout`, which holds the pinned commit; `*found` is 0 where there is no such checkout. */
static naula_status read_on_disk(const char *checkout, const naula_dependency *dependency, int *found,
                                 naula_repo_file *file, naula_refusal *refusal) {
    *found = 0;
    char *git = checkout == NULL ? NULL : cli_join(checkout, ".git");
    char *object = cli_format("%s:repo.json", dependency->commit);
    const char *arguments[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = object == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK && git != NULL && cli_exists(git) && cli_git(checkout, arguments, &result, &ignored) == NAULA_OK) {
        *found = 1;
        status = parse((const uint8_t *)result.output, result.output_length, dependency, file, refusal);
        naula_run_result_release(&result);
    }
    naula_memory_release(object);
    naula_memory_release(git);
    return status;
}

static naula_status refuse_unserved(const naula_dependency *dependency, naula_refusal *refusal) {
    naula_refuse(refusal, "true-tip-unreadable", "run again once a home serving the true tip answers",
                 "%s has no home serving its true tip in this run, so its repo.json could not be read",
                 cli_dependency_label(dependency));
    return NAULA_UNREACHABLE;
}

/**
 * The file as the pinned commit holds it, from the fetched history of a home custody admits.
 *
 * @implNote Never through the host's own file API: this file chooses what is cloned next, and only git's objects tie its
 * bytes to the commit the consumer pinned.
 */
static naula_status read_from_home(cli_context *context, const naula_dependency *dependency, naula_repo_file *file,
                                   naula_refusal *refusal) {
    naula_resolution resolution;
    naula_status status = cli_resolve_trusting(context, &dependency->reference, dependency->commit, &resolution, refusal);
    const naula_repository *serving = status == NAULA_OK ? cli_serving_repository(&resolution) : NULL;
    if (status == NAULA_OK && (resolution.state != NAULA_CURRENT || serving == NULL)) {
        status = refuse_unserved(dependency, refusal);
    }
    if (status == NAULA_OK) {
        status = cli_history_check_commit(context->history, serving->clone_url, dependency->commit, dependency->reference.id,
                                          refusal);
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    if (status == NAULA_OK) {
        const naula_history *history = cli_history_reader(context->history);
        status = history->read_file(history->context, &resolution.homes[cli_serving_home(&resolution)], dependency->commit,
                                    "repo.json", &bytes, &length, refusal);
    }
    if (status == NAULA_OK) {
        status = parse(bytes, length, dependency, file, refusal);
    }
    naula_memory_release(bytes);
    naula_resolution_release(&resolution);
    return status;
}

static naula_status read_file(cli_context *context, const naula_dependency *dependency, const char *checkout,
                              naula_repo_file *file, naula_refusal *refusal) {
    if (dependency->reference.id == NULL) {
        naula_refuse(refusal, "nested-unread", "name the dependency by its id and at, or leave nested out",
                     "%s is named by url, so naula cannot tell what its own dependencies are",
                     cli_dependency_label(dependency));
        return NAULA_REFUSED;
    }
    int found = 0;
    naula_status status = read_on_disk(checkout, dependency, &found, file, refusal);
    return status == NAULA_OK && !found ? read_from_home(context, dependency, file, refusal) : status;
}

/** The file of `dependency`, read once a run; `checkout` is where it may be checked out already, or NULL. */
static naula_status file_of(cli_context *context, nested_files *files, const naula_dependency *dependency,
                            const char *checkout, const naula_repo_file **file, naula_refusal *refusal) {
    char *key = cli_format("%s@%s", cli_dependency_label(dependency), dependency->commit);
    nested_file *known = NULL;
    for (size_t index = 0; key != NULL && known == NULL && index < files->count; index++) {
        known = strcmp(files->items[index]->key, key) == 0 ? files->items[index] : NULL;
    }
    if (known != NULL || key == NULL) {
        naula_memory_release(key);
    } else {
        nested_file **grown = naula_memory_reallocate(files->items, (files->count + 1) * sizeof *grown);
        files->items = grown == NULL ? files->items : grown;
        known = grown == NULL ? NULL : naula_memory_allocate(sizeof *known);
        if (known == NULL) {
            naula_memory_release(key);
            return NAULA_OUT_OF_MEMORY;
        }
        memset(known, 0, sizeof *known);
        known->key = key;
        known->refusal = cli_fresh_refusal();
        files->items[files->count++] = known;
        known->status = read_file(context, dependency, checkout, &known->file, &known->refusal);
    }
    if (known == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *file = &known->file;
    if (known->status != NAULA_OK) {
        *refusal = known->refusal;
    }
    return known->status;
}

/** What one search among the dependencies a file lists has found. */
typedef struct nested_search {
    const char *name;
    size_t length;
    const naula_dependency *found;
    char *place;
    char *listed;
    naula_status unread;
    naula_refusal unread_refusal;
} nested_search;

static const char *last_segment(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash == NULL ? path : slash + 1;
}

/** Weighs `entry`, checked out at `place`, against the name; a second one of that name is refused, never chosen from. */
static naula_status weigh(nested_search *search, const naula_dependency *entry, const char *place, naula_refusal *refusal) {
    const char *folder = last_segment(place);
    char *listed = cli_format("%s%s%s", search->listed == NULL ? "" : search->listed, search->listed == NULL ? "" : ", ",
                              folder);
    naula_memory_release(search->listed);
    search->listed = listed;
    if (listed == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (strlen(folder) != search->length || strncmp(folder, search->name, search->length) != 0) {
        return NAULA_OK;
    }
    if (search->found != NULL) {
        naula_refuse(refusal, "nested-ambiguous", "write the one meant as an entry of its own, with its path",
                     "%s names both %s and %s", folder, search->place, place);
        return NAULA_REFUSED;
    }
    search->found = entry;
    search->place = naula_memory_duplicate_text(place);
    return search->place == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status search_placed(nested_search *search, const naula_repo_file *file, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->dependency_count; index++) {
        const naula_dependency *entry = &file->dependencies[index];
        if (entry->path != NULL && !nested_is_copied(entry)) {
            status = weigh(search, entry, entry->path, refusal);
        }
    }
    return status;
}

/** An entry without a path goes by its own import name; one that cannot be read matters only if no other is meant. */
static naula_status search_named(cli_context *context, nested_files *files, nested_search *search,
                                 const naula_repo_file *file, const char *checkout, naula_refusal *refusal) {
    char *beside = checkout == NULL ? NULL : cli_format("%s/siblings/%.*s", checkout, (int)search->length, search->name);
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->dependency_count; index++) {
        const naula_dependency *entry = &file->dependencies[index];
        const naula_repo_file *own = NULL;
        naula_refusal unread = cli_fresh_refusal();
        if (entry->path != NULL) {
            continue;
        }
        naula_status read = file_of(context, files, entry, beside, &own, &unread);
        if (read == NAULA_OUT_OF_MEMORY) {
            status = read;
        } else if (read != NAULA_OK) {
            search->unread_refusal = search->unread == NAULA_OK ? unread : search->unread_refusal;
            search->unread = search->unread == NAULA_OK ? read : search->unread;
        } else {
            char *place = cli_format("siblings/%s", naula_repo_file_import_name(own));
            status = place == NULL ? NAULA_OUT_OF_MEMORY : weigh(search, entry, place, refusal);
            naula_memory_release(place);
        }
    }
    naula_memory_release(beside);
    return status;
}

static naula_status refuse_not_found(const nested_search *search, const naula_dependency *owner, naula_refusal *refusal) {
    if (search->unread != NAULA_OK) {
        naula_refuse(refusal, search->unread_refusal.code, search->unread_refusal.fix,
                     "%s lists no %.*s that could be read, and one it lists could not be: %.300s", cli_dependency_label(owner),
                     (int)search->length, search->name, search->unread_refusal.detail);
        return search->unread;
    }
    naula_refuse(refusal, "nested-unknown", UNKNOWN_FIX, "%s lists no dependency %.*s at its commit; it lists %s",
                 cli_dependency_label(owner), (int)search->length, search->name,
                 search->listed == NULL ? "none" : search->listed);
    return NAULA_REFUSED;
}

/** The dependency `owner` lists under the first segment of `name`, and where it goes below `owner`. */
static naula_status find_one(cli_context *context, nested_files *files, const naula_dependency *owner, const char *checkout,
                             const char *name, const naula_dependency **found, char **place, naula_refusal *refusal) {
    nested_search search;
    memset(&search, 0, sizeof search);
    search.name = name;
    search.length = strcspn(name, "/");
    const naula_repo_file *file = NULL;
    naula_status status = file_of(context, files, owner, checkout, &file, refusal);
    if (status == NAULA_OK) {
        status = search_placed(&search, file, refusal);
    }
    if (status == NAULA_OK && search.found == NULL) {
        status = search_named(context, files, &search, file, checkout, refusal);
    }
    if (status == NAULA_OK && search.found == NULL) {
        status = refuse_not_found(&search, owner, refusal);
    }
    naula_memory_release(search.listed);
    if (status != NAULA_OK) {
        naula_memory_release(search.place);
        return status;
    }
    *found = search.found;
    *place = search.place;
    return NAULA_OK;
}

naula_status nested_find(cli_context *context, nested_files *files, const naula_dependency *dependency,
                         const char *checkout, const char *name, const naula_dependency **found, char **place,
                         naula_refusal *refusal) {
    char *below = NULL;
    const naula_dependency *owner = dependency;
    naula_status status = NAULA_OK;
    *found = NULL;
    *place = NULL;
    for (const char *segment = name; status == NAULA_OK && segment != NULL;) {
        char *next = NULL;
        char *owner_checkout = checkout == NULL || below == NULL ? NULL : cli_join(checkout, below);
        status = find_one(context, files, owner, below == NULL ? checkout : owner_checkout, segment, found, &next, refusal);
        naula_memory_release(owner_checkout);
        if (status == NAULA_OK && below != NULL) {
            char *longer = cli_join(below, next);
            naula_memory_release(next);
            next = longer;
            status = longer == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
        naula_memory_release(below);
        below = next;
        owner = *found;
        segment = strchr(segment, '/');
        segment = segment == NULL ? NULL : segment + 1;
    }
    if (status != NAULA_OK) {
        naula_memory_release(below);
        *found = NULL;
        return status;
    }
    *place = below;
    return NAULA_OK;
}
