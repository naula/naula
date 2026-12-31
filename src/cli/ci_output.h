#ifndef NAULA_CI_OUTPUT_H
#define NAULA_CI_OUTPUT_H

/**
 * An entry of a job's `writes`: a path in the repo, `/` between its names, where `*` stands for any characters of one
 * name, a leading dot included, and never for a `/`.
 */
int ci_output_is_valid(const char *entry);

/** Whether `entry` stands for more than one path. */
int ci_output_has_star(const char *entry);

/**
 * Whether `entry` could name a file that says what runs, or git's own, in any case of letters: a job that wrote one would
 * choose what the next run does.
 */
int ci_output_reaches_protected(const char *entry);

/** Whether `entry` names `path`, a path in the repo as git writes it. */
int ci_output_names(const char *entry, const char *path);

#endif
