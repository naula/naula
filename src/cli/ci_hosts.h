#ifndef NAULA_CI_HOSTS_H
#define NAULA_CI_HOSTS_H

#include <stddef.h>

#include "naula/status.h"

#define CI_HOST_LIMIT 16

/** The kinds of git host a repo has a home on, each once, by the provider's word as `github`. */
typedef struct ci_hosts {
    char *providers[CI_HOST_LIMIT];
    size_t count;
} ci_hosts;

/**
 * The hosts of the homes repo.json states, or of the remotes where it states none or is not there. A `web` home runs
 * nothing. Refused with `ci-no-host` where none is left.
 */
naula_status ci_hosts_find(const char *repository, ci_hosts *hosts, naula_refusal *refusal);

void ci_hosts_release(ci_hosts *hosts);

#endif
