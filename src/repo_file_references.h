#ifndef NAULA_REPO_FILE_REFERENCES_H
#define NAULA_REPO_FILE_REFERENCES_H

#include "naula/repo_file.h"

/** Called with where the reference stands, as `dependencies[0]` or `org.parent`. Anything but NAULA_OK ends the walk. */
typedef naula_status (*repo_file_reference_visitor)(void *context, const char *member, naula_reference *reference);

/** Visits every reference the file holds, those of each sub-org too; answers what ended the walk. */
naula_status repo_file_each_reference(const naula_repo_file *file, repo_file_reference_visitor visit, void *context);

#endif
