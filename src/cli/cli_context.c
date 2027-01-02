#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <errno.h>
#include <sys/stat.h>
#endif

#include "address_pin.h"
#include "check_internal.h"
#include "cli.h"
#include "disk.h"
#include "naula/home.h"
#include "naula/memory.h"

/** The cache place: `NAULA_CACHE`, else the system's per-user cache folder with `naula` below it. */
char *cli_cache_directory(void) {
    char *named = cli_environment("NAULA_CACHE");
    if (named != NULL) {
        char *absolute = cli_absolute_path(named);
        naula_memory_release(named);
        return absolute;
    }
#if defined(_WIN32)
    char *base = cli_environment("LOCALAPPDATA");
    char *folder = base == NULL ? NULL : cli_join(base, "naula/cache");
#else
    char *base = cli_environment("XDG_CACHE_HOME");
    char *folder = base == NULL ? NULL : cli_join(base, "naula");
    if (base == NULL) {
        base = cli_environment("HOME");
        folder = base == NULL ? NULL : cli_join(base, ".cache/naula");
    }
#endif
    naula_memory_release(base);
    return folder;
}

static int is_absolute_path(const char *path) {
#if defined(_WIN32)
    int drive = ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':' &&
                (path[2] == '/' || path[2] == '\\');
    return drive || ((path[0] == '/' || path[0] == '\\') && (path[1] == '/' || path[1] == '\\'));
#else
    return path[0] == '/';
#endif
}

/** An environment variable naming a folder, taken only when it is absolute, as spisor's places take theirs. */
static char *absolute_environment(const char *name) {
    char *value = cli_environment(name);
    if (value != NULL && !is_absolute_path(value)) {
        naula_memory_release(value);
        return NULL;
    }
    return value;
}

char *cli_secrets_place(void) {
    char *named = absolute_environment("NAULA_SECRETS");
    if (named != NULL) {
        char *absolute = cli_absolute_path(named);
        naula_memory_release(named);
        return absolute;
    }
#if defined(_WIN32)
    char *base = absolute_environment("LOCALAPPDATA");
    char *folder = base == NULL ? NULL : cli_join(base, "naula");
#elif defined(__APPLE__)
    char *base = absolute_environment("HOME");
    char *folder = base == NULL ? NULL : cli_join(base, "Library/Application Support/naula");
#else
    char *base = absolute_environment("XDG_STATE_HOME");
    char *folder = base == NULL ? NULL : cli_join(base, "naula");
    if (base == NULL) {
        base = absolute_environment("HOME");
        folder = base == NULL ? NULL : cli_join(base, ".local/state/naula");
    }
#endif
    naula_memory_release(base);
    return folder;
}

static naula_status refuse_unsafe(const char *path, const char *why, naula_refusal *refusal) {
    naula_refuse(refusal, "secrets-place-unsafe", "make the folder readable by you alone (chmod 700), or name another "
                                                  "with NAULA_SECRETS",
                 "the secrets place %s %s", path, why);
    return NAULA_REFUSED;
}

/**
 * The secrets place as runtime's places makes it: on POSIX a folder of mode 0700, one already there refused while
 * anyone but its owner may read it; on Windows the ACL its parent passes on, which under %LOCALAPPDATA% admits only
 * the user (with SYSTEM and administrators), and a folder NAULA_SECRETS names keeps the ACL its owner chose.
 */
