#ifndef NAULA_CI_HOST_FILES_H
#define NAULA_CI_HOST_FILES_H

#include "ci_file.h"
#include "ci_hosts.h"
#include "naula/status.h"

/**
 * Writes the files each of `hosts` needs to run the jobs of `file`. Before the first is written, refused are a host this
 * naula has no writer for (`ci-no-writer`), a job a writer refuses, and a file there that is named like a written one and
 * belongs to no job (`ci-file-left`), which the person removes.
 */
naula_status ci_host_files_write(const char *repository, const ci_file *file, const ci_hosts *hosts,
                                 naula_refusal *refusal);

/**
 * Refuses what ci_host_files_write would, and a file that is not what it would write (`ci-file-stale`), but for carriage
 * returns a checkout put before line feeds. Names the other files there, which it does not judge.
 */
naula_status ci_host_files_check(const char *repository, const ci_file *file, const ci_hosts *hosts,
                                 naula_refusal *refusal);

#endif
