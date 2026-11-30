#include <string.h>

#include "naula/provider.h"
#include "resolve_internal.h"

#define GIT_READER_FIX "resolve it with the naula command line, which reads history with git"

static const naula_provider *provider_for(naula_session *session, const naula_place *home, naula_refusal *refusal) {
    if (home->kind != NAULA_HOME_PROVIDER) {
        naula_refuse(refusal, "unverifiable", GIT_READER_FIX,
                     "the installer reads history only through a provider, and a %s home has none",
                     home->kind == NAULA_HOME_WEB ? "web" : "url");
        return NULL;
    }
    return naula_providers_find(session->providers, home->provider, refusal);
}

static const char *token_for(naula_session *session, const naula_place *home) {
    return naula_session_token(session, home->provider, home->host);
}

static naula_status provider_contains(void *context, const naula_place *home, const char *ref, const char *commit,
                                      int *contained, naula_refusal *refusal) {
    naula_session *session = context;
    *contained = 0;
    const naula_provider *provider = provider_for(session, home, refusal);
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    return provider->contains(provider->context, home->host, home->number, ref, commit, token_for(session, home),
                              contained, refusal);
}

static naula_status provider_commit(void *context, const naula_place *home, const char *ref, naula_commit *commit,
                                    naula_refusal *refusal) {
    naula_session *session = context;
    const naula_provider *provider = provider_for(session, home, refusal);
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    return provider->commit(provider->context, home->host, home->number, ref, token_for(session, home), commit,
                            refusal);
}

static naula_status provider_read_file(void *context, const naula_place *home, const char *commit, const char *path,
                                       uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    naula_session *session = context;
    *bytes = NULL;
    *length = 0;
    const naula_provider *provider = provider_for(session, home, refusal);
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    return provider->read_file(provider->context, home->host, home->number, commit, path, token_for(session, home),
                               bytes, length, refusal);
}

void naula_history_over_providers(naula_session *session, naula_history *history) {
    memset(history, 0, sizeof *history);
    history->size = sizeof *history;
    history->context = session;
    history->contains = provider_contains;
    history->commit = provider_commit;
    history->read_file = provider_read_file;
}
