#include "nested.h"

#include "address_pin.h"

#include <string.h>

#include "naula/memory.h"

static const char *const UNKNOWN_FIX = "name one the dependency lists, or leave it out of nested";

/**
 * One dependency's file at its pinned commit, kept so no name asks again. The commit fixes what a file says, so `key` is
 * the id and commit; a home that could not answer is kept under the places it was asked at too, and speaks for no others.
 */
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
    naula_status status = naula_repo_file_parse_past(bytes, length, file, &parsed);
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

/** The file from a home custody admits by its number, for a commit no address of the dependency serves. */
static naula_status read_by_number(cli_context *context, const naula_dependency *dependency, uint8_t **bytes,
                                   size_t *length, naula_refusal *refusal) {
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
    if (status == NAULA_OK) {
        status = cli_history_file_at(context->history, serving->clone_url, dependency->commit, bytes, length, refusal);
    }
    naula_resolution_release(&resolution);
    return status;
}

/**
 * The file as the pinned commit holds it, from the fetched history of one of the dependency's addresses.
 *
 * @implNote Never through the host's own file API: this file chooses what is cloned next, and only git's objects tie its
 * bytes to the commit the consumer pinned.
 */
static naula_status read_from_home(cli_context *context, const naula_dependency *dependency, naula_repo_file *file,
                                   naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    char *url = NULL;
    naula_status status = address_pin_find(context, dependency, &url, refusal);
    if (status == NAULA_OK) {
        status = cli_history_file_at(context->history, url, dependency->commit, &bytes, &length, refusal);
    } else if (address_pin_asks_number(dependency, refusal)) {
        *refusal = cli_fresh_refusal();
        status = read_by_number(context, dependency, &bytes, &length, refusal);
    }
    if (status == NAULA_OK) {
        status = parse(bytes, length, dependency, file, refusal);
    }
    naula_memory_release(bytes);
    naula_memory_release(url);
    return status;
}

static naula_status refuse_url(const naula_dependency *dependency, naula_refusal *refusal) {
    naula_refuse(refusal, "nested-unread", "name the dependency by its id and at, or leave nested out",
                 "%s is named by url, so naula cannot tell what its own dependencies are", cli_dependency_label(dependency));
    return NAULA_REFUSED;
}

static nested_file *recall(const nested_files *files, const char *key) {
    for (size_t index = 0; index < files->count; index++) {
        if (strcmp(files->items[index]->key, key) == 0) {
            return files->items[index];
        }
    }
    return NULL;
}

/** Keeps a new file under `key`, which it takes over; NULL when memory ran out. */
static nested_file *keep(nested_files *files, char *key) {
    nested_file **grown = naula_memory_reallocate(files->items, (files->count + 1) * sizeof *grown);
    files->items = grown == NULL ? files->items : grown;
    nested_file *kept = grown == NULL || key == NULL ? NULL : naula_memory_allocate(sizeof *kept);
    if (kept == NULL) {
        naula_memory_release(key);
        return NULL;
    }
    memset(kept, 0, sizeof *kept);
    kept->key = key;
    kept->refusal = cli_fresh_refusal();
    files->items[files->count++] = kept;
    return kept;
}

