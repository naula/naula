#ifndef NAULA_CLI_FACTS_H
#define NAULA_CLI_FACTS_H

/**
 * facts.json: what a host says to anyone of some accounts and their repos, for a program a job starts, which then needs no
 * login and no network. docs/facts.md says what stands in it and what one costs in requests.
 */

#include <stddef.h>
#include <stdio.h>

#include "naula/provider.h"

#define FACTS_FILE_NAME "facts.json"

/** Not stated by the host, where a fact is written as unread for want of it. */
#define FACTS_NOT_STATED "not_stated"

/** More than a number in JSON can say exactly. */
#define FACTS_TOO_LARGE "too_large"

/**
 * Where the facts are asked: `host` NULL for the provider's own, `token` NULL for none, which changes how much may be asked
 * and never what is written.
 */
typedef struct facts_host {
    const naula_provider *provider;
    const char *host;
    const char *token;
} facts_host;

/**
 * `accounts` in the order they are written. `memberships` adds the organisations each person among them shows to anyone.
 * `release_topic` asks for the releases of the repos with that topic, NULL for of none.
 */
typedef struct facts_request {
    const char *const *accounts;
    size_t account_count;
    int memberships;
    const char *release_topic;
} facts_request;

/**
 * Writes `folder`/facts.json, whole or not at all: the same bytes for the same facts on the same day, whatever order the host
 * gives them in. A fact that could not be read is written as unread and said on `notices` with its reason, which names only
 * what was asked for and what is public. An asked account that cannot be read refuses the whole, since the file has no place
 * for one without a kind and an address, and so does a spent request budget, `rate_limited`. A refusal says when an older
 * facts.json is still there.
 */
naula_status facts_write(const facts_host *host, const facts_request *request, const char *folder, FILE *notices,
                         naula_refusal *refusal);

#endif
