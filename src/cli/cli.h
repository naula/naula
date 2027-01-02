#ifndef NAULA_CLI_H
#define NAULA_CLI_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "naula/history.h"
#include "naula/id.h"
#include "naula/provider.h"
#include "naula/reconcile.h"
#include "naula/repo_file.h"
#include "naula/resolve.h"
#include "naula/run.h"
#include "naula/session.h"
#include "naula/status.h"

#define CLI_DONE 0
#define CLI_REFUSED 1
#define CLI_USAGE 2

#define CLI_LIST_LIMIT 32
#define CLI_REMOTE_LIMIT 16

#define CLI_ALLOW_AT (1u << 0)
#define CLI_ALLOW_ROOT (1u << 1)
#define CLI_ALLOW_REPO (1u << 2)
#define CLI_ALLOW_PREVIOUS (1u << 3)
#define CLI_ALLOW_JSON (1u << 4)
#define CLI_ALLOW_OFFLINE (1u << 5)
#define CLI_ALLOW_ACCEPT (1u << 6)
#define CLI_ALLOW_PROJECT (1u << 7)
#define CLI_ALLOW_FORK_ID (1u << 8)
#define CLI_ALLOW_HOME (1u << 9)
#define CLI_ALLOW_REF (1u << 10)
#define CLI_ALLOW_DRY_RUN (1u << 11)
#define CLI_ALLOW_PRIVATE (1u << 12)
#define CLI_ALLOW_ALL (1u << 13)
#define CLI_ALLOW_CHAIN (1u << 14)
#define CLI_ALLOW_ADDRESSES (1u << 15)
#define CLI_ALLOW_ACCEPT_COMMIT (1u << 16)
#define CLI_ALLOW_YES (1u << 17)
#define CLI_ALLOW_FILES (1u << 18)

/** A command's words after its name. Every option value points into the process's own arguments. */
typedef struct cli_arguments {
    const char *positional[CLI_LIST_LIMIT];
    size_t positional_count;
    const char *at[CLI_LIST_LIMIT];
    size_t at_count;
    const char *root;
    const char *repo;
    const char *previous;
    const char *home;
    const char *ref;
    const char *project;
    const char *fork_id;
    const char *files;
    const char *accept_rewrite[CLI_LIST_LIMIT];
    size_t accept_rewrite_count;
    const char *accept_home[CLI_LIST_LIMIT];
    size_t accept_home_count;
    const char *accept_org[CLI_LIST_LIMIT];
    size_t accept_org_count;
    const char *accept_account[CLI_LIST_LIMIT];
    size_t accept_account_count;
    uint64_t accept_number[CLI_LIST_LIMIT];
    size_t accept_number_count;
    const char *accept_commit[CLI_LIST_LIMIT];
    size_t accept_commit_count;
    int json;
    int offline;
    int dry_run;
    int private_repo;
    int all;
    int chain;
    int land;
    int addresses;
    int yes;
} cli_arguments;

/** 0 after printing why the words are not a use of the command; `allowed` holds the CLI_ALLOW_ options it takes. */
int cli_parse_arguments(const char *command, int count, char **values, unsigned allowed, size_t minimum,
                        size_t maximum, cli_arguments *arguments);

void cli_usage(void);
int cli_usage_error(const char *command, const char *format, ...);

/** Prints the refusal's code, detail and fix to standard error and answers CLI_REFUSED. */
int cli_refused(naula_status status, const naula_refusal *refusal);
naula_refusal cli_fresh_refusal(void);

/** Text helpers; every answer is released with naula_memory_release and is NULL only when memory ran out. */
char *cli_format(const char *format, ...);
char *cli_join(const char *folder, const char *name);

/**
 * Prints text that came from a host, a repo or git, with `?` for each control character, change of direction and byte that
 * is no character: one of these would reach the terminal as a command, or show a person something else than is there.
 */