static naula_status answer(const nested_file *kept, const naula_repo_file **file, naula_refusal *refusal) {
    if (kept == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *file = &kept->file;
    if (kept->status != NAULA_OK) {
        *refusal = kept->refusal;
    }
    return kept->status;
}

static char *commit_key(const naula_dependency *dependency) {
    return cli_format("%s@%s", cli_dependency_label(dependency), dependency->commit);
}

static char *places_key(const naula_dependency *dependency) {
    char *key = commit_key(dependency);
    for (size_t index = 0; key != NULL && index < dependency->reference.at_count; index++) {
        char *place = naula_place_text(&dependency->reference.at[index]);
        const char *address = dependency->reference.at[index].url;
        char *longer = place == NULL ? NULL : cli_format("%s %s %s", key, place, address == NULL ? "" : address);
        naula_memory_release(place);
        naula_memory_release(key);
        key = longer;
    }
    return key;
}

/**
 * The file of `dependency` where it was read already or stands in the checkout at `checkout`, which may be NULL;
 * NAULA_NOT_FOUND where only a home could say.
 */
static naula_status file_at_hand(nested_files *files, const naula_dependency *dependency, const char *checkout,
                                 const naula_repo_file **file, naula_refusal *refusal) {
    char *key = commit_key(dependency);
    nested_file *kept = key == NULL ? NULL : recall(files, key);
    if (key == NULL || kept != NULL) {
        naula_memory_release(key);
        return answer(kept, file, refusal);
    }
    int found = 0;
    naula_repo_file read;
    naula_refusal why = cli_fresh_refusal();
    memset(&read, 0, sizeof read);
    naula_status status = read_on_disk(checkout, dependency, &found, &read, &why);
    if (!found) {
        naula_memory_release(key);
        return status == NAULA_OK ? NAULA_NOT_FOUND : status;
    }
    kept = keep(files, key);
    if (kept == NULL) {
        naula_repo_file_release(&read);
        return NAULA_OUT_OF_MEMORY;
    }
    kept->file = read;
    kept->status = status;
    kept->refusal = why;
    return answer(kept, file, refusal);
}

/** The file of `dependency`, from what is at hand or else from a home. */
static naula_status file_of(cli_context *context, nested_files *files, const naula_dependency *dependency,
                            const char *checkout, const naula_repo_file **file, naula_refusal *refusal) {
    if (dependency->reference.id == NULL) {
        return refuse_url(dependency, refusal);
    }
    naula_status status = file_at_hand(files, dependency, checkout, file, refusal);
    if (status != NAULA_NOT_FOUND) {
        return status;
    }
    char *key = places_key(dependency);
    nested_file *kept = key == NULL ? NULL : recall(files, key);
    if (key == NULL || kept != NULL) {
        naula_memory_release(key);
        return answer(kept, file, refusal);
    }
    kept = keep(files, key);
    if (kept == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    kept->status = read_from_home(context, dependency, &kept->file, &kept->refusal);
    if (kept->status == NAULA_OK) {
        char *shared = commit_key(dependency);
        if (shared == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        naula_memory_release(kept->key);
        kept->key = shared;
    }
    return answer(kept, file, refusal);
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

/** Looks for the name among the entries without a path in the folder it would stand in, so what is there needs no home. */
static naula_status search_on_disk(nested_files *files, nested_search *search, const naula_repo_file *file,
                                   const char *checkout, naula_refusal *refusal) {
    char *place = cli_format("siblings/%.*s", (int)search->length, search->name);
    char *beside = place == NULL || checkout == NULL ? NULL : cli_join(checkout, place);
    naula_status status = place == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && beside != NULL && index < file->dependency_count; index++) {
        const naula_dependency *entry = &file->dependencies[index];
        const naula_repo_file *own = NULL;
        naula_refusal ignored = cli_fresh_refusal();
        if (entry->path != NULL || entry->reference.id == NULL) {
            continue;
        }
        naula_status read = file_at_hand(files, entry, beside, &own, &ignored);
        if (read == NAULA_OUT_OF_MEMORY) {
            status = read;
        } else if (read == NAULA_OK && strcmp(naula_repo_file_import_name(own), last_segment(place)) == 0) {
            status = weigh(search, entry, place, refusal);
        }
    }
    naula_memory_release(beside);
    naula_memory_release(place);
    return status;
}

/** An entry without a path goes by its own import name; one that cannot be read matters only if no other is meant. */
static naula_status search_named(cli_context *context, nested_files *files, nested_search *search,
                                 const naula_repo_file *file, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->dependency_count; index++) {
        const naula_dependency *entry = &file->dependencies[index];
        const naula_repo_file *own = NULL;
        naula_refusal unread = cli_fresh_refusal();
        if (entry->path != NULL) {
            continue;
        }
        naula_status read = file_of(context, files, entry, NULL, &own, &unread);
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
        status = search_on_disk(files, &search, file, checkout, refusal);
    }
    if (status == NAULA_OK && search.found == NULL) {
        status = search_named(context, files, &search, file, refusal);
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

char *nested_name_of(const char *path) {
    static const char siblings[] = "/siblings/";
    const char *first = strstr(path, siblings);
    char *name = first == NULL ? NULL : naula_memory_duplicate_text(first + sizeof siblings - 1);
    for (char *each = name == NULL ? NULL : strstr(name, siblings); each != NULL; each = strstr(each, siblings)) {
        memmove(each + 1, each + sizeof siblings - 1, strlen(each + sizeof siblings - 1) + 1);
    }
    return name;
}

naula_status nested_import_name(cli_context *context, nested_files *files, const naula_dependency *dependency, char **name,
                                naula_refusal *refusal) {
    const naula_repo_file *file = NULL;
    naula_status status = file_of(context, files, dependency, NULL, &file, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    *name = naula_memory_duplicate_text(naula_repo_file_import_name(file));
    return *name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}
