#define _POSIX_C_SOURCE 200809L
#ifdef __linux__
#define _GNU_SOURCE
#endif
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "disk.h"
#include "disk_posix_internal.h"
#include "download/sha256.h"
#include "naula/memory.h"

#define FILE_LIMIT (16 * 1024 * 1024)
#define HASH_BUFFER_SIZE (64 * 1024)

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

struct disk_appender {
    int descriptor;
};

static naula_status refused(unsigned long *error) {
    *error = (unsigned long)errno;
    return NAULA_REFUSED;
}

#ifdef NAULA_TEST_HOOKS
static const char *test_failing_name;
static int test_failing_error;

void naula_disk_test_fail_folder_make(const char *name, int error) {
    test_failing_name = name;
    test_failing_error = error;
}

static int make_folder_at(int folder, const char *name) {
    if (test_failing_name != NULL && strcmp(name, test_failing_name) == 0) {
        errno = test_failing_error;
        return -1;
    }
    return mkdirat(folder, name, 0777);
}
#else
static int make_folder_at(int folder, const char *name) {
    return mkdirat(folder, name, 0777);
}
#endif

static char *copy_of(const char *text, size_t length) {
    char *copy = naula_memory_allocate(length + 1);
    if (copy != NULL) {
        memcpy(copy, text, length);
        copy[length] = '\0';
    }
    return copy;
}

#ifdef NAULA_TEST_HOOKS
static disk_test_hook test_hook;
static void *test_hook_context;

void naula_disk_test_hook(disk_test_hook hook, void *context) {
    test_hook = hook;
    test_hook_context = context;
}

void disk_test_reach(disk_test_point point, const char *name) {
    if (test_hook != NULL) {
        test_hook(point, name, test_hook_context);
    }
}
#endif