void cli_print_plain(FILE *file, const char *text, size_t length);
/** Writes `text` over as cli_print_plain prints it, for words that go into a refusal. */
void cli_make_plain(char *text);
/** cli_print_plain of what the format gives, cut short where memory ran out. A line end in it is replaced too. */
void cli_print_plain_format(FILE *file, const char *format, ...);
/** cli_print_plain that keeps tabs and the ends of lines, for a reason of several lines. */
void cli_print_plain_lines(FILE *file, const char *text);
/** cli_print_plain_lines of what the format gives, its own line ends included, cut short where memory ran out. */
void cli_print_plain_lines_format(FILE *file, const char *format, ...);
/** Prints `json` on a line of its own, with the same characters escaped, which inside a text is the same JSON. */
void cli_print_json_line(FILE *file, const char *json);

/** The value of an environment variable as UTF-8, NULL when unset or empty. */
char *cli_environment(const char *name);

/**
 * The secrets place (spisor's S-51 file store, named for naula): `NAULA_SECRETS` when it is absolute, else
 * `%LOCALAPPDATA%/naula` on Windows, `~/Library/Application Support/naula` on macOS, and `$XDG_STATE_HOME/naula`
 * (taken only when absolute), else `~/.local/state/naula`, elsewhere. NULL when no folder can be named or memory ran
 * out.
 */
char *cli_secrets_place(void);

/** The cache folder: `NAULA_CACHE`, else the system's place for one. NULL when none can be named or memory ran out. */
char *cli_cache_directory(void);

/**
 * The text a root's applied org state is kept under: its real folder, every link and junction on the way resolved, and
 * on Windows with `/` separators and ASCII folded to lower case, so one root reached by another spelling or through a
 * link is still one root. A root that does not exist yet keeps its own spelling.
 */
naula_status cli_root_key(const char *root, char **key, naula_refusal *refusal);

/** cli_secrets_place made where it is missing, refused `no-secrets-place` where none can be named. */
naula_status cli_open_secrets_place(char **secrets, naula_refusal *refusal);

/** `path` made absolute against the working folder, with `/` separators and no `.` or `..` segment. */
char *cli_absolute_path(const char *path);

/**
 * Makes `path` and every missing folder above it, each by path under its parent; a link on the way is followed, since
 * the folder is the user's. Only for folders outside any root, and a root's own ancestors at `init`: a folder below a
 * root is made with cli_make_folders_below.
 */
naula_status cli_make_folders(const char *path, naula_refusal *refusal);

/** Makes every missing folder of `below` under `root` by the walk from the root, which refuses a link on the way. */
naula_status cli_make_folders_below(const char *root, const char *below, naula_refusal *refusal);

/** Whether `path` itself is a folder, never what a link there points at. */
int cli_is_folder(const char *path);
int cli_exists(const char *path);

/** The whole file, NUL-terminated past `length`; NAULA_NOT_FOUND when there is none. */
naula_status cli_read_file(const char *path, uint8_t **bytes, size_t *length, naula_refusal *refusal);

/** A host reads a line of a job's log that starts in its own way as a command, and paths and git's words stand in ours. */
void cli_keep_on_one_line(naula_refusal *refusal);

/** The whole path of the program that runs, released with naula_memory_release; NULL when the system cannot tell it. */
char *cli_own_program(void);

/** The tar of the operating system, which on Windows unpacks a zip too, whatever another one on PATH can. */
char *cli_system_tar(void);

/** Answers git's output for `arguments` in `repository`, refusing a git that exits other than 0. */
naula_status cli_git(const char *repository, const char *const *arguments, naula_run_result *result,
                     naula_refusal *refusal);

/** Fills `refusal` as `git-failed` for a git that ran and exited other than 0, naming its first argument. */
void cli_git_refusal(const char *const *arguments, const naula_run_result *result, naula_refusal *refusal);

/**
 * Takes every address out of what git or a host said while `url` was read, NULL for none: a log may be public, and the
 * address may be the new name of a private repo.
 */
void cli_refusal_conceal(naula_refusal *refusal, const char *url);

/**
 * The names of the folders directly in `folder` in byte order, never a link or other reparse point; none for a folder
 * that is missing. Release each name and the list with naula_memory_release.
 */
naula_status cli_folder_names(const char *folder, char ***names, size_t *count);

