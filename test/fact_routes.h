#ifndef NAULA_TEST_FACT_ROUTES_H
#define NAULA_TEST_FACT_ROUTES_H

#include <stddef.h>

#include "http_fixture.h"

#define FACT_TOKEN "not-a-real-token"
#define PUBLIC_REPO "\"private\":false,\"visibility\":\"public\""

/** A made GitHub on loopback: the answers a test adds to it, and its server once it is started. */
typedef struct fact_routes {
    http_route routes[160];
    char *bodies[160];
    size_t count;
    http_fixture *server;
} fact_routes;

/** An answer to `path`, the body made from the format. A path given twice answers with the first. */
void fact_answer(fact_routes *world, const char *path, int status, const char *format, ...);

void fact_person(fact_routes *world, const char *name);

/** An organisation, answered as an account of either kind. */
void fact_organization(fact_routes *world, const char *name);

/** One repo of a listing, `more` its topics, stars and who may read it. */
const char *fact_repo(unsigned number, const char *account, const char *name, const char *topics, unsigned stars,
                      const char *who);

/** The one page of an account's repos. `kind` is `users` or `orgs`. */
void fact_repos(fact_routes *world, const char *kind, const char *account, const char *items);

const char *fact_release(unsigned number, const char *version, const char *published, const char *states,
                         unsigned downloads);

/** The releases of a repo that is still public when it is asked for once more. */
void fact_releases(fact_routes *world, unsigned number, const char *items);

/** A repo asked for by its number. */
void fact_repository(fact_routes *world, unsigned number, int status, const char *who);

/** Sends `headers`, each with its line end, with the answer added last. */
void fact_say(fact_routes *world, const char *headers);

/** Starts the server and points the provider for GitHub at it. */
void fact_start(fact_routes *world);

/** Stops the server and answers every request it got, released with naula_memory_release. The world is empty then. */
char *fact_stop(fact_routes *world);

size_t fact_requests(const char *log);

#endif
