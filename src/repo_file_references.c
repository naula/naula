#include "repo_file_references.h"

#include <stdio.h>

#include "repo_file_internal.h"

typedef struct reference_walk {
    repo_file_reference_visitor visit;
    void *context;
} reference_walk;

static naula_status visit_one(const reference_walk *walk, const member_path *path, const naula_reference *reference) {
    return reference == NULL ? NAULA_OK : walk->visit(walk->context, path->text, (naula_reference *)reference);
}

static naula_status visit_list(const reference_walk *walk, const member_path *path, const naula_reference *references,
                               size_t count) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        member_path item = member_path_index(path, index);
        status = visit_one(walk, &item, &references[index]);
    }
    return status;
}

static naula_status visit_org(const reference_walk *walk, const member_path *path, const naula_org_declaration *org) {
    member_path parent = member_path_child(path, "parent");
    member_path rules = member_path_child(path, "rules");
    member_path rules_repo = member_path_child(&rules, "repo");
    member_path hold = member_path_child(path, "hold");
    member_path standards = member_path_child(path, "standards");
    member_path suborgs = member_path_child(path, "suborgs");
    size_t standard_count = 0;
    const naula_reference *repos = naula_org_standards(org, &standard_count);
    naula_status status = visit_one(walk, &parent, org->parent);
    if (status == NAULA_OK) {
        status = visit_one(walk, &rules_repo, naula_org_rules_repo(org));
    }
    if (status == NAULA_OK) {
        status = visit_list(walk, &hold, org->hold, org->hold_count);
    }
    if (status == NAULA_OK) {
        status = visit_list(walk, &standards, repos, standard_count);
    }
    for (size_t index = 0; status == NAULA_OK && index < org->suborg_count; index++) {
        member_path suborg = member_path_child(&suborgs, org->suborgs[index].name);
        status = visit_org(walk, &suborg, &org->suborgs[index]);
    }
    return status;
}

naula_status repo_file_each_reference(const naula_repo_file *file, repo_file_reference_visitor visit, void *context) {
    reference_walk walk = {visit, context};
    member_path root = member_path_root();
    member_path dependencies = member_path_child(&root, "dependencies");
    member_path implementations = member_path_child(&root, "implements");
    member_path org = member_path_child(&root, "org");
    member_path member_of = member_path_child(&org, "memberOf");
    size_t implementation_count = 0;
    const naula_implementation *entries = naula_repo_file_implementations(file, &implementation_count);
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < file->dependency_count; index++) {
        member_path item = member_path_index(&dependencies, index);
        status = visit_one(&walk, &item, &file->dependencies[index].reference);
    }
    for (size_t index = 0; status == NAULA_OK && index < implementation_count; index++) {
        member_path item = member_path_index(&implementations, index);
        status = visit_one(&walk, &item, &entries[index].reference);
    }
    if (status == NAULA_OK && file->org != NULL) {
        status = visit_org(&walk, &org, file->org);
    }
    return status == NAULA_OK ? visit_one(&walk, &member_of, file->member_of) : status;
}

typedef struct place_name {
    char *text;
    size_t capacity;
} place_name;

static naula_status stop_at_no_address(void *context, const char *member, naula_reference *reference) {
    place_name *name = context;
    for (size_t index = 0; index < reference->at_count; index++) {
        if (reference->at[index].url == NULL) {
            snprintf(name->text, name->capacity, "%s.at[%zu]", member, index);
            return NAULA_NOT_FOUND;
        }
    }
    return NAULA_OK;
}

int repo_file_find_no_address(const naula_repo_file *file, char *place, size_t capacity) {
    place_name name = {place, capacity};
    return repo_file_each_reference(file, stop_at_no_address, &name) == NAULA_NOT_FOUND;
}