/**
 * cli_folder_names that says why a folder could not be listed: `*reason` is NULL when it was, else the system's own
 * text, released with naula_memory_release.
 */
naula_status cli_subfolders(const char *folder, char ***names, size_t *count, char **reason);

/** When the file at `path` was last written, in seconds since 1970; NAULA_NOT_FOUND when there is none. */
naula_status cli_modified_time(const char *path, int64_t *seconds);

/** Whether a person reads standard error in a terminal, so a line of progress there is of use. */
int cli_is_watched(void);
/** Whether a person is there to be asked: standard input and output are both a terminal. */
int cli_is_at_a_terminal(void);

#define CLI_TIME_SIZE 32

/** The time now in UTC as `2026-12-17T03:12:45Z`, `-` where the system cannot tell it. */
void cli_write_time(char text[CLI_TIME_SIZE]);

/** Milliseconds on a clock nobody sets, so the difference of two is the time between them. */
int64_t cli_steady_milliseconds(void);

/**
 * Lets Windows open no dialog about a missing DLL, a drive without a disk or a program that failed, neither here nor
 * in what it starts, which inherits it: nobody may be there to close one. Call it first in a program; nothing elsewhere.
 */
void cli_forbid_dialogs(void);

/** Waits `milliseconds` before returning. */
void cli_pause_milliseconds(unsigned milliseconds);

/** The bytes of the regular files directly in `folder`, never following a link; 0 for a folder that is missing. */
naula_status cli_folder_bytes(const char *folder, uint64_t *bytes);

/**
 * Refuses `path-linked` for a link or other reparse point at any folder of `relative` below `base`, its first folder
 * included, and `path-in-git` for a path through a `.git` folder: a link a repo tracks would carry a write out of it.
 * Ask it right before the write, since an earlier write can bring links of its own.
 */
naula_status cli_refuse_links_below(const char *base, const char *relative, naula_refusal *refusal);

/** Whether a clone url may be handed to git: https, and in a test build a local file url or a loopback server. */
int cli_clone_url_is_allowed(const char *url);

typedef struct cli_credentials cli_credentials;

/** Tokens from `git credential fill`, asked once per host in a run and wiped when the run ends. */
cli_credentials *cli_credentials_open(void);
const char *cli_credentials_token(cli_credentials *credentials, const char *provider, const char *host);

/** `host`, or the provider's own host where it has one and `host` is NULL; NULL for none. */
const char *cli_host_named(const char *provider, const char *host);
void cli_credentials_close(cli_credentials *credentials);

typedef struct cli_history cli_history;

/**
 * How many commits `to` holds at `place` that `from` does not, both whole commits; `*holds_from` is 0, and nothing counted,
 * where `to` does not hold `from`.
 */
naula_status cli_history_count(cli_history *history, const naula_place *place, const char *from, const char *to,
                               int *holds_from, size_t *count, naula_refusal *refusal);

/**
 * The commits of the first-parent line of `to` that hold `from`, newest first from `to` itself and without `from`, released
 * with naula_memory_release. None where `to` does not hold `from`. Both are whole commits.
 */
naula_status cli_history_line(cli_history *history, const naula_place *place, const char *from, const char *to,
                              char (**commits)[65], size_t *count, naula_refusal *refusal);

#define CLI_HELD_BRANCHES_SIZE 64

/**
 * The command line's history reader: each home's branches are fetched once in a run, commits only, into a bare repo
 * under `<cache>/history`, and every question is answered there by git.
 */
naula_status cli_history_open(const char *cache_directory, naula_providers *providers, cli_credentials *credentials,
                              cli_history **history, naula_refusal *refusal);
/** From now on nothing is fetched: a home answers with what an earlier run fetched of it, or is refused `offline`. */
void cli_history_stay_offline(cli_history *history);
/** From now on each fetch brings trees and files too, so a commit found is one to check out with no second fetch. */
void cli_history_fetch_whole(cli_history *history);
/**
 * Fetches the homes at `urls` several at a time, for the questions that follow about each. One that does not arrive
 * complete is left for its own question, which fetches it again and says why it fails.
 */
void cli_history_fetch_together(cli_history *history, const char *const *urls, size_t count);

