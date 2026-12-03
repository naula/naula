#ifndef NAULA_ORG_INTERNAL_H
#define NAULA_ORG_INTERNAL_H

#include "naula/org.h"

/** The deepest chain naula_org_member_of checks a placement through. */
#define ORG_CHAIN_DEPTH 16

/** Whether two provider homes name one provider on one host, the host compared ignoring ASCII case. */
int org_same_provider_and_host(const naula_home *left, const naula_home *right);

/** Whether `org` is one of `parent`'s own `suborgs` entries, so the parent's file declares it. */
int org_is_entry_of(const naula_org_declaration *parent, const naula_org_declaration *org);

#endif
