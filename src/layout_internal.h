#ifndef NAULA_LAYOUT_INTERNAL_H
#define NAULA_LAYOUT_INTERNAL_H

#include <stddef.h>

#include "naula/layout.h"

#define LAYOUT_NONE ((size_t)-1)

/**
 * Link removals come first, so a link naula made is gone before a folder is made where it was or below it, and the folders
 * they empty follow, so a link may go where one was.
 */
typedef enum layout_phase {
    LAYOUT_PHASE_LINK_REMOVALS = 1,
    LAYOUT_PHASE_FOLDER_REMOVALS = 2,
    LAYOUT_PHASE_TREE_FOLDERS = 3,
    LAYOUT_PHASE_MOVES = 4,
    LAYOUT_PHASE_LINK_FOLDERS = 5,
    LAYOUT_PHASE_FILES = 6,
    LAYOUT_PHASE_LINKS = 7,
    LAYOUT_PHASE_REPORTS = 8
} layout_phase;

typedef struct layout_entry {
    int phase;
    size_t order;
    naula_layout_step step;
} layout_entry;

typedef struct layout_builder {
    layout_entry *entries;
    size_t count;
    size_t capacity;
} layout_builder;

naula_status layout_add(layout_builder *builder, int phase, size_t order, naula_layout_step_kind kind,
                        const char *path, const char *target, const char *content);
naula_status layout_report(layout_builder *builder, const char *code, const char *path, const char *target,
                           const char *format, ...);
void layout_builder_release(layout_builder *builder);

/** ASCII case folded, since the folder names a layout accepts are ASCII and Windows and macOS fold their case. */
int layout_same_name(const char *left, const char *right);
/** Names an org folder keeps for naula and Claude Code, so no repo, category or org may take them. */
int layout_is_reserved(const char *name);
/** Whether a category may name the folder `name`, one segment of it. */
int layout_is_folder_of_links(const char *name);
char *layout_join(const char *parent, const char *name);
char *layout_concatenate(const char *first, const char *second);
/** Whether `inner` is `outer` or below it, case folded and either separator, so a doubt counts as a clash. */
int layout_path_encloses(const char *outer, const char *inner);
int layout_path_strictly_encloses(const char *outer, const char *inner);
int layout_path_equal(const char *left, const char *right);
/** 1 for `/`, 3 for a drive letter, a colon and a separator, 0 for a path that is not absolute. */
size_t layout_filesystem_root_length(const char *path);
/** An absolute path with no empty, `.`, `..` or colon-holding segment and no trailing separator. */
int layout_is_clean_absolute(const char *path);
/** Whether every segment of the relative `path` is a name Windows holds as itself, see windows_name_is_safe. */
int layout_is_portable_relative(const char *path);
const char *layout_basename(const char *path);
/**
 * The folder of an org in the `orgs` of its parent's: the one naula_id_folder names after its own declaring repo, or for a
 * `suborgs` entry, where `own` is NULL, twelve hex digits of the sha256 of the repo `declaring` it and its name, the two
 * it is known by.
 */
void layout_org_folder_name(const naula_id *own, const naula_id *declaring, const char *name, char folder[13]);
/**
 * The line importing `imported` into the CLAUDE.md of the org folder `folder`, both below `root`: relative within that
 * folder and absolute out of it, since `..` leads elsewhere where the org folder is reached through its link.
 */
char *layout_import_line(const char *root, const char *folder, const char *imported);
/** The path a line of layout_import_line imports, NULL out of memory. */
char *layout_imported(const char *folder, const char *line);
char *layout_relative(const char *from, const char *to);
const char *layout_below_root(const char *root, const char *path);
int layout_same_repository(const naula_id *left, const naula_id *right);
int layout_reference_names(const naula_reference *reference, const naula_id *id, const naula_home *home);

/** Whether a `url` reference names one of `repo`'s homes, by that url. */
int layout_reference_names_repo(const naula_reference *reference, const naula_layout_repo *repo);

/** Whether one of `repo`'s homes is in `account`: the same provider, host and account. */
int layout_repo_homed_in(const naula_layout_repo *repo, const naula_home *account);

