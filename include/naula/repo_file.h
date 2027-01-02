#ifndef NAULA_REPO_FILE_H
#define NAULA_REPO_FILE_H

/**
 * repo.json, format 4, the one a repo's own file is in. Formats 2 and 3 name a place by text with no address and are read
 * in commits of the past alone, by naula_repo_file_parse_past. Every struct here is read only up to its `size`; the caller sets the outer `size` and the parser sets every nested one. Adoption is
 * gradual: a repo with no repo.json is unadopted, which only the caller can see, so naula_repo_file_parse never answers
 * NAULA_NOT_FOUND and that answer stays free to mean "no file".
 */

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "naula/home.h"
#include "naula/metadata.h"
#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Another repo: an `id` with the places `at` to start looking, or a `url` alone. A `url` is accepted everywhere a
 * reference is, `parent`, `hold` and `memberOf` included, since naming a repo by url is warned and never an error; a
 * `local:` id and an id with segments are refused in `parent`, `hold` and `memberOf`, which name a whole rules repo
 * that a home must confirm. In a file read by
 * naula_repo_file_parse_format_one, `id` is the format 1 text verbatim, segments included, and `at` its forge number.
 * First shape ends at `at_count`.
 */
typedef struct naula_reference {
    uint32_t size;
    char *id;
    char *url;
    naula_place *at;
    size_t at_count;
} naula_reference;

/**
 * `path` is NULL when the dependency sits at the default `siblings/<importName>`, the import name the dependency's
 * own repo.json gives at `commit`, so a consumer never writes its dependency's name. First shape ends at `path`;
 * `pinned` follows it, read through naula_dependency_pinned, then `nested`, read through naula_dependency_nested.
 */
typedef struct naula_dependency {
    uint32_t size;
    naula_reference reference;
    char *commit;
    char *path;
    char *pinned;
    char **nested;
    size_t nested_count;
} naula_dependency;

/** The task a pin held back on purpose names (`"pinned"`), NULL for none or a struct too small to carry it. */
const char *naula_dependency_pinned(const naula_dependency *dependency);

/**
 * The dependency's own dependencies this repo's build needs beside it (`"nested"`), each by the folder its entry there is
 * checked out in, its last segment alone, with `/` before one of that one's own. None for a struct too small to carry it.
 */
char *const *naula_dependency_nested(const naula_dependency *dependency, size_t *count);

/**
 * One standard a repo owns: `name`, unique among the repo's standards, `version`, the current one, and `oldest`, the
 * oldest an implementation may still declare, with 1 <= oldest <= version. `required` (`"required": true`) makes an org
 * requiring the repo require the standard of every repo it holds; `retired` names the task withdrawing the standard,
 * NULL for none. First shape ends at `retired`.
 */
typedef struct naula_owned_standard {
    uint32_t size;
    char *name;
    uint32_t version;
    uint32_t oldest;
    int required;
    char *retired;
} naula_owned_standard;

/**
 * One standard an `implements` entry names, by its `name` among the owning repo's standards: either `version`, the one
 * implemented, with `pinned` the task holding it back on purpose (NULL for none), or `waived`, the reason the standard
 * does not fit this repo, with `version` 0. First shape ends at `waived`.
 */
typedef struct naula_implemented_standard {
    uint32_t size;
    char *name;
    uint32_t version;
    char *pinned;
    char *waived;
} naula_implemented_standard;

/**
 * One `implements` entry: the repo owning the standards, by a git id with `at`, written once, and the standards of it
 * this repo implements, each name once. First shape ends at `standard_count`.
 */
typedef struct naula_implementation {
    uint32_t size;
    naula_reference reference;
    naula_implemented_standard *standards;
    size_t standard_count;
} naula_implementation;