static naula_status make_private_folder(const char *path, naula_refusal *refusal) {
#if defined(_WIN32)
    return cli_make_folders(path, refusal);
#else
    struct stat facts;
    if (lstat(path, &facts) != 0) {
        char *parent = naula_memory_duplicate_text(path);
        char *slash = parent == NULL ? NULL : strrchr(parent, '/');
        if (parent == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        naula_status status = NAULA_OK;
        if (slash != NULL && slash != parent) {
            *slash = 0;
            status = cli_make_folders(parent, refusal);
        }
        naula_memory_release(parent);
        if (status != NAULA_OK) {
            return status;
        }
        if (mkdir(path, 0700) != 0 && errno != EEXIST) {
            return refuse_unsafe(path, "cannot be made", refusal);
        }
        if (lstat(path, &facts) != 0) {
            return refuse_unsafe(path, "cannot be read", refusal);
        }
    }
    if (!S_ISDIR(facts.st_mode)) {
        return refuse_unsafe(path, "is not a folder", refusal);
    }
    if ((facts.st_mode & 0077) != 0) {
        return refuse_unsafe(path, "may be read or written by others than its owner", refusal);
    }
    return NAULA_OK;
#endif
}

naula_status cli_open_secrets_place(char **secrets, naula_refusal *refusal) {
    *secrets = NULL;
    char *named = cli_environment("NAULA_SECRETS");
    int relative = named != NULL && !is_absolute_path(named);
    naula_memory_release(named);
    if (relative) {
        naula_refuse(refusal, "secrets-place-invalid", "set NAULA_SECRETS to an absolute path, or unset it",
                     "NAULA_SECRETS names a relative path, which would move with the working folder");
        return NAULA_REFUSED;
    }
    *secrets = cli_secrets_place();
    if (*secrets == NULL) {
        naula_refuse(refusal, "no-secrets-place", "set NAULA_SECRETS to a private folder for naula's org state",
                     "no secrets place could be found for this user");
        return NAULA_REFUSED;
    }
    return make_private_folder(*secrets, refusal);
}

naula_status cli_root_key(const char *root, char **key, naula_refusal *refusal) {
    unsigned long error = 0;
    naula_status status = disk_real_folder(root, key, &error);
    if (status == NAULA_NOT_FOUND) {
        *key = naula_memory_duplicate_text(root);
        status = *key == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else if (status == NAULA_REFUSED) {
        naula_refuse(refusal, "root-unreadable", "make the root a folder naula can read",
                     "the root %s cannot be resolved to its real folder", root);
    }
#if defined(_WIN32)
    for (char *cursor = status == NAULA_OK ? *key : NULL; cursor != NULL && *cursor != 0; cursor++) {
        if (*cursor == 92) {
            *cursor = '/';
        } else if (*cursor >= 'A' && *cursor <= 'Z') {
            *cursor = (char)(*cursor + 32);
        }
    }
#endif
    return status;
}

/** Takes `question` over and keeps it once, however often the run meets it. */
static void ask(cli_context *context, char *question) {
    for (size_t index = 0; question != NULL && index < context->question_count; index++) {
        if (strcmp(context->questions[index], question) == 0) {
            naula_memory_release(question);
            return;
        }
    }
    if (question != NULL && context->question_count < CLI_LIST_LIMIT) {
        context->questions[context->question_count++] = question;
    } else {
        naula_memory_release(question);
    }
}

static const char *session_token(void *opaque, const char *provider, const char *host) {
    cli_context *context = opaque;
    return cli_credentials_token(context->credentials, provider, host);
}

/** A rewrite is followed only in a run given the new true tip with --accept-rewrite; any other run names it. */
static int accept_rewrite(void *opaque, const char *id, const char *was, const char *becomes) {
    cli_context *context = opaque;
    for (size_t index = 0; index < context->arguments->accept_rewrite_count; index++) {
        if (strcmp(context->arguments->accept_rewrite[index], becomes) == 0) {
            return 1;
        }
    }
    ask(context, cli_format("history-rewritten: no admitted home of %s holds its true tip %s any more, and they all "
                            "serve %s; once you know the rewrite is genuine, run again with --accept-rewrite %s",
                            id, was, becomes, becomes));
    return 0;
}

/**
 * Never remembers a refusal and never asks a person: each run names the disputed number and the record's number it
 * disagrees with, and only a run given that number with --accept-number takes it.
 */
static int accept_number(void *opaque, const char *id, const naula_home *account, uint64_t was, uint64_t becomes) {
    cli_context *context = opaque;
    for (size_t index = 0; index < context->arguments->accept_number_count; index++) {
        if (context->arguments->accept_number[index] == becomes) {
            return 1;
        }
    }
    ask(context, cli_format("number-disputed: an earlier record of %s holds %s account %s as repository %llu, and "
                            "the host now answers %llu; it may be a re-registered account, so check on the host, then "
                            "run again with --accept-number %llu",
                            id, account->provider == NULL ? "a" : account->provider,
                            account->account == NULL ? "(unnamed)" : account->account, (unsigned long long)was,
                            (unsigned long long)becomes, (unsigned long long)becomes));
    return 0;
}

void cli_print_questions(const cli_context *context) {
    for (size_t index = 0; index < context->question_count; index++) {
        fputs("naula: ", stderr);
        cli_print_plain_lines(stderr, context->questions[index]);
        fputc('\n', stderr);
    }
}

naula_status cli_providers_open(naula_providers **providers, naula_refusal *refusal) {
    naula_status status = naula_providers_open(providers);
#if defined(NAULA_TEST_HOOKS)
    if (status == NAULA_OK) {
        status = cli_test_forge_register(*providers, refusal);
    }
#else
    (void)refusal;
#endif
    return status;
}

static const char *const rehearsed_folders[] = {"identities", "homes"};

static naula_status copy_files(const char *from, const char *to, naula_refusal *refusal) {
    if (!cli_is_folder(from)) {
        return NAULA_OK;
    }
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    naula_status status = disk_names(from, &names, &count, &error);
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        char *path = cli_join(from, names[index]);
        disk_kind kind = DISK_MISSING;
        status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(path, &kind, &error);
        uint8_t *bytes = NULL;
        size_t length = 0;
        if (status == NAULA_OK && kind == DISK_FILE) {
            status = disk_file_read(path, &bytes, &length, &error);
        }
        if (status == NAULA_OK && kind == DISK_FILE) {
            status = disk_file_replace(to, names[index], bytes, length, DISK_FOR_NAULA_FILE, &error);
        }
        naula_memory_release(bytes);
        naula_memory_release(path);
    }
    disk_names_release(names, count);
    if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
        naula_refuse(refusal, "rehearsal-cache", "check the cache folder can be read and written",
                     "the cache could not be copied for the dry run from %s", from);
        status = NAULA_REFUSED;
    }
    return status;
}