/**
 * The repo.json at the tip of `branch` of `url`, from what this run already fetched of that home: `*known` is 0, and
 * nothing is fetched, where that does not hold it, and `*bytes` NULL where the branch has no such file. Release with
 * naula_memory_release.
 */
naula_status cli_history_tip_file(cli_history *history, const char *url, const char *branch, int *known, uint8_t **bytes,
                                  size_t *length, naula_refusal *refusal);
const naula_history *cli_history_reader(cli_history *history);
void cli_history_close(cli_history *history);

/**
 * The bare repo that holds the whole commit id `commit` with its trees and files, fetched once in a run, or refused
 * `missing_commit_or_ref` where no branch of the home at `place` holds it. The history's own, good until it is closed or
 * its fetches are forgotten.
 */
naula_status cli_history_holding(cli_history *history, const naula_place *place, const char *commit,
                                 const char **repository, naula_refusal *refusal);

/**
 * Forgets every fetch of this run and every answer of a provider that is as passing (naula_providers_forget_passing), so a
 * home that took a push since is read again.
 */
void cli_history_forget_fetches(cli_history *history);

/**
 * The id of the repo `url` serves, from its development branch where it has one and else `default_branch`, with
 * `stated_id` checked as the fork exception. `working_branch` answers the branch read, released by the caller.
 */
naula_status cli_history_id(cli_history *history, const char *url, const char *default_branch, const char *stated_id,
                            naula_id *id, char **working_branch, naula_refusal *refusal);

/**
 * Refuses a `commit` that is not of the repo `id_text` names: a branch of `url` must hold it, and its first-parent line
 * must start at the id, or pass it as the fork exception.
 */
naula_status cli_history_check_commit(cli_history *history, const char *url, const char *commit, const char *id_text,
                                      naula_refusal *refusal);

/**
 * The repo.json of the whole commit id `commit`, which a branch of `url` must hold; `missing_file_or_ref` where it has
 * none. Only git's objects tie the bytes to the commit. Release with naula_memory_release.
 */
naula_status cli_history_file_at(cli_history *history, const char *url, const char *commit, uint8_t **bytes,
                                 size_t *length, naula_refusal *refusal);

/**
 * What was fetched from `url`, a branch of which holds `commit`: the bare repo it is in and, as `refs/naula/<space>/`,
 * where that home's own branches stand there.
 */
naula_status cli_history_held(cli_history *history, const char *url, const char *commit, const char **repository,
                              char branches[CLI_HELD_BRANCHES_SIZE], naula_refusal *refusal);

/** The commit the development branch of `url` stands at, or its HEAD where it has none. It proves nothing of its owner. */
naula_status cli_history_newest(cli_history *history, const char *url, char tip[65], naula_refusal *refusal);

/** cli_history_count at an address: a branch of `url` must hold `to`. */
naula_status cli_history_ahead(cli_history *history, const char *url, const char *from, const char *to,
                               int *holds_from, size_t *count, naula_refusal *refusal);

/** What the provider answers for `place`, its clone url checked. Release with naula_repository_release. */
naula_status cli_history_lookup(cli_history *history, const naula_place *place, naula_repository *repository,
                                naula_refusal *refusal);

/**
 * Everything a command that reaches homes needs, opened from its arguments. `host_changes` counts what it wrote to hosts
 * or, as a dry run, would write. `shown_writes`, NULL for none, is the list sync_shown_hear_write keeps or holds to.
 * `kept_orgs` is what cli_kept_org_of_account read, `keeps_names` says cli_account_learn_names took a listing, and while
 * `asks_afresh` it takes none.
 */
typedef struct cli_context {
    const cli_arguments *arguments;
    char *cache_directory;
    char *rehearsal_directory;
    naula_providers *providers;
    cli_credentials *credentials;
    cli_history *history;
    naula_session *session;
    char *questions[CLI_LIST_LIMIT];
    size_t question_count;
    int org_change_pending;
    const struct sync_gate *gate;
    struct cli_account_answer *answers;
    size_t answer_count;
    size_t host_changes;
    struct cli_paths *shown_writes;
    struct cli_kept_org *kept_orgs;
    int keeps_names;
    int asks_afresh;
} cli_context;