/** Bits of naula_naming's `stated`, one per member the file writes, so a rewrite keeps a `false` or a `[]`. */
typedef enum naula_naming_member {
    NAULA_NAMING_LOWERCASE_WORDS = 1u << 0,
    NAULA_NAMING_ROLES = 1u << 1,
    NAULA_NAMING_ABBREVIATIONS = 1u << 2,
    NAULA_NAMING_ABBREVIATION_ENDINGS = 1u << 3,
    NAULA_NAMING_RETIRED = 1u << 4,
    NAULA_NAMING_RETIRED_PREFIXES = 1u << 5,
    NAULA_NAMING_SHARED_NAMES = 1u << 6,
    NAULA_NAMING_UNIQUE = 1u << 7,
    NAULA_NAMING_SHARED = 1u << 8,
    NAULA_NAMING_APPLICATIONS = 1u << 9
} naula_naming_member;

/**
 * An org's `naming`: the policy `naula check` enforces on the org's repos and every org below it, and nothing it does
 * not state. `role_topics[i]` requires the name to end in the word `role_words[i]`. First shape ends at
 * `application_count`.
 */
typedef struct naula_naming {
    uint32_t size;
    uint32_t stated;
    int lowercase_words;
    int unique;
    char **role_topics;
    char **role_words;
    size_t role_count;
    char **abbreviations;
    size_t abbreviation_count;
    char **abbreviation_endings;
    size_t abbreviation_ending_count;
    char **retired;
    size_t retired_count;
    char **retired_prefixes;
    size_t retired_prefix_count;
    char **shared_names;
    size_t shared_name_count;
    char **shared;
    size_t shared_count;
    char **applications;
    size_t application_count;
} naula_naming;

/**
 * What one entry of an org's `accounts` is: `accounts[account_index]`, whose `account` the file wrote when
 * `account_stated` and which is otherwise the org's name (a sub-org's key). The first entry per provider and host is
 * where the org places its repos (spec 8.2.1). `in_parent` is `"in": "parent"`: a sub-org's repos on that provider live
 * in its parent's account, which only the parent's own file may grant (naula_homes_derive); in a `suborgs` entry such a
 * placement that states no account is read as the parent's account on that provider and host. `rename` is how a
 * change of the account moves the org's repos there (spec 7.4): NAULA_PLACEMENT_RENAME_DEFAULT where the placement
 * states none, which renames the account where the provider can, NAULA_PLACEMENT_RENAME_ACCOUNT, or
 * NAULA_PLACEMENT_RENAME_TRANSFER, which transfers every repo. First shape ends at `rename`.
 */
#define NAULA_PLACEMENT_RENAME_DEFAULT 0u
#define NAULA_PLACEMENT_RENAME_ACCOUNT 1u
#define NAULA_PLACEMENT_RENAME_TRANSFER 2u

typedef struct naula_placement {
    uint32_t size;
    size_t account_index;
    int account_stated;
    int in_parent;
    uint32_t rename;
} naula_placement;

/**
 * The `org` member, or one of its `suborgs` (whose `name` is its key and which has no `parent` or `hold`).
 * `project_names[i]` is described by `project_descriptions[i]`. First shape ends at `hold_count`; `naming` follows it
 * and is NULL for an org that states none. `adoption_required` (`"adoption": "required"`) and `incoming` follow
 * `naming`: the ids of repos of another org's tree this org consents to receive as homes in its accounts, and the
 * accounts no org holds that this org consents to its repos naming as homes. Read them only through
 * naula_org_adoption_required, naula_org_incoming and naula_org_incoming_accounts. `visibility` and `resources`
 * follow them, read through naula_org_visibility and naula_org_resources. `placements` follow those, one per
 * `accounts` entry, then the org's published coordinates and `rules_repo`, the repo `rules` names a file in when it
 * is not this one (NULL for this one); read them through naula_org_placements, naula_org_registry_npm,
 * naula_org_registry_maven and naula_org_rules_repo. `members` follows, a `suborgs` entry's ids of the parent's repos
 * that belong to it (spec 8.2.1 rule 2), read through naula_org_members. `standards` follows it, the repos whose
 * required standards every repo the org holds implements, each by a git id with `at`, read through
 * naula_org_standards. `repo_names_are_products` (`"repoNames": "products"`) follows it, read through
 * naula_org_repo_names_are_products. Every `accounts[i].account` is filled, stated or defaulted.
 */
