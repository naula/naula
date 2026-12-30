#ifndef NAULA_CI_ENVIRONMENT_H
#define NAULA_CI_ENVIRONMENT_H

#include "ci_file.h"
#include "naula/status.h"

/**
 * What a command of a job sees, as naula_run takes it: nothing this process has but the variables that say where programs,
 * the home, temporary files and the language are, those Windows itself starts programs by, `CI=true`, and `additions` as
 * `NAME=value`, which come before all of them. So no token of a host reaches a command, whatever its name. Release with
 * ci_environment_release.
 */
naula_status ci_environment_build(const ci_texts *additions, ci_texts *environment);

void ci_environment_release(ci_texts *environment);

#endif
