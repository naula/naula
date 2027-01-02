#ifndef NAULA_LAYOUT_APPLY_H
#define NAULA_LAYOUT_APPLY_H

/**
 * Carrying out a layout plan on the disk, journalled so a run cut short resumes. Every struct is read only up to its
 * `size`; the caller sets it.
 *
 * Everything naula keeps about a root lives in the root itself and nowhere else: the journals and the record of the
 * links naula made in `<root>/.naula-journal/`, and the orgs it holds in `<root>/.naula.json`. Each is refused, and
 * so is the root, when it is a link or other reparse point, so nothing inside a checkout, a repo or a remote can
 * speak for them.
 *
 * Before any change, every step is checked against the disk: no component of its `path` or `target` below the root
 * may be a link or other reparse point, except the link a MAKE_LINK replaces or a REMOVE_LINK removes. A step that
 * finds the disk already as it asks changes nothing, so a plan applied twice changes nothing the second time. A step
 * whose `path` or `target` ends in a separator, or holds below the root a name Windows does not hold as itself (one
 * ending in a dot or a space, or a DOS device name such as `CON` or `com1.txt`), is refused as `apply-input-invalid`
 * on every platform, so a plan applies alike everywhere. So is one that names `.naula-journal` or `.naula.json`, on
 * Windows also by an 8.3 alias such as `NAULA-~1`, and on every platform by any first component below the root that
 * the disk opens as one of them, compared by file identity without following a link, so an alias no rule on names
 * knows is refused as well.
 *
 * Every change opens the root and walks to the folder it changes in, never through a link. On POSIX a folder on that
 * walk mounted from elsewhere, a bind mount included, stops the run with `mount-inside` before the change is made. On
 * Linux only a mount id tells a bind mount from the root's own file system, so where neither statx nor a file handle
 * gives one (Linux before 5.8 on a file system without file handles), a step whose walk passes any folder below the
 * root, or below the memory banks folder, stops the run with `mount-unverifiable` before its change is made. naula's
 * own files, `.naula.json` and what `.naula-journal` holds, are judged there by their folder's device alone, so the
 * lock and the journal still report that refusal.
 */

#include <stddef.h>
#include <stdint.h>

#include "naula/layout.h"
#include "naula/repo_file.h"
#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * `root` is the root the plan was made for; every step's paths must lie below it. `memory_banks` is the folder of
 * Claude Code's memory banks, NULL to leave banks alone: it is followed once, at the start of a run or a resume, to
 * its real folder, a link on the way or at it included, and the banks are reached below that folder only, never
 * through a link. None there leaves the banks alone; anything else but a folder refuses the run as
 * `memory-banks-unreadable` before any change. With `dry_run` nothing is written and no lock is taken: each step
 * the disk does not already hold is passed to `report`, read from the disk as it stands. `report`, when set, is told
 * each step once it is applied and changed the disk, with NAULA_OK, or with the status of the refusal that stopped
 * the run there. First shape ends at `context`. `moved`, appended, is called once a checkout stands at its target and
 * before the step is done, to mend what led to its old place; it may be called again for the same move by a resumed run.
 * Where it refuses, the checkout and its memory bank go back, `moved` is called with both paths exchanged, and the run
 * stops cleanly; where they cannot go back it stops with the journal to be resumed.
 */
typedef struct naula_apply_options {
    uint32_t size;
    const char *root;
    const char *memory_banks;
    int dry_run;
    void (*report)(void *context, const naula_layout_step *step, naula_status status);
    void *context;
    naula_status (*moved)(void *context, const char *from, const char *to, naula_refusal *refusal);
} naula_apply_options;

