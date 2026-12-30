#ifndef NAULA_IGNORE_RULES_H
#define NAULA_IGNORE_RULES_H

#include <stddef.h>
#include <stdint.h>

#include "ignore_pattern.h"
#include "naula/status.h"

typedef struct ignore_rule {
    ignore_pattern pattern;
    /** What git before 2.54 reads in the text where that is something else, `count` 0 where it is not. */
    ignore_pattern older;
    /** Written with a `!`: what it stands for is not ignored. */
    int is_kept;
    int is_for_folders;
    /** Without a `/` before its end, so it is held against the last name of a path alone. */
    int is_for_names;
} ignore_rule;

/** The rules of one file, for what lies in `folder`, `/` at its end, or "" for the top. */
typedef struct ignore_list {
    char *folder;
    ignore_rule *rules;
    size_t count;
    /** The list to ask where this one says nothing. */
    size_t outer;
} ignore_list;

/**
 * What git's ignore files say, held apart from the files: naula judges with them after a job that may have changed the files.
 * A list is named by its place, IGNORE_NO_LIST for none.
 */
typedef struct ignore_rules {
    ignore_list *lists;
    size_t count;
    size_t capacity;
    int ignores_case;
    uint8_t *states;
    size_t state_capacity;
} ignore_rules;

#define IGNORE_NO_LIST ((size_t)-1)

/** Adds the rules in the `length` bytes of `text` for `folder`, asked before the list `outer`, and names them in `added`. */
naula_status ignore_rules_add(ignore_rules *rules, const char *folder, const char *text, size_t length, size_t outer,
                              size_t *added);

/** The list of `folder` itself, else `outer`, the one of the folder around it. */
size_t ignore_rules_list_of(const ignore_rules *rules, const char *folder, size_t outer);

/**
 * Whether git ignores `path`, asked from the list of the folder it lies in, which is not ignored itself. Where one git reads
 * a rule otherwise than another, the file is ignored only if both do.
 */
int ignore_rules_ignore(const ignore_rules *rules, size_t list, const char *path, int is_folder);

void ignore_rules_release(ignore_rules *rules);

#endif
