#ifndef NAULA_REPOSITORY_INTERNAL_H
#define NAULA_REPOSITORY_INTERNAL_H

#include "naula/provider.h"

/** An empty repository of naula's own size, every fact unread. */
naula_repository naula_repository_fresh(void);

int naula_repository_covers_first_shape(const naula_repository *repository);

/** Whether `repository` is as long as its facts need, which one of a caller or a provider built before them is not. */
int naula_repository_covers_facts(const naula_repository *repository);

/** The facts neither stated nor absent. */
uint32_t naula_repository_unread(const naula_repository *repository);

/** Copies `from` into `to`, whose `size` the caller set and nothing else, as far as both reach. */
naula_status naula_repository_copy(const naula_repository *from, naula_repository *to);

/** Gives `to` each fact of `facts` as `from` has it, unread included. Where memory runs out that fact is unread. */
naula_status naula_repository_take_facts(naula_repository *to, const naula_repository *from, uint32_t facts);

/** States a description or a language. NULL and the empty text Gitea writes for none both say there is none. */
naula_status naula_repository_state_text(naula_repository *repository, naula_repository_fact fact, const char *text);

naula_status naula_repository_state_topics(naula_repository *repository, char *const *topics, size_t count);

void naula_repository_state_fork(naula_repository *repository, int is_fork);

/** States who may read the repo, where the caller's struct reaches that far. */
void naula_repository_state_visibility(naula_repository *repository, naula_visibility visibility);

/**
 * Rewrites a list a provider answered in naula's own size, each element moved, where the provider was built with another.
 * A list whose elements do not all state one usable size is refused and dropped.
 */
naula_status naula_repository_list_fit(naula_repository **list, size_t *count, naula_refusal *refusal);

#endif