/** Fetches the histories of an account's `listed` repos several at a time (cli_history_fetch_together). */
naula_status cli_fetch_listed(cli_context *context, const naula_repository *listed, size_t count);

/** cli_read_home_file for a repo whose clone url is `url`, asking its host only for what cli_fetch_listed did not bring. */
naula_status cli_read_listed_file(cli_context *context, const naula_place *place, const char *url, const char *branch,
                                  uint8_t **bytes, size_t *length, naula_refusal *refusal);

/** The providers of this build, whose every answer is the host's own; closed with naula_providers_close. */
naula_status cli_providers_open(naula_providers **providers, naula_refusal *refusal);

naula_status cli_context_open(const cli_arguments *arguments, cli_context *context, naula_refusal *refusal);

/** Forgets all a host said in this run, for a git push, which no provider carries. */
void cli_context_forget_hosts(cli_context *context);
void cli_context_close(cli_context *context);

const char *cli_identity_cache(const cli_context *context);

/** Prints every acceptance the run asked for and did not get, each with the option that grants it. */
void cli_print_questions(const cli_context *context);

/**
 * The repo.json of the repo at `place` on `branch`, NAULA_NOT_FOUND when that branch holds none. Release with
 * naula_memory_release.
 */
naula_status cli_read_home_file(cli_context *context, const naula_place *place, const char *branch, uint8_t **bytes,
                                size_t *length, naula_refusal *refusal);

/**
 * A reference from the command line: an id with the `--at` places, or one place alone, whose id is derived from its
 * history and its repo.json. Release with cli_reference_release.
 */
naula_status cli_reference_from_arguments(cli_context *context, const char *text, const char *const *at,
                                          size_t at_count, naula_reference *reference, naula_refusal *refusal);
void cli_reference_release(naula_reference *reference);

/** Whether `at` names `home`, however either writes it. */
int cli_reference_names(const naula_reference *reference, const naula_place *home);

/** The id of the repo at a provider place: its history's first-parent root, or the fork id its repo.json states. */
naula_status cli_derive_id(cli_context *context, const naula_place *place, char **id_text, naula_refusal *refusal);
naula_status cli_reference_copy(const naula_reference *from, naula_reference *to);

/** Resolves `reference` with the context's session; the resolution is the caller's to release. */
naula_status cli_resolve(cli_context *context, const naula_reference *reference, naula_resolution *resolution,
                         naula_refusal *refusal);

/**
 * cli_resolve starting from `trusted`, a commit the caller already holds, where the cache keeps no true tip. Each
 * home's `url` is the address its provider answered, and where that is no plain one the address `reference` gave, or NULL.
 */
naula_status cli_resolve_trusting(cli_context *context, const naula_reference *reference, const char *trusted,
                                  naula_resolution *resolution, naula_refusal *refusal);

/** Whether the admitted home `home` of a resolution serves its true tip, by its verdict. */
int cli_serves_true_tip(const naula_resolution *resolution, size_t home);

/** The index of an admitted home serving the true tip with a clone url, `home_count` for none. */
size_t cli_serving_home(const naula_resolution *resolution);

/**
 * Whether naula writes the admitted home into an `at` nobody asked it to: one with a plain address whose repo its provider
 * does not call private, since a file may be public or become so.
 */
int cli_is_named_unasked(const naula_resolution *resolution, size_t home);

/** What the provider answered for an admitted home serving the true tip with a clone url, NULL for none. */
const naula_repository *cli_serving_repository(const naula_resolution *resolution);

/** The verdicts of a resolution as lines on standard error, for a refused one. */
void cli_print_verdicts(const naula_resolution *resolution);

#define CLI_TOLD_SIZE 256

/**
 * What of a verdict's `detail` anyone may read, since a line of naula may end in a public log: all of it for a home its
 * host calls public, and for any other the code of what its host refused, as the rest may hold a private name.
 */
const char *cli_verdict_told(const naula_verdict *verdict, char told[CLI_TOLD_SIZE]);

