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

/**
 * Where the facts are asked: `host` NULL for the provider's own, `token` NULL for none, which changes how much may be asked
 * and never what is written. A provider of a registry that remembers (naula_providers_remember) is asked nothing more once
 * its budget is spent.
 */
typedef struct facts_host {
    const naula_provider *provider;
    const char *host;
    const char *token;
} facts_host;

/**
 * `accounts` in the order they are written. `memberships` adds the organisations each person among them shows to anyone,
 * but those of `left_out`, which are then in no list of memberships either. `release_topic` asks for the releases of the
 * repos with that topic, NULL for of none.
 */
typedef struct facts_request {
    const char *const *accounts;
    size_t account_count;
    const char *const *left_out;
    size_t left_out_count;
    int memberships;
    const char *release_topic;
} facts_request;

/**
 * The text of facts.json, the same for the same facts whatever order the host gives them in, released with
 * naula_memory_release. `day` is written as the day of asking, as 2026-01-31. A fact that could not be read is written as
 * unread and said on `notices` with its reason. An asked account that cannot be read refuses the whole, since the file has
 * no place for one without a kind and an address.
 */
naula_status facts_text(const facts_host *host, const facts_request *request, const char *day, FILE *notices,
                        char **text, naula_refusal *refusal);

/** Writes facts_text of today into `folder`/facts.json, whole or not at all, with the notices on the error output. */
naula_status facts_write(const facts_host *host, const facts_request *request, const char *folder,
                         naula_refusal *refusal);

#endif
