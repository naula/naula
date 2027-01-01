#ifndef NAULA_LAYOUT_H
#define NAULA_LAYOUT_H

/**
 * The layout of a root, derived and never written: which folder every org and every repo becomes, as a plan of steps
 * that nothing here carries out. Every struct is read only up to its `size`; the caller sets it. An array of structs
 * is read at the stride of this header's `sizeof`, whatever `size` its elements carry.
 *
 * Every path is absolute (`/`, or a drive letter and a separator) with no empty, `.` or `..` segment and no `:`
 * past the drive, or the input is refused as `layout-input-invalid`; the root is a folder, never `/` or a whole drive.
 * A checkout's `current_path` must name the real folder, never a link to it or a path through one: the plan cannot
 * see the disk, so it leaves alone every checkout at or below an `existing_links` path. A link without
 * `made_by_naula` at or above any path the plan would write, make, move to, remove or import through makes that step
 * `path-occupied`: it is skipped with everything below it, and the plan is refused when the link holds an org or
 * `repos` folder. The applier checks every component of both a step's `path` and its `target` below the root and
 * refuses a step that reaches through a link, except the link a MAKE_LINK replaces or a REMOVE_LINK removes.
 *
 * The trust model rests on `naula_layout_repo.homes`: an org holds an account because a repo is homed there, so
 * `homes` must be the homes custody admitted at the repo's true tip, each the account the host answered for that very
 * repository by number, never the `homes` text of a repo.json, which anyone can write. Task 15's reader fills it so.
 */

#include <stddef.h>
#include <stdint.h>

#include "naula/home.h"
#include "naula/id.h"
#include "naula/repo_file.h"
#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * One repo the root may hold, as its hosts and its checkout show it. `homes` are its provider-verified homes, every one
 * equal (see the top of this header); with none, or a `local:` id, it is a repo with no home. Its org is the one that
 * holds the accounts of its homes, the deepest where they lie in one org tree; homes in two orgs that are not one tree
 * give it no place and are reported `homes-in-two-orgs` (spec 8.3). `current_path` is where its checkout is now,
 * NULL when it is not cloned; a held repo whose checkout is outside the root is left alone and reported
 * `path-outside-root`. An `archived` repo is laid out as any other, with its link in `archive` whatever its
 * `category`; naula removes no clone.
 * `member_of` is the `org.memberOf` of its repo.json, NULL when it states none: it confirms the accounts of `homes`,
 * and no other, for the org the referenced repo declares. `left_code`, NULL for every other repo, leaves the repo as it
 * is, for the reason `left_why`, as when custody cannot tell its homes: it is never taken for one with no home, it is
 * neither moved, cloned nor removed, gets no link, and is reported under that code; the caller keeps the links it has,
 * marked as `kept_for_hidden`. `category` is the folder below its org's
 * folder its link goes in, one name or several joined by `/`, NULL for the org's folder itself. One that cannot be a
 * folder there, that makes the link a longer path than every system takes, or that leads through the link of another repo
 * leaves its repo alone out, reported `category-invalid`: a checkout stays where it is, the repo gets no link, and keeps
 * one it has that nothing else needs the place of. Where that folder holds the link of a repo already and the repo named
 * like it has none there, that one is left out instead, alone, reported the same way with the folder. A repo whose link
 * finds its place taken keeps the one it has the same way. `not_downloaded` says the repo is not to be cloned: without
 * a checkout it gets nothing, and one that is there is laid out as any other. First shape ends at `current_path`; a
 * struct without `adopted` is read as adopted, one without `member_of` confirms nothing, one without `left_why` is laid
 * out, and one without `category` or `not_downloaded` has none and is downloaded.
 */
typedef struct naula_layout_repo {
    uint32_t size;
    naula_id id;
    char *name;
    char **topics;
    size_t topic_count;
    naula_home *homes;
    size_t home_count;
    int archived;
    char *current_path;
    int adopted;
    const naula_reference *member_of;
    const char *left_code;
    const char *left_why;
    const char *category;
    int not_downloaded;
} naula_layout_repo;