/** The same lines with what anyone may read of each alone, a home without a number being called `(home)`. */
void cli_print_public_verdicts(const naula_resolution *resolution);

/**
 * Refuses a repo held as an org whose resolution carries no `org`: `home-unheard` when no admitted home was heard
 * (a STALE answer, whose file was never read), naming why from the first unheard verdict, and `not-an-org`, with
 * `fix`, only when the file at the true tip was read and declares none. `named` is the repo as the caller named it.
 */
naula_status cli_refuse_without_org(const naula_resolution *resolution, const char *named, const char *fix,
                                    naula_refusal *refusal);

/**
 * naula_reconcile for the checkout at `repository`, printing every change on standard output; a home is created or
 * transferred into only in one of the `held` accounts or one `--accept-home` names. `named` are every account the
 * root's orgs and sub-orgs name, held or not, searched for a repo whose file states no homes.
 */
naula_status cli_reconcile(cli_context *context, const char *repository, const naula_home *held, size_t held_count,
                           const naula_home *named, size_t named_count, naula_reconcile_report *report,
                           naula_refusal *refusal);

/**
 * Whether a host did not answer: a timeout, an unreachable host or a spent rate limit. Silence may end by itself, so a
 * later run may hear it; a host that refuses a question may do so for ever.
 */
int cli_is_silence(naula_status status, const naula_refusal *refusal);

/** Whether the credential in use owns an account; ordered, so the least of several answers is what holds for all. */
typedef enum cli_ownership {
    CLI_OWNERSHIP_NONE = 0,
    CLI_OWNERSHIP_UNTOLD = 1,
    CLI_OWNERSHIP_UNHEARD = 2,
    CLI_OWNERSHIP_HELD = 3
} cli_ownership;

/**
 * Asks the account's provider for `account_role`, once a run for each account. Only a role the host names makes it HELD
 * or NONE. UNHEARD is silence alone (a timeout, an unreachable host, a spent rate limit); UNTOLD is any other failure, a
 * 403 included, and a provider that tells no roles. `why` names either. Anything but NAULA_OK is NAULA_OUT_OF_MEMORY.
 */
naula_status cli_account_ownership(cli_context *context, const naula_home *account, cli_ownership *ownership,
                                   naula_refusal *why);

/** Whether the provider says the account does not exist, from the same one question. */
naula_status cli_account_is_absent(cli_context *context, const naula_home *account, int *is_absent);

/**
 * Takes the account's listing, where the credential sees all of it, so the searches by name that follow need no question
 * each. The first search of a run asks by name, which is cheaper for a single checkout. What goes wrong here is no fault:
 * the search then asks by name.
 */
void cli_account_learn_names(cli_context *context, const naula_home *account);

/** Forgets every listing cli_account_learn_names took, and the orgs cli_kept_org_of_account read. */
void cli_kept_answers_forget(cli_context *context);

/** Forgets every role the run heard, once it changed an account on a host. */
void cli_account_roles_forget(cli_context *context);

void cli_account_answers_release(cli_context *context);

/**
 * Whether ownership confirms `org->accounts[account]`, one the repo declaring `org` is not homed in: the credential
 * must own it and the account of every home the declaring file states or custody admits, so the org file's word alone
 * never confirms one; a home that is silent, or whose owner is, leaves it UNHEARD, and one whose owner nobody tells
 * UNTOLD, while one that is another's makes it NONE whatever else is unknown. One whose listing a limited credential or
 * none made is UNTOLD at best, since a hidden repo may name another org; the caller has seen that no repo it lists does.
 * An account cli_ownership_applies refuses is NONE.
 */
naula_status cli_extra_account_ownership(cli_context *context, const naula_org_declaration *org, size_t account,
                                         const naula_resolution *declaring, cli_ownership *ownership,
                                         naula_refusal *why);

/**
 * Whether `org->accounts[account]` is one ownership may confirm: never a placement inside a parent, nor one a `suborgs`
 * entry lists, which waits for its acceptance.
 */
int cli_ownership_applies(const naula_org_declaration *org, size_t account);

/**
 * Why a listing of an account proves nothing about a repo it lacks. It is WHOLE only where the credential in use owns
 * the account and states no limit on what it sees.
 */