typedef struct naula_org_declaration {
    uint32_t size;
    char *name;
    naula_reference *parent;
    naula_home *accounts;
    size_t account_count;
    char *rules;
    char **project_names;
    char **project_descriptions;
    size_t project_count;
    struct naula_org_declaration *suborgs;
    size_t suborg_count;
    naula_reference *hold;
    size_t hold_count;
    naula_naming *naming;
    int adoption_required;
    char **incoming;
    size_t incoming_count;
    naula_home *incoming_accounts;
    size_t incoming_account_count;
    int visibility;
    char **resources;
    size_t resource_count;
    naula_placement *placements;
    size_t placement_count;
    char *registry_npm;
    char *registry_maven;
    naula_reference *rules_repo;
    char **members;
    size_t member_count;
    naula_reference *standards;
    size_t standard_count;
    int repo_names_are_products;
} naula_org_declaration;

/** An org's `visibility`: what `naula new` creates a repo as in the org's accounts. */
#define NAULA_ORG_VISIBILITY_UNSTATED 0
#define NAULA_ORG_VISIBILITY_PRIVATE 1
#define NAULA_ORG_VISIBILITY_PUBLIC 2

/**
 * The org's `naming` when its struct is large enough to carry one and the naming's own `size` covers its first shape,
 * else NULL.
 */
const naula_naming *naula_org_naming(const naula_org_declaration *org);

/** Whether the org states `"adoption": "required"`; 0 for a struct too small to carry it. */
int naula_org_adoption_required(const naula_org_declaration *org);

/** Whether the org states `"repoNames": "products"`; 0 for a struct too small to carry it. */
int naula_org_repo_names_are_products(const naula_org_declaration *org);

/** The org's `incoming` ids and their count; NULL and 0 for none or a struct too small to carry them. */
char *const *naula_org_incoming(const naula_org_declaration *org, size_t *count);

/** The accounts the org's `incoming` names and their count; NULL and 0 for none or a struct too small. */
const naula_home *naula_org_incoming_accounts(const naula_org_declaration *org, size_t *count);

/** The org's `visibility`, NAULA_ORG_VISIBILITY_UNSTATED for none or a struct too small to carry it. */
int naula_org_visibility(const naula_org_declaration *org);

/** The names the org's `resources` lists and their count; NULL and 0 for none or a struct too small to carry them. */
char *const *naula_org_resources(const naula_org_declaration *org, size_t *count);

/** Whether the org lists `name` among its `resources`. */
int naula_org_is_resource(const naula_org_declaration *org, const char *name);

/** One placement per `accounts` entry and their count; NULL and 0 for none or a struct too small to carry them. */
const naula_placement *naula_org_placements(const naula_org_declaration *org, size_t *count);

/** The org's own `registries` members, NULL for one it leaves out or a struct too small to carry them. */
const char *naula_org_registry_npm(const naula_org_declaration *org);
const char *naula_org_registry_maven(const naula_org_declaration *org);

/** The repo `rules` names a file in, NULL when the file is in the declaring repo or the struct is too small. */
const naula_reference *naula_org_rules_repo(const naula_org_declaration *org);

/** A `suborgs` entry's `members` and their count; NULL and 0 for none or a struct too small to carry them. */
char *const *naula_org_members(const naula_org_declaration *org, size_t *count);

/** The org's own `standards` and their count; NULL and 0 for none or a struct too small to carry them. */
const naula_reference *naula_org_standards(const naula_org_declaration *org, size_t *count);