/**
 * `top` is the root's top org and `orgs` the other orgs it holds; `dropped` names orgs, a sub-org included, that the
 * root leaves out (the top org is never dropped). `top_repository` and `org_repositories[i]` are the ids of the repos
 * declaring `top` and `orgs[i]`, which is how an org's `parent` and its rules file are found. `extra` are single repos
 * kept from accounts no held org owns, `extra_orgs[i]` naming the org `extra[i]` is kept in, NULL meaning the top
 * org. `existing_links` are the links found under the root, each `path` pointing at `target`. Only one marked
 * `made_by_naula` is ever removed, and only when the plan does not make it again; one that is not marked is never
 * written through, as the top of this header says. Links are removed before any folder is made, so one naula made
 * where an org, checkout or category folder now goes is gone first; a marked one the plan cannot remove counts as
 * unmarked for every folder the plan makes at or below it. Task 14 must record every link it makes, in its journal or
 * root file, and pass that record back as the flag. First shape ends at `existing_link_count`. `accepted_accounts`,
 * appended and read only when `size` covers `accepted_account_count`, are the sub-org accounts the root accepted, or
 * found a listed key signed: the sub-org entry `suborg` of the org `declaring` declares holds `account` when it places
 * its repos there by its own placement, never `"in": "parent"` and never in one its parent names, with no `memberOf`
 * written (spec 8.2.1 rule 6). No other org or sub-org naming that account holds it by the entry. `owned_accounts`,
 * appended and read only when `size` covers `owned_account_count`, are the accounts an org declared by its own repo
 * holds because their owner is that repo's owner too; never one a sub-org entry names.
 *
 * An org holds an account it names when any repo with its declaring repo's id is homed there (for a sub-org entry, the
 * repo that lists it), when a repo homed there names that declaring repo in `member_of`, or when `owned_accounts` says
 * so; any other account it names is reported `account-not-owned` and ignored. A `member_of` naming no repo that
 * declares a held org is reported `member-of-unknown`, one whose org does not name its account `member-of-unlisted`,
 * and one naming an org left out `org-name-taken`; none confirms anything. When two orgs claim one account, a declaring
 * repo homed there beats a confirmation, which is reported `member-of-contested`; two confirmations hold neither, both
 * reported; an owned account gives way to either and two orgs owning one hold neither, reported the same; a sub-org
 * entry naming the account of the repo that declares it gives way, reported `suborg-lists-parent-account`; two
 * declaring repos refuse the plan. An org nests under its `parent` only when its declaring repo is homed in an account
 * the parent's own declaring repo is homed in (a confirmation never counts here), or the parent lists its name and that
 * repo is homed in an account the entry names; otherwise it is laid out under the root and reported
 * `parent-not-listing`, and the parent's entry stays. An org at the root by default or refused by its parent never
 * takes the folder of an entry or an accepted org or a folder naula keeps: it is left out and
 * reported `org-name-taken`; two orgs of equal standing refuse the plan as `name-collides`. An org folder always takes
 * a repo's link path, whatever the org's standing, since a repo's name never decides the tree: the repo gets no link,
 * reported `name-collides`. Two `orgs` from one declaring repo with different declarations refuse the input as
 * `layout-input-invalid`; an identical one is kept once. A listed sub-org whose declaration the entry accepts is nested
 * by the entry and takes its members from its own declaration, reported `suborg-declares-itself`.
 */
/**
 * A link found under the root. `made_by_naula` is set only from naula's own record of the links it made (task 14's
 * journal or root file), never inferred from where the link sits or what it points at: a link without it is never
 * removed, so a first sync with no record removes nothing. First shape ends at `made_by_naula`; `kept_for_hidden`,
 * appended, says that a link not marked so is one naula made and the caller keeps, since the repo it is for may only be
 * hidden from the credential in use, who owns its account is unknown, or custody could not settle its homes: what it is
 * in the way of is then told that, not that naula never made it.
 */
typedef struct naula_layout_link {
    uint32_t size;
    char *path;
    char *target;
    int made_by_naula;
    int kept_for_hidden;
} naula_layout_link;

/** One sub-org account the root accepted, matched on all three members. First shape ends at `account`. */
typedef struct naula_layout_accepted {
    uint32_t size;
    const naula_id *declaring;
    const char *suborg;
    const naula_home *account;
} naula_layout_accepted;

/**
 * One account the credential in use owns together with the account the org `declaring` declares is served from, as the
 * caller asked the hosts; no repo it read there may declare or name another org. First shape ends at `account`.
 */
typedef struct naula_layout_owned {
    uint32_t size;
    const naula_id *declaring;
    const naula_home *account;
} naula_layout_owned;

