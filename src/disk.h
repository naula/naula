#ifndef NAULA_DISK_H
#define NAULA_DISK_H

/**
 * What the layout applier does to the disk, one call per change and none of them following a link. Every call
 * answers NAULA_OK, NAULA_NOT_FOUND where it says so, NAULA_OUT_OF_MEMORY, or NAULA_REFUSED with the system's own
 * error number in `error` for the refusal's detail. Paths are UTF-8 and either separator.
 *
 * A call that changes the disk takes a folder `root` and a path `below` it, opens `root` once and every component of
 * `below` but the last relative to the folder before it, never through a link, and acts on the last component by its
 * name in the folder it holds open, never by a full path. So a link swapped in anywhere below `root` after the caller
 * checked the path is refused rather than followed. A component that is empty, `.` or `..` is refused, and on Windows
 * one windows_name_is_safe refuses. On POSIX the mount `root` is on is recorded and every folder the walk opens is
 * judged against it: one on another file system or mount, a bind mount included, is refused with an error
 * disk_error_is_mount names, so no change lands in data mounted under the root from elsewhere. On Linux a bind mount
 * shares its file system's device and only a mount id tells it apart; what a walk does where none can be read is set
 * by its disk_walk_purpose. On Windows a mounted folder is a reparse point, refused on the walk like a link.
 */

#include <stddef.h>
#include <stdint.h>

#include "naula/status.h"

/**
 * What a walk from a root reaches, which sets what it asks of a folder whose mount id Linux gives none of, from neither
 * statx nor a file handle. A removal always walks as DISK_FOR_PLAN_STEP. Elsewhere than Linux the two walk alike.
 */
typedef enum disk_walk_purpose {
    /**
     * naula's own files in the root's own folder, its journal folder included: such a folder is judged by its device
     * alone, so the lock and the journal still report a refusal on a system that gives no mount id.
     */
    DISK_FOR_NAULA_FILE = 0,
    /**
     * A change a plan's step asks for, anywhere below the root, or below the memory banks folder: such a folder is
     * refused with an error disk_error_is_mount_unverifiable names, since a bind mount there shares the root's device.
     */
    DISK_FOR_PLAN_STEP = 1
} disk_walk_purpose;

/** DISK_LINK is a junction or a symlink; DISK_OTHER is any other reparse point or special file. */
typedef enum disk_kind { DISK_MISSING = 0, DISK_FOLDER = 1, DISK_FILE = 2, DISK_LINK = 3, DISK_OTHER = 4 } disk_kind;

/** What `path` itself is, never what a link there points at. */
naula_status disk_kind_of(const char *path, disk_kind *kind, unsigned long *error);

/** Which file an entry is on its volume, so two names that open one file compare equal. */
typedef struct disk_identity {
    uint64_t volume;
    uint64_t high;
    uint64_t low;
} disk_identity;

/** The identity of `path` itself, never of what a link there points at: NAULA_NOT_FOUND when there is nothing. */
naula_status disk_identity_of(const char *path, disk_identity *identity, unsigned long *error);

/**
 * Where the link at `path` points, with `/` separators and Windows' `\??\` prefix taken off, exactly as
 * disk_link_make was given it. Release with naula_memory_release.
 */
naula_status disk_link_target(const char *path, char **target, unsigned long *error);

/** A junction on Windows and a symlink elsewhere, at `below` under `root`, which must not exist. */
naula_status disk_link_make(const char *root, const char *below, const char *target, disk_walk_purpose purpose,
                            unsigned long *error);

/** Removes the link at `below` under `root` and never what it points at; anything but a link there is refused. */
naula_status disk_link_remove(const char *root, const char *below, disk_walk_purpose purpose, unsigned long *error);

/** Removes the regular file at `below` under `root`; a link, a folder or anything else there is refused. */
naula_status disk_file_remove(const char *root, const char *below, disk_walk_purpose purpose, unsigned long *error);

/**
 * Removes the regular file at `below` under `root` only while it holds exactly `bytes`, setting `holding` when it did.
 * The file is read through the one open the walk reached and removed in that same walked folder, by its handle on
 * Windows and on POSIX by its name once that name still names the file read, so nothing swapped in between the read
 * and the removal is removed. A link, a folder or anything else there is refused; NAULA_NOT_FOUND when nothing is.
 * On POSIX an edit made in place to that same file between the compare and the unlink is lost with it, a window no
 * POSIX call closes; a file renamed in over the name is caught and kept.
 */
naula_status disk_file_remove_if_holding(const char *root, const char *below, const uint8_t *bytes, size_t length,
                                         disk_walk_purpose purpose, int *holding, unsigned long *error);

/** Makes the one folder `below` under `root`; its parent must exist. */
naula_status disk_folder_make(const char *root, const char *below, disk_walk_purpose purpose, unsigned long *error);

/** Removes the folder `below` under `root` in one call that the system refuses for one holding anything, or for a link. */
naula_status disk_folder_remove(const char *root, const char *below, disk_walk_purpose purpose, unsigned long *error);

