#ifndef NAULA_CLI_SYNC_INTERNAL_H
#define NAULA_CLI_SYNC_INTERNAL_H

#include <stddef.h>
#include <stdio.h>

#include "cli.h"
#include "naula/layout.h"
#include "naula/layout_apply.h"
#include "pace.h"
#include "worktrees.h"

typedef struct sync_gate sync_gate;

/**
 * Clones this run moved and took back, since a linked worktree failed in the new place, with what git said there.
 * `done` are the moves and link removals of the plans that stopped at one, `failed_move` the clone whose mending the
 * applier was refused last.
 */
typedef struct sync_put_back {
    cli_paths paths;
    cli_paths reasons;
    naula_layout_plan done;
    char *failed_move;
} sync_put_back;

/**
 * sync_request's `trust_first_use`: none, the one org `trusted_org` names when the root has no applied state of it
 * (`naula hold` adding it), or every org of a new root (`naula init`).
 */
#define SYNC_TRUST_NONE 0
#define SYNC_TRUST_UNKNOWN_ORGS 1
#define SYNC_TRUST_NEW_ROOT 2

struct sync_request;
struct sync_model;

/** Reads what a run gathered of a root, and writes nothing. */
typedef naula_status (*sync_look)(cli_context *context, struct sync_request *request, struct sync_model *model,
                                  naula_refusal *refusal);

/**
 * What one layout command asks of a root: the root, what `.naula.json` holds once the command is done, whether the
 * command changed that, whether it records the applied org state of an org it lays out first (`trust_first_use`), the
 * org whose missing repos are cloned (NULL for all), the org `naula release` leaves out (`released`), and the org
 * change gate's judgement while a sync runs it. With `relink_only` the run moves no checkout, resumes no journal,
 * clones nothing, except that it clones the missing repos of the org `relink_org` names, when it names one. `carries_org_changes` says the run carries an applied org change to
 * the hosts (naula sync's own run, and the helper's after his push); every other run works from each org's applied
 * state, whatever its change (spec 7.6). With `founds_only` the run plans, writes `.naula.json` and trusts the orgs, and
 * lays nothing out (`naula init`).
 *
 * `is_preview` marks the dry run that says what the run after it does (sync_preview): it leaves behind `is_previewed` once
 * it got through the layout, and `previewed`, the plan whose reports are said. `changes` counts what the last run wrote
 * or, dry, would write to the hosts, `.naula.json` and the disk, `left_out` the repos whose category cannot be.
 *
 * A run with `look`, always a dry one, hands it the model once every repo is gathered, and ends.
 */
typedef struct sync_request {
    char *root;
    naula_root_file root_file;
    int write_root_file;
    int trust_first_use;
    const char *trusted_org;
    const char *org_filter;
    const char *released;
    const naula_reference *clone;
    int plan_only;
    int root_held;
    int reconcile;
    int relink_only;
    int dry_run;
    const char *relink_org;
    int carries_org_changes;
    char **rules_files;
    char **rules_contents;
    size_t rules_file_count;
    sync_gate *gate;
    sync_put_back put_back;
    int founds_only;
    int is_preview;
    int is_previewed;
    naula_layout_plan previewed;
    cli_paths shown_writes;
    cli_paths shown_layout;
    size_t changes;
    size_t finished_changes;
    size_t left_out;
    sync_look look;
} sync_request;

/**
 * One repo of a held account, as its host and its checkout show it, owning every text it points at. `at` is the `at`
 * it was resolved with, in its normal text form, which a checkout naula clones keeps as its remote's `naula-at`.
 * `declares_an_org` and `names_an_org` (its `memberOf`) are what the file of its listed home says, which outlives an
 * answer from the cache alone. `unsettled` is what custody left open about a repo it admits no home of in an account of
 * the root's orgs, else NULL; `left_why` is the text the layout leaves the repo as it is for. `listed_account` and
 * `listed_name` are what its host calls it.
 */
typedef struct sync_repo {
    naula_layout_repo layout;
    naula_place place;
    char *clone_url;
    char *working_branch;
    naula_resolution resolution;
    int resolved;
    char **at;
    size_t at_count;
    int unjudged;
    int declares_an_org;
    int names_an_org;
    char *unsettled;
    char *left_why;
    char *listed_account;
    char *listed_name;
} sync_repo;

