#ifndef NAULA_PROVIDER_GITHUB_INTERNAL_H
#define NAULA_PROVIDER_GITHUB_INTERNAL_H

#include "forge_common.h"

const forge_flavor *naula_github_flavor(void);

/** Who may read the repo of an answer, UNKNOWN too for what is no repo. */
naula_visibility naula_github_visibility_of(const cJSON *repository);

/** One request to the API root the host names; method NULL is GET and body NULL sends none. */
naula_status naula_github_request(const char *host, const char *method, const char *route, const char *token,
                                  const cJSON *body, size_t capacity, forge_reply *reply, naula_refusal *refusal);

/** Looks the repository up by number: NAULA_OK while it is live, NAULA_NOT_FOUND once it is gone. */
naula_status naula_github_still_the_same_number(const char *host, uint64_t number, const char *token,
                                               naula_refusal *refusal);

/** A 404 on a file or a commit reads the same as a repository that is gone, so the repository decides which. */
naula_status naula_github_settle_missing(const char *host, uint64_t number, const char *token, const char *code,
                                         const char *what, const char *fix, naula_refusal *refusal);

naula_status naula_github_create(void *context, const char *host, const char *account, const char *name,
                                 const naula_metadata *metadata, const char *token, uint64_t *number,
                                 naula_refusal *refusal);
naula_status naula_github_rename(void *context, const char *host, uint64_t number, const char *name, const char *token,
                                 naula_refusal *refusal);
naula_status naula_github_transfer(void *context, const char *host, uint64_t number, const char *account,
                                   const char *token, naula_refusal *refusal);
naula_status naula_github_archive(void *context, const char *host, uint64_t number, const char *token,
                                  naula_refusal *refusal);
naula_status naula_github_read_metadata(void *context, const char *host, uint64_t number, const char *token,
                                        naula_metadata *out, naula_refusal *refusal);
naula_status naula_github_write_metadata(void *context, const char *host, uint64_t number,
                                         const naula_metadata *wanted, const char *token, uint32_t *applied,
                                         naula_refusal *refusal);

/**
 * Whose a token is and what it says it may do: `own`, whether the account asked about is its own user; and, where it
 * `states_scopes`, as a classic and an OAuth token do and a fine-grained one does not, whether they let it see private
 * repositories and the person's organisation memberships.
 */
typedef struct github_person {
    int own;
    int states_scopes;
    int sees_private;
    int sees_memberships;
} github_person;

/** Whether the token is an app's installation token, a CI job's included, which belongs to no person. */
int naula_github_is_app_token(const char *token);

/** Asks `/user`; `account` may be NULL. Any answer but a user fails it, since a 403 there may be a rate limit's. */
naula_status naula_github_read_person(const char *host, const char *account, const char *token,
                                      github_person *person, naula_refusal *refusal);
naula_status naula_github_listing_may_hide(void *context, const char *host, const char *token, int *may_hide,
                                           naula_refusal *refusal);

naula_status naula_github_account_role(void *context, const char *host, const char *account, const char *token,
                                      uint32_t *role, naula_refusal *refusal);
naula_status naula_github_create_account(void *context, const char *host, const char *account, const char *token,
                                         naula_refusal *refusal);
naula_status naula_github_rename_account(void *context, const char *host, const char *account, const char *name,
                                         const char *token, naula_refusal *refusal);

naula_status naula_github_read_checks(void *context, const char *host, uint64_t number, const char *commit,
                                      const char *token, naula_check **out, size_t *count, naula_refusal *refusal);
/** A list the host answers page by page: `route` ends where its page goes, a refusal calls it "the `what` of `owner`". */
typedef struct github_list {
    const char *host;
    const char *route;
    const char *token;
    const char *what;
    const char *owner;
    size_t page_capacity;
} github_list;

typedef naula_status (*github_take_item)(const cJSON *item, void *into, naula_refusal *refusal);

/**
 * Hands every item of the list to `take`, each told apart by its `id`. Pages are counted by place, so an item added or gone
 * while they are read can move another past the reader without a word: every full page but the last is read again, and a list
 * that changed is refused `listing_changed`. What `take` was given of a refused list is not to be used.
 */
naula_status naula_github_read_list(const github_list *list, github_take_item take, void *into,
                                    naula_refusal *refusal);

naula_status naula_github_public_account(void *context, const char *host, const char *account,
                                         naula_account_kind kind, const char *token, naula_public_account *out,
                                         naula_refusal *refusal);
naula_status naula_github_public_memberships(void *context, const char *host, const char *person, const char *token,
                                             char ***names, size_t *count, naula_refusal *refusal);
naula_status naula_github_public_repositories(void *context, const char *host, const char *account,
                                              naula_account_kind kind, const char *token,
                                              naula_public_repository **out, size_t *count, naula_refusal *refusal);
naula_status naula_github_public_releases(void *context, const char *host, uint64_t number, const char *token,
                                          naula_public_releases *out, naula_refusal *refusal);
naula_status naula_github_mark_commit(void *context, const char *host, uint64_t number, const char *commit,
                                      const char *check, const char *token, naula_refusal *refusal);

naula_status naula_github_rerun(void *context, const char *host, uint64_t number, uint64_t check, const char *token,
                                naula_refusal *refusal);

naula_status naula_github_ci_files(const naula_ci_graph *graph, naula_ci_file **out, size_t *count,
                                   naula_refusal *refusal);
extern const char naula_github_ci_made[];
extern const char *const naula_github_ci_protected[];

#endif