/**
 * Applies `plan` in its order, journalled in `<root>/.naula-journal/<sequence>-<UTC yyyymmddThhmmssZ>.jsonl`, the
 * sequence of ten to nineteen digits, one past the largest there: journals are ordered by it, never by the clock, which
 * can be set back; the time is only information. A root whose journals cannot be put in order refuses every run, every
 * resume and every search for an unfinished journal: a name of a journal's form whose sequence naula cannot read as
 * `journal-sequence-invalid`, two journals of one sequence, as a copied journal leaves, as `journal-sequence-duplicate`
 * naming both. A journal of the largest sequence leaves none for the next run, refused as `journal-sequence-exhausted`.
 * A journal named in the form before sequences is not read. The whole plan goes first, then a line before each step
 * (`intended`) and after it (`done`), each flushed to the disk before the step goes on. Stops at the first step it
 * refuses. A refusal that found the disk exactly at the step's start ends the journal as `stopped`, so a new plan may
 * be applied; one that came after part of a step's change, an allocation that failed, or a process that died leaves it
 * unfinished, and while any journal of the root is unfinished a new run is refused as `journal-unfinished`: that
 * journal is resumed first. An unfinished one that plans to remove a clone, as an earlier naula did, is refused as
 * `journal-step-retired` by every run, resume and search; it is taken away by hand. One that ended stops nothing.
 *
 * The run holds `<root>/.naula-journal/lock`, made in one exclusive create naming its process id, and removes it at
 * the end. A lock another running naula holds refuses as `root-locked`; one whose process is gone is
 * taken over where no journal is unfinished, and else refuses as `stale-lock`: it is removed by hand once no naula runs.
 * A root two machines share is not for naula, as neither sees the other's processes.
 *
 * - MAKE_FOLDER makes the one folder; its parent must exist.
 * - WRITE_FILE replaces the file through a temporary beside it, and only one holding a text a journal of the root
 *   planned for that path: any other was written by somebody else and is refused as `file-edited`, by a dry run too. What
 *   is replaced is first copied, hex encoded, into the `intended` line as `previous`, so its old content survives.
 * - REMOVE_FILE removes the file only while it holds exactly the step's `content`; any other stays, which is no fault.
 * - MOVE_CHECKOUT is one rename that never replaces and never copies: a process holding the folder stops the run
 *   with `folder-held`. The memory bank `<memory_banks>/<key of path>` is then renamed to the key of `target`; a
 *   bank already at the new key refuses the move before it is made, as `memory-bank-exists`.
 * - MAKE_LINK makes a junction on Windows and a symlink elsewhere, to a target that is a real folder. It replaces only
 *   a link naula's record says it made, with the target recorded; the link is recorded once it is made.
 * - REMOVE_LINK removes only a link whose target is exactly the recorded one and which the record holds, by one
 *   non-recursive call, never falling back to removing a folder; the record forgets it once it is gone.
 * - REPORT changes nothing.
 *
 * What it does not guard: each step reads the disk and then changes it, so another program that makes something at a
 * target between that check and that change is not caught by the check; a link swapped in above the path is refused by
 * the change's walk. A move never replaces its target on Windows and on Linux (renameat2 with RENAME_NOREPLACE);
 * elsewhere, or on a Linux file system without it, it checks that the target is missing and then renames, since
 * rename(2) would replace an empty folder there. The lock covers naula against itself only, never another program.
 */
naula_status naula_layout_apply(const naula_layout_plan *plan, const naula_apply_options *options,
                                naula_refusal *refusal);

/**
 * Carries on the run `journal_file` records from where it stopped, checking every remaining step against the disk
 * as naula_layout_apply does, and appending to the same journal. The journal must sit directly in
 * `<options->root>/.naula-journal/` and name that root. A journal that finished changes nothing. One that stopped
 * cleanly is refused as `journal-stopped`, since its plan was made for the disk as it stood then: a new plan is made
 * instead. One while the root holds a journal of a larger sequence is refused as `journal-superseded`. It takes the
 * root's lock as naula_layout_apply does.
 */
naula_status naula_journal_resume(const char *journal_file, const naula_apply_options *options,
                                  naula_refusal *refusal);

/**
 * The journal of the largest sequence in `<root>/.naula-journal/` that neither finished nor stopped cleanly,
 * NAULA_NOT_FOUND when there is none. A journal whose opening append was cut short, holding part of its plan and no
 * step begun, stopped cleanly.
 */
naula_status naula_journal_unfinished(const char *root, char **journal_file, naula_refusal *refusal);

/**
 * Claude Code's memory bank key for a folder: `real_path` with every character that is not an ASCII letter or digit
 * replaced by `-`, one for each UTF-16 unit it takes, as `C:\Users\finn\.claude\verbrauch` is
 * `C--Users-finn--claude-verbrauch`; the drive letter keeps its case. Past 200 units the key is its first 200, `-`,
 * and the base 36 magnitude of a 32-bit hash of the path's UTF-16 units (`h = h * 31 + unit`, signed), as Claude Code
 * 2.1.332 does (measured). A key that does not fit `capacity` leaves `key` empty, never cut short, since a shortened
 * key names another folder's bank.
 */
void naula_memory_bank_key(const char *real_path, char *key, size_t capacity);

/** First shape ends at `count`. */
typedef struct naula_layout_links {
    uint32_t size;
    naula_layout_link *links;
    size_t count;
} naula_layout_links;