/**
 * Renames `from` to `to`, both below `root`, in one call, never replacing what is at `to` and never copying. `held` is
 * set when Windows refused because a process holds something inside `from`.
 */
naula_status disk_move(const char *root, const char *from, const char *to, disk_walk_purpose purpose, int *held,
                       unsigned long *error);

/**
 * Removes the real folder `below` names under the folder `root`, and everything in it. The walk from `root` follows
 * no link, so a link anywhere from `root` down, `below` itself included, is refused. A link or other reparse point
 * found inside is removed itself and never entered. The walk keeps its folders on its own stack, never the call stack,
 * and carries each folder's listing on past every subfolder it holds, so its time is linear in the entries it finds.
 *
 * Two bounds stop a removal another program keeps feeding; each answers NAULA_REFUSED having removed what it removed,
 * and `reason` says which. Across a folder: one found holding entries on DISK_REMOVAL_REFILL_PASSES listings after its
 * first whole one, or whose listing holds more entries than the one before it, is DISK_REMOVAL_REFILLED. In depth: a
 * folder more than disk_removal_depth_limit() levels below the clone is DISK_REMOVAL_TOO_DEEP, which is what stops a
 * writer making ever deeper new folders, since each of those is filled only once.
 *
 * On POSIX the clone and every folder and file in it are judged against the root's mount as the walk's folders are:
 * one on another file system or mount, a bind mount included, is DISK_REMOVAL_MOUNT_INSIDE and never entered or
 * removed, so a mount at or above the clone stops the removal before anything is removed, a deliberate one included.
 * On Linux a bind mount is told apart only by its mount id, from statx or else a file handle; where neither gives one,
 * the removal stops as DISK_REMOVAL_MOUNT_UNVERIFIABLE. On Windows a mounted folder is a reparse point, refused on the
 * way to the clone like a link and removed itself inside it.
 */
typedef enum disk_removal_refusal {
    DISK_REMOVAL_REFUSED = 0,
    DISK_REMOVAL_HELD = 1,
    DISK_REMOVAL_REFILLED = 2,
    DISK_REMOVAL_MOUNT_INSIDE = 3,
    DISK_REMOVAL_MOUNT_UNVERIFIABLE = 4,
    DISK_REMOVAL_TOO_DEEP = 5
} disk_removal_refusal;

#define DISK_REMOVAL_REFILL_PASSES 8

/**
 * How many levels below the clone a removal enters: the longest path the system opens, at two bytes a level, so no
 * checkout git makes is deeper. 2048 on Linux, 512 on macOS, 16383 on Windows.
 */
size_t disk_removal_depth_limit(void);

naula_status disk_tree_remove(const char *root, const char *below, disk_removal_refusal *reason,
                              unsigned long *error);

#ifdef NAULA_TEST_HOOKS
/**
 * How many names every removal's listings have read in this process, so a test bounds the walk's work by count, which
 * no machine's speed can blur.
 *
 * @implNote Defined only when NAULA_TEST_HOOKS is set, which only the naula_test_hooks library does.
 */
size_t naula_disk_test_names_listed(void);
#endif

/** Where a test hook is called; `name` is the path or entry the call is about to reach. */
typedef enum disk_test_point {
    /** A call that walks from its root, before it opens the root: `name` is its `below`. */
    DISK_TEST_BEFORE_WALK = 0,
    /** A removal, after it judged an entry a real folder and before it opens it: `name` is the entry's name. */
    DISK_TEST_BEFORE_ENTRY_OPEN = 1,
    /** disk_file_read, before it opens: `name` is its path. */
    DISK_TEST_BEFORE_FILE_OPEN = 2
} disk_test_point;

#ifdef NAULA_TEST_HOOKS
typedef void (*disk_test_hook)(disk_test_point point, const char *name, void *context);

/**
 * Calls `hook` at every disk_test_point until it is set back to NULL, so a test changes the disk at exactly the moment
 * a race would.
 *
 * @implNote Defined only when NAULA_TEST_HOOKS is set, which only the naula_test_hooks library does.
 */
void naula_disk_test_hook(disk_test_hook hook, void *context);

/**
 * Makes disk_removal_depth_limit() answer `levels`, 0 restoring the system's own, so a test reaches the bound where
 * reaching the real one costs more than a test may: NTFS spends time on every open that grows with the folder's depth,
 * so a Windows tree 16383 levels deep takes far longer to make and remove than the depth alone suggests.
 *
 * @implNote Defined only when NAULA_TEST_HOOKS is set, which only the naula_test_hooks library does.
 */
void naula_disk_test_depth_limit(size_t levels);
#endif

/**
 * The whole regular file at `path`, never through a link: NAULA_NOT_FOUND when there is none. Anything else there, a
 * FIFO swapped in after a check included, is refused without waiting on it.
 */
naula_status disk_file_read(const char *path, uint8_t **bytes, size_t *length, unsigned long *error);

