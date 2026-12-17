#include <wchar.h>

#include "disk_private.h"
#include "disk_windows_internal.h"
#include "naula/memory.h"
#include "wide_path.h"

#define FOLDER_ACCESS (FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE)

/** Without FILE_SHARE_DELETE, so the folder keeps its name and place while it is held. */
#define FOLDER_SHARE (FILE_SHARE_READ | FILE_SHARE_WRITE)

struct disk_private_folder {
    relative_opener opener;
    HANDLE handle;
};

static naula_status refused(unsigned long *error) {
    *error = GetLastError();
    return NAULA_REFUSED;
}

static naula_status keep(const relative_opener *opener, HANDLE handle, disk_private_folder **folder) {
    *folder = naula_memory_allocate(sizeof **folder);
    if (*folder == NULL) {
        CloseHandle(handle);
        return NAULA_OUT_OF_MEMORY;
    }
    (*folder)->opener = *opener;
    (*folder)->handle = handle;
    return NAULA_OK;
}

naula_status disk_private_base_open(const char *path, disk_private_folder **base, disk_private_refusal *refusal,
                                    unsigned long *error) {
    *base = NULL;
    *error = 0;
    *refusal = DISK_PRIVATE_REFUSED;
    relative_opener opener;
    if (!relative_opener_load(&opener)) {
        return refused(error);
    }
    wchar_t *wide = NULL;
    naula_status status = wide_path(path, &wide);
    if (status != NAULA_OK) {
        return status;
    }
    HANDLE handle = CreateFileW(wide, FOLDER_ACCESS, FOLDER_SHARE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS, NULL);
    DWORD code = GetLastError();
    naula_memory_release(wide);
    if (handle == INVALID_HANDLE_VALUE) {
        *error = code;
        return NAULA_REFUSED;
    }
    return keep(&opener, handle, base);
}

static naula_status open_entry(const disk_private_folder *parent, const char *name, ACCESS_MASK access, ULONG share,
                               ULONG disposition, ULONG options, HANDLE *opened, unsigned long *error) {
    wchar_t *wide = NULL;
    naula_status status = wide_text(name, &wide);
    if (status == NAULA_OK) {
        status = disk_open_at(&parent->opener, parent->handle, wide, (DWORD)(wcslen(wide) * sizeof *wide), access, share,
                              disposition, options | DISK_OPEN_OPTIONS, opened, error);
    }
    naula_memory_release(wide);
    return status;
}

static naula_status refuse_link(HANDLE handle, unsigned long *error) {
    BY_HANDLE_FILE_INFORMATION facts;
    if (!GetFileInformationByHandle(handle, &facts)) {
        return refused(error);
    }
    if (facts.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        *error = ERROR_DIRECTORY;
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static naula_status open_folder(const disk_private_folder *parent, const char *name, ULONG disposition,
                                disk_private_folder **folder, unsigned long *error) {
    HANDLE handle = INVALID_HANDLE_VALUE;
    naula_status status =
        open_entry(parent, name, FOLDER_ACCESS, FOLDER_SHARE, disposition, FILE_DIRECTORY_FILE, &handle, error);
    if (status != NAULA_OK) {
        return status;
    }
    status = refuse_link(handle, error);
    if (status != NAULA_OK) {
        CloseHandle(handle);
        return status;
    }
    return keep(&parent->opener, handle, folder);
}

naula_status disk_private_folder_enter(const disk_private_folder *parent, const char *name,
                                       disk_private_folder **folder, disk_private_refusal *refusal,
                                       unsigned long *error) {
    *folder = NULL;
    *error = 0;
    *refusal = DISK_PRIVATE_REFUSED;
    return open_folder(parent, name, FILE_OPEN_IF, folder, error);
}

naula_status disk_private_folder_make(const disk_private_folder *parent, const char *name, int *exists,
                                      disk_private_folder **folder, unsigned long *error) {
    *folder = NULL;
    *error = 0;
    naula_status status = open_folder(parent, name, FILE_CREATE, folder, error);
    *exists = status != NAULA_OK && (*error == ERROR_FILE_EXISTS || *error == ERROR_ALREADY_EXISTS);
    return status;
}

naula_status disk_private_file_write(const disk_private_folder *folder, const char *name, const uint8_t *bytes,
                                     size_t length, unsigned long *error) {
    *error = 0;
    HANDLE file = INVALID_HANDLE_VALUE;
    naula_status status = open_entry(folder, name, GENERIC_WRITE | SYNCHRONIZE, 0, FILE_CREATE, FILE_NON_DIRECTORY_FILE,
                                     &file, error);
    if (status != NAULA_OK) {
        return status;
    }
    status = disk_handle_write(file, bytes, length) ? NAULA_OK : refused(error);
    CloseHandle(file);
    return status;
}

naula_status disk_private_file_read(const disk_private_folder *folder, const char *name, uint8_t **bytes, size_t *length,
                                    unsigned long *error) {
    *bytes = NULL;
    *length = 0;
    *error = 0;
    HANDLE file = INVALID_HANDLE_VALUE;
    naula_status status = open_entry(folder, name, GENERIC_READ | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                     FILE_OPEN, FILE_NON_DIRECTORY_FILE, &file, error);
    if (status != NAULA_OK) {
        return *error == ERROR_FILE_NOT_FOUND ? NAULA_NOT_FOUND : status;
    }
    status = disk_handle_read(file, bytes, length, error);
    CloseHandle(file);
    return status;
}

void disk_private_folder_close(disk_private_folder *folder) {
    if (folder != NULL) {
        CloseHandle(folder->handle);
        naula_memory_release(folder);
    }
}