#define SYNC_NO_OWNER ((size_t)-1)
#define SYNC_DROPPED_OWNER ((size_t)-2)

/**
 * A checkout found under the root, by the id its history gives. `owner` is the place in the model's `repos` of the repo it
 * is a clone of, the only one that may take it; SYNC_NO_OWNER where nothing says which that is, and SYNC_DROPPED_OWNER once
 * that repo is out of the run.
 */
typedef struct sync_checkout {
    char *path;
    naula_id id;
    size_t owner;
} sync_checkout;

/**
 * An org the root holds: one it holds by reference owns its resolution, one found declared in a held account points
 * at the declaration its repo's resolution holds.
 */
typedef struct sync_org {
    naula_resolution resolution;
    int owns_resolution;
    const naula_org_declaration *declaration;
    naula_id id;
} sync_org;

/**
 * A listed repo a home it lists disowns, or a fork of the repo that holds the id: skipped unless naula recorded a link
 * for it, one carrying its `name` to a checkout of its id. One that `yields_its_link`, from another account of the org
 * than the repo it copies or from an archived home, is skipped whenever this run lays that repo out, the link being that
 * repo's, unless a checkout of the id may hold an archived copy's work.
 */
typedef struct sync_copy {
    naula_id id;
    char *place;
    char *name;
    char code[64];
    char detail[256];
    int archived;
    int yields_its_link;
} sync_copy;

/** A listed repo whose history holds no commit yet, judged once the links are read: a note unless naula linked it. */
typedef struct sync_empty {
    char *place;
    char *name;
    char detail[1024];
} sync_empty;

/** A place to name under `code`: a folder the scan passed over, or one where a worktree is no more. */
typedef struct sync_passed {
    char *path;
    char *why;
    const char *code;
} sync_passed;

/**
 * The homes a checkout is a clone of: the places naula kept for it, else the repo its remote names, else, where no remote
 * names a place, those its repo.json states, each by the number the id was admitted at there before, or the one its host finds. `is_known` says
 * one of them named something naula could ask about; `unheard` why a host did not answer. `elsewhere`, where there is no
 * place, says which repo it is a clone of all the same, one its host does not show or none of naula's hosts holds, so that
 * its first commit alone makes it no other repo's, and `way`, where not NULL, what to do about that. `is_gone`: that repo is deleted, as the owner of its account sees it.
 */
typedef struct sync_origin {
    naula_place *places;
    size_t count;
    int is_known;
    char *unheard;
    char *elsewhere;
    const char *way;
    int is_gone;
} sync_origin;

/** What a host listed of one account. It owns its texts, since the org file naming the account may be let go of before. */
typedef struct sync_listing {
    char *provider;
    char *host;
    naula_repository *repositories;
    size_t count;
} sync_listing;

/**
 * What the home that serves a repo's true tip says of it (cli_repo_facts). `home` points into the model, and is NULL
 * where no such home was heard, the repository then empty with every fact unread. Release with sync_facts_release.
 */
typedef struct sync_facts {
    const naula_place *home;
    naula_repository repository;
} sync_facts;

typedef struct sync_model {
    sync_org *orgs;
    size_t org_count;
    sync_repo *repos;
    size_t repo_count;
    size_t repo_capacity;
    /** Tells how many repos were read, as gathering them is the longest wait of a run. */
    cli_pace pace;
    sync_checkout *checkouts;
    size_t checkout_count;
    size_t checkout_capacity;
    naula_layout_links links;
    naula_org_declaration *declarations;
    naula_id *org_ids;
    naula_layout_repo *layout_repos;
    size_t unread_count;
    naula_refusal first_unread;
    sync_copy *copies;
    size_t copy_count;
    sync_empty *empties;
    size_t empty_count;
    char (*held_ids)[65];
    size_t held_id_count;
    naula_refusal first_held;
    naula_layout_accepted *accepted;
    naula_layout_owned *owned;
    size_t owned_count;
    const naula_home **undecided;
    size_t undecided_count;
    const naula_home **denied;
    size_t denied_count;
    const naula_home **hiding;
    size_t hiding_count;
    sync_passed *passed;
    size_t passed_count;
    cli_paths movable;
    cli_paths stale_records;
    cli_paths true_folders;
    sync_listing *listings;
    size_t listing_count;
} sync_model;

/** Keeps a listing for the facts in it, taking `repositories` over, also where memory runs out. */
naula_status sync_keep_listing(sync_model *model, const naula_home *account, naula_repository *repositories,
                               size_t count);
