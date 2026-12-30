#ifndef NAULA_CI_OUTPUT_H
#define NAULA_CI_OUTPUT_H

/**
 * An entry of a job's `writes`: a path in the repo, `/` between its names, where `*` stands for any characters a plain path
 * may hold in one name, a leading dot included, and never for a `/`.
 */
int ci_output_is_valid(const char *entry);

/** Whether `entry` stands for more than one path. */
int ci_output_has_star(const char *entry);

/**
 * Whether `path` is made of letters, digits, `.`, `_` and `-` alone, with no `..` and no name Windows keeps for itself. No
 * other path is ever written: one could be another file on a file system that folds characters or reads a `\\` or a `~1`.
 */
int ci_output_is_plain_path(const char *path);

/**
 * Whether `entry` could name a file that says what runs, or git's own, in any case of letters: a job that wrote one would
 * choose what the next run does. Those are naula's own files and what each built-in provider protects.
 */
int ci_output_reaches_protected(const char *entry);

/** Whether `entry` names `path`, a path in the repo as git writes it, which is never so for one that is not plain. */
int ci_output_names(const char *entry, const char *path);

#endif
