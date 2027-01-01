#ifndef NAULA_PROVIDER_MEMO_INTERNAL_H
#define NAULA_PROVIDER_MEMO_INTERNAL_H

#include "naula/provider.h"

/** Turns the registry's copy of a provider into one that remembers its answers; `owned` goes to naula_memo_release. */
naula_status naula_memo_wrap(naula_provider *entry, void **owned);
void naula_memo_release(void *owned);

/** Both take the `owned` of a wrapped provider, or NULL. */
void naula_memo_forget(void *owned);
void naula_memo_forget_passing(void *owned);

/** See naula_providers_keep_names, naula_providers_keeps_names and naula_providers_lacks_name. */
void naula_memo_keep_names(void *owned, const char *host, const char *account, const char *token,
                           const naula_repository *listed, size_t count);
int naula_memo_keeps_names(void *owned, const char *host, const char *account, const char *token);

int naula_memo_lacks_name(void *owned, const char *host, const char *account, const char *name, const char *token);
void naula_memo_forget_names(void *owned);

int naula_memo_is_spent(const void *owned, const char *host, naula_refusal *refusal);

#endif