#define REHEARSAL_NAME_SIZE 96
#define REHEARSAL_ATTEMPTS 1000

/** `<process>-<UTC stamp>`, with `-<attempt>` behind it from the second on. */
static void name_rehearsal(char name[REHEARSAL_NAME_SIZE], unsigned long process, const char *stamp, unsigned long attempt) {
    snprintf(name, REHEARSAL_NAME_SIZE, attempt == 0 ? "%lu-%s" : "%lu-%s-%lu", process, stamp, attempt);
}

/** Copies the `yyyymmddThhmmssZ` at `text`; 0 where none is there. */
static int read_stamp(const char *text, char stamp[17]) {
    static const char form[] = "00000000T000000Z";
    for (size_t index = 0; index < sizeof form - 1; index++) {
        int is_digit = text[index] >= '0' && text[index] <= '9';
        if (form[index] == '0' ? !is_digit : text[index] != form[index]) {
            return 0;
        }
        stamp[index] = text[index];
    }
    stamp[sizeof form - 1] = '\0';
    return 1;
}

/** The process a scratch folder belongs to; 0 for a name that is not, letter for letter, one name_rehearsal gives. */
static unsigned long owner_of(const char *name) {
    char stamp[17];
    char given[REHEARSAL_NAME_SIZE];
    char *end = NULL;
    unsigned long process = strtoul(name, &end, 10);
    if (end == name || *end != '-' || !read_stamp(end + 1, stamp)) {
        return 0;
    }
    const char *rest = end + sizeof stamp;
    unsigned long attempt = *rest == '-' ? strtoul(rest + 1, NULL, 10) : 0;
    name_rehearsal(given, process, stamp, attempt);
    return attempt < REHEARSAL_ATTEMPTS && strcmp(given, name) == 0 ? process : 0;
}