#define DISK_HASH_SIZE 32

/**
 * The sha256 of the bytes of the regular file at `path`, of any length and never through a link, and whether its owner may
 * run it, which Windows has no mark for. NAULA_NOT_FOUND when there is none. A file another program writes to is read as
 * it is.
 */
naula_status disk_file_hash(const char *path, uint8_t digest[DISK_HASH_SIZE], int *is_executable, unsigned long *error);

/**
 * Gives `below` under `root` exactly `bytes`: written to `<below>.naula-tmp`, flushed to the disk, then renamed over
 * `below`, so a crash leaves either the old file or the new one. A hidden file stays hidden on Windows.
 */
naula_status disk_file_replace(const char *root, const char *below, const uint8_t *bytes, size_t length,
                               disk_walk_purpose purpose, unsigned long *error);

/** What keeps disk_file_replace from giving a file new content. */
typedef enum disk_writability {
    DISK_WRITABLE = 0,
    /** Marked read-only, not this process's to write, or no regular file. */
    DISK_READ_ONLY = 1,
    /** Another program holds it open and shares no write, which only Windows does. */
    DISK_HELD_OPEN = 2
} disk_writability;

/** Asked before a replacement its owner must allow: a rename replaces a read-only file on POSIX without a word. */
disk_writability disk_file_writability(const char *path);

/**
 * A file this process created and will remove, its folder held open and its name kept, so the removal reaches the
 * same folder and allocates nothing.
 */
typedef struct disk_owned_file disk_owned_file;

/**
 * Creates `below` under `root` holding `bytes` in one exclusive create, flushed; one already there refuses and sets
 * `exists`.
 */
naula_status disk_owned_file_create(const char *root, const char *below, const uint8_t *bytes, size_t length,
                                    int *exists, disk_owned_file **owned, unsigned long *error);
/** Removes the file and releases `owned`, allocating nothing. NULL does nothing. */
void disk_owned_file_remove(disk_owned_file *owned);
/** Releases `owned` and leaves the file where it is, as a process that dies would. */
void disk_owned_file_abandon(disk_owned_file *owned);

unsigned long disk_process_id(void);

/** Whether a process with this id runs now; a process the system will not let naula see counts as running. */
int disk_process_is_alive(unsigned long process_id);

/** An exclusive operating system lock on a file, which the system releases when its holder ends however it ends. */
typedef struct disk_lock disk_lock;

/**
 * Opens `below` under `root`, creating it empty when it is not there, and tries once to lock it exclusively: refused
 * with `busy` set when another open of it holds the lock. The file is never removed, so every run locks the same file.
 */
naula_status disk_lock_try(const char *root, const char *below, int *busy, disk_lock **lock, unsigned long *error);
/** Unlocks and closes the file, leaving it in place. NULL does nothing. */
void disk_lock_release(disk_lock *lock);

/** The names in the folder `path`, without `.` and `..`, in byte order. Release with disk_names_release. */
naula_status disk_names(const char *path, char ***names, size_t *count, unsigned long *error);
void disk_names_release(char **names, size_t count);

/** Puts names a system listed in its own order into byte order, so that every system walks a folder alike. */
void disk_names_sort(char **names, size_t count);

/** A file only ever appended to, each append flushed to the disk before it returns. */
typedef struct disk_appender disk_appender;

/** Opens `below` under `root`: `create` makes a new file and refuses an existing one; otherwise it must exist. */
naula_status disk_appender_open(const char *root, const char *below, int create, disk_appender **appender,
                                unsigned long *error);
naula_status disk_append(disk_appender *appender, const char *bytes, size_t length, unsigned long *error);
void disk_appender_close(disk_appender *appender);

/** The time now in UTC as `yyyymmddThhmmssZ`. */
void disk_utc_stamp(char stamp[17]);

/**
 * The real folder `path` names, as a path with no link in it: every link on the way to it, its last component
 * included, is followed, for a folder outside the root that its owner may keep behind a link. NAULA_NOT_FOUND when
 * nothing is there; anything but a folder is refused. Release with naula_memory_release.
 */
naula_status disk_real_folder(const char *path, char **real, unsigned long *error);

/** Whether a change refused with `error` because its walk reached a folder mounted from elsewhere. */
int disk_error_is_mount(unsigned long error);

/**
 * The error a walk answers when it could read no mount id for a folder it needs one for, which only Linux does. It
 * lies above every errno value and every Windows system error code, so no system call answers it and a call the
 * system does not support is never taken for it.
 */
#define DISK_ERROR_MOUNT_UNVERIFIABLE ((1UL << 30) + 1UL)

/** Whether a walk refused with `error` for want of a folder's mount id: DISK_ERROR_MOUNT_UNVERIFIABLE. */
int disk_error_is_mount_unverifiable(unsigned long error);

/** The system's text for `error`, for a refusal's detail, cut to fit `text`. */
void disk_error_text(unsigned long error, char *text, size_t capacity);

#endif