typedef struct naula_layout_input {
    uint32_t size;
    const char *root;
    const naula_org_declaration *top;
    const naula_org_declaration *orgs;
    size_t org_count;
    const char *const *dropped;
    size_t dropped_count;
    const naula_layout_repo *repos;
    size_t repo_count;
    const naula_reference *extra;
    size_t extra_count;
    const naula_id *top_repository;
    const naula_id *org_repositories;
    const char *const *extra_orgs;
    const naula_layout_link *existing_links;
    size_t existing_link_count;
    const naula_layout_accepted *accepted_accounts;
    size_t accepted_account_count;
    const naula_layout_owned *owned_accounts;
    size_t owned_account_count;
} naula_layout_input;

/**
 * Enums append only. 6 removed a clone, which naula never does, so a plan that holds it is refused, and so is an unfinished
 * journal.
 */
typedef enum naula_layout_step_kind {
    NAULA_MAKE_FOLDER = 1,
    NAULA_WRITE_FILE = 2,
    NAULA_MAKE_LINK = 3,
    NAULA_MOVE_CHECKOUT = 4,
    NAULA_REMOVE_LINK = 5,
    NAULA_REPORT = 7,
    NAULA_REMOVE_FOLDER = 8,
    NAULA_REMOVE_FILE = 9
} naula_layout_step_kind;

/**
 * One step, each meant to be compared with the disk before it changes anything, so a plan from a laid-out root
 * changes nothing:
 * - MAKE_FOLDER `path` makes the folder if it is missing.
 * - MOVE_CHECKOUT moves the checkout at `path` to `target`; the applier refuses when `path` is a link.
 * - REMOVE_LINK removes the link at `path` only while it is a link to `target`, never what it points at. Only a link
 *   naula's record says it made is removed, and of those only one at an org folder's top, in its `archive`, or in folders
 *   below it none of which is reserved or a laid-out org (a category nothing answers any more is named nowhere),
 *   pointing at a checkout folder (twelve lowercase hex, or `local-...`) directly in that org folder's `repos`, or one at
 *   its top pointing at an org's folder (twelve lowercase hex) directly in its `orgs`, and
 *   outside every checkout, never at or above a `current_path`. Task 14 removes it only after verifying that `path`
 *   is a reparse point or symlink whose target is exactly the recorded one, and never falls back to removing a folder.
 * - REMOVE_FOLDER removes the folder at `path` only where it is empty, and leaves it where anything is in it. It is one
 *   a removed link lay in, and nothing the plan makes or keeps needs it.
 * - REMOVE_FILE removes the file at `path` only while it holds exactly `content`. naula_layout_plan_make makes none; a
 *   caller that knows what naula wrote there adds it.
 * - WRITE_FILE gives the file at `path` exactly `content`, and replaces only a text naula wrote there itself.
 * - MAKE_LINK makes `path` a link to `target`, replacing only a link.
 * - REPORT names what the layout left alone: `code`, the repo or org at `path`, another one involved at `target` or
 *   NULL, and `content` saying why. `unadopted`, `not-held`, `path-outside-root` and `suborg-declares-itself` are
 *   notes; every other code is a refusal, `under-existing-link` among them.
 * First shape ends at `code`.
 */
typedef struct naula_layout_step {
    uint32_t size;
    uint32_t kind;
    char *path;
    char *target;
    char *content;
    char code[64];
} naula_layout_step;

/** First shape ends at `step_count`. */
typedef struct naula_layout_plan {
    uint32_t size;
    naula_layout_step *steps;
    size_t step_count;
} naula_layout_plan;

/**
 * Derives the plan for `input`, its steps in the order they are to run: link removals, the folders they
 * empty, org and `repos` folders, moves, category and archive folders, the org `CLAUDE.md` files, links, then reports.
 * A repo it cannot place safely is reported and left where it is; the whole plan is refused only when the org tree itself is undefined:
 * `account-held-twice`, `parent-cycle`, `name-collides` or `name-invalid` for an org folder, and
 * `path-occupied` for a checkout, or a link the plan does not remove first, at or above an org or `repos` folder. A
 * struct smaller than its first shape is refused as `layout-input-invalid`. On anything but NAULA_OK the plan is left
 * empty.
 */
naula_status naula_layout_plan_make(const naula_layout_input *input, naula_layout_plan *plan, naula_refusal *refusal);

void naula_layout_plan_release(naula_layout_plan *plan);

#ifdef __cplusplus
}
#endif

#endif