/**
 * `format` is the format the bytes were in. `import_name` is NULL where the file
 * leaves `importName` out, which means it equals `name`: read it through naula_repo_file_import_name. `id` is set only
 * for a fork taking its own identity or a repo that is `local:`. `access` is kept opaque so a rewrite never drops it.
 * `org` is written in one of two shapes: a declaration, read into `org`, or `{ "memberOf": <reference> }`, read into
 * `member_of`, by which a repo confirms that its account belongs to the org its reference's repo declares; at most one
 * of the two is set. First shape ends at `member_of`. `home_count` 0 is a file that states no `homes`: its homes are
 * its org's placements (spec 8.2.1), and custody keeps the homes an earlier version stated (spec 5.3). `standards`, the
 * standards the repo owns, and `implementations` follow `member_of`, read through naula_repo_file_standards and
 * naula_repo_file_implementations.
 */
typedef struct naula_repo_file {
    uint32_t size;
    int format;
    char *name;
    char *import_name;
    naula_home *homes;
    size_t home_count;
    char *id;
    naula_metadata metadata;
    char *registry_npm;
    char *registry_maven;
    naula_dependency *dependencies;
    size_t dependency_count;
    naula_org_declaration *org;
    cJSON *access;
    naula_reference *member_of;
    naula_owned_standard *standards;
    size_t standard_count;
    naula_implementation *implementations;
    size_t implementation_count;
} naula_repo_file;

/** The standards the repo owns and their count; NULL and 0 for none or a struct too small to carry them. */
const naula_owned_standard *naula_repo_file_standards(const naula_repo_file *file, size_t *count);

/** The repo's `implements` entries and their count; NULL and 0 for none or a struct too small to carry them. */
const naula_implementation *naula_repo_file_implementations(const naula_repo_file *file, size_t *count);

/**
 * Reads format 4, which every reader of a repo's own current file calls. Bytes that are not JSON answer NAULA_MALFORMED (`repo-file-not-json`); a format 1 file is
 * refused as `repo-file-format-one`, a format 2 or 3 one as `repo-file-format-past`, and a member out of shape as `repo-file-invalid` with the member's path in `detail`.
 */
naula_status naula_repo_file_parse(const uint8_t *bytes, size_t length, naula_repo_file *file, naula_refusal *refusal);

/**
 * naula_repo_file_parse for a file as a commit or a host holds it, which cannot be rewritten: formats 2 and 3 are read
 * too, and their places have no `url`. A format 2 file naming a standard is refused as `repo-file-format`.
 */
naula_status naula_repo_file_parse_past(const uint8_t *bytes, size_t length, naula_repo_file *file,
                                        naula_refusal *refusal);

/**
 * Writes `file` as format 4: members in the order of the format's table, two-space indent, LF, a trailing newline. A
 * file with a place that has no address was read by naula_repo_file_parse_past and is written as format 3 again.
 * Writing what was read changes no byte only for a file already in that canonical form: a number in `access` is
 * written back in its shortest exact form, so `1.0` becomes `1` and a large integer may gain an exponent. Answers
 * NAULA_REFUSED for a struct smaller than its first shape or one setting both `org` and `member_of`, and
 * NAULA_MALFORMED, with no text, for any other file the parser would refuse.
 */
naula_status naula_repo_file_write(const naula_repo_file *file, char **json, size_t *length);

void naula_repo_file_release(naula_repo_file *file);

/** The compiler-facing name: `importName` where the file states it, else `name`. */
const char *naula_repo_file_import_name(const naula_repo_file *file);

/**
 * Reads format 1 for `naula adopt` alone: `hosts` become `homes`, `projects` an `org` with no `name`, `place` and
 * `claims` are dropped, `name` is left NULL for adopt to take from the host, and a dependency's `importName` becomes
 * its `path`, `siblings/<importName>`, where it states none, for adopt to drop where the dependency's own file gives
 * the same name.
 */
naula_status naula_repo_file_parse_format_one(const uint8_t *bytes, size_t length, naula_repo_file *file,
                                              naula_refusal *refusal);

#ifdef __cplusplus
}
#endif

#endif