typedef enum cli_listing_doubt {
    CLI_LISTING_WHOLE = 0,
    CLI_LISTING_ANONYMOUS,
    CLI_LISTING_LIMITED,
    CLI_LISTING_NOT_OWNED,
    CLI_LISTING_OWNER_UNTOLD,
    CLI_LISTING_OWNER_UNHEARD
} cli_listing_doubt;

/** Judges a listing of `account`; `why` names a silence. Anything but NAULA_OK is NAULA_OUT_OF_MEMORY. */
naula_status cli_listing_doubt_of(cli_context *context, const naula_home *account, cli_listing_doubt *doubt,
                                  naula_refusal *why);

const char *cli_listing_doubt_text(cli_listing_doubt doubt);
const char *cli_listing_doubt_fix(cli_listing_doubt doubt);

typedef enum cli_account_warning { CLI_WARNING_HIDING, CLI_WARNING_UNDECIDED } cli_account_warning;

/** Whether this is the run's first `warning` about the account, which it then counts as printed. */
naula_status cli_say_once(cli_context *context, const naula_home *account, cli_account_warning warning, int *is_first);

/**
 * Whether the repo `id`, whose true version is `file`, speaks for another org than the one `declaring_id` declares: it
 * declares one, or names one with `memberOf`. Only a repo custody admits is asked; a copy speaks for nobody.
 */
int cli_names_another_org(const naula_repo_file *file, const char *id, const char *declaring_id);

/** Whether the verdict is a definite copy: another home disowns it, or it forks the id. */
int cli_is_copy(const naula_verdict *verdict);

/** `<provider>[@<host>]:<account>`, as `--accept-home` takes it. */
char *cli_account_text(const naula_home *account);

/** The same provider, host and account, ignoring the case of the last two. */
int cli_same_account(const naula_home *left, const naula_home *right);

/** Copies what names an account; `out` is released with naula_home_release. */
naula_status cli_copy_account(const naula_home *account, naula_home *out);

/** Whether `home` is one of `held`, or one the run accepted with `--accept-home <provider>[@<host>]:<account>`. */
int cli_home_is_allowed(const cli_context *context, const naula_home *home, const naula_home *held, size_t held_count);

/** The checkout a command acts on: `--repo`, else the working folder, absolute. */
char *cli_repository(const cli_arguments *arguments);

/** The local branch work happens on: `development` where it exists, else the one checked out. */
naula_status cli_working_branch(const char *repository, char **branch, naula_refusal *refusal);

/** Writes `file` canonically as `<repository>/repo.json`, through a temporary beside it; `changed` 0 for same bytes. A place without an address is refused. */
naula_status cli_write_repo_file(const char *repository, const naula_repo_file *file, int *changed,
                                 naula_refusal *refusal);

/** The bytes of a repo.json as they stood when a command read them, `bytes` released with naula_memory_release. */
typedef struct cli_repo_bytes {
    uint8_t *bytes;
    size_t length;
} cli_repo_bytes;

naula_status cli_read_repo_bytes(const char *repository, cli_repo_bytes *read, naula_refusal *refusal);

/** cli_write_repo_file unless the file is no longer `read`, as an editor beside a run of a minute may make it. */
naula_status cli_write_repo_file_over(const char *repository, const naula_repo_file *file, const cli_repo_bytes *read,
                                      int *changed, naula_refusal *refusal);

/** What names a dependency in a message: its id, else its url. */
const char *cli_dependency_label(const naula_dependency *dependency);

/** Puts what names the dependency before the refusal's detail. */
void cli_refusal_name(naula_refusal *refusal, const naula_dependency *dependency);

/** The repo.json in the working tree of `repository`, in the present format; NAULA_NOT_FOUND when there is none. */
naula_status cli_read_repo_file(const char *repository, naula_repo_file *file, naula_refusal *refusal);

/**
 * Every remote's url, `origin` first, at most CLI_REMOTE_LIMIT, each read from git and never from a file naula parses.
 */
naula_status cli_remote_urls(const char *repository, char **urls, size_t *count, naula_refusal *refusal);