/**
 * `rules_repository` is the repo that declares the org: an account any input repo with that id is homed in is held
 * without confirmation, and a `memberOf` names that repo to confirm another account. `not_listing` marks an org laid
 * out under the root because its parent does not accept it; `accepted` one that is the top org, a `suborgs` entry or
 * nested by its parent's agreement, which outranks an org at the root by default; `replaces_entry` one that takes the
 * place of its parent's
 * `suborgs` entry of the same name. `set_aside[i]`, once the tree is built, is why the claim on the declaration's
 * account `i` gave way to another org's, 0 while the claim stands. `folder` is `<parent folder>/orgs/<12 hex>`, or the root
 * for the top org, and `link`, NULL for the top org, the link to it by the org's name; `shown` names the org the way a
 * person goes, by the links alone.
 */
typedef struct layout_org {
    const naula_org_declaration *declaration;
    const naula_id *repository;
    const naula_id *rules_repository;
    size_t parent;
    int nested;
    int is_top;
    int not_listing;
    int replaces_entry;
    int accepted;
    unsigned char *set_aside;
    char *folder;
    char *repos_folder;
    char *link;
    char *shown;
} layout_org;

/** A repo's `memberOf`, `declaring` the held repo it names, NULL when it names none that declares a held org. */
typedef struct layout_confirmation {
    const naula_layout_repo *repo;
    const naula_id *declaring;
} layout_confirmation;

/**
 * An org left out because something accepted owns its folder: `owner` says what, and the report names the folder it
 * would have taken under `parent`. `repository` is its declaring repo, so a `memberOf` naming it is told apart.
 */
typedef struct layout_left_out {
    const naula_org_declaration *declaration;
    const naula_org_declaration *parent;
    const naula_id *repository;
    const char *owner;
} layout_left_out;

/** What the plan does with a link of the input it does not make again. KEPT is one of a repo that gets no other. */
typedef enum layout_link_fate { LAYOUT_LINK_LASTING = 0, LAYOUT_LINK_REMOVABLE = 1, LAYOUT_LINK_KEPT = 2 } layout_link_fate;

typedef struct layout_tree {
    const naula_layout_repo *repos;
    size_t repo_count;
    char *root;
    layout_org *orgs;
    size_t count;
    size_t capacity;
    layout_confirmation *confirmations;
    size_t confirmation_count;
    const naula_layout_accepted *accepted_accounts;
    size_t accepted_account_count;
    const naula_layout_owned *owned_accounts;
    size_t owned_account_count;
    layout_left_out *left_out;
    size_t left_out_count;
    unsigned char *removable_links;
} layout_tree;

/**
 * `removable_links[i]`, set by the plan once the tree is built, is the layout_link_fate of `existing_links[i]`: a removable
 * one goes before the plan makes any folder.
 */
naula_status layout_tree_build(const naula_layout_input *input, layout_tree *tree, layout_builder *builder,
                               naula_refusal *refusal);
void layout_tree_release(layout_tree *tree);
size_t layout_tree_account_owner(const layout_tree *tree, const naula_home *home);
/** The one laid-out org called `name`; LAYOUT_NONE for none, and for two, which `ambiguous` tells apart. */
size_t layout_tree_named(const layout_tree *tree, const char *name, int *ambiguous);
/** The deepest org whose folder holds `path`, the top org when none does. */
size_t layout_tree_enclosing(const layout_tree *tree, const char *path);
/** The link of the org that goes at `path`, NULL when none does. */
const char *layout_tree_org_link_at(const layout_tree *tree, const char *path);
/** The org folder, its link or its `repos` at or below `path`, NULL when there is none. */
const char *layout_tree_folder_within(const layout_tree *tree, const char *path);
/**
 * `member-of-unknown`, `member-of-unlisted`, or `org-name-taken` for an org left out, when `repo`'s `memberOf` confirms
 * nothing; NULL otherwise.
 */
const char *layout_tree_confirmation_problem(const layout_tree *tree, const naula_layout_repo *repo);

typedef enum layout_note {
    LAYOUT_NOTE_NAME_INVALID = 1u << 0,
    LAYOUT_NOTE_OUTSIDE_ROOT = 1u << 1,
    LAYOUT_NOTE_ORG_UNKNOWN = 1u << 2,
    LAYOUT_NOTE_HOMES_IN_TWO_ORGS = 1u << 3,
    LAYOUT_NOTE_LEFT = 1u << 4
} layout_note;

/**
 * Where one repo goes. `stays` means it is left exactly where it is: not moved or linked. `category_problem`, NULL for
 * none, is why its category gives it no link, with `category_other` the path of what is in its way, NULL for none.
 * `is_newcomer` says that `category_other` is instead the folder of links its own link would take the place of.
 * `is_link_refused` says that something else is where its link goes.
 */