/**
 * Every link and other reparse point under `root`, for naula_layout_input's `existing_links`, without entering a
 * link, a checkout (a folder holding `.git`) or `.naula-journal`. `made_by_naula` is set only where naula's record
 * holds the path and the link on disk still points at exactly the recorded target, so a link someone replaced or
 * repointed reads as unrecorded. Another reparse point reads as an unrecorded link with an empty target. A recorded
 * link the disk no longer holds exactly as recorded is first forgotten, under the root's lock and journalled as
 * `forgotten`, so a link someone makes at that path later is never read as naula's. While a journal of the root is
 * unfinished, a scan that would forget refuses as `journal-unfinished`, since its newer journal would leave the
 * unfinished one unresumable.
 */
naula_status naula_layout_links_scan(const char *root, naula_layout_links *links, naula_refusal *refusal);
void naula_layout_links_release(naula_layout_links *links);

/** What a rule asks of a fact that is true or false, or answers to such a question; SILENT where it does not. */
typedef enum naula_rule_flag { NAULA_RULE_SILENT = 0, NAULA_RULE_YES = 1, NAULA_RULE_NO = 2 } naula_rule_flag;

/**
 * One rule of `folders`: every condition it states must hold for a repo, NULL, an empty list or SILENT being none.
 * `repo_names[i]` stands beside `repo_ids[i]` for the reader alone, and `name` takes `*` for any characters. Its answers
 * are `folder`, a path below the folder of the repo's org or `.` for that folder itself, and `download`. Release with
 * naula_folder_rule_release.
 */
typedef struct naula_folder_rule {
    char **repo_ids;
    char **repo_names;
    size_t repo_count;
    char *org;
    char *name;
    char *language;
    char *topic;
    naula_rule_flag fork;
    naula_rule_flag archived;
    char *folder;
    naula_rule_flag download;
} naula_folder_rule;

void naula_folder_rule_release(naula_folder_rule *rule);

/**
 * `<root>/.naula.json`: the top org, the orgs added and dropped against its `org.hold`, and `extra`, the single repos
 * kept from accounts no held org owns, `extra_orgs[i]` naming the org `extra[i]` is kept in, NULL for the top org.
 * `quiet` lists folders relative to the root that `naula status` folds away. `folders` are the rules for where a repo's
 * link lies and whether it is cloned: for each of the two, the first that holds and answers it counts.
 * First shape ends at `extra_count`.
 */
typedef struct naula_root_file {
    uint32_t size;
    naula_reference top;
    naula_reference *added;
    size_t added_count;
    char **dropped;
    size_t dropped_count;
    naula_reference *extra;
    size_t extra_count;
    char **extra_orgs;
    char **quiet;
    size_t quiet_count;
    naula_folder_rule *folders;
    size_t folder_count;
} naula_root_file;

/**
 * Takes the root's lock, as naula_layout_apply does, and keeps it until naula_root_unhold, so a command's several
 * steps (writing `.naula.json`, cloning, scanning links, applying, resuming) run under one lock with no other naula
 * between them: while it is held, every call of this process on that root uses the held lock instead of taking its
 * own. One root at a time per process, and not for several threads at once. Makes `<root>/.naula-journal` when it is
 * missing; the root itself must exist.
 */
naula_status naula_root_hold(const char *root, naula_refusal *refusal);
void naula_root_unhold(void);

/**
 * NAULA_NOT_FOUND when the root has no `.naula.json`, and the refusal `no-top-org` when the file holds `quiet` and no
 * `top`, as a folder `naula init` has not made a root yet may. The caller sets `size`, and a struct smaller than its first
 * shape is refused. Release with naula_root_file_release.
 */
naula_status naula_root_file_read(const char *root, naula_root_file *file, naula_refusal *refusal);
/**
 * Replaces `<root>/.naula.json` whole, through a temporary beside it, holding the root's lock as naula_layout_apply
 * does, so it refuses as `root-locked` or `stale-lock` alike.
 */
naula_status naula_root_file_write(const char *root, const naula_root_file *file, naula_refusal *refusal);
void naula_root_file_release(naula_root_file *file);

/** The file's `quiet` list alone, whether or not it names a top org; an empty one when there is no file. */
naula_status naula_root_quiet_read(const char *root, char ***quiet, size_t *count, naula_refusal *refusal);
void naula_root_quiet_release(char **quiet, size_t count);

#ifdef __cplusplus
}
#endif

#endif
