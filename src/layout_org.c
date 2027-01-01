#include <stdio.h>
#include <string.h>

#include "download/sha256.h"
#include "layout_internal.h"
#include "naula/memory.h"

#define ID_FOLDER_DIGITS 12

static char lowered(char character) {
    return character >= 'A' && character <= 'Z' ? (char)(character - 'A' + 'a') : character;
}

void layout_org_folder_name(const naula_id *own, const naula_id *declaring, const char *name, char folder[13]) {
    folder[0] = '\0';
    if (own != NULL) {
        naula_id_folder(own, folder);
    }
    if (folder[0] != '\0') {
        return;
    }
    const naula_id *repository = own != NULL ? own : declaring;
    const char *known = repository == NULL                   ? ""
                        : repository->kind == NAULA_ID_GIT   ? repository->commit
                        : repository->local_name == NULL     ? ""
                                                             : repository->local_name;
    download_sha256 hash;
    char hex[65];
    download_sha256_start(&hash);
    download_sha256_add(&hash, (const uint8_t *)known, strlen(known));
    download_sha256_add(&hash, (const uint8_t *)"\n", 1);
    for (const char *each = name; *each != '\0'; each++) {
        uint8_t character = (uint8_t)lowered(*each);
        download_sha256_add(&hash, &character, 1);
    }
    download_sha256_hex(&hash, hex);
    memcpy(folder, hex, ID_FOLDER_DIGITS);
    folder[ID_FOLDER_DIGITS] = '\0';
}

/** @implNote Claude Code ends an import at the first space that has no backslash before it. */
static char *escaped_line(const char *path) {
    char *line = naula_memory_allocate(strlen(path) * 2 + 3);
    if (line == NULL) {
        return NULL;
    }
    char *cursor = line;
    *cursor++ = '@';
    for (const char *each = path; *each != '\0'; each++) {
        if (*each == ' ') {
            *cursor++ = '\\';
        }
        *cursor++ = *each;
    }
    memcpy(cursor, "\n", 2);
    return line;
}

char *layout_import_line(const char *root, const char *folder, const char *imported) {
    if (!layout_path_strictly_encloses(folder, imported)) {
        return escaped_line(imported);
    }
    char *relative = layout_relative(layout_below_root(root, folder), layout_below_root(root, imported));
    char *line = relative == NULL ? NULL : escaped_line(relative);
    naula_memory_release(relative);
    return line;
}

char *layout_imported(const char *folder, const char *line) {
    char *path = naula_memory_duplicate_text(line + 1);
    if (path == NULL) {
        return NULL;
    }
    path[strcspn(path, "\r\n")] = '\0';
    char *kept = path;
    for (const char *each = path; *each != '\0'; each++) {
        if (each[0] != '\\' || each[1] != ' ') {
            *kept++ = *each;
        }
    }
    *kept = '\0';
    if (layout_filesystem_root_length(path) > 0) {
        return path;
    }
    char *joined = layout_join(folder, path);
    naula_memory_release(path);
    return joined;
}
