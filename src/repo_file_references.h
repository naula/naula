#ifndef NAULA_REPO_FILE_REFERENCES_H
#define NAULA_REPO_FILE_REFERENCES_H

#include "naula/repo_file.h"

#define REPO_FILE_PLACE_NAME_SIZE 200

/** Called with where the reference stands, as `dependencies[0]` or `org.parent`. Anything but NAULA_OK ends the walk. */
typedef naula_status (*repo_file_reference_visitor)(void *context, const char *member, naula_reference *reference);

/** A place of `at` as one line of JSON, `{ "url": ..., "number": ... }`. NULL when memory ran out. */
char *repo_file_place_line(const naula_place *place);

/** Where the first place without an address stands, as `dependencies[0].at[1]`; 0 where every place has one. */
int repo_file_find_no_address(const naula_repo_file *file, char *place, size_t capacity);

/** Visits every reference the file holds, those of each sub-org too; answers what ended the walk. */
naula_status repo_file_each_reference(const naula_repo_file *file, repo_file_reference_visitor visit, void *context);

#endif