void sync_listings_release(sync_model *model);

/**
 * The facts of `repo` from the answers of the run, asking no host: those its home gave by number, where custody settled
 * the repo, and for a fact that leaves open, or a repo custody does not judge, the listing of that home's account.
 */
naula_status sync_facts_of(const sync_model *model, const sync_repo *repo, sync_facts *facts);

/**
 * Asks the home for the facts still unread, where its provider knows where else they are told: one request for a repo on
 * Gitea or Forgejo that is in no listing of the run, two where the host keeps topics apart (before Gitea 1.23), none on
 * GitHub. What is refused or not answered stays unread, so anything but NAULA_OK is NAULA_OUT_OF_MEMORY.
 */
naula_status sync_complete_facts(cli_context *context, sync_facts *facts);
void sync_facts_release(sync_facts *facts);

/** An empty repo at the end of the model, NULL when memory ran out. Every sync_repo pointer taken before is void. */
sync_repo *sync_model_add_repo(sync_model *model);

/** Takes the repo at `index` out of the run as a copy that yields its link to the repo of its id another listing settles. */
naula_status sync_model_yield_repo(sync_model *model, size_t index);

/** Leaves the repo as it is under `code`, for `why`, which the repo takes over; a NULL `why` is memory that ran out. */
naula_status sync_leave(sync_repo *repo, const char *code, char *why);

/** sync_leave for what `repo->unsettled` says. */
naula_status sync_leave_unsettled(sync_repo *repo);

/** Keeps `path`, whose `.git` leads elsewhere, among the folders passed over, which sync_say_passed_over names. */
naula_status sync_pass_over(sync_model *model, const char *path);

/** Names every folder passed over, and every clone beside the one that is a repo's checkout. */
void sync_say_passed_over(const sync_model *model);

/**
 * Says of every checkout which repo it is of, before any repo takes it by its id alone. One whose own repo is unsettled,
 * or is none this run lays out, holds the id for the whole run: every other repo of it that has no checkout of its own is
 * left as it is and named. An unsettled repo without a checkout yields to a settled one of its id.
 */
naula_status sync_settle_checkouts(cli_context *context, sync_model *model);

/** Gives each repo its checkout: the one where naula keeps it, else the only one; several elsewhere are all left. */
naula_status sync_place_checkouts(sync_model *model);

/** Whether another repo of the run carries the id of the one at `index`. */
int sync_shares_its_id(const sync_model *model, size_t index);

/** The repo the checkout at `path` is a clone of, NULL where that is not known. */
const sync_repo *sync_owner_at(const sync_model *model, const char *path);

/**
 * Leaves every repo whose checkout `plan` moves although a linked worktree would break for good, `left` receiving how
 * many, so a plan made again moves none of them, and neither one this run took back already (`put_back`). What the
 * other moves need corrected first is kept for sync_correct_records.
 */
naula_status sync_leave_unmovable(sync_model *model, const sync_put_back *put_back, const naula_layout_plan *plan,
                                  size_t *left);

/** The code of a refusal for a linked worktree that fails once its clone has moved. */
extern const char SYNC_NOT_MENDED[];

void sync_put_back_release(sync_put_back *put_back);

/** Why the clone at `path` was put back, NULL where it was not. */
const char *sync_put_back_reason(const sync_put_back *put_back, const char *path);

/** Keeps `failed_move` as put back for what `why` says, and empties `why`, since the run goes on. */
naula_status sync_put_back_keep(sync_put_back *put_back, naula_refusal *why);

/**
 * Refuses a command that did everything else, where a clone was put back or a repo's category cannot be; NAULA_OK where
 * neither was.
 */
naula_status sync_refuse_unfinished(const sync_request *request, naula_refusal *refusal);

/**
 * Brings the model to the disk after `plan` stopped at `failed_move`, so the rest can be planned from there, and takes
 * the moves and link removals it got through into `done`.
 */
naula_status sync_follow_done(const char *root, sync_model *model, sync_put_back *put_back, naula_layout_plan *plan,
                              naula_refusal *refusal);

/** Has `next` make the links again that were removed for the move of a clone that was put back. */
naula_status sync_put_links_back(const sync_put_back *put_back, naula_layout_plan *next);