typedef struct layout_placement {
    const naula_layout_repo *repo;
    size_t org;
    int homeless;
    int stays;
    unsigned notes;
    char *checkout;
    char *link;
    const char *category_problem;
    char *category_other;
    int is_newcomer;
    int is_link_refused;
    size_t order;
} layout_placement;

typedef struct layout_placements {
    layout_placement *items;
    size_t count;
} layout_placements;

int layout_repo_is_adopted(const naula_layout_repo *repo);
/** Whether the caller leaves the repo as it is, under `left_code` for `left_why`. */
int layout_repo_is_left(const naula_layout_repo *repo);
const naula_reference *layout_repo_member_of(const naula_layout_repo *repo);
const char *layout_repo_category(const naula_layout_repo *repo);
int layout_placement_moves(const layout_placement *placement);
int layout_placement_has_link(const layout_placement *placement);
/**
 * Joins the folders of `category` to `folder`, the org's own, which it releases and replaces. Where one of them cannot be,
 * `placement` holds the problem and `folder` no answer; it is NULL only where memory ran out.
 */
naula_status layout_enter_category(const layout_tree *tree, layout_placement *placement, const char *category,
                                   char **folder);
/** Leaves the placement out where its link, which it has, is too long a path. */
naula_status layout_check_link_length(layout_placement *placement);
/**
 * Of a repo and those whose category leads through its link, leaves out the repo where one of theirs is on the disk and
 * its own is not, and else those.
 */
naula_status layout_settle_categories(const naula_layout_input *input, const layout_tree *tree,
                                      layout_placements *placements);
naula_status layout_report_category(const layout_placement *placement, layout_builder *builder);
/** Keeps the link of a repo that gets no other, unless something the plan makes goes there, above or below. */
void layout_keep_links_left_out(const naula_layout_input *input, layout_tree *tree, const layout_placements *placements);
/** Removes each folder between `link`, which the plan removes, and the org folder `top` that nothing needs any more. */
naula_status layout_empty_folders(const naula_layout_input *input, const layout_tree *tree,
                                  const layout_placements *placements, const char *link, const char *top,
                                  layout_builder *builder);
naula_status layout_place(const naula_layout_input *input, const layout_tree *tree, layout_placements *placements,
                          naula_refusal *refusal);
naula_status layout_refuse_collisions(layout_placements *placements, layout_builder *builder);
/**
 * The link naula has no record of making at `path` or above it, NULL when there is none. Whatever the plan writes,
 * makes, moves to or imports through there would land wherever that link points.
 */
const naula_layout_link *layout_unrecorded_link_over(const naula_layout_input *input, const char *path);
/** The link at `path` or above it that is still there when the plan makes folders: unrecorded, or one it keeps. */
const naula_layout_link *layout_lasting_link_over(const naula_layout_input *input, const layout_tree *tree,
                                                  const char *path);
/**
 * Leaves alone a checkout sitting where naula puts its own links and folders, since that path may be a link, and one
 * whose checkout folder is reached through a link naula has no record of making.
 */
naula_status layout_guard_naula_paths(const naula_layout_input *input, const layout_tree *tree,
                                      layout_placements *placements, layout_builder *builder);
naula_status layout_order_moves(layout_placements *placements, layout_builder *builder);
const char *layout_placement_name(const layout_placement *placement);
/** Where a report names a repo: where it will be once the plan has run. */
const char *layout_placement_subject(const layout_placement *placement);
/** layout_placement_subject, or the repo's name, or its id, so a report never names nothing. */
const char *layout_placement_reported_at(const layout_placement *placement);
void layout_placements_release(layout_placements *placements);

/**
 * Where a plan of `input` puts the checkout of its repo at `index`; NULL in `checkout` for a repo it lays out nowhere, as
 * one no org holds, one that is left, and each of two that carry one id.
 */
naula_status layout_checkout_of(const naula_layout_input *input, size_t index, char **checkout, naula_refusal *refusal);

/**
 * The org a repo is laid out in, NULL for one no org holds, one without a home and one that is left or lies outside the
 * root. `folder` is the folder of that org and `shown` its path by the links alone. `serves_the_org` marks the repo that declares an org or holds its rules,
 * which no layout can do without.
 */
typedef struct layout_holding {
    const naula_org_declaration *org;
    char *folder;
    char *shown;
    int serves_the_org;
} layout_holding;

/** Answers in `holdings` one for each repo of `input`, empty on anything but NAULA_OK. Release each `folder` and `shown`. */
naula_status layout_holdings_of(const naula_layout_input *input, layout_holding *holdings, naula_refusal *refusal);

#endif
