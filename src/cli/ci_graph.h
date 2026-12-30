#ifndef NAULA_CI_GRAPH_H
#define NAULA_CI_GRAPH_H

#include "ci_file.h"

/**
 * The jobs a repo runs, offline: ci.json, or ci.resolved.json where a job is a shared workflow. That one is refused with
 * `ci-resolved-missing` where it is not there and `ci-resolved-stale` where ci.json has changed since it was written; what
 * it says of the shared workflows is as true as the last ci_graph_check.
 */
naula_status ci_graph_read(const char *repository, ci_file *file, naula_refusal *refusal);

/** Reads ci.json and its shared workflows, and writes ci.resolved.json, or removes one no job needs. */
naula_status ci_graph_write(const char *repository, const ci_shared_reader *reader, naula_refusal *refusal);

/** Refuses a ci.resolved.json that is not what ci_graph_write would leave, line ends aside. */
naula_status ci_graph_check(const char *repository, const ci_shared_reader *reader, naula_refusal *refusal);

#endif