/**
 * Says how many repos the run clones, `checkouts[i]` being where the model's repo `i` goes and NULL for none, how large
 * their hosts state them to be, and which are above 1 GB. Nothing to clone says nothing.
 */
naula_status sync_say_clones(const sync_model *model, char *const *checkouts, int is_dry);

/**
 * Finishes the run an unfinished journal of the root records, counting what that changed in `finished_changes`; a dry run
 * is refused where there is one.
 */
naula_status sync_resume_unfinished(sync_request *request, naula_refusal *refusal);

/** Gives the last plan, once applied, the moves of those before it, as what reads it wants every move of the run. */
naula_status sync_join_moves(sync_put_back *put_back, naula_layout_plan *plan);

/** Makes each record a move rests on name its worktree, which was moved by hand, right before the plan is applied. */
naula_status sync_correct_records(sync_model *model, naula_refusal *refusal);

/**
 * Holds the plan against what stands on the disk before anything is written: a file where a folder goes refuses it, and a
 * link whose place something naula did not make has becomes a report, no CLAUDE.md importing through it, and the link
 * the repo has stays where nothing else needs its place.
 */
naula_status sync_weigh_the_disk(const char *root, naula_layout_plan *plan, naula_refusal *refusal);

/** Adds a step to the end of the plan, `target` and `content` NULL where its kind has none. */
naula_status sync_add_step(naula_layout_plan *plan, uint32_t kind, const char *path, const char *target,
                           const char *content);

/** Takes the step at `index` out of the plan. */
void sync_drop_step(naula_layout_plan *plan, size_t index);

/** Whether the checkout keeps the repo's own number or url as its origin. */
int sync_is_cloned_from(const sync_checkout *checkout, const sync_repo *repo);

/** A remote that names no home naula knows: its url without its credentials, NULL for no remote, and why it names none. */
typedef struct sync_foreign_remote {
    cli_url_names names;
    char *url;
    char *fault;
} sync_foreign_remote;

void sync_foreign_remote_release(sync_foreign_remote *foreign);

/**
 * The home and name the checkout's first remote names, `origin` before any other; NAULA_NOT_FOUND where it names none.
 * `foreign`, empty before the call or NULL, then receives what it does name, for the caller to release.
 */
naula_status sync_remote_home(const char *path, naula_home *home, char **name, sync_foreign_remote *foreign);

naula_status sync_origin_of(cli_context *context, const char *path, const naula_id *id, sync_origin *origin);
void sync_origin_release(sync_origin *origin);

/**
 * Reads everything the plan needs: the orgs the root holds, every repo of their accounts, the extra repos, the
 * checkouts and the links under the root. Any home that cannot be heard, and any listed or kept repo that got no
 * definite answer (refused, unreadable, without its branch, with an invalid repo.json, or unconfirmed), refuses the
 * whole read as `repos-unread`, each named on standard error: a plan made from part of a root would remove the links
 * of what it could not see, and a dropped org-declaring repo would drop its sub-orgs and accounts with it. So does a
 * copy or an empty repo naula recorded a link for. An `id-contested` id (two repos of one account serving it, or two
 * repos of the run carrying an id naula linked a checkout of) is held instead: no repo of it is laid out, every link to
 * its checkout counts as one naula never made so the plan keeps it, the rest of the root is read, and `held_id_count`
 * and `first_held` say so for the run to refuse once it has laid the rest out.
 */
naula_status sync_gather(cli_context *context, const sync_request *request, sync_model *model,
                         naula_refusal *refusal);

/** Names a repo or account that got no definite answer; the gather goes on, so each is named, then refuses. */
void sync_record_unread(sync_model *model, const char *code, const char *what, const naula_refusal *refusal);

/** Keeps `account` among the model's `hiding` when its listing may lack repos, and says so once a run, with why. */
naula_status sync_note_hiding(cli_context *context, sync_model *model, const naula_home *account);

/**
 * Counts each link the plan takes from a checkout it no longer knows as one naula keeps and never removes, where the
 * repo may only be hidden by the listing of an account its org names, nobody told who owns the account it was found in,
 * or custody could not settle its homes, so a plan made again keeps it; `kept` receives how many. A repo no listing of
 * the run showed is asked of custody then, and named. The links of an org being released go.
 */
naula_status sync_keep_hidden_links(cli_context *context, const sync_request *request, sync_model *model,
                                    const naula_layout_plan *plan, size_t *kept);

