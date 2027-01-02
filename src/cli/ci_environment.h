#ifndef NAULA_CI_ENVIRONMENT_H
#define NAULA_CI_ENVIRONMENT_H

#include "ci_texts.h"
#include "naula/status.h"

/**
 * What a command of a job sees, as naula_run takes it: nothing this process has but the variables that say where programs,
 * the home, temporary files and the language are, those Windows itself starts programs by, where PowerShell keeps what it knows of modules, `CI=true`, `placed`, which the tools of
 * the job bring, and `additions`, both as `NAME=value`, each before all named ahead of it. So no token of a host reaches a command but the one
 * `placed` holds for a job with `login`. Release with
 * ci_texts_release whatever this answers.
 */
naula_status ci_environment_build(const ci_texts *placed, const ci_texts *additions, ci_texts *environment);

#endif
