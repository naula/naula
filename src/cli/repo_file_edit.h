#ifndef NAULA_REPO_FILE_EDIT_H
#define NAULA_REPO_FILE_EDIT_H

#include <stddef.h>
#include <stdint.h>

#include "naula/repo_file.h"

/**
 * The bytes of a repo.json with the pins of `wanted` in them and no other byte changed: a commit that differs is replaced
 * where it stands, and a home `at` holds beyond those written follows the last one, spaced as they are. `wanted` is what
 * `bytes` parse to but for those two members. `*edited` is NUL-terminated past its length and released with
 * naula_memory_release. Refused `repo-file-unwritable` where the result would not say what `wanted` does.
 */
naula_status repo_file_move_pins(const uint8_t *bytes, size_t length, const naula_repo_file *wanted, char **edited,
                                 size_t *edited_length, naula_refusal *refusal);

#endif