/**
 * Marks every repo custody admits no home of in an account the root's orgs name, and whose listed home it did not call a
 * copy or gone, as `unsettled`. One an org of the root rests on is recorded unread instead, which refuses the gather:
 * letting go of it would let go of every repo it speaks for. Run once every account is gathered, since an org found in
 * one may name another.
 */
naula_status sync_judge_unsettled(cli_context *context, sync_model *model);

const naula_verdict *sync_verdict_on(const naula_resolution *resolution, const naula_place *place);

/** What custody left open about the home and what settles it, as its file and host stand now; NULL without memory. */
char *sync_reason_of(cli_context *context, const naula_verdict *verdict);

/**
 * Why no other repo of its id may take the checkout: custody leaves its own repo open, or it is another repo, shown to this
 * run or not. NULL where nothing at all says which it was.
 */
naula_status sync_why_not_yours(cli_context *context, const sync_model *model, const sync_checkout *checkout,
                                const sync_origin *origin, char **reason);

/**
 * What custody leaves open about the homes the clone at `path` came from (sync_origin_of), or that nothing says which
 * they are, for the caller to release; NULL where it settles every one of them, dead ones included.
 */
naula_status sync_why_unsettled(cli_context *context, const sync_model *model, const char *path, char **reason);

/**
 * Asks the hosts which extra accounts of the orgs this root still holds their owner vouches for (naula_layout_input's
 * `owned_accounts`), once every repo and link is read, and only where nothing else confirms or settles the account. One
 * the host names no owner's, or a repo there gives to another org, goes to `denied`; one whose owner is unknown goes to
 * `undecided` and is held by nobody this run, and silence about it is recorded unread, which refuses the gather, where
 * something of the account is laid out. Both lists hold the entries of the org files themselves, so an account two orgs
 * list is judged for each. Anything but NAULA_OK is NAULA_OUT_OF_MEMORY.
 */
naula_status sync_gather_owned(cli_context *context, const sync_request *request, sync_model *model);

/** The org folder of a checkout at `<org folder>/repos/<folder>`, "" for a path of another shape; NULL out of memory. */
char *sync_org_folder_of(const char *checkout);

/**
 * Whether `folder`, an org folder, is the one the link naula made by the name `name` leads to, or lies in it: the links
 * name an org the root released, whose declaration this run does not read.
 */
int sync_is_below_org_folder(const naula_layout_links *links, const char *folder, const char *name);

/** An org of the run with the repo declaring it. In a list of them the first is the top org, `declaration` NULL if unread. */
typedef struct sync_named_org {
    const naula_org_declaration *declaration;
    const naula_id *declaring;
} sync_named_org;

/** The orgs of the model, pointing into it, for naula_memory_release; NULL out of memory. */
sync_named_org *sync_named_orgs(const sync_model *model);

/** The name of the org whose folder is `folder`, the top's for the root itself; NULL where it is none of `orgs`. */
const char *sync_org_name_of(const char *root, const char *folder, const sync_named_org *orgs, size_t count);

/** Whether the checkout at `<org folder>/repos/<folder>` lies in the folder of the org `name`. */
int sync_is_checkout_of_org(const char *root, const char *checkout, const sync_named_org *orgs, size_t count,
                            const char *name);

/**
 * Every account the org whose folder is `folder` names, its sub-orgs' included, each pointing into its declaration; the
 * root's own folder is the top's. None for a folder of none of `orgs`. Two orgs of one name answer both. Release the list
 * with naula_memory_release.
 */
naula_status sync_accounts_of_folder(const char *root, const char *folder, const sync_named_org *orgs, size_t org_count,
                                     const naula_home ***accounts, size_t *count);

/**
 * Calls `visit` for every place the `naula-at` of the checkout at `path` names, with NULL for one that is no place;
 * answers how many it called it for.
 */
size_t sync_visit_kept_places(const char *path, void (*visit)(void *context, const naula_place *place), void *context);

/** Whether the root released the org of this name. */
int sync_is_dropped(const sync_request *request, const char *name);

/** Whether `target` is where naula keeps a checkout, directly in a `repos`. */
int sync_is_checkout(const char *target);

/** Whether `target` is a checkout folder of `id`: it ends in `repos/<12 hex>`. */
int sync_is_checkout_of(const char *target, const naula_id *id);