/**
 * What a remote's url names. NO_PLACE: an id alone, as naula's own url, or one word. A_HOST and AN_SSH_HOST: a host naula
 * does not know, the latter maybe a name of the ssh configuration. A_KNOWN_HOST: one it knows, but no repo there, by
 * another port or path. UNREAD: the form does not say for certain which host it names.
 */
typedef enum cli_url_names {
    CLI_URL_UNREAD = 0,
    CLI_URL_NO_PLACE,
    CLI_URL_A_DISK,
    CLI_URL_A_HOST,
    CLI_URL_AN_SSH_HOST,
    CLI_URL_A_KNOWN_HOST,
    CLI_URL_A_REPO
} cli_url_names;

/**
 * A url read, its texts lying in the url itself and not ended there. `host` is set for the three kinds of host and a repo;
 * `provider`, `home_host` (NULL where a home there states none), `account` and `name` for a repo alone.
 */
typedef struct cli_url {
    cli_url_names names;
    int has_user;
    const char *host;
    size_t host_length;
    const char *provider;
    const char *home_host;
    const char *account;
    size_t account_length;
    const char *name;
    size_t name_length;
} cli_url;

/**
 * The one reading of a remote's url, as git tells its forms apart: `<scheme>://[user[:password]@]<host>[:port]/<path>` for
 * https, http, git and ssh, and `[user@]<host>:<path>`. It knows the other names its hosts have, and their ports.
 */
cli_url cli_read_url(const char *url);

/** Why a url that names no repo names none, as a clause that shows nothing of the url but its host; NULL without memory. */
char *cli_url_fault(const cli_url *read);

/** The url without the user and password it may carry, the only form to print; NULL without memory. */
char *cli_url_shown(const char *url);

/**
 * The account and name the url states where cli_read_url finds a repo in it. It names the home alone: what naula fetches
 * from and pushes to is the url the home's host gives. The test build also knows its own forge, and by the host
 * `forge.invalid`.
 */
int cli_home_for_url(const char *url, naula_home *home, char **name);

/**
 * The commit `url` holds at `refs/heads/<branch>`, or at its HEAD for a NULL `branch`, 40 or 64 hex. A host that does not
 * answer within five minutes is NAULA_TIMED_OUT.
 */
naula_status cli_remote_tip(const char *url, const char *branch, char tip[65], naula_refusal *refusal);

#if defined(NAULA_TEST_HOOKS)
/** Registers the test forge `NAULA_TEST_FORGE` describes, and points no provider at any real host. */
naula_status cli_test_forge_register(naula_providers *providers, naula_refusal *refusal);

/** Reads the file of the test forge again, which a run reads once otherwise. */
void cli_test_forge_read_again(void);

/** The credential a test hands the test forge in `NAULA_TEST_FORGE_TOKEN`, NULL for an anonymous run. */
const char *cli_test_forge_token(void);

/** The forge account and name whose repo the clone `url` reaches, 0 when none does. */
int cli_test_forge_repo_for_url(const char *url, char **account, char **name);

/** The plain address of the forge's repo `number`, whose own url is a local file. */
char *cli_test_forge_address(uint64_t number);

/** The local repository a plain address stands for, one that does not exist for an address the forge does not know. */
char *cli_test_forge_fetch_url(const char *address);
#endif

int cli_command_resolve(int count, char **values);
int cli_command_check(int count, char **values);
int cli_command_siblings(int count, char **values);
int cli_command_init(int count, char **values);
int cli_command_hold(int count, char **values);
int cli_command_release(int count, char **values);
int cli_command_sync(int count, char **values);
int cli_command_clone(int count, char **values);
int cli_command_new(int count, char **values);
int cli_command_adopt(int count, char **values);
int cli_command_add(int count, char **values);
int cli_command_retire(int count, char **values);
int cli_command_repos(int count, char **values);
int cli_command_org(int count, char **values);
int cli_command_stamp(int count, char **values);
int cli_command_status(int count, char **values);
int cli_command_update(int count, char **values);
int cli_command_where(int count, char **values);
int cli_command_organize(int count, char **values);
int cli_command_ci(int count, char **values);

#endif
