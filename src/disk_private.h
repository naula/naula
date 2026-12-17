#ifndef NAULA_DISK_PRIVATE_H
#define NAULA_DISK_PRIVATE_H

/**
 * Folders naula makes for this user alone and keeps open, for what it hands a program of its own and takes back. What is
 * written and read goes through the open folder, so it is that very one, whatever its path names by then.
 *
 * On POSIX such a folder is made 0700 and a file in it 0600, each in the one call that makes it. On Windows they take the
 * ACL their parent passes on, which below the user's own folder admits that user, SYSTEM and administrators, and nobody
 * can rename or remove a folder while it is held.
 */

#include <stddef.h>
#include <stdint.h>

#include "naula/status.h"

typedef struct disk_private_folder disk_private_folder;

/** Why a folder was refused: by the system, whose number is in `error`, or for who may reach it. */
typedef enum disk_private_refusal {
    DISK_PRIVATE_REFUSED = 0,
    DISK_PRIVATE_NOT_OWN = 1,
    DISK_PRIVATE_WRITABLE = 2
} disk_private_refusal;

/**
 * Opens the folder at `path`, a link on the way followed, to make private ones in. Refused on POSIX where it belongs to
 * another user or others can write into it, since they could then put a folder of their own in place of one made there.
 */
naula_status disk_private_base_open(const char *path, disk_private_folder **base, disk_private_refusal *refusal,
                                    unsigned long *error);

/** The folder `name` in `parent`, made where it is missing. One already there must be this user's, and is made 0700. */
naula_status disk_private_folder_enter(const disk_private_folder *parent, const char *name,
                                       disk_private_folder **folder, disk_private_refusal *refusal,
                                       unsigned long *error);

/** Makes `name` in `parent`; one already there refuses and sets `exists`. */
naula_status disk_private_folder_make(const disk_private_folder *parent, const char *name, int *exists,
                                      disk_private_folder **folder, unsigned long *error);

/** Makes the file `name`, which must not exist. */
naula_status disk_private_file_write(const disk_private_folder *folder, const char *name, const uint8_t *bytes,
                                     size_t length, unsigned long *error);

/** disk_file_read of `name` in the open folder. */
naula_status disk_private_file_read(const disk_private_folder *folder, const char *name, uint8_t **bytes, size_t *length,
                                    unsigned long *error);

/** Closes the folder and leaves it where it is. NULL does nothing. */
void disk_private_folder_close(disk_private_folder *folder);

#endif
