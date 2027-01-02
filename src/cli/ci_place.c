#include "ci_place.h"

#include "ci_file.h"
#include "ci_workflows.h"
#include "cli.h"
#include "naula/memory.h"

static const char *const FOLDERS[] = {"", CI_FOLDER "/"};

static naula_status holds(const char *repository, const char *folder, const char *name, int *is_there) {
    char *path = cli_format("%s/%s%s", repository, folder, name);
    *is_there = path != NULL && cli_exists(path);
    naula_memory_release(path);
    return path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** A folder `workflows` at the top is the repo's own, so it is looked for in the folder of naula alone, as the last name. */
static naula_status refuse_outside(const char *repository, const char *other, naula_refusal *refusal) {
    static const char *const names[] = {CI_FILE_NAME, CI_RESOLVED_NAME, CI_WORKFLOWS_FOLDER};
    size_t count = other[0] == '\0' ? 2 : 3;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        int is_there = 0;
        status = holds(repository, other, names[index], &is_there);
        if (is_there) {
            naula_refuse_on_one_line(refusal, "ci-file-twice", "keep all of them in " CI_FOLDER ", or both files at the top",
                                     "%s%s stands apart from the ci.json of the repo", other, names[index]);
            status = NAULA_REFUSED;
        }
    }
    return status;
}

naula_status ci_place_find(const char *repository, const char **folder, naula_refusal *refusal) {
    for (size_t index = 0; index < sizeof FOLDERS / sizeof FOLDERS[0]; index++) {
        int is_there = 0;
        naula_status status = holds(repository, FOLDERS[index], CI_FILE_NAME, &is_there);
        if (status != NAULA_OK || is_there) {
            *folder = FOLDERS[index];
            return status != NAULA_OK ? status : refuse_outside(repository, FOLDERS[1 - index], refusal);
        }
    }
    naula_refuse_on_one_line(refusal, "ci-file-missing", "write one there, or name another folder with --repo",
                             "%s holds no ci.json, neither at the top nor in " CI_FOLDER, repository);
    return NAULA_REFUSED;
}