/** Opens `name` in `folder` only when it is a real folder there, never through a link. */
static int open_folder_at(int folder, const char *name) {
    return openat(folder, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
}

void disk_walk_release(disk_walk *walk) {
    if (walk->parent >= 0) {
        close(walk->parent);
    }
    naula_memory_release(walk->below);
    walk->parent = -1;
    walk->below = NULL;
}

naula_status disk_folder_make(const char *root, const char *below, disk_walk_purpose purpose, unsigned long *error) {
    *error = 0;
    disk_walk walk;
    naula_status status = disk_walk_to_parent(root, below, purpose, &walk, error);
    if (status == NAULA_OK && make_folder_at(walk.parent, walk.name) != 0) {
        status = refused(error);
    }
    if (status == NAULA_OK) {
        fsync(walk.parent);
    }
    disk_walk_release(&walk);
    return status;
}

/** 1 when the rename was made or refused, 0 when this system or file system cannot rename without replacing. */
static int rename_without_replacing(const disk_walk *from, const disk_walk *to, int *renamed) {
    *renamed = 0;
#if defined(__linux__) && defined(RENAME_NOREPLACE)
    if (renameat2(from->parent, from->name, to->parent, to->name, RENAME_NOREPLACE) == 0) {
        *renamed = 1;
        return 1;
    }
    return errno != EINVAL && errno != ENOSYS;
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    if (renameatx_np(from->parent, from->name, to->parent, to->name, RENAME_EXCL) == 0) {
        *renamed = 1;
        return 1;
    }
    return errno != EINVAL && errno != ENOTSUP;
#else
    (void)from;
    (void)to;
    return 0;
#endif
}

/**
 * @implNote renameat(2) replaces an empty folder at `to`, so where no rename refuses to replace (an old kernel, or a
 * file system that answers EINVAL) the absence is checked first and the window accepted.
 */
static naula_status rename_walked(const disk_walk *from, const disk_walk *to, unsigned long *error) {
    int renamed = 0;
    if (rename_without_replacing(from, to, &renamed)) {
        return renamed ? NAULA_OK : refused(error);
    }
    struct stat found;
    if (fstatat(to->parent, to->name, &found, AT_SYMLINK_NOFOLLOW) == 0) {
        *error = EEXIST;
        return NAULA_REFUSED;
    }
    return renameat(from->parent, from->name, to->parent, to->name) == 0 ? NAULA_OK : refused(error);
}

naula_status disk_move(const char *root, const char *from, const char *to, disk_walk_purpose purpose, int *held,
                       unsigned long *error) {
    *held = 0;
    *error = 0;
    disk_walk source;
    disk_walk target;
    naula_status status = disk_walk_to_parent(root, from, purpose, &source, error);
    target.parent = -1;
    target.below = NULL;
    if (status == NAULA_OK) {
        status = disk_walk_to_parent(root, to, purpose, &target, error);
    }
    if (status == NAULA_OK) {
        status = rename_walked(&source, &target, error);
    }
    if (status == NAULA_OK) {
        fsync(target.parent);
        fsync(source.parent);
    }
    disk_walk_release(&target);
    disk_walk_release(&source);
    return status;
}

#ifdef NAULA_TEST_HOOKS
static size_t test_depth_limit;

void naula_disk_test_depth_limit(size_t levels) {
    test_depth_limit = levels;
}
#else
#define test_depth_limit 0
#endif

size_t disk_removal_depth_limit(void) {
    return test_depth_limit != 0 ? test_depth_limit : PATH_MAX / 2;
}

#define OWNER_ALL (S_IRUSR | S_IWUSR | S_IXUSR)
#define OPEN_FOLDER_BUDGET 64

/** A folder without the owner's write and search rights keeps its entries, so it gets them before it is emptied. */
static naula_status let_owner_empty(int folder, unsigned long *error) {
    struct stat found;
    if (fstat(folder, &found) != 0) {
        return refused(error);
    }
    if ((found.st_mode & OWNER_ALL) == OWNER_ALL) {
        return NAULA_OK;
    }
    return fchmod(folder, (found.st_mode & 07777) | OWNER_ALL) == 0 ? NAULA_OK : refused(error);
}

/** The names of one listing, each ended by a NUL. */
typedef struct listing_snapshot {
    char *names;
    size_t length;
    size_t capacity;
    size_t count;
} listing_snapshot;

/**
 * One folder being emptied: its name in the folder below it on the stack, and its identity, so that when its
 * descriptor was closed to stay within OPEN_FOLDER_BUDGET, the one reopened through `..` is proven the same folder.
 * The snapshot of its names is worked through from `next`; `listed` says one was ever taken, and `refills` counts
 * those found holding names after the first was worked through.
 */
typedef struct removal_frame {
    int folder;
    dev_t device;
    ino_t inode;
    char *name;
    listing_snapshot listing;
    size_t next;
    int listed;
    unsigned refills;
} removal_frame;

/**
 * The file system and the mount an entry is on. A bind mount shares its file system's device, so on Linux only the
 * mount id tells it apart; elsewhere the device alone does.
 */
typedef struct mount_identity {
    dev_t device;
    uint64_t mount;
    int has_mount;
} mount_identity;

#ifdef __linux__
#ifdef NAULA_TEST_HOOKS
static int test_without_statx;
static int test_without_file_handle;

void naula_disk_test_mount_ids(int by_statx, int by_file_handle) {
    test_without_statx = !by_statx;
    test_without_file_handle = !by_file_handle;
}
#else
#define test_without_statx 0
#define test_without_file_handle 0
#endif

/** The mount id statx gives since Linux 5.8; 0 with `errno` set where it gives none. */
static int mount_by_statx(int folder, const char *name, uint64_t *mount) {
    if (test_without_statx) {
        errno = ENOSYS;
        return 0;
    }
#ifdef STATX_MNT_ID
    struct statx extended;
    int flags = AT_SYMLINK_NOFOLLOW | (name[0] == '\0' ? AT_EMPTY_PATH : 0);
    if (statx(folder, name, flags, STATX_MNT_ID, &extended) != 0) {
        return 0;
    }
    if (!(extended.stx_mask & STATX_MNT_ID)) {
        errno = ENOTSUP;
        return 0;
    }
    *mount = extended.stx_mnt_id;
    return 1;
#else
    (void)folder;
    (void)name;
    (void)mount;
    errno = ENOSYS;
    return 0;
#endif
}

/**
 * The same mount id, from a file handle, which Linux gives since 2.6.39 on every file system that can name its files
 * by handle; 0 with `errno` set where it gives none.
 */
static int mount_by_file_handle(int folder, const char *name, uint64_t *mount) {
    _Alignas(struct file_handle) unsigned char room[sizeof(struct file_handle) + MAX_HANDLE_SZ];
    struct file_handle *handle = (struct file_handle *)room;
    handle->handle_bytes = MAX_HANDLE_SZ;
    int mount_id = 0;
    if (test_without_file_handle) {
        errno = ENOSYS;
        return 0;
    }
    if (name_to_handle_at(folder, name, handle, &mount_id, name[0] == '\0' ? AT_EMPTY_PATH : 0) != 0) {
        return 0;
    }
    *mount = (uint64_t)(unsigned)mount_id;
    return 1;
}
#endif

/**
 * The mount of the entry `name` in `folder`, never through a link, or of `folder` itself when `name` is empty. Answers
 * 0, or the error of the last way tried when none gave a mount id, with `has_mount` left 0.
 */
static int mount_identity_at(int folder, const char *name, dev_t device, mount_identity *identity) {
    identity->device = device;
    identity->mount = 0;
    identity->has_mount = 0;
#ifdef __linux__
    identity->has_mount =
        mount_by_statx(folder, name, &identity->mount) || mount_by_file_handle(folder, name, &identity->mount);
    return identity->has_mount ? 0 : errno;
#else
    (void)folder;
    (void)name;
    return 0;
#endif
}

/**
 * The mount a walk's root is on, recorded from the root, and why a folder was refused as on another one.
 * `needs_mount_id` refuses as unverifiable a folder whose mount id cannot be read on Linux, where only a mount id tells
 * a bind mount apart; without it such a folder is judged by its device alone.
 */
typedef struct mount_judge {
    mount_identity root;
    int root_judged;
    int needs_mount_id;
    disk_removal_refusal reason;
} mount_judge;

static naula_status refuse_mount(mount_judge *judge, disk_removal_refusal reason, unsigned long code,
                                 unsigned long *error) {
    judge->reason = reason;
    *error = code;
    return NAULA_REFUSED;
}

/** NAULA_OK when `found` is on the mount the root is on. */
static naula_status judge_mount(mount_judge *judge, const mount_identity *found, unsigned long *error) {
    if (found->device != judge->root.device) {
        return refuse_mount(judge, DISK_REMOVAL_MOUNT_INSIDE, EXDEV, error);
    }
#ifdef __linux__
    if (!judge->root.has_mount || !found->has_mount) {
        if (!judge->needs_mount_id) {
            return NAULA_OK;
        }
        return refuse_mount(judge, DISK_REMOVAL_MOUNT_UNVERIFIABLE, DISK_ERROR_MOUNT_UNVERIFIABLE, error);
    }
    if (found->mount != judge->root.mount) {
        return refuse_mount(judge, DISK_REMOVAL_MOUNT_INSIDE, EXDEV, error);
    }
#endif
    return NAULA_OK;
}

static naula_status judge_folder(mount_judge *judge, int folder, const struct stat *found, unsigned long *error) {
    mount_identity identity;
    mount_identity_at(folder, "", found->st_dev, &identity);
    return judge_mount(judge, &identity, error);
}

/** Records the root's mount from the first folder of a walk, and judges every later one against it. */
static naula_status judge_walked_folder(mount_judge *judge, int folder, unsigned long *error) {
    struct stat found;
    if (fstat(folder, &found) != 0) {
        return refused(error);
    }
    if (judge->root_judged) {
        return judge_folder(judge, folder, &found, error);
    }
    judge->root_judged = 1;
    mount_identity_at(folder, "", found.st_dev, &judge->root);
    return NAULA_OK;
}

static int is_walkable_name(const char *name) {
    return name[0] != '\0' && strcmp(name, ".") != 0 && strcmp(name, "..") != 0;
}

static naula_status refuse_name(unsigned long *error) {
    *error = EINVAL;
    return NAULA_REFUSED;
}

/**
 * Opens `root`, then every component of `below` but the last relative to the folder before it, never through a link,
 * judging each folder's mount against the root's, and hands back the last folder and where the last component starts.
 * Cuts `below` while it works.
 */
static naula_status walk_from_root(const char *root, char *below, mount_judge *judge, int *parent, const char **name,
                                   unsigned long *error) {
    *parent = -1;
    disk_test_reach(DISK_TEST_BEFORE_WALK, below);
    int folder = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (folder < 0) {
        return refused(error);
    }
    naula_status status = judge_walked_folder(judge, folder, error);
    char *component = below;
    for (char *slash = strchr(component, '/'); status == NAULA_OK && slash != NULL; slash = strchr(component, '/')) {
        *slash = '\0';
        int next = is_walkable_name(component) ? open_folder_at(folder, component) : -1;
        status = next >= 0 ? NAULA_OK : is_walkable_name(component) ? refused(error) : refuse_name(error);
        *slash = '/';
        close(folder);
        folder = next;
        if (status == NAULA_OK) {
            status = judge_walked_folder(judge, folder, error);
        }
        component = slash + 1;
    }
    if (status == NAULA_OK && !is_walkable_name(component)) {
        status = refuse_name(error);
    }
    if (status != NAULA_OK) {
        if (folder >= 0) {
            close(folder);
        }
        return status;
    }
    *parent = folder;
    *name = component;
    return NAULA_OK;
}

naula_status disk_walk_to_parent(const char *root, const char *below, disk_walk_purpose purpose, disk_walk *walk,
                                 unsigned long *error) {
    walk->parent = -1;
    walk->name = NULL;
    walk->below = copy_of(below, strlen(below));
    if (walk->below == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    mount_judge judge;
    memset(&judge, 0, sizeof judge);
    judge.needs_mount_id = purpose == DISK_FOR_PLAN_STEP;
    return walk_from_root(root, walk->below, &judge, &walk->parent, &walk->name, error);
}

typedef struct removal {
    int parent;
    removal_frame *frames;
    size_t depth;
    size_t capacity;
    mount_judge mounts;
    disk_removal_refusal reason;
} removal;

static naula_status refuse_too_deep(removal *removing, unsigned long *error) {
    removing->reason = DISK_REMOVAL_TOO_DEEP;
    *error = ENAMETOOLONG;
    return NAULA_REFUSED;
}

/** Takes ownership of `folder` and `name`, closing and releasing both when it cannot push them. */
static naula_status push_frame(removal *removing, int folder, char *name, unsigned long *error) {
    struct stat found;
    naula_status status = removing->depth > disk_removal_depth_limit() ? refuse_too_deep(removing, error)
                          : fstat(folder, &found) == 0 ? judge_folder(&removing->mounts, folder, &found, error)
                                                       : refused(error);
    if (status == NAULA_OK) {
        status = let_owner_empty(folder, error);
    }
    if (status == NAULA_OK && removing->depth == removing->capacity) {
        size_t grown = removing->capacity == 0 ? 64 : removing->capacity * 2;
        removal_frame *larger = naula_memory_reallocate(removing->frames, grown * sizeof *larger);
        status = larger == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        if (larger != NULL) {
            removing->frames = larger;
            removing->capacity = grown;
        }
    }
    if (status != NAULA_OK) {
        close(folder);
        naula_memory_release(name);
        return status;
    }
    removal_frame *frame = &removing->frames[removing->depth++];
    memset(frame, 0, sizeof *frame);
    frame->folder = folder;
    frame->device = found.st_dev;
    frame->inode = found.st_ino;
    frame->name = name;
    if (removing->depth > OPEN_FOLDER_BUDGET) {
        removal_frame *resting = &removing->frames[removing->depth - 1 - OPEN_FOLDER_BUDGET];
        close(resting->folder);
        resting->folder = -1;
    }
    return NAULA_OK;
}

static void pop_frame(removal *removing) {
    removal_frame *top = &removing->frames[--removing->depth];
    if (top->folder >= 0) {
        close(top->folder);
    }
    naula_memory_release(top->name);
    naula_memory_release(top->listing.names);
}

#ifdef NAULA_TEST_HOOKS
static size_t test_names_listed;

size_t naula_disk_test_names_listed(void) {
    return test_names_listed;
}
#endif

static naula_status snapshot_append(listing_snapshot *taken, const char *name) {
#ifdef NAULA_TEST_HOOKS
    test_names_listed++;
#endif
    size_t needed = strlen(name) + 1;
    if (taken->length + needed > taken->capacity) {
        size_t grown = taken->capacity == 0 ? 64 : taken->capacity * 2;
        while (grown < taken->length + needed) {
            grown *= 2;
        }
        char *larger = naula_memory_reallocate(taken->names, grown);
        if (larger == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        taken->names = larger;
        taken->capacity = grown;
    }
    memcpy(taken->names + taken->length, name, needed);
    taken->length += needed;
    taken->count++;
    return NAULA_OK;
}

/**
 * Every name in `folder`, read before any is acted on: a listing that removes as it reads can be fed new names behind
 * its cursor for as long as another program writes, so a pass would never end.
 */
static naula_status read_snapshot(int folder, listing_snapshot *taken, unsigned long *error) {
    int copy = dup(folder);
    DIR *listing = copy < 0 ? NULL : fdopendir(copy);
    if (listing == NULL) {
        naula_status status = refused(error);
        if (copy >= 0) {
            close(copy);
        }
        return status;
    }
    rewinddir(listing);
    naula_status status = NAULA_OK;
    while (status == NAULA_OK) {
        errno = 0;
        struct dirent *entry = readdir(listing);
        if (entry == NULL) {
            status = errno != 0 ? refused(error) : NAULA_OK;
            break;
        }
        if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
            status = snapshot_append(taken, entry->d_name);
        }
    }
    closedir(listing);
    return status;
}

/** Unlinks the entry `name` of `folder`, which is no real folder, unless it is mounted there from elsewhere. */
static naula_status remove_entry(removal *removing, int folder, const char *name, const struct stat *found,
                                 unsigned long *error) {
    mount_identity identity;
    if (mount_identity_at(folder, name, found->st_dev, &identity) == ENOENT) {
        return NAULA_OK;
    }
    naula_status status = judge_mount(&removing->mounts, &identity, error);
    if (status != NAULA_OK) {
        return status;
    }
    return unlinkat(folder, name, 0) == 0 || errno == ENOENT ? NAULA_OK : refused(error);
}

/**
 * Removes the entry `name` of `folder` unless it is a real folder, which is handed back opened in `descend`; a file
 * on another file system or mount, a bind-mounted file included, is refused, never removed.
 */
static naula_status take_entry(removal *removing, int folder, const char *name, int *descend, char **descend_name,
                               unsigned long *error) {
    struct stat found;
    if (fstatat(folder, name, &found, AT_SYMLINK_NOFOLLOW) != 0) {
        return errno == ENOENT ? NAULA_OK : refused(error);
    }
    if (!S_ISDIR(found.st_mode)) {
        return remove_entry(removing, folder, name, &found, error);
    }
    *descend_name = copy_of(name, strlen(name));
    if (*descend_name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    disk_test_reach(DISK_TEST_BEFORE_ENTRY_OPEN, name);
    *descend = open_folder_at(folder, name);
    if (*descend < 0) {
        naula_status status = refused(error);
        naula_memory_release(*descend_name);
        *descend_name = NULL;
        return status;
    }
    return NAULA_OK;
}

/** The descriptor of the folder below the top of the stack, reopened through `..` when it was closed. */
static naula_status parent_of_top(removal *removing, int *parent, unsigned long *error) {
    if (removing->depth == 1) {
        *parent = removing->parent;
        return NAULA_OK;
    }
    removal_frame *below = &removing->frames[removing->depth - 2];
    if (below->folder < 0) {
        int reopened = openat(removing->frames[removing->depth - 1].folder, "..", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        struct stat found;
        if (reopened < 0 || fstat(reopened, &found) != 0) {
            naula_status status = refused(error);
            if (reopened >= 0) {
                close(reopened);
            }
            return status;
        }
        if (found.st_dev != below->device || found.st_ino != below->inode) {
            close(reopened);
            *error = ESTALE;
            return NAULA_REFUSED;
        }
        below->folder = reopened;
    }
    *parent = below->folder;
    return NAULA_OK;
}

/** Removes the emptied top folder and pops it; one that something refilled first stays, with `refilled` set. */
static naula_status remove_top_folder(removal *removing, int *refilled, unsigned long *error) {
    *refilled = 0;
    int parent = -1;
    naula_status status = parent_of_top(removing, &parent, error);
    removal_frame *top = &removing->frames[removing->depth - 1];
    if (status == NAULA_OK && unlinkat(parent, top->name, AT_REMOVEDIR) != 0) {
        if (errno == ENOTEMPTY || errno == EEXIST) {
            *refilled = 1;
            return NAULA_OK;
        }
        status = refused(error);
    }
    pop_frame(removing);
    return status;
}

/**
 * A folder found holding entries after a snapshot of it was worked through was refilled by another program. One
 * holding more than the snapshot before it is refilled faster than it is emptied, which no number of listings outruns.
 */
static naula_status count_refill(removal *removing, removal_frame *top, int outpaced, unsigned long *error) {
    if (++top->refills < DISK_REMOVAL_REFILL_PASSES && !outpaced) {
        return NAULA_OK;
    }
    removing->reason = DISK_REMOVAL_REFILLED;
    *error = ENOTEMPTY;
    return NAULA_REFUSED;
}

/** Takes a new snapshot of the top folder once the last is worked through, and removes the folder when it is empty. */
static naula_status relist_top(removal *removing, unsigned long *error) {
    removal_frame *top = &removing->frames[removing->depth - 1];
    int worked_through = top->listed;
    size_t previous = top->listing.count;
    top->listed = 1;
    top->listing.length = 0;
    top->listing.count = 0;
    top->next = 0;
    naula_status status = read_snapshot(top->folder, &top->listing, error);
    if (status != NAULA_OK) {
        return status;
    }
    if (top->listing.length > 0) {
        return worked_through ? count_refill(removing, top, top->listing.count > previous, error) : NAULA_OK;
    }
    int refilled = 0;
    status = remove_top_folder(removing, &refilled, error);
    return status == NAULA_OK && refilled ? count_refill(removing, top, 0, error) : status;
}

/**
 * One step of the walk: the top folder's next name goes, or is pushed when it is a real folder, so the folder below
 * carries on with its own snapshot once that one is removed; a snapshot worked through is followed by a new one.
 */
static naula_status take_one_step(removal *removing, unsigned long *error) {
    removal_frame *top = &removing->frames[removing->depth - 1];
    if (top->next >= top->listing.length) {
        return relist_top(removing, error);
    }
    const char *name = top->listing.names + top->next;
    top->next += strlen(name) + 1;
    int descend = -1;
    char *child = NULL;
    naula_status status = take_entry(removing, top->folder, name, &descend, &child, error);
    return status == NAULA_OK && descend >= 0 ? push_frame(removing, descend, child, error) : status;
}

/** Empties and removes the folder `name` in `parent`, depth first, on its own stack rather than the call stack. */
static naula_status remove_tree_at(removal *removing, int parent, const char *name, unsigned long *error) {
    removing->parent = parent;
    char *own_name = copy_of(name, strlen(name));
    int clone = own_name == NULL ? -1 : open_folder_at(parent, name);
    naula_status status = own_name == NULL ? NAULA_OUT_OF_MEMORY : (clone < 0 ? refused(error) : NAULA_OK);
    if (status == NAULA_OK) {
        status = push_frame(removing, clone, own_name, error);
    } else {
        naula_memory_release(own_name);
    }
    while (status == NAULA_OK && removing->depth > 0) {
        status = take_one_step(removing, error);
    }
    while (removing->depth > 0) {
        pop_frame(removing);
    }
    naula_memory_release(removing->frames);
    return status;
}

naula_status disk_tree_remove(const char *root, const char *below, disk_removal_refusal *reason,
                              unsigned long *error) {
    *reason = DISK_REMOVAL_REFUSED;
    *error = 0;
    char *copy = copy_of(below, strlen(below));
    if (copy == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    removal removing;
    memset(&removing, 0, sizeof removing);
    int parent = -1;
    const char *name = NULL;
    removing.mounts.needs_mount_id = 1;
    naula_status status = walk_from_root(root, copy, &removing.mounts, &parent, &name, error);
    if (status == NAULA_OK) {
        status = remove_tree_at(&removing, parent, name, error);
    }
    if (status == NAULA_OK) {
        fsync(parent);
    }
    if (parent >= 0) {
        close(parent);
    }
    naula_memory_release(copy);
    *reason = removing.mounts.reason != DISK_REMOVAL_REFUSED ? removing.mounts.reason : removing.reason;
    if (status == NAULA_REFUSED && *reason == DISK_REMOVAL_REFUSED && *error == EBUSY) {
        *reason = DISK_REMOVAL_HELD;
    }
    return status;
}

naula_status disk_identity_of(const char *path, disk_identity *identity, unsigned long *error) {
    struct stat found;
    *error = 0;
    memset(identity, 0, sizeof *identity);
    if (lstat(path, &found) != 0) {
        *error = (unsigned long)errno;
        return errno == ENOENT || errno == ENOTDIR ? NAULA_NOT_FOUND : NAULA_REFUSED;
    }
    identity->volume = (uint64_t)found.st_dev;
    identity->low = (uint64_t)found.st_ino;
    return NAULA_OK;
}

naula_status disk_real_folder(const char *path, char **real, unsigned long *error) {
    *real = NULL;
    *error = 0;
    char resolved[PATH_MAX];
    if (realpath(path, resolved) == NULL) {
        *error = (unsigned long)errno;
        return errno == ENOENT ? NAULA_NOT_FOUND : NAULA_REFUSED;
    }
    int folder = open(resolved, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    naula_status status = folder >= 0 ? NAULA_OK : refused(error);
    if (folder >= 0) {
        close(folder);
    }
    if (status == NAULA_OK) {
        *real = copy_of(resolved, strlen(resolved));
        status = *real == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    return status;
}

static naula_status hash_descriptor(int descriptor, uint8_t digest[DISK_HASH_SIZE], unsigned long *error) {
    uint8_t *buffer = naula_memory_allocate(HASH_BUFFER_SIZE);
    download_sha256 hash;
    ssize_t got = 1;
    if (buffer == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    download_sha256_start(&hash);
    while (got > 0 || (got < 0 && errno == EINTR)) {
        got = read(descriptor, buffer, HASH_BUFFER_SIZE);
        if (got > 0) {
            download_sha256_add(&hash, buffer, (size_t)got);
        }
    }
    naula_status status = got < 0 ? refused(error) : NAULA_OK;
    download_sha256_finish(&hash, digest);
    naula_memory_release(buffer);
    return status;
}

naula_status disk_file_hash(const char *path, uint8_t digest[DISK_HASH_SIZE], int *is_executable, unsigned long *error) {
    struct stat found;
    *is_executable = 0;
    *error = 0;
    int descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0) {
        *error = (unsigned long)errno;
        return errno == ENOENT ? NAULA_NOT_FOUND : NAULA_REFUSED;
    }
    naula_status status = fstat(descriptor, &found) == 0 ? NAULA_OK : refused(error);
    if (status == NAULA_OK && !S_ISREG(found.st_mode)) {
        *error = EINVAL;
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        *is_executable = (found.st_mode & S_IXUSR) != 0;
        status = hash_descriptor(descriptor, digest, error);
    }
    close(descriptor);
    return status;
}

naula_status disk_file_read(const char *path, uint8_t **bytes, size_t *length, unsigned long *error) {
    *bytes = NULL;
    *length = 0;
    *error = 0;
    disk_test_reach(DISK_TEST_BEFORE_FILE_OPEN, path);
    int descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0) {
        *error = (unsigned long)errno;
        return errno == ENOENT ? NAULA_NOT_FOUND : NAULA_REFUSED;
    }
    struct stat found;
    naula_status status = fstat(descriptor, &found) == 0 ? NAULA_OK : refused(error);
    if (status == NAULA_OK && (!S_ISREG(found.st_mode) || found.st_size < 0 || found.st_size > FILE_LIMIT)) {
        *error = EINVAL;
        status = NAULA_REFUSED;
    }
    int flags = status == NAULA_OK ? fcntl(descriptor, F_GETFL) : -1;
    if (status == NAULA_OK && (flags < 0 || fcntl(descriptor, F_SETFL, flags & ~O_NONBLOCK) != 0)) {
        status = refused(error);
    }
    size_t expected = status == NAULA_OK ? (size_t)found.st_size : 0;
    *bytes = status == NAULA_OK ? naula_memory_allocate(expected + 1) : NULL;
    if (status == NAULA_OK && *bytes == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    size_t total = 0;
    while (status == NAULA_OK && total < expected) {
        ssize_t got = read(descriptor, *bytes + total, expected - total);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            *error = got < 0 ? (unsigned long)errno : EIO;
            status = NAULA_REFUSED;
            break;
        }
        total += (size_t)got;
    }
    close(descriptor);
    if (status != NAULA_OK) {
        naula_memory_release(*bytes);
        *bytes = NULL;
        return status;
    }
    (*bytes)[total] = 0;
    *length = total;
    return NAULA_OK;
}

static int write_all(int descriptor, const uint8_t *bytes, size_t length) {
    size_t total = 0;
    while (total < length) {
        ssize_t written = write(descriptor, bytes + total, length - total);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return 0;
        }
        total += (size_t)written;
    }
    return 1;
}

static naula_status clear_stale_temporary(int folder, const char *temporary, unsigned long *error) {
    struct stat found;
    if (fstatat(folder, temporary, &found, AT_SYMLINK_NOFOLLOW) != 0) {
        return errno == ENOENT ? NAULA_OK : refused(error);
    }
    if (!S_ISREG(found.st_mode)) {
        *error = EEXIST;
        return NAULA_REFUSED;
    }
    return unlinkat(folder, temporary, 0) == 0 ? NAULA_OK : refused(error);
}

static naula_status write_temporary(int folder, const char *temporary, const uint8_t *bytes, size_t length,
                                    unsigned long *error) {
    int descriptor = openat(folder, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0666);
    if (descriptor < 0) {
        return refused(error);
    }
    naula_status status = write_all(descriptor, bytes, length) && fsync(descriptor) == 0 ? NAULA_OK : refused(error);
    close(descriptor);
    if (status != NAULA_OK) {
        unlinkat(folder, temporary, 0);
    }
    return status;
}

naula_status disk_file_replace(const char *root, const char *below, const uint8_t *bytes, size_t length,
                               disk_walk_purpose purpose, unsigned long *error) {
    *error = 0;
    disk_walk walk;
    naula_status status = disk_walk_to_parent(root, below, purpose, &walk, error);
    size_t name_length = status == NAULA_OK ? strlen(walk.name) : 0;
    char *temporary = status == NAULA_OK ? naula_memory_allocate(name_length + 11) : NULL;
    if (status == NAULA_OK && temporary == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK) {
        memcpy(temporary, walk.name, name_length);
        memcpy(temporary + name_length, ".naula-tmp", 11);
        status = clear_stale_temporary(walk.parent, temporary, error);
    }
    if (status == NAULA_OK) {
        status = write_temporary(walk.parent, temporary, bytes, length, error);
    }
    if (status == NAULA_OK && renameat(walk.parent, temporary, walk.parent, walk.name) != 0) {
        status = refused(error);
        unlinkat(walk.parent, temporary, 0);
    }
    if (status == NAULA_OK) {
        fsync(walk.parent);
    }
    naula_memory_release(temporary);
    disk_walk_release(&walk);
    return status;
}

void disk_names_release(char **names, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(names[index]);
    }
    naula_memory_release(names);
}

static naula_status append_name(char ***names, size_t *count, size_t *capacity, const char *name) {
    if (*count == *capacity) {
        size_t grown = *capacity == 0 ? 16 : *capacity * 2;
        char **larger = naula_memory_reallocate(*names, grown * sizeof *larger);
        if (larger == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        *names = larger;
        *capacity = grown;
    }
    char *copy = copy_of(name, strlen(name));
    if (copy == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    (*names)[(*count)++] = copy;
    return NAULA_OK;
}

disk_writability disk_file_writability(const char *path) {
    struct stat facts;
    char *folder = naula_memory_duplicate_text(path);
    char *slash = folder == NULL ? NULL : strrchr(folder, '/');
    int can = slash != NULL && lstat(path, &facts) == 0 && S_ISREG(facts.st_mode) && (facts.st_mode & 0222) != 0 &&
              access(path, W_OK) == 0;
    if (can) {
        slash[slash == folder] = '\0';
        can = access(folder, W_OK | X_OK) == 0;
    }
    naula_memory_release(folder);
    return can ? DISK_WRITABLE : DISK_READ_ONLY;
}

naula_status disk_names(const char *path, char ***names, size_t *count, unsigned long *error) {
    *names = NULL;
    *count = 0;
    *error = 0;
    int folder = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    DIR *listing = folder < 0 ? NULL : fdopendir(folder);
    if (listing == NULL) {
        naula_status status = refused(error);
        if (folder >= 0) {
            close(folder);
        }
        return status;
    }
    size_t capacity = 0;
    naula_status status = NAULA_OK;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(listing);
        if (entry == NULL) {
            status = errno != 0 ? refused(error) : NAULA_OK;
            break;
        }
        if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
            status = append_name(names, count, &capacity, entry->d_name);
            if (status != NAULA_OK) {
                break;
            }
        }
    }
    closedir(listing);
    if (status != NAULA_OK) {
        disk_names_release(*names, *count);
        *names = NULL;
        *count = 0;
    }
    return status;
}

naula_status disk_appender_open(const char *root, const char *below, int create, disk_appender **appender,
                                unsigned long *error) {
    *appender = NULL;
    *error = 0;
    disk_appender *made = naula_memory_allocate(sizeof *made);
    if (made == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    disk_walk walk;
    naula_status status = disk_walk_to_parent(root, below, DISK_FOR_NAULA_FILE, &walk, error);
    int flags = O_WRONLY | O_APPEND | O_NOFOLLOW | (create ? O_CREAT | O_EXCL : 0);
    int descriptor = status == NAULA_OK ? openat(walk.parent, walk.name, flags, 0666) : -1;
    if (status == NAULA_OK && descriptor < 0) {
        status = refused(error);
    }
    if (status == NAULA_OK && create) {
        fsync(walk.parent);
    }
    disk_walk_release(&walk);
    if (status != NAULA_OK) {
        if (descriptor >= 0) {
            close(descriptor);
        }
        naula_memory_release(made);
        return status;
    }
    made->descriptor = descriptor;
    *appender = made;
    return NAULA_OK;
}

naula_status disk_append(disk_appender *appender, const char *bytes, size_t length, unsigned long *error) {
    *error = 0;
    if (!write_all(appender->descriptor, (const uint8_t *)bytes, length) || fsync(appender->descriptor) != 0) {
        return refused(error);
    }
    return NAULA_OK;
}

void disk_appender_close(disk_appender *appender) {
    if (appender != NULL) {
        close(appender->descriptor);
        naula_memory_release(appender);
    }
}

void disk_utc_stamp(char stamp[17]) {
    time_t now = time(NULL);
    struct tm parts;
    memset(&parts, 0, sizeof parts);
    gmtime_r(&now, &parts);
    snprintf(stamp, 17, "%04u%02u%02uT%02u%02u%02uZ", (unsigned)(parts.tm_year + 1900) % 10000u,
             (unsigned)(parts.tm_mon + 1) % 100u, (unsigned)parts.tm_mday % 100u, (unsigned)parts.tm_hour % 100u,
             (unsigned)parts.tm_min % 100u, (unsigned)parts.tm_sec % 100u);
}

int disk_error_is_mount(unsigned long error) {
    return error == EXDEV;
}

int disk_error_is_mount_unverifiable(unsigned long error) {
    return error == DISK_ERROR_MOUNT_UNVERIFIABLE;
}

void disk_error_text(unsigned long error, char *text, size_t capacity) {
    if (capacity > 0 && disk_error_is_mount_unverifiable(error)) {
        snprintf(text, capacity, "this system gives no mount id for a folder on the way");
    } else if (capacity > 0) {
        snprintf(text, capacity, "%s (errno %lu)", strerror((int)error), error);
    }
}

struct disk_owned_file {
    int folder;
    char *name;
};

naula_status disk_owned_file_create(const char *root, const char *below, const uint8_t *bytes, size_t length,
                                    int *exists, disk_owned_file **owned, unsigned long *error) {
    *owned = NULL;
    *exists = 0;
    *error = 0;
    disk_owned_file *made = naula_memory_allocate(sizeof *made);
    if (made == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    disk_walk walk;
    naula_status status = disk_walk_to_parent(root, below, DISK_FOR_NAULA_FILE, &walk, error);
    made->name = status == NAULA_OK ? copy_of(walk.name, strlen(walk.name)) : NULL;
    if (status == NAULA_OK && made->name == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    int descriptor = status == NAULA_OK ? openat(walk.parent, walk.name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0666)
                                        : -1;
    if (status == NAULA_OK && descriptor < 0) {
        *exists = errno == EEXIST;
        status = refused(error);
    } else if (status == NAULA_OK) {
        status = write_all(descriptor, bytes, length) && fsync(descriptor) == 0 ? NAULA_OK : refused(error);
        close(descriptor);
        if (status != NAULA_OK) {
            unlinkat(walk.parent, walk.name, 0);
        } else {
            fsync(walk.parent);
        }
    }
    if (status != NAULA_OK) {
        naula_memory_release(made->name);
        naula_memory_release(made);
        disk_walk_release(&walk);
        return status;
    }
    made->folder = walk.parent;
    walk.parent = -1;
    disk_walk_release(&walk);
    *owned = made;
    return NAULA_OK;
}

void disk_owned_file_remove(disk_owned_file *owned) {
    if (owned != NULL) {
        unlinkat(owned->folder, owned->name, 0);
    }
    disk_owned_file_abandon(owned);
}

void disk_owned_file_abandon(disk_owned_file *owned) {
    if (owned != NULL) {
        close(owned->folder);
        naula_memory_release(owned->name);
        naula_memory_release(owned);
    }
}

unsigned long disk_process_id(void) {
    return (unsigned long)getpid();
}

struct disk_lock {
    int descriptor;
};

/**
 * @implNote Made exclusively, else opened as it is: on macOS an open that may do either fails with ENOENT for one of
 * two that make the same file at once.
 */
static int open_or_make_at(int folder, const char *name) {
    int flags = O_RDWR | O_NOFOLLOW | O_CLOEXEC;
    int made = openat(folder, name, flags | O_CREAT | O_EXCL, 0666);
    return made >= 0 || errno != EEXIST ? made : openat(folder, name, flags);
}

/** @implNote flock, not fcntl: an fcntl lock is the process's, so a second open of the file in it would not wait. */
naula_status disk_lock_try(const char *root, const char *below, int *busy, disk_lock **lock, unsigned long *error) {
    *lock = NULL;
    *busy = 0;
    *error = 0;
    disk_walk walk;
    naula_status status = disk_walk_to_parent(root, below, DISK_FOR_NAULA_FILE, &walk, error);
    int descriptor = status == NAULA_OK ? open_or_make_at(walk.parent, walk.name) : -1;
    if (status == NAULA_OK && descriptor < 0) {
        status = refused(error);
    }
    disk_walk_release(&walk);
    if (status != NAULA_OK) {
        return status;
    }
    if (flock(descriptor, LOCK_EX | LOCK_NB) != 0) {
        *busy = errno == EWOULDBLOCK;
        status = refused(error);
        close(descriptor);
        return status;
    }
    *lock = naula_memory_allocate(sizeof **lock);
    if (*lock == NULL) {
        close(descriptor);
        return NAULA_OUT_OF_MEMORY;
    }
    (*lock)->descriptor = descriptor;
    return NAULA_OK;
}

void disk_lock_release(disk_lock *lock) {
    if (lock != NULL) {
        flock(lock->descriptor, LOCK_UN);
        close(lock->descriptor);
        naula_memory_release(lock);
    }
}

int disk_process_is_alive(unsigned long process_id) {
    if (process_id == 0 || process_id > (unsigned long)INT_MAX) {
        return 0;
    }
    return kill((pid_t)process_id, 0) == 0 || errno == EPERM;
}