/**
 * Removes every scratch folder whose process is gone, a crashed dry run's included, and nothing of another name. It
 * assumes a cache used from one machine and one process id namespace; a cache shared across them could lose a live
 * run's folder to another machine's sweep.
 */
static void sweep_rehearsals(const char *rehearsals) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (!cli_is_folder(rehearsals) || disk_names(rehearsals, &names, &count, &error) != NAULA_OK) {
        return;
    }
    for (size_t index = 0; index < count; index++) {
        unsigned long owner = owner_of(names[index]);
        if (owner != 0 && !disk_process_is_alive(owner)) {
            disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
            disk_tree_remove(rehearsals, names[index], &reason, &error);
        }
    }
    disk_names_release(names, count);
}

/** A folder no other run has used: the process, the time and, while one of those names exists, a count. */
static char *fresh_rehearsal_folder(const char *rehearsals) {
    char stamp[17];
    disk_utc_stamp(stamp);
    for (unsigned long attempt = 0; attempt < REHEARSAL_ATTEMPTS; attempt++) {
        char name[REHEARSAL_NAME_SIZE];
        name_rehearsal(name, disk_process_id(), stamp, attempt);
        char *folder = cli_join(rehearsals, name);
        if (folder == NULL || !cli_is_folder(folder)) {
            return folder;
        }
        naula_memory_release(folder);
    }
    return NULL;
}

/**
 * A dry run resolves and reconciles against a copy of the identity cache and the home hints, so what the rehearsed
 * hosts answer is kept for the rest of the run, as a real run keeps what the hosts answer, and never reaches the
 * cache a later run reads. The fetched history is shared: it holds commits, which no rehearsed write changes.
 */
static naula_status open_rehearsal_cache(cli_context *context, naula_refusal *refusal) {
    char *rehearsals = cli_join(context->cache_directory, "rehearsals");
    if (rehearsals != NULL) {
        sweep_rehearsals(rehearsals);
        context->rehearsal_directory = fresh_rehearsal_folder(rehearsals);
    }
    naula_memory_release(rehearsals);
    naula_status status = context->rehearsal_directory == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < sizeof rehearsed_folders / sizeof rehearsed_folders[0];
         index++) {
        char *from = cli_join(context->cache_directory, rehearsed_folders[index]);
        char *to = cli_join(context->rehearsal_directory, rehearsed_folders[index]);
        status = from == NULL || to == NULL ? NAULA_OUT_OF_MEMORY : cli_make_folders(to, refusal);
        if (status == NAULA_OK) {
            status = copy_files(from, to, refusal);
        }
        naula_memory_release(from);
        naula_memory_release(to);
    }
    return status;
}

static void close_rehearsal_cache(cli_context *context) {
    if (context->rehearsal_directory == NULL) {
        return;
    }
    char *rehearsals = cli_join(context->cache_directory, "rehearsals");
    const char *below = rehearsals == NULL ? NULL : context->rehearsal_directory + strlen(rehearsals) + 1;
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    if (below != NULL) {
        disk_tree_remove(rehearsals, below, &reason, &error);
    }
    naula_memory_release(rehearsals);
    naula_memory_release(context->rehearsal_directory);
    context->rehearsal_directory = NULL;
}

/** The cache a run's identities and hints live in: a dry run's own copy, else the cache itself. */
const char *cli_identity_cache(const cli_context *context) {
    return context->rehearsal_directory != NULL ? context->rehearsal_directory : context->cache_directory;
}