/** The repo.json in the checkout at `path`, released with naula_repo_file_release; 0 when there is none to read. */
int sync_read_checkout_file(const char *path, naula_repo_file *file);

/** Adds one kept repo to the model from its reference; one its homes refuse is refused, never left out silently. */
naula_status sync_gather_extra(cli_context *context, sync_model *model, const naula_reference *reference,
                               naula_refusal *refusal);

/** Adds every checkout under `root` to the model, never entering a link, a checkout or naula's own files. */
naula_status sync_scan_checkouts(sync_model *model, const char *root);

/**
 * The push half of `naula sync`: reconciles the hosts of every adopted checkout under the root to its true version's
 * repo.json. A checkout whose hosts it could not bring there sets `incomplete` and is named on standard error; one
 * without a repo.json naula reads is left alone. A write the run before did not show stops it as `changed-since-shown`.
 */
naula_status sync_push_half(cli_context *context, const sync_request *request, int *incomplete, naula_refusal *refusal);

typedef struct sync_held sync_held;

/**
 * The accounts the orgs of the root hold, read from their declaring repos, and every account those orgs and their
 * sub-orgs name (sync_held_named); one that does not resolve holds nothing.
 * NULL only when memory ran out. Release with sync_held_release.
 */
sync_held *sync_held_gather(cli_context *context, const sync_request *request);
const naula_home *sync_held_homes(const sync_held *held, size_t *count);
const naula_home *sync_held_named(const sync_held *held, size_t *count);
void sync_held_release(sync_held *held);

/** Whether the model holds a repo with this id. */
int sync_model_holds(const sync_model *model, const naula_id *id);

/** Edits of what `.naula.json` will hold, each copying what it adds. */
naula_status sync_root_add_held(naula_root_file *file, const naula_reference *reference);
naula_status sync_root_add_extra(naula_root_file *file, const naula_reference *reference);
naula_status sync_root_drop(naula_root_file *file, const char *name);
void sync_root_remove_added(naula_root_file *file, size_t index);
void sync_root_undrop(naula_root_file *file, const char *name);

/** The plan's input over the model; valid while the model is. */
naula_status sync_input(const sync_request *request, sync_model *model, naula_layout_input *input);

void sync_model_release(sync_model *model);

/**
 * Plans, clones what is missing, and applies, writing nothing when the plan is refused, all under the root's lock,
 * taken before the first write unless `root_held` says the command holds it already. A link naula made where a clone goes,
 * or above it, is removed right before that clone, in a journal of its own. `rules_files` ends holding every
 * org `CLAUDE.md` the final plan writes and `rules_contents` what it writes there; with `plan_only` the run stops
 * there, having applied and cloned nothing. With `reconcile` the push half runs first, under the same lock, and a
 * checkout whose hosts it left unmatched refuses the run as `reconcile-incomplete` once the root is laid out.
 * A clone put back does not stop it: the command does what it still has to, then ends on sync_refuse_unfinished.
 */
naula_status sync_run(cli_context *context, sync_request *request, naula_refusal *refusal);

void sync_rules_files_release(sync_request *request);

/**
 * Whether the plan takes everything out of `folder`: each entry is a checkout it moves, a link or file it removes, or a
 * folder naula makes or the plan takes from, of which the same holds. A missing folder has nothing left.
 */
naula_status sync_all_leaves(const naula_layout_plan *plan, const char *folder, int *leaves);

/** Whether the plan moves or removes anything below `folder`. */
int sync_is_taken_from(const naula_layout_plan *plan, const char *folder);

/** Removes `folder`, of which sync_all_leaves holds, from the inside out by steps before the one at `at`, which it moves on. */
naula_status sync_remove_left(naula_layout_plan *plan, const char *folder, size_t *at);

/**
 * Has the plan clear every org folder all checkouts leave for another org folder, and that it lays nothing out in: the
 * CLAUDE.md there while it holds what the plan writes in the new folder, `repos` and the folder itself, each only once
 * empty. Moves of this run that are done already, in `request->put_back`, count as the plan's own.
 */
naula_status sync_plan_left_org_folders(const sync_request *request, naula_layout_plan *plan);

/** Names each org folder the applied plan was to remove and that something naula did not make still holds. */
void sync_say_kept_org_folders(const naula_layout_plan *plan);

/** The root a command acts on: `--root`, or the nearest folder above the working one holding `.naula.json`. */
naula_status sync_find_root(const cli_arguments *arguments, char **root, naula_refusal *refusal);

