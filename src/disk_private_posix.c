#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "disk_posix_internal.h"
#include "disk_private.h"
#include "naula/memory.h"

#define OTHERS_WRITE 0022
#define OTHERS_ANYTHING 0077
#define FOLDER_MODE 0700
#define FILE_MODE 0600

struct disk_private_folder {
    int descriptor;
};

static naula_status refused(unsigned long *error) {
    *error = (unsigned long)errno;
    return NAULA_REFUSED;
}

/** Hands out the open folder, closing it where that fails. */
static naula_status keep(int descriptor, disk_private_folder **folder) {
    *folder = naula_memory_allocate(sizeof **folder);
    if (*folder == NULL) {
        close(descriptor);
        return NAULA_OUT_OF_MEMORY;
    }
    (*folder)->descriptor = descriptor;
    return NAULA_OK;
}

/** Whether the open folder is this user's; `mode` answers who may reach it. */
static naula_status judge_owner(int descriptor, mode_t *mode, disk_private_refusal *refusal, unsigned long *error) {
    struct stat facts;
    if (fstat(descriptor, &facts) != 0) {
        return refused(error);
    }
    if (facts.st_uid != geteuid()) {
        *refusal = DISK_PRIVATE_NOT_OWN;
        return NAULA_REFUSED;
    }
    *mode = facts.st_mode;
    return NAULA_OK;
}

naula_status disk_private_base_open(const char *path, disk_private_folder **base, disk_private_refusal *refusal,
                                    unsigned long *error) {
    *base = NULL;
    *error = 0;
    *refusal = DISK_PRIVATE_REFUSED;
    int descriptor = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0) {
        return refused(error);
    }
    mode_t mode = 0;
    naula_status status = judge_owner(descriptor, &mode, refusal, error);
    if (status == NAULA_OK && (mode & OTHERS_WRITE) != 0) {
        *refusal = DISK_PRIVATE_WRITABLE;
        status = NAULA_REFUSED;
    }
    if (status != NAULA_OK) {
        close(descriptor);
        return status;
    }
    return keep(descriptor, base);
}

static int open_below(const disk_private_folder *parent, const char *name) {
    return openat(parent->descriptor, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

naula_status disk_private_folder_enter(const disk_private_folder *parent, const char *name,
                                       disk_private_folder **folder, disk_private_refusal *refusal,
                                       unsigned long *error) {
    *folder = NULL;
    *error = 0;
    *refusal = DISK_PRIVATE_REFUSED;
    if (mkdirat(parent->descriptor, name, FOLDER_MODE) != 0 && errno != EEXIST) {
        return refused(error);
    }
    int descriptor = open_below(parent, name);
    if (descriptor < 0) {
        return refused(error);
    }
    mode_t mode = 0;
    naula_status status = judge_owner(descriptor, &mode, refusal, error);
    if (status == NAULA_OK && (mode & OTHERS_ANYTHING) != 0 && fchmod(descriptor, FOLDER_MODE) != 0) {
        status = refused(error);
    }
    if (status != NAULA_OK) {
        close(descriptor);
        return status;
    }
    return keep(descriptor, folder);
}

naula_status disk_private_folder_make(const disk_private_folder *parent, const char *name, int *exists,
                                      disk_private_folder **folder, unsigned long *error) {
    *folder = NULL;
    *exists = 0;
    *error = 0;
    if (mkdirat(parent->descriptor, name, FOLDER_MODE) != 0) {
        *exists = errno == EEXIST;
        return refused(error);
    }
    int descriptor = open_below(parent, name);
    return descriptor < 0 ? refused(error) : keep(descriptor, folder);
}

naula_status disk_private_file_write(const disk_private_folder *folder, const char *name, const uint8_t *bytes,
                                     size_t length, unsigned long *error) {
    *error = 0;
    int descriptor =
        openat(folder->descriptor, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, FILE_MODE);
    if (descriptor < 0) {
        return refused(error);
    }
    naula_status status = disk_descriptor_write(descriptor, bytes, length) ? NAULA_OK : refused(error);
    if (close(descriptor) != 0 && status == NAULA_OK) {
        status = refused(error);
    }
    return status;
}

naula_status disk_private_file_read(const disk_private_folder *folder, const char *name, uint8_t **bytes, size_t *length,
                                    unsigned long *error) {
    return disk_descriptor_read(openat(folder->descriptor, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC), bytes,
                                length, error);
}

void disk_private_folder_close(disk_private_folder *folder) {
    if (folder != NULL) {
        close(folder->descriptor);
        naula_memory_release(folder);
    }
}
