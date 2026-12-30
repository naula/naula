#include <stddef.h>
#include <string.h>

#include "layout_internal.h"
#include "naula/memory.h"
#include "repo_file_internal.h"

static int is_folder_of_links(const char *name) {
    return name[0] != '.' && repo_file_is_folder_name(name) && !layout_is_reserved(name);
}

static naula_status leave_out(layout_placement *placement, const char *why, const char *other) {
    placement->category_problem = why;
    placement->category_other = other == NULL ? NULL : naula_memory_duplicate_text(other);
    return other != NULL && placement->category_other == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Whether `segment` may be the folder below `parent`, which it is joined to, else `placement` is left out. */
static naula_status enter_folder(const layout_tree *tree, layout_placement *placement, char **parent, const char *segment) {
    if (!is_folder_of_links(segment)) {
        return leave_out(placement, "a part of it is no plain folder name, starts with a dot or is one naula keeps", NULL);
    }
    char *folder = layout_join(*parent, segment);
    naula_memory_release(*parent);
    *parent = folder;
    if (folder == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *org = layout_tree_org_folder_at(tree, folder);
    return org != NULL ? leave_out(placement, "that is the folder of an org", org) : NAULA_OK;
}

naula_status layout_enter_category(const layout_tree *tree, layout_placement *placement, const char *category,
                                   char **folder) {
    char *parts = naula_memory_duplicate_text(category);
    naula_status status = parts == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (char *segment = parts; status == NAULA_OK && segment != NULL && placement->category_problem == NULL;) {
        char *end = strchr(segment, '/');
        if (end != NULL) {
            *end = '\0';
        }
        status = enter_folder(tree, placement, folder, segment);
        segment = end == NULL ? NULL : end + 1;
    }
    naula_memory_release(parts);
    return status;
}

int layout_placement_has_link(const layout_placement *placement) {
    return placement->link != NULL && !placement->stays;
}

/** The placement whose link lies in the folder `link` names, NULL when there is none. */
static const layout_placement *category_at(const layout_placements *placements, const char *link) {
    for (size_t index = 0; index < placements->count; index++) {
        const layout_placement *placement = &placements->items[index];
        if (layout_placement_has_link(placement) && layout_path_strictly_encloses(link, placement->link)) {
            return placement;
        }
    }
    return NULL;
}

/** Answers in `losers` who gives way before any link is taken back, so the order of the repos decides nothing. */
static naula_status find_losers(const layout_tree *tree, layout_placements *placements, unsigned char *losers) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < placements->count; index++) {
        layout_placement *placement = &placements->items[index];
        int collides_anyway = !layout_placement_has_link(placement) ||
                              layout_is_reserved(layout_basename(placement->link)) ||
                              layout_tree_org_folder_at(tree, placement->link) != NULL;
        const layout_placement *holder = collides_anyway ? NULL : category_at(placements, placement->link);
        losers[index] = holder != NULL;
        if (holder != NULL) {
            status = leave_out(placement, "that is the folder of a category, which holds the link of the other repo",
                               layout_placement_subject(holder));
        }
    }
    return status;
}

naula_status layout_settle_categories(const layout_tree *tree, layout_placements *placements) {
    if (placements->count == 0) {
        return NAULA_OK;
    }
    unsigned char *losers = naula_memory_allocate(placements->count);
    if (losers == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = find_losers(tree, placements, losers);
    for (size_t index = 0; status == NAULA_OK && index < placements->count; index++) {
        if (losers[index]) {
            naula_memory_release(placements->items[index].link);
            placements->items[index].link = NULL;
        }
    }
    naula_memory_release(losers);
    return status;
}

static const char *category_of(const layout_placement *placement) {
    const char *category = layout_repo_category(placement->repo);
    return category == NULL ? "" : category;
}

naula_status layout_report_category(const layout_placement *placement, layout_builder *builder) {
    return placement->category_problem == NULL || placement->stays
               ? NAULA_OK
               : layout_report(builder, "category-invalid", layout_placement_subject(placement), placement->category_other,
                               "%s cannot be linked in the category \"%s\": %s; it keeps the link it has, where nothing "
                               "else goes there",
                               layout_placement_name(placement), category_of(placement), placement->category_problem);
}

static int is_in_the_way(const layout_tree *tree, const layout_placements *placements, const char *path) {
    if (layout_tree_folder_within(tree, path) != NULL) {
        return 1;
    }
    for (size_t index = 0; index < placements->count; index++) {
        const layout_placement *placement = &placements->items[index];
        if (layout_placement_has_link(placement) &&
            (layout_path_encloses(path, placement->link) || layout_path_encloses(placement->link, path))) {
            return 1;
        }
    }
    return 0;
}

static int is_of_a_repo_left_out(const layout_placements *placements, const char *target) {
    for (size_t index = 0; index < placements->count; index++) {
        const layout_placement *placement = &placements->items[index];
        if (placement->category_problem != NULL && !placement->stays && layout_path_equal(placement->checkout, target)) {
            return 1;
        }
    }
    return 0;
}

void layout_keep_links_left_out(const naula_layout_input *input, layout_tree *tree, const layout_placements *placements) {
    for (size_t index = 0; index < input->existing_link_count; index++) {
        const naula_layout_link *link = &input->existing_links[index];
        if (tree->removable_links[index] == LAYOUT_LINK_REMOVABLE && is_of_a_repo_left_out(placements, link->target) &&
            !is_in_the_way(tree, placements, link->path)) {
            tree->removable_links[index] = LAYOUT_LINK_KEPT;
        }
    }
}

/** Whether something at `folder` or below it is there once the plan has run. */
static int is_needed(const naula_layout_input *input, const layout_tree *tree, const layout_placements *placements,
                     const char *folder) {
    if (layout_tree_folder_within(tree, folder) != NULL) {
        return 1;
    }
    for (size_t index = 0; index < placements->count; index++) {
        const layout_placement *placement = &placements->items[index];
        if (layout_placement_has_link(placement) && layout_path_strictly_encloses(folder, placement->link)) {
            return 1;
        }
    }
    for (size_t index = 0; index < input->existing_link_count; index++) {
        if (tree->removable_links[index] != LAYOUT_LINK_REMOVABLE &&
            layout_path_encloses(folder, input->existing_links[index].path)) {
            return 1;
        }
    }
    return 0;
}

naula_status layout_empty_folders(const naula_layout_input *input, const layout_tree *tree,
                                  const layout_placements *placements, const char *link, const char *top,
                                  layout_builder *builder) {
    char *folder = naula_memory_duplicate_text(link);
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t length = folder == NULL ? 0 : strlen(folder); status == NAULA_OK && length > 0; length--) {
        if (folder[length] != '/' && folder[length] != '\\') {
            continue;
        }
        folder[length] = '\0';
        if (!layout_path_strictly_encloses(top, folder) || is_needed(input, tree, placements, folder)) {
            break;
        }
        status = layout_add(builder, LAYOUT_PHASE_FOLDER_REMOVALS, (size_t)-1 - length, NAULA_REMOVE_FOLDER, folder, NULL,
                            NULL);
    }
    naula_memory_release(folder);
    return status;
}