/** Whether `folder` holds a `.naula.json`, not counting one that lists `quiet` folders and names no top org. */
naula_status sync_holds_root(const char *folder, int *found);

/** The nearest folder at or above the absolute `start` that is a root; NAULA_NOT_FOUND when there is none. */
naula_status sync_find_root_above(const char *start, char **root);

/** The nearest folder at or above the absolute `start` holding any `.naula.json`; NAULA_NOT_FOUND when there is none. */
naula_status sync_find_root_file_above(const char *start, char **root);

void sync_request_release(sync_request *request);

/** Finds the root, reads its `.naula.json` and opens the context, for every command acting on a root. */
naula_status sync_open_root(const cli_arguments *arguments, cli_context *context, sync_request *request,
                            naula_refusal *refusal);

/** The name of the org the repo `reference` names declares, refused `not-an-org` for a repo that declares none. */
naula_status sync_org_name(cli_context *context, const naula_reference *reference, char **name,
                           naula_refusal *refusal);

/** The checkout under `root` of the repo `id_text` (`git:<hex>`) names, by its history; NAULA_NOT_FOUND for none. */
naula_status sync_find_checkout(const char *root, const char *id_text, char **path);

/**
 * Runs the org change gate (spec 7.6) for every org the root holds by reference whose declaring repo it holds a
 * checkout of, the true tip fetched into that checkout, and prints each outcome: `org-change-pending` with why, or what
 * applies. `--accept-org <org>` accepts one. Outcomes are written to `say`: the helper names stderr, since its stdout
 * is git's. Release with sync_gate_release.
 */
naula_status sync_gate_open(cli_context *context, const sync_request *request, FILE *say, sync_gate **gate,
                            naula_refusal *refusal);

/**
 * Judges the org the declaring repo `id` declares, from `resolution`, unless the gate judged it already: how the gate
 * reaches a sub-org with a declaring repo of its own, found in a held account.
 */
naula_status sync_gate_judge(cli_context *context, const sync_request *request, sync_gate *gate, const char *id,
                             const naula_resolution *resolution, naula_refusal *refusal);

/**
 * The declaration the root works from for the org `declaring_id` declares: `tip` while its change applies, else the
 * applied state's gated members beside the tip's ungated ones (spec 7.6), or nothing held where no applied state can be
 * read.
 */
const naula_org_declaration *sync_gate_declaration(const sync_gate *gate, const char *declaring_id,
                                                   const naula_org_declaration *tip);

/**
 * The declaration a pending org is held to, its declaring repo's file at the applied state (NULL where it cannot be
 * read), with `pending` set; NULL and 0 for an org whose change applies.
 */
const naula_org_declaration *sync_gate_applied(const sync_gate *gate, const char *declaring_id, int *pending);

int sync_gate_any_pending(const sync_gate *gate);

/**
 * Records the true tip of every org whose change applied, once the run's writes are done. A run that never ran the org
 * moves (`moves_ran` 0) records only the orgs it trusted on first use: an applied state recorded without the moves it
 * asks for would leave them for no later run to carry.
 */
naula_status sync_gate_record(sync_gate *gate, const sync_request *request, int moves_ran, naula_refusal *refusal);

size_t sync_gate_org_count(const sync_gate *gate);

/**
 * The org the gate judged at `index` when its change applies this run by his signature or an acceptance: its declaring
 * repo's id, its declaration at the applied state and at the tip, and whether no account needs naming
 * (`signed_change`: signed, or accepted with --accept-org). 0 for an org whose change does not apply.
 */
int sync_gate_moving(const sync_gate *gate, size_t index, const char **declaring_id,
                     const naula_org_declaration **applied, const naula_org_declaration **tip, int *signed_change);

/**
 * Holds the org `declaring_id` declares at its applied state for the rest of the run, as a pending change is, so its
 * placements keep resolving where its repos are served and the tip is not recorded as applied (spec 7.4 gate 6).
 */
naula_status sync_gate_hold_back(sync_gate *gate, const char *declaring_id);

/**
 * The org the gate judged at `index`: its declaring repo's id, the declaration at the tip, and at the applied state
 * where the tip may still ask for moves from it (a pending, signed or accepted change), else NULL. 0 for an org taken
 * on first use, or whose tip the gate could not keep.
 */