naula_status cli_context_open(const cli_arguments *arguments, cli_context *context, naula_refusal *refusal) {
    memset(context, 0, sizeof *context);
    context->arguments = arguments;
    context->cache_directory = cli_cache_directory();
    if (context->cache_directory == NULL) {
        naula_refuse(refusal, "no-cache-folder", "set NAULA_CACHE to a folder naula may keep its cache in",
                     "no cache folder could be found for this user");
        return NAULA_REFUSED;
    }
    naula_status status = cli_make_folders(context->cache_directory, refusal);
    if (status == NAULA_OK) {
        status = cli_providers_open(&context->providers, refusal);
        if (status == NAULA_OK) {
            status = naula_providers_remember(context->providers);
        }
        if (status == NAULA_OK && arguments->dry_run) {
            status = naula_providers_rehearse(context->providers);
        }
        if (status == NAULA_OK && arguments->dry_run) {
            status = open_rehearsal_cache(context, refusal);
        }
    }
    if (status == NAULA_OK) {
        context->credentials = cli_credentials_open();
        status = context->credentials == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = cli_history_open(context->cache_directory, context->providers, context->credentials,
                                  &context->history, refusal);
    }
    if (status == NAULA_OK && arguments->offline) {
        cli_history_stay_offline(context->history);
    }
    if (status == NAULA_OK) {
        naula_session_options options;
        memset(&options, 0, sizeof options);
        options.size = sizeof options;
        options.cache_directory = cli_identity_cache(context);
        options.providers = context->providers;
        options.history = cli_history_reader(context->history);
        options.token_for = session_token;
        options.accept_number = accept_number;
        options.accept_rewrite = accept_rewrite;
        options.offline = arguments->offline;
        options.context = context;
        status = naula_session_open(&options, &context->session, refusal);
    }
    if (status != NAULA_OK) {
        cli_context_close(context);
    }
    return status;
}

void cli_context_forget_hosts(cli_context *context) {
    naula_providers_forget(context->providers);
    cli_history_forget_fetches(context->history);
    cli_kept_answers_forget(context);
}

void cli_context_close(cli_context *context) {
    naula_session_close(context->session);
    cli_history_close(context->history);
    cli_credentials_close(context->credentials);
    naula_providers_close(context->providers);
    cli_account_answers_release(context);
    cli_kept_orgs_forget(context);
    close_rehearsal_cache(context);
    naula_memory_release(context->cache_directory);
    for (size_t index = 0; index < context->question_count; index++) {
        naula_memory_release(context->questions[index]);
    }
    memset(context, 0, sizeof *context);
}

naula_status cli_read_home_file(cli_context *context, const naula_place *place, const char *branch, uint8_t **bytes,
                                size_t *length, naula_refusal *refusal) {
    *bytes = NULL;
    *length = 0;
    const naula_provider *provider = naula_providers_find(context->providers, place->provider, refusal);
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    const char *token = cli_credentials_token(context->credentials, place->provider, place->host);
    naula_status status = provider->read_file(provider->context, place->host, place->number, branch, "repo.json",
                                              token, bytes, length, refusal);
    if (status == NAULA_REFUSED && strcmp(refusal->code, "missing_file_or_ref") == 0) {
        return NAULA_NOT_FOUND;
    }
    return status;
}

naula_status cli_resolve(cli_context *context, const naula_reference *reference, naula_resolution *resolution,
                         naula_refusal *refusal) {
    return cli_resolve_trusting(context, reference, NULL, resolution, refusal);
}

static naula_status address_homes(naula_resolution *resolution) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < resolution->home_count; index++) {
        naula_place *home = &resolution->homes[index];
        char *address = NULL;
        status = address_of_repository(&resolution->repositories[index], &address);
        if (address != NULL) {
            naula_memory_release(home->url);
            home->url = address;
        }
    }
    return status;
}

