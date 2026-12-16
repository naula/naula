#ifndef NAULA_NESTED_H
#define NAULA_NESTED_H

#include <stddef.h>

#include "cli.h"

typedef struct nested_file nested_file;

/** The files read in a run to find nested dependencies, each once. Start it zeroed; what is found points into it. */
typedef struct nested_files {
    nested_file **items;
    size_t count;
} nested_files;

void nested_files_release(nested_files *files);

/**
 * The entry `name`, as a `nested` list writes it, stands for: the dependency of that folder which `dependency`'s own
 * repo.json lists at its pinned commit, and for each further segment one that one lists. `*place` is where it goes below
 * `dependency`, released with naula_memory_release. `checkout` is the folder `dependency` may be checked out in already,
 * which is then read in place of a home; NULL for none. An entry that states a `path` is meant before one that does not.
 * Refused `nested-unknown` for a name not listed and `nested-ambiguous` for one that two of a kind share; NAULA_UNREACHABLE
 * or NAULA_TIMED_OUT when no home answered.
 */
naula_status nested_find(cli_context *context, nested_files *files, const naula_dependency *dependency,
                         const char *checkout, const char *name, const naula_dependency **found, char **place,
                         naula_refusal *refusal);

/** Whether the entry is checked out below another dependency's own siblings, so it copies what that one's file says. */
int nested_is_copied(const naula_dependency *dependency);

/** The name `nested` gives the copied entry at `path`: every folder below the dependency it lies in. NULL without memory. */
char *nested_name_of(const char *path);

/** The import name of `dependency`, as its file at the pinned commit gives it, released with naula_memory_release. */
naula_status nested_import_name(cli_context *context, nested_files *files, const naula_dependency *dependency, char **name,
                                naula_refusal *refusal);

#endif