int sync_gate_org_at(const sync_gate *gate, size_t index, const char **declaring_id,
                     const naula_org_declaration **applied, const naula_org_declaration **tip);

/**
 * Whether every repo the org's placements at `tip` take is served there: no source account of a move from the
 * placements at `applied` still lists a repo that move would carry, one that no longer exists listing none. A source
 * the host does not answer for, a toggle, or more moves than a run carries answer no.
 */
int sync_org_hosts_hold(cli_context *context, const naula_org_declaration *applied, const naula_org_declaration *tip);

/**
 * While `viewing`, the org `declaring_id` declares is read at its applied state as a pending one is, so a gather sees its
 * repos where they are served before a move; its outcome is unchanged.
 */
naula_status sync_gate_view_applied(sync_gate *gate, const char *declaring_id, int viewing);

/**
 * Carries every applied org change that moves accounts to the hosts with naula_reconcile_org (spec 7.4), before the
 * push half. A move that waits, or that this machine may not make, holds its org back at the applied state and is
 * written to `say` as a note; one a host refused sets `incomplete`.
 */
naula_status sync_org_moves(cli_context *context, const sync_request *request, FILE *say, int *incomplete,
                            naula_refusal *refusal);

/**
 * What carrying the org `name` from `applied` to `tip` would move, as the text of one `org-move-pending` note (spec
 * 7.4 gate 3): each planned move's kind and accounts, with the repos its source account lists, a toggle's only those
 * of its sub-org by `model`'s membership, or with no gathered `model` the ids its `members` list. `text` is NULL when
 * the change moves nothing; a listing the host does not answer refuses `home-unheard`.
 */
naula_status sync_org_move_describe(cli_context *context, const char *name, const naula_org_declaration *applied,
                                    const naula_org_declaration *tip, const sync_model *model, char **text,
                                    naula_refusal *refusal);

/** Whether the org `declaring_id` declares waits on an org change this run. */
int sync_gate_pending(const sync_gate *gate, const char *declaring_id);

/**
 * Whether the root accepted `account` for the sub-org entry `suborg` of the org `declaring_id` declares: kept beside
 * that org's applied state in the secrets place, or accepted by this run.
 */
int sync_gate_accepts(const sync_gate *gate, const char *declaring_id, const char *suborg, const naula_home *account);

/** Every accepted sub-org account, as the layout takes them; release `list` with naula_memory_release. */
naula_status sync_gate_accepted_list(const sync_gate *gate, naula_layout_accepted **list, size_t *count);

/**
 * For each org whose change applies this run, drops the accepted accounts its tip no longer places for that sub-org,
 * and accepts each own-placement account of a sub-org the change adds or changes against the applied state: every such
 * one when a listed key signed it or `--accept-org` accepted it, else those `--accept-account` names. An account the
 * applied state already named, as at trust on first use, is never accepted by another change, and ownership alone
 * never accepts one. Nothing is recorded until sync_gate_record records the applied state, in the same step.
 */
naula_status sync_gate_accept_suborg_accounts(sync_gate *gate, const cli_context *context);

/**
 * The name an org named `name` at its applied state goes by once this run applies its declaring repo's change, NULL
 * when no org applying a change this run was so named or the change keeps the name.
 */
const char *sync_gate_renamed(const sync_gate *gate, const char *name);

void sync_gate_release(sync_gate *gate);

/**
 * Every refusal a members commit for `suborg` can meet, run before anything is made: the declaring repo's checkout
 * missing or unclean, the sub-org unknown to it, its working branch not checked out, and, where the commit would be
 * signed, a key git cannot sign with.
 */
naula_status cli_org_commit_ready(const char *root, const char *declaring_id, const char *suborg,
                                  naula_refusal *refusal);

/**
 * `naula org commit`'s path, the only writer of the `Naula-Org` trailer (spec 7.6): commits the declaring repo
 * `declaring_id`'s repo.json in its checkout under `root`, signed, onto its working branch, refusing a change outside
 * its `org` member. With `member_id` it first adds that id to the `members` of the sub-org `suborg`, a change the gate
 * does not cover, committed signed only where the signers list names a key and put back if the commit fails. `naula
 * new` and `naula adopt` in a sub-org call it for the id they add.
 */
naula_status cli_org_commit(const char *root, const char *declaring_id, const char *org_name, const char *suborg,
                            const char *member_id, naula_refusal *refusal);

#endif