naula_status cli_resolve_trusting(cli_context *context, const naula_reference *reference, const char *trusted,
                                  naula_resolution *resolution, naula_refusal *refusal) {
    memset(resolution, 0, sizeof *resolution);
    resolution->size = sizeof *resolution;
    naula_status status = naula_resolve(context->session, reference, trusted, resolution, refusal);
    return status == NAULA_OK ? address_homes(resolution) : status;
}

size_t cli_serving_home(const naula_resolution *resolution) {
    for (size_t index = 0; index < resolution->home_count; index++) {
        if (resolution->repositories[index].clone_url != NULL && cli_serves_true_tip(resolution, index)) {
            return index;
        }
    }
    return resolution->home_count;
}

int cli_is_named_unasked(const naula_resolution *resolution, size_t home) {
    return resolution->homes[home].url != NULL && resolution->repositories[home].visibility != NAULA_VISIBILITY_PRIVATE;
}

const naula_repository *cli_serving_repository(const naula_resolution *resolution) {
    size_t index = cli_serving_home(resolution);
    return index < resolution->home_count ? &resolution->repositories[index] : NULL;
}

static int is_verdict_on(const naula_verdict *verdict, const naula_place *place) {
    return verdict->home.kind == place->kind && verdict->home.number == place->number &&
           verdict->home.kind == NAULA_HOME_PROVIDER && strcmp(verdict->home.provider, place->provider) == 0 &&
           (verdict->home.host == NULL) == (place->host == NULL) &&
           (verdict->home.host == NULL || strcmp(verdict->home.host, place->host) == 0);
}

int cli_serves_true_tip(const naula_resolution *resolution, size_t home) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        if (is_verdict_on(verdict, &resolution->homes[home])) {
            return strcmp(verdict->code, "admitted") == 0 || strcmp(verdict->code, "rename-pending") == 0 ||
                   strcmp(verdict->code, "move-pending") == 0;
        }
    }
    return 0;
}

naula_status cli_refuse_without_org(const naula_resolution *resolution, const char *named, const char *fix,
                                    naula_refusal *refusal) {
    if (resolution->state == NAULA_CURRENT) {
        naula_refuse(refusal, "not-an-org", fix, "%s declares no org", named);
        return NAULA_REFUSED;
    }
    const char *why = "no home answered";
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        if (strcmp(resolution->verdicts[index].code, "home-unheard") == 0) {
            why = resolution->verdicts[index].detail;
            break;
        }
    }
    naula_refuse(refusal, "home-unheard", "run again once the host answers; nothing was changed",
                 "the declaration of %s could not be read, so whether it declares an org is unknown: %s", named, why);
    return NAULA_UNREACHABLE;
}

static void print_verdict(const naula_verdict *verdict, const char *place, const char *detail) {
    cli_print_plain_lines_format(stderr, "  %s %s: %s\n", place == NULL ? "(home)" : place, verdict->code, detail);
}

void cli_print_verdicts(const naula_resolution *resolution) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        char *place = naula_place_text(&resolution->verdicts[index].home);
        print_verdict(&resolution->verdicts[index], place, resolution->verdicts[index].detail);
        naula_memory_release(place);
    }
}

const char *cli_verdict_told(const naula_verdict *verdict, char told[CLI_TOLD_SIZE]) {
    if (verdict->visibility == NAULA_VISIBILITY_PUBLIC) {
        return verdict->detail;
    }
    snprintf(told, CLI_TOLD_SIZE, "%s%sits host does not call it public; naula resolve says more", verdict->cause,
             verdict->cause[0] == '\0' ? "" : ": ");
    return told;
}

void cli_print_public_verdicts(const naula_resolution *resolution) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        char told[CLI_TOLD_SIZE];
        char *place = verdict->home.kind == NAULA_HOME_PROVIDER ? naula_place_text(&verdict->home) : NULL;
        print_verdict(verdict, place, cli_verdict_told(verdict, told));
        naula_memory_release(place);
    }
}
