#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "cache_internal.h"
#include "disk.h"
#include "naula/git.h"
#include "naula/home.h"
#include "naula/memory.h"
#include "sync_internal.h"
#include "worktrees.h"

#define ACCOUNT_LIMIT 256
#define SCAN_DEPTH 8

typedef struct account_list {
    const naula_home *items[ACCOUNT_LIMIT];
    size_t count;
} account_list;

static int same_text(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (tolower((unsigned char)*left) != tolower((unsigned char)*right)) {
            return 0;
        }
    }
    return *left == *right;
}

static int same_place(const naula_place *left, const naula_place *right) {
    return left->kind == NAULA_HOME_PROVIDER && right->kind == NAULA_HOME_PROVIDER &&
           strcmp(left->provider, right->provider) == 0 && same_text(left->host, right->host) &&
           left->number == right->number;
}

static char *copy_text(const char *text) {
    return text == NULL ? NULL : naula_memory_duplicate_text(text);
}

/** Adds a provider-verified home to the repo's layout, every home equal. */
static naula_status add_home(naula_layout_repo *layout, const char *provider, const char *host, const char *account) {
    naula_home *grown = naula_memory_reallocate(layout->homes, (layout->home_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    layout->homes = grown;
    naula_home *home = &layout->homes[layout->home_count];
    memset(home, 0, sizeof *home);
    home->size = sizeof *home;
    home->kind = NAULA_HOME_PROVIDER;
    home->provider = copy_text(provider);
    home->host = copy_text(host);
    home->account = copy_text(account);
    if (home->provider == NULL || home->account == NULL || (host != NULL && home->host == NULL)) {
        naula_home_release(home);
        return NAULA_OUT_OF_MEMORY;
    }
    layout->home_count++;
    return NAULA_OK;
}

static naula_status copy_place(const naula_place *from, naula_place *to) {
    memset(to, 0, sizeof *to);
    to->size = sizeof *to;
    to->kind = from->kind;
    to->number = from->number;
    to->provider = copy_text(from->provider);
    to->host = copy_text(from->host);
    to->domain = copy_text(from->domain);
    to->url = copy_text(from->url);
    if ((from->provider != NULL && to->provider == NULL) || (from->host != NULL && to->host == NULL) ||
        (from->domain != NULL && to->domain == NULL) || (from->url != NULL && to->url == NULL)) {
        naula_place_release(to);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static naula_status copy_topics(naula_layout_repo *layout, char *const *topics, size_t count) {
    layout->topics = count == 0 ? NULL : naula_memory_allocate(count * sizeof *layout->topics);
    if (count > 0 && layout->topics == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < count; index++) {
        layout->topics[index] = copy_text(topics[index]);
        if (layout->topics[index] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        layout->topic_count++;
    }
    return NAULA_OK;
}

static void release_repo(sync_repo *repo) {
    naula_id_release(&repo->layout.id);
    naula_memory_release(repo->layout.name);
    for (size_t index = 0; index < repo->layout.topic_count; index++) {
        naula_memory_release(repo->layout.topics[index]);
    }
    naula_memory_release(repo->layout.topics);
    for (size_t index = 0; index < repo->layout.home_count; index++) {
        naula_home_release(&repo->layout.homes[index]);
    }
    naula_memory_release(repo->layout.homes);
    naula_memory_release(repo->layout.current_path);
    naula_place_release(&repo->place);
    naula_memory_release(repo->clone_url);
    naula_memory_release(repo->working_branch);
    naula_resolution_release(&repo->resolution);
    naula_cache_release_texts(repo->at, repo->at_count);
    naula_memory_release(repo->unsettled);
    naula_memory_release(repo->left_why);
    naula_memory_release(repo->listed_account);
    naula_memory_release(repo->listed_name);
    memset(repo, 0, sizeof *repo);
}

void sync_model_release(sync_model *model) {
    for (size_t index = 0; index < model->repo_count; index++) {
        release_repo(&model->repos[index]);
    }
    naula_memory_release(model->repos);
    for (size_t index = 0; index < model->org_count; index++) {
        if (model->orgs[index].owns_resolution) {
            naula_resolution_release(&model->orgs[index].resolution);
        }
        naula_id_release(&model->orgs[index].id);
    }
    naula_memory_release(model->orgs);
    for (size_t index = 0; index < model->checkout_count; index++) {
        naula_memory_release(model->checkouts[index].path);
        naula_id_release(&model->checkouts[index].id);
    }
    naula_memory_release(model->checkouts);
    naula_layout_links_release(&model->links);
    naula_memory_release(model->declarations);
    naula_memory_release(model->org_ids);
    naula_memory_release(model->layout_repos);
    naula_memory_release(model->accepted);
    naula_memory_release(model->owned);
    naula_memory_release(model->undecided);
    naula_memory_release(model->denied);
    naula_memory_release(model->hiding);
    for (size_t index = 0; index < model->copy_count; index++) {
        naula_id_release(&model->copies[index].id);
        naula_memory_release(model->copies[index].place);
        naula_memory_release(model->copies[index].name);
    }
    naula_memory_release(model->copies);
    for (size_t index = 0; index < model->empty_count; index++) {
        naula_memory_release(model->empties[index].place);
        naula_memory_release(model->empties[index].name);
    }
    naula_memory_release(model->empties);
    naula_memory_release(model->held_ids);
    for (size_t index = 0; index < model->passed_count; index++) {
        naula_memory_release(model->passed[index].path);
        naula_memory_release(model->passed[index].why);
    }
    naula_memory_release(model->passed);
    cli_paths_release(&model->movable);
    cli_paths_release(&model->stale_records);
    cli_paths_release(&model->true_folders);
    memset(model, 0, sizeof *model);
}

int sync_is_dropped(const sync_request *request, const char *name) {
    for (size_t index = 0; name != NULL && index < request->root_file.dropped_count; index++) {
        if (same_text(request->root_file.dropped[index], name)) {
            return 1;
        }
    }
    return 0;
}

static int holds_org(const sync_model *model, const naula_id *id) {
    for (size_t index = 0; index < model->org_count; index++) {
        if (naula_id_compare(&model->orgs[index].id, id) == 0) {
            return 1;
        }
    }
    return 0;
}

static sync_org *new_org(sync_model *model) {
    sync_org *grown = naula_memory_reallocate(model->orgs, (model->org_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NULL;
    }
    model->orgs = grown;
    sync_org *org = &model->orgs[model->org_count++];
    memset(org, 0, sizeof *org);
    org->id.size = sizeof org->id;
    org->resolution.size = sizeof org->resolution;
    return org;
}

static naula_status parse_id(const char *text, naula_id *id, naula_refusal *refusal) {
    memset(id, 0, sizeof *id);
    id->size = sizeof *id;
    return naula_id_parse(text, strlen(text), id, refusal);
}

/** Resolves a held org's declaring repo; one whose true version declares no org is refused, since a root holds orgs. */
static naula_status hold_org(cli_context *context, const sync_request *request, sync_model *model,
                             const naula_reference *reference, naula_refusal *refusal) {
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    if (reference->id == NULL) {
        naula_refuse(refusal, "org-by-url", "hold the org by its rules repo's id and at",
                     "the root holds an org by the url %s, which naula cannot confirm", reference->url);
        return NAULA_REFUSED;
    }
    naula_status status = parse_id(reference->id, &id, refusal);
    if (status != NAULA_OK || holds_org(model, &id)) {
        naula_id_release(&id);
        return status;
    }
    sync_org *org = new_org(model);
    if (org == NULL) {
        naula_id_release(&id);
        return NAULA_OUT_OF_MEMORY;
    }
    org->id = id;
    org->owns_resolution = 1;
    status = cli_resolve(context, reference, &org->resolution, refusal);
    if (status != NAULA_OK) {
        cli_print_verdicts(&org->resolution);
        return status;
    }
    if (org->resolution.file.org == NULL) {
        cli_print_verdicts(&org->resolution);
        return cli_refuse_without_org(&org->resolution, reference->id,
                                      "hold the repo that declares the org in its repo.json", refusal);
    }
    status = sync_gate_judge(context, request, request->gate, reference->id, &org->resolution, refusal);
    org->declaration = sync_gate_declaration(request->gate, reference->id, org->resolution.file.org);
    return status;
}

static int same_account(const naula_home *left, const naula_home *right) {
    return strcmp(left->provider, right->provider) == 0 && same_text(left->host, right->host) &&
           same_text(left->account, right->account);
}

static void add_account(account_list *accounts, const naula_home *home) {
    if (home->kind != NAULA_HOME_PROVIDER) {
        return;
    }
    for (size_t index = 0; index < accounts->count; index++) {
        if (same_account(accounts->items[index], home)) {
            return;
        }
    }
    if (accounts->count < ACCOUNT_LIMIT) {
        accounts->items[accounts->count++] = home;
    }
}

static void add_declared_accounts(account_list *accounts, const naula_org_declaration *declaration) {
    for (size_t index = 0; index < declaration->account_count; index++) {
        add_account(accounts, &declaration->accounts[index]);
    }
    for (size_t suborg = 0; suborg < declaration->suborg_count; suborg++) {
        add_declared_accounts(accounts, &declaration->suborgs[suborg]);
    }
}

sync_repo *sync_model_add_repo(sync_model *model) {
    if (model->repo_count == model->repo_capacity) {
        size_t capacity = model->repo_capacity == 0 ? 16 : model->repo_capacity * 2;
        sync_repo *grown = naula_memory_reallocate(model->repos, capacity * sizeof *grown);
        if (grown == NULL) {
            return NULL;
        }
        model->repos = grown;
        model->repo_capacity = capacity;
    }
    sync_repo *repo = &model->repos[model->repo_count++];
    memset(repo, 0, sizeof *repo);
    repo->layout.size = sizeof repo->layout;
    repo->layout.id.size = sizeof repo->layout.id;
    repo->resolution.size = sizeof repo->resolution;
    return repo;
}

static void drop_last_repo(sync_model *model) {
    release_repo(&model->repos[--model->repo_count]);
}

static int is_listed_elsewhere(const sync_model *model, const naula_place *place) {
    for (size_t index = 0; index < model->repo_count; index++) {
        const sync_repo *repo = &model->repos[index];
        for (size_t home = 0; repo->resolved && home < repo->resolution.home_count; home++) {
            if (same_place(&repo->resolution.homes[home], place)) {
                return 1;
            }
        }
    }
    return 0;
}

static int cannot_be_heard(naula_status status) {
    return status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE;
}

void sync_record_unread(sync_model *model, const char *code, const char *what, const naula_refusal *refusal) {
    cli_print_plain_lines_format(stderr, "naula: unread %s: %s: %s: %s\n", what, code, refusal->code, refusal->detail);
    if (model->unread_count++ == 0) {
        naula_refuse(&model->first_unread, "repos-unread",
                     "run again once every repo answers; a repo refused for its own content (its branch, its repo.json, "
                     "its confirmation) needs that fixed first",
                     "%s: %s: %s", what, code, refusal->code);
    }
}

static void record_unread_place(sync_model *model, const char *code, const naula_place *place,
                                const naula_refusal *refusal) {
    char *text = naula_place_text(place);
    sync_record_unread(model, code, text == NULL ? "(home)" : text, refusal);
    naula_memory_release(text);
}

static int is_held(const sync_model *model, const naula_id *id) {
    for (size_t index = 0; id->kind == NAULA_ID_GIT && index < model->held_id_count; index++) {
        if (strcmp(model->held_ids[index], id->commit) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Holds a contested id: it is named now, laid out by no repo, and the run refuses once the rest is laid out. */
static naula_status hold_contested(sync_model *model, const naula_id *id, const char *what,
                                   const naula_refusal *refusal) {
    cli_print_plain_lines_format(stderr, "naula: held %s: %s: %s\n", what, refusal->code, refusal->detail);
    if (model->held_id_count == 0) {
        model->first_held = *refusal;
    }
    if (is_held(model, id)) {
        return NAULA_OK;
    }
    char(*grown)[65] = naula_memory_reallocate(model->held_ids, (model->held_id_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    model->held_ids = grown;
    snprintf(model->held_ids[model->held_id_count++], sizeof model->held_ids[0], "%s", id->commit);
    return NAULA_OK;
}

static naula_status hold_contested_place(sync_model *model, const naula_id *id, const naula_place *place,
                                         const naula_refusal *refusal) {
    char *text = naula_place_text(place);
    naula_status status = hold_contested(model, id, text == NULL ? "(home)" : text, refusal);
    naula_memory_release(text);
    return status;
}

/**
 * The repo.json the listed home holds on its working branch; `*file` stays empty for an unadopted repo, and for an
 * archived one whose file naula does not read: it can take no new file, and the host alone places it (spec 8.6).
 */
static naula_status read_listed_file(cli_context *context, sync_model *model, sync_repo *repo, int archived,
                                     naula_repo_file *file, int *adopted, int *skipped, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    *adopted = 0;
    naula_status status = cli_read_home_file(context, &repo->place, repo->working_branch, &bytes, &length, refusal);
    if (status == NAULA_NOT_FOUND) {
        return NAULA_OK;
    }
    if (status == NAULA_REFUSED) {
        record_unread_place(model, "repo-file-unreadable", &repo->place, refusal);
        *skipped = 1;
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        return status;
    }
    naula_refusal parsed = cli_fresh_refusal();
    status = naula_repo_file_parse(bytes, length, file, &parsed);
    naula_memory_release(bytes);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        naula_repo_file_release(file);
        if (!archived) {
            record_unread_place(model, "repo-file-invalid", &repo->place, &parsed);
            *skipped = 1;
        }
        return NAULA_OK;
    }
    *adopted = 1;
    return NAULA_OK;
}

/** The layout's homes: every home admitted at the true tip, by the account its provider answered. */
static naula_status homes_from_resolution(sync_repo *repo) {
    const naula_resolution *resolution = &repo->resolution;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < resolution->home_count; index++) {
        const naula_place *home = &resolution->homes[index];
        const char *account = resolution->repositories[index].account;
        if (home->kind == NAULA_HOME_PROVIDER && account != NULL) {
            status = add_home(&repo->layout, home->provider, home->host, account);
        }
    }
    return status;
}

/**
 * Fills the layout from the true version's file; `member_of` points into the resolution, which the repo owns. An answer
 * from the cache alone holds no file, so the repo then keeps `listed_name`.
 */
static naula_status fill_from_resolution(sync_repo *repo, const char *listed_name) {
    const naula_repo_file *file = &repo->resolution.file;
    repo->layout.adopted = 1;
    const naula_repository *serving = cli_serving_repository(&repo->resolution);
    repo->layout.archived = serving != NULL && serving->archived;
    repo->layout.member_of = file->member_of;
    repo->layout.name = copy_text(file->name == NULL ? listed_name : file->name);
    if (repo->layout.name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = copy_topics(&repo->layout, file->metadata.topics, file->metadata.topic_count);
    return status == NAULA_OK ? homes_from_resolution(repo) : status;
}

static naula_status host_topics(cli_context *context, const naula_provider *provider, sync_repo *repo) {
    uint32_t supported = 0;
    int anonymous = 0;
    if (!naula_provider_offers_writes(provider) || provider->describe(provider->context, &supported, &anonymous) != NAULA_OK ||
        !(supported & NAULA_OP_READ_METADATA)) {
        return NAULA_OK;
    }
    naula_metadata metadata;
    memset(&metadata, 0, sizeof metadata);
    metadata.size = sizeof metadata;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = provider->read_metadata(provider->context, repo->place.host, repo->place.number,
                                                  cli_credentials_token(context->credentials, repo->place.provider,
                                                                        repo->place.host),
                                                  &metadata, &refusal);
    if (status == NAULA_OK) {
        status = copy_topics(&repo->layout, metadata.topics, metadata.topic_count);
    } else if (status != NAULA_OUT_OF_MEMORY) {
        status = cannot_be_heard(status) ? status : NAULA_OK;
    }
    naula_metadata_release(&metadata);
    return status;
}

static naula_status fill_from_host(cli_context *context, const naula_provider *provider,
                                   const naula_repository *listed, const naula_repo_file *file, sync_repo *repo) {
    repo->layout.archived = listed->archived;
    repo->layout.adopted = file->name != NULL;
    repo->layout.name = copy_text(file->name != NULL ? file->name : listed->name);
    if (repo->layout.name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = add_home(&repo->layout, repo->place.provider, repo->place.host, listed->account);
    if (status == NAULA_OK && file->name != NULL) {
        return copy_topics(&repo->layout, file->metadata.topics, file->metadata.topic_count);
    }
    return status == NAULA_OK ? host_topics(context, provider, repo) : status;
}

static naula_status add_found_org(cli_context *context, sync_model *model, const sync_request *request,
                                  const sync_repo *repo, account_list *accounts, naula_refusal *refusal) {
    const naula_org_declaration *declaration = repo->resolution.file.org;
    if (declaration == NULL || holds_org(model, &repo->layout.id) || sync_is_dropped(request, declaration->name)) {
        return NAULA_OK;
    }
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    char text[80];
    snprintf(text, sizeof text, "git:%s", repo->layout.id.commit);
    naula_status status = parse_id(text, &id, NULL);
    sync_org *org = status == NAULA_OK ? new_org(model) : NULL;
    if (org == NULL) {
        naula_id_release(&id);
        return status == NAULA_OK ? NAULA_OUT_OF_MEMORY : status;
    }
    org->id = id;
    status = sync_gate_judge(context, request, request->gate, text, &repo->resolution, refusal);
    org->declaration = sync_gate_declaration(request->gate, text, declaration);
    add_declared_accounts(accounts, org->declaration);
    return status;
}

/** Derives the id from the listed home's history, then reads its file, taking a stated id as the fork exception. */
static naula_status derive_listed_id(cli_context *context, sync_model *model, sync_repo *repo,
                                     const naula_repository *listed, naula_repo_file *file, int *adopted, int *skipped,
                                     naula_refusal *refusal) {
    naula_status status = cli_history_id(context->history, repo->clone_url, listed->default_branch, NULL,
                                         &repo->layout.id, &repo->working_branch, refusal);
    if (status == NAULA_OK) {
        status = read_listed_file(context, model, repo, listed->archived, file, adopted, skipped, refusal);
    }
    if (status == NAULA_OK && !*skipped && *adopted && file->id != NULL) {
        naula_id_release(&repo->layout.id);
        naula_memory_release(repo->working_branch);
        repo->working_branch = NULL;
        status = cli_history_id(context->history, repo->clone_url, listed->default_branch, file->id,
                                &repo->layout.id, &repo->working_branch, refusal);
    }
    return status;
}

/** The verdict on the listed home itself when it is a definite copy: another home disowns it, or it forks the id. */
static const naula_verdict *copy_verdict(const sync_repo *repo) {
    for (size_t index = 0; index < repo->resolution.verdict_count; index++) {
        const naula_verdict *verdict = &repo->resolution.verdicts[index];
        if (same_place(&verdict->home, &repo->place) &&
            cli_is_copy(verdict)) {
            return verdict;
        }
    }
    return NULL;
}

static naula_status add_copy(sync_model *model, sync_repo *repo, const char *name, const naula_verdict *verdict,
                             int yields_its_link) {
    sync_copy *grown = naula_memory_reallocate(model->copies, (model->copy_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    model->copies = grown;
    sync_copy *copy = &model->copies[model->copy_count];
    memset(copy, 0, sizeof *copy);
    copy->place = naula_place_text(&repo->place);
    copy->name = copy_text(name);
    if (copy->place == NULL || (name != NULL && copy->name == NULL)) {
        naula_memory_release(copy->place);
        naula_memory_release(copy->name);
        return NAULA_OUT_OF_MEMORY;
    }
    copy->id = repo->layout.id;
    memset(&repo->layout.id, 0, sizeof repo->layout.id);
    repo->layout.id.size = sizeof repo->layout.id;
    snprintf(copy->code, sizeof copy->code, "%s", verdict->code);
    snprintf(copy->detail, sizeof copy->detail, "%s", verdict->detail);
    copy->archived = repo->layout.archived;
    copy->yields_its_link = yields_its_link;
    model->copy_count++;
    return NAULA_OK;
}

static naula_status add_empty(sync_model *model, const sync_repo *repo, const char *name, const naula_refusal *why) {
    sync_empty *grown = naula_memory_reallocate(model->empties, (model->empty_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    model->empties = grown;
    sync_empty *empty = &model->empties[model->empty_count];
    memset(empty, 0, sizeof *empty);
    empty->place = naula_place_text(&repo->place);
    empty->name = copy_text(name);
    if (empty->place == NULL || (name != NULL && empty->name == NULL)) {
        naula_memory_release(empty->place);
        naula_memory_release(empty->name);
        return NAULA_OUT_OF_MEMORY;
    }
    snprintf(empty->detail, sizeof empty->detail, "%s", why->detail);
    model->empty_count++;
    return NAULA_OK;
}

static int declares_account(const naula_org_declaration *org, const char *provider, const char *host,
                            const char *account) {
    for (size_t index = 0; index < org->account_count; index++) {
        const naula_home *entry = &org->accounts[index];
        if (entry->kind == NAULA_HOME_PROVIDER && strcmp(entry->provider, provider) == 0 &&
            same_text(entry->host, host) && same_text(entry->account, account)) {
            return 1;
        }
    }
    return 0;
}

/** Whether one declaration in `org`, or in a sub-org below it, lists both `account` and the account `other` names. */
static int one_org_declares(const naula_org_declaration *org, const naula_home *account, const char *provider,
                            const char *host, const char *other) {
    if (declares_account(org, account->provider, account->host, account->account) &&
        declares_account(org, provider, host, other)) {
        return 1;
    }
    for (size_t suborg = 0; suborg < org->suborg_count; suborg++) {
        if (one_org_declares(&org->suborgs[suborg], account, provider, host, other)) {
            return 1;
        }
    }
    return 0;
}

static int is_account_of_its_org(const sync_model *model, const sync_repo *repo, const naula_home *account) {
    for (size_t home = 0; home < repo->layout.home_count; home++) {
        for (size_t org = 0; org < model->org_count; org++) {
            const naula_home *held = &repo->layout.homes[home];
            if (model->orgs[org].declaration != NULL &&
                one_org_declares(model->orgs[org].declaration, account, held->provider, held->host, held->account)) {
                return 1;
            }
        }
    }
    return 0;
}

static int has_home_in(const naula_layout_repo *layout, const naula_home *account) {
    for (size_t index = 0; index < layout->home_count; index++) {
        const naula_home *home = &layout->homes[index];
        if (strcmp(home->provider, account->provider) == 0 && same_text(home->host, account->host) &&
            same_text(home->account, account->account)) {
            return 1;
        }
    }
    return 0;
}

/**
 * The repo of `id` already gathered from another account of its own org, so the listing in `account` is a second home
 * of that one repo (5.3) and never a second repo to clone; NULL when there is none. Two repos of one id in the same
 * account stay two, for the contested-id judgement.
 */
static sync_repo *holder_in_its_org(sync_model *model, const naula_id *id, const naula_home *account) {
    for (size_t index = 0; index + 1 < model->repo_count; index++) {
        sync_repo *repo = &model->repos[index];
        if (!repo->unjudged && naula_id_compare(&repo->layout.id, id) == 0 && !has_home_in(&repo->layout, account) &&
            is_account_of_its_org(model, repo, account)) {
            return repo;
        }
    }
    return NULL;
}

static naula_status add_second_home(sync_repo *holder, const naula_home *account, const naula_repository *listed) {
    return add_home(&holder->layout, account->provider, account->host, listed->account);
}

static int is_admitted(const sync_repo *repo) {
    for (size_t index = 0; index < repo->resolution.home_count; index++) {
        if (same_place(&repo->resolution.homes[index], &repo->place)) {
            return 1;
        }
    }
    return 0;
}

static int is_in_account(const naula_place *place, const char *served, const naula_home *account) {
    return strcmp(place->provider, account->provider) == 0 && same_text(place->host, account->host) &&
           same_text(served, account->account);
}

/**
 * Whether a home admitted at the true tip is in an account one org declares together with `account`; with
 * `elsewhere`, only a home in another account than `account` counts.
 */
static int admits_a_home_of_its_org(const sync_model *model, const sync_repo *repo, const naula_home *account,
                                    int elsewhere) {
    for (size_t index = 0; index < repo->resolution.home_count; index++) {
        const naula_place *place = &repo->resolution.homes[index];
        const char *served = repo->resolution.repositories[index].account;
        if (place->kind != NAULA_HOME_PROVIDER || served == NULL ||
            (elsewhere && is_in_account(place, served, account))) {
            continue;
        }
        for (size_t org = 0; org < model->org_count; org++) {
            if (model->orgs[org].declaration != NULL &&
                one_org_declares(model->orgs[org].declaration, account, place->provider, place->host, served)) {
                return 1;
            }
        }
    }
    return 0;
}

/**
 * Skips a listed home custody did not admit when the repo's admitted home is in another account of the same org: it
 * is a copy of that repo, kept under the verdict custody gave it, and never a second home or a second clone.
 */
static naula_status skip_unadmitted(sync_model *model, sync_repo *repo, const char *name, int in_another_account) {
    for (size_t index = 0; index < repo->resolution.verdict_count; index++) {
        const naula_verdict *verdict = &repo->resolution.verdicts[index];
        if (same_place(&verdict->home, &repo->place) && !verdict->admitted) {
            return add_copy(model, repo, name, verdict, in_another_account);
        }
    }
    naula_verdict verdict;
    memset(&verdict, 0, sizeof verdict);
    verdict.size = sizeof verdict;
    verdict.home = repo->place;
    snprintf(verdict.code, sizeof verdict.code, "copy-of");
    snprintf(verdict.detail, sizeof verdict.detail, "custody did not admit this home at the true tip of its id");
    return add_copy(model, repo, name, &verdict, in_another_account);
}

/**
 * Resolves the listed repo's id from its own home, beside `holder`'s home when the id was already gathered from
 * another account of its org, so custody judges the listed home against the repo it would join.
 */
static naula_status confirm_listed(cli_context *context, sync_model *model, sync_repo *repo, const sync_repo *holder,
                                   const naula_home *account, const char *name, naula_refusal *refusal, int *skipped) {
    char *id_text = cli_format("git:%s", repo->layout.id.commit);
    if (id_text == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = id_text;
    naula_place places[2];
    places[0] = repo->place;
    if (holder != NULL) {
        places[1] = holder->place;
    }
    reference.at = places;
    reference.at_count = holder != NULL ? 2 : 1;
    naula_refusal confirmed = cli_fresh_refusal();
    naula_status status = naula_cache_normal_at(reference.at, reference.at_count, &repo->at, &repo->at_count);
    if (status == NAULA_OK) {
        status = cli_resolve(context, &reference, &repo->resolution, &confirmed);
    }
    naula_memory_release(id_text);
    repo->resolved = status == NAULA_OK;
    if (status == NAULA_REFUSED && strcmp(confirmed.code, "id-contested") == 0) {
        *skipped = 1;
        cli_print_verdicts(&repo->resolution);
        return hold_contested_place(model, &repo->layout.id, &repo->place, &confirmed);
    }
    if (status == NAULA_REFUSED || status == NAULA_NOT_FOUND) {
        const naula_verdict *copy = copy_verdict(repo);
        *skipped = 1;
        if (copy != NULL) {
            return add_copy(model, repo, name, copy,
                            holder != NULL || admits_a_home_of_its_org(model, repo, account, 1));
        }
        record_unread_place(model, "unconfirmed", &repo->place, &confirmed);
        cli_print_verdicts(&repo->resolution);
        return NAULA_OK;
    }
    if (status != NAULA_OK && refusal != NULL) {
        *refusal = confirmed;
    }
    return status;
}

static naula_status gather_listed(cli_context *context, const sync_request *request, sync_model *model,
                                  const naula_provider *provider, const naula_home *account,
                                  const naula_repository *listed, account_list *accounts, naula_refusal *refusal) {
    naula_place place = {sizeof place, NAULA_HOME_PROVIDER, account->provider, account->host, listed->number, NULL,
                         NULL};
    if (is_listed_elsewhere(model, &place)) {
        return NAULA_OK;
    }
    sync_repo *repo = sync_model_add_repo(model);
    if (repo == NULL || copy_place(&place, &repo->place) != NAULA_OK ||
        ((repo->clone_url = copy_text(listed->clone_url)) == NULL && listed->clone_url != NULL) ||
        ((repo->listed_account = copy_text(listed->account)) == NULL && listed->account != NULL) ||
        ((repo->listed_name = copy_text(listed->name)) == NULL && listed->name != NULL)) {
        if (repo != NULL) {
            drop_last_repo(model);
        }
        return NAULA_OUT_OF_MEMORY;
    }
    naula_repo_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    int adopted = 0;
    int skipped = 0;
    naula_refusal derived = cli_fresh_refusal();
    naula_status status = NAULA_REFUSED;
    if (cli_clone_url_is_allowed(listed->clone_url)) {
        status = derive_listed_id(context, model, repo, listed, &file, &adopted, &skipped, &derived);
    } else {
        naula_refuse(&derived, "clone-url-refused", "ask the host for an https clone url",
                     "the host answered no clone url naula hands to git");
    }
    int judged = adopted && !listed->archived;
    sync_repo *holder =
        status == NAULA_OK && !skipped && judged ? holder_in_its_org(model, &repo->layout.id, account) : NULL;
    if (status == NAULA_NOT_FOUND) {
        status = add_empty(model, repo, listed->name, &derived);
        skipped = 1;
    } else if (status == NAULA_REFUSED) {
        record_unread_place(model, "unreadable", &repo->place, &derived);
        skipped = 1;
        status = NAULA_OK;
    } else if (status != NAULA_OK && refusal != NULL) {
        *refusal = derived;
    }
    if (status == NAULA_OK && !skipped && judged) {
        status = confirm_listed(context, model, repo, holder, account, file.name, refusal, &skipped);
    }
    if (status == NAULA_OK && !skipped && repo->resolved && !is_admitted(repo) &&
        (holder != NULL || admits_a_home_of_its_org(model, repo, account, 0))) {
        status = skip_unadmitted(model, repo, file.name,
                                 holder != NULL || admits_a_home_of_its_org(model, repo, account, 1));
        skipped = 1;
    } else if (status == NAULA_OK && !skipped && holder != NULL && repo->resolved) {
        status = add_second_home(holder, account, listed);
        skipped = 1;
    }
    if (status == NAULA_OK && !skipped) {
        repo->unjudged = !judged;
        repo->declares_an_org = file.org != NULL;
        repo->names_an_org = file.member_of != NULL;
        status = repo->resolved ? fill_from_resolution(repo, file.name)
                                : fill_from_host(context, provider, listed, &file, repo);
    }
    if (status == NAULA_OK && !skipped && repo->resolved) {
        status = add_found_org(context, model, request, repo, accounts, refusal);
    }
    naula_repo_file_release(&file);
    if (status != NAULA_OK || skipped) {
        drop_last_repo(model);
    }
    return status;
}

static void remove_repo(sync_model *model, size_t index) {
    release_repo(&model->repos[index]);
    memmove(&model->repos[index], &model->repos[index + 1], (model->repo_count - index - 1) * sizeof *model->repos);
    model->repo_count--;
}

/** Whether `other` is a repo of `repo`'s id in another account one org declares together with `repo`'s account. */
static int shares_id_in_its_org(const sync_model *model, const sync_repo *repo, const sync_repo *other) {
    return repo != other && repo->layout.home_count > 0 && naula_id_compare(&other->layout.id, &repo->layout.id) == 0 &&
           !has_home_in(&other->layout, &repo->layout.homes[0]) &&
           is_account_of_its_org(model, other, &repo->layout.homes[0]);
}

static size_t find_sharer(const sync_model *model, size_t index, int want_judged) {
    for (size_t other = 0; other < model->repo_count; other++) {
        if (model->repos[other].unjudged != want_judged &&
            shares_id_in_its_org(model, &model->repos[index], &model->repos[other])) {
            return other;
        }
    }
    return model->repo_count;
}

/**
 * Whether `index` is an archived listing of an id a judged repo of this root holds, in whichever account. Its owner can
 * neither adopt it nor state another id, so it never contests the repo that can.
 */
static int is_archived_copy(const sync_model *model, size_t index) {
    const sync_repo *repo = &model->repos[index];
    for (size_t other = 0; repo->layout.archived && other < model->repo_count; other++) {
        if (!model->repos[other].unjudged && naula_id_compare(&model->repos[other].layout.id, &repo->layout.id) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status skip_as_copy_of_judged(sync_model *model, size_t index) {
    sync_repo *repo = &model->repos[index];
    naula_verdict verdict;
    memset(&verdict, 0, sizeof verdict);
    verdict.size = sizeof verdict;
    verdict.home = repo->place;
    snprintf(verdict.code, sizeof verdict.code, "copy-of");
    snprintf(verdict.detail, sizeof verdict.detail, "%s",
             repo->layout.archived ? "it serves the history of an adopted repo from an archived home, which custody "
                                     "never judges"
                                   : "it serves the history of an adopted repo without its repo file");
    naula_status status = add_copy(model, repo, repo->layout.name, &verdict, 1);
    remove_repo(model, index);
    return status;
}

static naula_status refuse_contested(sync_model *model, size_t first, size_t second) {
    char *places[2] = {naula_place_text(&model->repos[first].place), naula_place_text(&model->repos[second].place)};
    naula_status status = places[0] == NULL || places[1] == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        naula_refusal refusal = cli_fresh_refusal();
        naula_refuse(&refusal, "id-contested", "adopt the repo that is ours, or delete the other",
                     "%s and %s carry the id git:%s in two accounts of one org and neither states a repo file custody "
                     "could judge, so neither is cloned",
                     places[0], places[1], model->repos[first].layout.id.commit);
        status = hold_contested(model, &model->repos[first].layout.id, places[0], &refusal);
    }
    naula_memory_release(places[0]);
    naula_memory_release(places[1]);
    remove_repo(model, first > second ? first : second);
    remove_repo(model, first > second ? second : first);
    return status;
}

/**
 * Settles every listing custody did not judge, once every account was gathered, so the order accounts are listed in
 * never matters: one whose id a judged repo of its org holds is a copy of it, as an archived one is of a judged repo
 * anywhere, two of one id in different accounts of one org with no judged one are contested, and neither kind is ever
 * cloned or merged as a home.
 */
static naula_status settle_unjudged(sync_model *model) {
    naula_status status = NAULA_OK;
    size_t index = 0;
    while (status == NAULA_OK && index < model->repo_count) {
        size_t judged = model->repos[index].unjudged ? find_sharer(model, index, 1) : model->repo_count;
        size_t rival = model->repos[index].unjudged ? find_sharer(model, index, 0) : model->repo_count;
        if (judged < model->repo_count || (model->repos[index].unjudged && is_archived_copy(model, index))) {
            status = skip_as_copy_of_judged(model, index);
        } else if (rival < model->repo_count) {
            status = refuse_contested(model, index, rival);
        } else {
            index++;
        }
    }
    return status;
}

naula_status sync_model_yield_repo(sync_model *model, size_t index) {
    naula_status status = skip_unadmitted(model, &model->repos[index], model->repos[index].layout.name, 1);
    remove_repo(model, index);
    return status;
}

static naula_status list_account(cli_context *context, const sync_request *request, sync_model *model,
                                 account_list *accounts, size_t which, naula_refusal *refusal) {
    const naula_home *account = accounts->items[which];
    const naula_provider *provider = naula_providers_find(context->providers, account->provider, refusal);
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    naula_repository *listed = NULL;
    size_t count = 0;
    naula_status status = provider->list_repos(provider->context, account->host, account->account,
                                               cli_credentials_token(context->credentials, account->provider,
                                                                     account->host),
                                               &listed, &count, refusal);
    if (status == NAULA_OK) {
        status = sync_note_hiding(context, model, account);
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        status = gather_listed(context, request, model, provider, account, &listed[index], accounts, refusal);
    }
    naula_repository_list_release(listed, count);
    return status;
}

int sync_model_holds(const sync_model *model, const naula_id *id) {
    for (size_t index = 0; index < model->repo_count; index++) {
        if (naula_id_compare(&model->repos[index].layout.id, id) == 0) {
            return 1;
        }
    }
    return 0;
}

naula_status sync_gather_extra(cli_context *context, sync_model *model, const naula_reference *reference,
                               naula_refusal *refusal) {
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    if (reference->id == NULL || parse_id(reference->id, &id, NULL) != NAULA_OK) {
        naula_refuse(refusal, "extra-by-url", "keep the repo by its id and at, as naula clone writes it",
                     "%s is kept by url, which naula cannot confirm", reference->url == NULL ? "(reference)" : reference->url);
        return NAULA_REFUSED;
    }
    if (sync_model_holds(model, &id)) {
        naula_id_release(&id);
        return NAULA_OK;
    }
    sync_repo *repo = sync_model_add_repo(model);
    if (repo == NULL) {
        naula_id_release(&id);
        return NAULA_OUT_OF_MEMORY;
    }
    repo->layout.id = id;
    naula_refusal resolved = cli_fresh_refusal();
    naula_status status = naula_cache_normal_at(reference->at, reference->at_count, &repo->at, &repo->at_count);
    if (status == NAULA_OK) {
        status = cli_resolve(context, reference, &repo->resolution, &resolved);
    }
    repo->resolved = status == NAULA_OK;
    if (status == NAULA_REFUSED || status == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "extra-unconfirmed", resolved.fix == NULL ? "run again once its homes confirm it" : resolved.fix,
                     "%s: %s: %s", reference->id, resolved.code, resolved.detail);
        cli_print_verdicts(&repo->resolution);
        drop_last_repo(model);
        return NAULA_REFUSED;
    }
    if (status != NAULA_OK && refusal != NULL) {
        *refusal = resolved;
    }
    size_t serving = repo->resolved ? cli_serving_home(&repo->resolution) : 0;
    if (status == NAULA_OK && serving == repo->resolution.home_count) {
        char *reason = sync_reason_of(context, sync_verdict_on(&repo->resolution, &reference->at[0]));
        naula_refuse(refusal, "extra-unconfirmed", "settle what is said of it, then run again",
                     "no admitted home serving its true tip could be read: %s",
                     reason == NULL ? "(memory ran out)" : reason);
        naula_memory_release(reason);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = copy_place(&repo->resolution.homes[serving], &repo->place);
    }
    if (status == NAULA_OK) {
        repo->clone_url = copy_text(repo->resolution.repositories[serving].clone_url);
        status = fill_from_resolution(repo, NULL);
    }
    if (status != NAULA_OK) {
        cli_print_verdicts(&repo->resolution);
        drop_last_repo(model);
    }
    return status;
}

#define CLEAN_CHECK_LIMIT_MILLISECONDS (60u * 1000u)

/** Whether git answers `arguments` in the checkout at `path` with exactly `wanted`; not, when it fails or takes long. */
static int git_answers(const char *path, const char *const *arguments, const char *wanted) {
    naula_run_limits limits = {sizeof limits, CLEAN_CHECK_LIMIT_MILLISECONDS, NULL, NULL};
    naula_run_result result;
    if (naula_git_run_limited(path, arguments, NULL, 0, &limits, &result, NULL) != NAULA_OK) {
        return 0;
    }
    size_t length = strlen(wanted);
    int same = result.exit_code == 0 && result.output_length >= length &&
               (length == 0 || strncmp(result.output, wanted, length) == 0) &&
               (result.output_length == length || (length > 0 && (result.output[length] == '\n' || result.output[length] == '\r')));
    naula_run_result_release(&result);
    return same;
}

/**
 * Whether the folder at `path` holds nothing a clone would not bring back, which lets sync remove an archived repo's: no
 * change, untracked or ignored file, and no commit only a branch, stash, tag or detached HEAD of its own holds.
 *
 * @implNote Never `git status --ignored`: it walks into untracked and ignored folders through every link, so a folder
 * linking back to its own checkout keeps it running for hours.
 */
static int is_clean_and_pushed(const char *path) {
    const char *changes[] = {"status", "--porcelain", "--untracked-files=normal", NULL};
    const char *ignored[] = {"ls-files", "--others", "--ignored", "--exclude-standard", "--directory", NULL};
    const char *unpushed[] = {"rev-list", "--count", "--all", "--not", "--remotes", NULL};
    return git_answers(path, changes, "") && git_answers(path, ignored, "") && git_answers(path, unpushed, "0");
}

static naula_status add_checkout(sync_model *model, const char *path) {
    naula_refusal refusal = cli_fresh_refusal();
    sync_checkout found;
    memset(&found, 0, sizeof found);
    found.id.size = sizeof found.id;
    char *stated = NULL;
    char *file_path = cli_join(path, "repo.json");
    uint8_t *bytes = NULL;
    size_t length = 0;
    if (file_path != NULL && cli_read_file(file_path, &bytes, &length, &refusal) == NAULA_OK) {
        naula_repo_file file;
        memset(&file, 0, sizeof file);
        file.size = sizeof file;
        if (naula_repo_file_parse(bytes, length, &file, &refusal) == NAULA_OK && file.id != NULL) {
            stated = copy_text(file.id);
        }
        naula_repo_file_release(&file);
    }
    naula_memory_release(bytes);
    naula_memory_release(file_path);
    naula_status status = naula_git_repository_id(path, "HEAD", stated, &found.id, &refusal);
    naula_memory_release(stated);
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    cli_paths living;
    status = cli_worktrees_of(path, &living);
    found.clean_and_pushed = status == NAULA_OK && living.count == 0 && is_clean_and_pushed(path);
    cli_paths_release(&living);
    found.path = copy_text(path);
    if (found.path == NULL || model->checkout_count == model->checkout_capacity) {
        size_t capacity = model->checkout_capacity == 0 ? 16 : model->checkout_capacity * 2;
        sync_checkout *grown = found.path == NULL ? NULL
                                                  : naula_memory_reallocate(model->checkouts, capacity * sizeof *grown);
        if (grown == NULL) {
            naula_memory_release(found.path);
            naula_id_release(&found.id);
            return NAULA_OUT_OF_MEMORY;
        }
        model->checkouts = grown;
        model->checkout_capacity = capacity;
    }
    model->checkouts[model->checkout_count++] = found;
    return NAULA_OK;
}

/**
 * Every clone under `folder`, never entering a link, a clone or naula's own files. A folder whose `.git` leads elsewhere,
 * a linked worktree or a submodule's, is passed over: the clone it belongs to is the checkout.
 */
static naula_status scan_checkouts(sync_model *model, const char *folder, unsigned depth) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (disk_names(folder, &names, &count, &error) != NAULA_OK) {
        return NAULA_OK;
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        if (strcmp(names[index], ".naula-journal") == 0 || strcmp(names[index], ".git") == 0) {
            continue;
        }
        char *path = cli_join(folder, names[index]);
        cli_git_kind kind = CLI_GIT_NONE;
        int is_folder = path != NULL && cli_is_folder(path);
        status = path == NULL ? NAULA_OUT_OF_MEMORY : is_folder ? cli_git_kind_of(path, &kind) : NAULA_OK;
        if (status == NAULA_OK && kind == CLI_GIT_CLONE) {
            status = add_checkout(model, path);
        } else if (status == NAULA_OK && kind == CLI_GIT_LEADS_ELSEWHERE) {
            status = sync_pass_over(model, path);
        } else if (status == NAULA_OK && is_folder && depth < SCAN_DEPTH) {
            status = scan_checkouts(model, path, depth + 1);
        }
        naula_memory_release(path);
    }
    disk_names_release(names, count);
    return status;
}

static naula_status hold_orgs(cli_context *context, const sync_request *request, sync_model *model,
                              naula_refusal *refusal) {
    naula_status status = hold_org(context, request, model, &request->root_file.top, refusal);
    const naula_org_declaration *top = status == NAULA_OK ? model->orgs[0].declaration : NULL;
    for (size_t index = 0; status == NAULA_OK && index < top->hold_count; index++) {
        status = hold_org(context, request, model, &top->hold[index], refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < request->root_file.added_count; index++) {
        status = hold_org(context, request, model, &request->root_file.added[index], refusal);
    }
    return status;
}

static naula_status gather_accounts(cli_context *context, const sync_request *request, sync_model *model,
                                    naula_refusal *refusal) {
    account_list *accounts = naula_memory_allocate(sizeof *accounts);
    if (accounts == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    accounts->count = 0;
    for (size_t index = 0; index < model->org_count; index++) {
        if (index == 0 || !sync_is_dropped(request, model->orgs[index].declaration->name)) {
            add_declared_accounts(accounts, model->orgs[index].declaration);
        }
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < accounts->count; index++) {
        status = list_account(context, request, model, accounts, index, refusal);
    }
    naula_memory_release(accounts);
    if (status == NAULA_OK) {
        status = sync_judge_unsettled(context, model);
    }
    return status == NAULA_OK ? settle_unjudged(model) : status;
}

static int is_separator(char character) {
    return character == '/' || character == '\\';
}

static int same_path(const char *left, const char *right) {
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (*left != *right && !(is_separator(*left) && is_separator(*right))) {
            return 0;
        }
    }
    return *left == *right;
}

/** The last segment of `path`, which must not end in a separator. */
static const char *last_segment(const char *path, size_t length) {
    while (length > 0 && !is_separator(path[length - 1])) {
        length--;
    }
    return path + length;
}

int sync_is_checkout_of(const char *target, const naula_id *id) {
    char folder[13];
    naula_id_folder(id, folder);
    size_t length = strlen(target);
    const char *name = last_segment(target, length);
    if (folder[0] == '\0' || strcmp(name, folder) != 0 || name == target) {
        return 0;
    }
    size_t parent_length = (size_t)(name - target) - 1;
    const char *parent = last_segment(target, parent_length);
    return (size_t)(target + parent_length - parent) == strlen("repos") && strncmp(parent, "repos", 5) == 0;
}

/** Whether a link is the repo `name`'s own: a link's last segment is always the name of the repo it is made for. */
static int is_named(const naula_layout_link *link, const char *name) {
    return name != NULL && link->path != NULL && same_text(last_segment(link->path, strlen(link->path)), name);
}

/**
 * Whether naula recorded a link for this repo: one carrying its name to a checkout of its id. The record names a repo
 * by nothing else, so a fork of the id under another name is never taken for the repo naula linked.
 */
static int has_recorded_link(const sync_model *model, const naula_id *id, const char *name) {
    for (size_t index = 0; index < model->links.count; index++) {
        const naula_layout_link *link = &model->links.links[index];
        if (link->made_by_naula && link->target != NULL && sync_is_checkout_of(link->target, id) && is_named(link, name)) {
            return 1;
        }
    }
    return 0;
}

static int holds_as_copy(const sync_model *model, const naula_id *id) {
    for (size_t index = 0; index < model->copy_count; index++) {
        if (naula_id_compare(&model->copies[index].id, id) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Whether the checkout at `path` is one of a repo this run read, laid out or skipped as a copy. */
static int is_claimed_checkout(const sync_model *model, const char *path) {
    for (size_t index = 0; index < model->checkout_count; index++) {
        const sync_checkout *checkout = &model->checkouts[index];
        if (same_path(checkout->path, path)) {
            return sync_model_holds(model, &checkout->id) || holds_as_copy(model, &checkout->id);
        }
    }
    return 0;
}

/** Whether one line git config prints for `key` in the checkout at `path` is `wanted`. */
static int checkout_names(const char *path, const char *key, const char *wanted) {
    const char *arguments[] = {"config", "--get-all", key, NULL};
    naula_run_result result;
    naula_refusal refusal = cli_fresh_refusal();
    if (wanted == NULL || cli_git(path, arguments, &result, &refusal) != NAULA_OK) {
        return 0;
    }
    int found = 0;
    for (char *line = result.output_length > 0 ? strtok(result.output, "\r\n") : NULL; line != NULL && !found;
         line = strtok(NULL, "\r\n")) {
        found = strcmp(line, wanted) == 0;
    }
    naula_run_result_release(&result);
    return found;
}

/** Whether the checkout was cloned from `repo`'s own home, by the numbers or the url its origin keeps. */
int sync_is_cloned_from(const sync_checkout *checkout, const sync_repo *repo) {
    char *place = repo->place.provider == NULL ? NULL : naula_place_text(&repo->place);
    int cloned = checkout_names(checkout->path, "remote.origin.naula-at", place) ||
                 checkout_names(checkout->path, "remote.origin.url", repo->clone_url);
    naula_memory_release(place);
    for (size_t index = 0; !cloned && index < repo->at_count; index++) {
        cloned = checkout_names(checkout->path, "remote.origin.naula-at", repo->at[index]);
    }
    return cloned;
}

static const sync_repo *laid_out_repo_of(const sync_model *model, const naula_id *id) {
    for (size_t index = 0; index < model->repo_count; index++) {
        if (model->repos[index].layout.left_code == NULL && naula_id_compare(&model->repos[index].layout.id, id) == 0) {
            return &model->repos[index];
        }
    }
    return NULL;
}

/**
 * Holds the id of every archived copy of a repo this run lays out while a checkout of that id keeps work no home has
 * and does not name that repo as its origin: the work may be the archived one's, so the live repo never takes it over.
 */
static naula_status hold_checked_out_copies(sync_model *model) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; index < model->copy_count; index++) {
        const sync_copy *copy = &model->copies[index];
        const sync_repo *repo = copy->archived ? laid_out_repo_of(model, &copy->id) : NULL;
        for (size_t each = 0; status == NAULA_OK && repo != NULL && each < model->checkout_count; each++) {
            const sync_checkout *checkout = &model->checkouts[each];
            if (checkout->clean_and_pushed || naula_id_compare(&checkout->id, &copy->id) != 0 ||
                sync_is_cloned_from(checkout, repo)) {
                continue;
            }
            naula_refusal refusal = cli_fresh_refusal();
            naula_refuse(&refusal, "id-contested",
                         "push the work to the repo it belongs to, or move the checkout out of the root, then run again",
                         "%s is archived and %s carries its id git:%s, and the checkout at %s holds work no home has "
                         "and does not name %s as its origin",
                         copy->place, repo->layout.name, copy->id.commit, checkout->path, repo->layout.name);
            status = hold_contested(model, &copy->id, copy->place, &refusal);
        }
    }
    return status;
}

/** Whether `copy` is a copy of a repo this run lays out that yields its link to it, never a rival of it. */
static int copies_a_repo_of_this_run(const sync_model *model, const sync_copy *copy) {
    return copy->yields_its_link && sync_model_holds(model, &copy->id);
}

/**
 * A copy naula recorded a link for refuses: it may be our own repo with a mistake in its homes. A copy that yields its
 * link to a repo this run lays out does not: the link is that repo's, as init judged it.
 */
static void judge_copies(sync_model *model) {
    for (size_t index = 0; index < model->copy_count; index++) {
        const sync_copy *copy = &model->copies[index];
        if (!copies_a_repo_of_this_run(model, copy) && has_recorded_link(model, &copy->id, copy->name)) {
            naula_refusal refusal = cli_fresh_refusal();
            naula_refuse(&refusal, copy->code, "fix the homes in its repo.json, or remove the link by hand",
                         "%s, and naula linked a checkout of its id for it", copy->detail);
            sync_record_unread(model, "copy-linked", copy->place, &refusal);
        } else {
            cli_print_plain_lines_format(stdout, "warning copy-skipped: %s: %s: %s\n",
                                         copy->place, copy->code, copy->detail);
        }
    }
}

/** naula's link for an empty repo, which has no id: one carrying its name to a checkout no repo of this run holds. */
static const naula_layout_link *link_of_empty(const sync_model *model, const sync_empty *empty) {
    for (size_t index = 0; index < model->links.count; index++) {
        const naula_layout_link *link = &model->links.links[index];
        if (link->made_by_naula && link->target != NULL && is_named(link, empty->name) &&
            !is_claimed_checkout(model, link->target)) {
            return link;
        }
    }
    return NULL;
}

/** An empty repo naula linked refuses, since leaving it out would remove that link; any other is unadopted, a note. */
static void judge_empties(sync_model *model) {
    for (size_t index = 0; index < model->empty_count; index++) {
        const sync_empty *empty = &model->empties[index];
        const naula_layout_link *linked = link_of_empty(model, empty);
        if (linked != NULL) {
            naula_refusal refusal = cli_fresh_refusal();
            naula_refuse(&refusal, "repo-empty", "push its history back, or remove the link by hand",
                         "%s, and naula linked %s for a repo of that name", empty->detail, linked->path);
            sync_record_unread(model, "empty-linked", empty->place, &refusal);
        } else {
            cli_print_plain_lines_format(stdout, "note unadopted: %s: %s\n", empty->place, empty->detail);
        }
    }
}

/** One repo of this run that carries an id, laid out or skipped as a copy, with where its home is. */
typedef struct id_carrier {
    const naula_id *id;
    const char *name;
    char *place;
} id_carrier;

static naula_status list_carriers(const sync_model *model, id_carrier **carriers, size_t *count) {
    size_t capacity = model->repo_count + model->copy_count;
    *count = 0;
    *carriers = capacity == 0 ? NULL : naula_memory_allocate(capacity * sizeof **carriers);
    if (capacity > 0 && *carriers == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < model->repo_count; index++) {
        const sync_repo *repo = &model->repos[index];
        if (repo->layout.left_code != NULL) {
            continue;
        }
        id_carrier carrier = {&repo->layout.id, repo->layout.name, naula_place_text(&repo->place)};
        if (carrier.place == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        (*carriers)[(*count)++] = carrier;
    }
    for (size_t index = 0; index < model->copy_count; index++) {
        const sync_copy *copy = &model->copies[index];
        if (copies_a_repo_of_this_run(model, copy)) {
            continue;
        }
        id_carrier carrier = {&copy->id, copy->name, copy_text(copy->place)};
        if (carrier.place == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        (*carriers)[(*count)++] = carrier;
    }
    return NAULA_OK;
}

static void release_carriers(id_carrier *carriers, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(carriers[index].place);
    }
    naula_memory_release(carriers);
}

/** A link naula recorded making to a checkout of `id`, whatever name it carries; NULL when there is none. */
static const naula_layout_link *recorded_link_to(const sync_model *model, const naula_id *id) {
    for (size_t index = 0; index < model->links.count; index++) {
        const naula_layout_link *link = &model->links.links[index];
        if (link->made_by_naula && link->target != NULL && sync_is_checkout_of(link->target, id)) {
            return link;
        }
    }
    return NULL;
}

static size_t first_carrier_of(const id_carrier *carriers, size_t count, const naula_id *id) {
    for (size_t index = 0; index < count; index++) {
        if (naula_id_compare(carriers[index].id, id) == 0) {
            return index;
        }
    }
    return count;
}

/**
 * An id two repos of this run carry, where naula recorded a link to that id's checkout, refuses the whole run: the
 * record cannot say which of them the link and checkout are for, so laying either out could unlink or move ours.
 */
static naula_status judge_contested_ids(sync_model *model) {
    id_carrier *carriers = NULL;
    size_t count = 0;
    naula_status status = list_carriers(model, &carriers, &count);
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        const id_carrier *first = &carriers[index];
        if (first->id->kind != NAULA_ID_GIT || first_carrier_of(carriers, count, first->id) != index) {
            continue;
        }
        size_t other = first_carrier_of(carriers + index + 1, count - index - 1, first->id) + index + 1;
        const naula_layout_link *link = other < count ? recorded_link_to(model, first->id) : NULL;
        if (link == NULL) {
            continue;
        }
        naula_refusal refusal = cli_fresh_refusal();
        naula_refuse(&refusal, "id-contested",
                     "delete or rename the repo.json of the repo that is not ours, or release the account holding it",
                     "%s at %s and %s at %s carry the id git:%s, and naula linked %s to its checkout",
                     first->name == NULL ? "(repo)" : first->name, first->place,
                     carriers[other].name == NULL ? "(repo)" : carriers[other].name, carriers[other].place,
                     first->id->commit, link->path);
        status = hold_contested(model, first->id, first->place, &refusal);
    }
    release_carriers(carriers, count);
    return status;
}

/**
 * Takes every repo and copy of a held id out of the run and keeps every link to its checkout: the plan never removes a
 * link it counts as made by someone else, so the contested id's links and checkout stay exactly as they are.
 */
static void drop_held(sync_model *model) {
    size_t index = 0;
    while (index < model->repo_count) {
        if (is_held(model, &model->repos[index].layout.id)) {
            remove_repo(model, index);
        } else {
            index++;
        }
    }
    index = 0;
    while (index < model->copy_count) {
        if (is_held(model, &model->copies[index].id)) {
            naula_id_release(&model->copies[index].id);
            naula_memory_release(model->copies[index].place);
            naula_memory_release(model->copies[index].name);
            memmove(&model->copies[index], &model->copies[index + 1],
                    (model->copy_count - index - 1) * sizeof *model->copies);
            model->copy_count--;
        } else {
            index++;
        }
    }
    for (size_t link = 0; link < model->links.count; link++) {
        naula_layout_link *each = &model->links.links[link];
        for (size_t held = 0; each->target != NULL && held < model->held_id_count; held++) {
            naula_id id;
            memset(&id, 0, sizeof id);
            id.size = sizeof id;
            id.kind = NAULA_ID_GIT;
            snprintf(id.commit, sizeof id.commit, "%s", model->held_ids[held]);
            if (sync_is_checkout_of(each->target, &id)) {
                each->made_by_naula = 0;
            }
        }
    }
}

/** Leaves a repo kept by `naula clone` as it is while its homes do not confirm it: nothing else rests on it. */
static naula_status leave_extra(sync_model *model, const naula_reference *extra, const naula_refusal *why) {
    sync_repo *repo = sync_model_add_repo(model);
    naula_status status = repo == NULL ? NAULA_OUT_OF_MEMORY : parse_id(extra->id, &repo->layout.id, NULL);
    if (status == NAULA_OK && extra->at_count > 0) {
        status = copy_place(&extra->at[0], &repo->place);
    }
    if (status == NAULA_OK) {
        status = naula_cache_normal_at(extra->at, extra->at_count, &repo->at, &repo->at_count);
    }
    if (status == NAULA_OK) {
        repo->layout.name = copy_text(extra->id);
        repo->unsettled = copy_text(why->detail);
        status = repo->layout.name == NULL || repo->unsettled == NULL ? NAULA_OUT_OF_MEMORY : sync_leave_unsettled(repo);
    }
    return status;
}

naula_status sync_gather(cli_context *context, const sync_request *request, sync_model *model,
                         naula_refusal *refusal) {
    memset(model, 0, sizeof *model);
    model->links.size = sizeof model->links;
    naula_status status = hold_orgs(context, request, model, refusal);
    if (status == NAULA_OK) {
        status = gather_accounts(context, request, model, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < request->root_file.extra_count; index++) {
        const naula_reference *extra = &request->root_file.extra[index];
        naula_refusal kept = cli_fresh_refusal();
        status = sync_gather_extra(context, model, extra, &kept);
        if (status == NAULA_REFUSED && extra->id == NULL) {
            sync_record_unread(model, "extra", "(kept repo)", &kept);
            status = NAULA_OK;
        } else if (status == NAULA_REFUSED || cannot_be_heard(status)) {
            status = leave_extra(model, extra, &kept);
        } else if (status != NAULA_OK && refusal != NULL) {
            *refusal = kept;
        }
    }
    if (status == NAULA_OK && cli_is_folder(request->root)) {
        status = scan_checkouts(model, request->root, 0);
        if (status == NAULA_OK) {
            status = sync_keep_worktrees_clones(model);
        }
        if (status == NAULA_OK) {
            status = naula_layout_links_scan(request->root, &model->links, refusal);
        }
    }
    if (status == NAULA_OK) {
        status = sync_settle_checkouts(context, model);
    }
    if (status == NAULA_OK) {
        status = sync_gather_owned(context, request, model);
    }
    if (status == NAULA_OK) {
        status = hold_checked_out_copies(model);
    }
    if (status == NAULA_OK) {
        drop_held(model);
        judge_copies(model);
        judge_empties(model);
        status = judge_contested_ids(model);
    }
    if (status == NAULA_OK) {
        drop_held(model);
    }
    if (status == NAULA_OK) {
        status = sync_place_checkouts(model);
    }
    if (status == NAULA_OK && model->unread_count > 0) {
        if (refusal != NULL) {
            naula_refuse(refusal, "repos-unread", model->first_unread.fix,
                         "%zu repos or accounts of this root got no definite answer, so nothing was changed; the first: "
                         "%s",
                         model->unread_count, model->first_unread.detail);
        }
        status = NAULA_REFUSED;
    }
    return status;
}

naula_status sync_input(const sync_request *request, sync_model *model, naula_layout_input *input) {
    memset(input, 0, sizeof *input);
    input->size = sizeof *input;
    size_t others = model->org_count - 1;
    naula_memory_release(model->declarations);
    naula_memory_release(model->org_ids);
    naula_memory_release(model->layout_repos);
    model->declarations = naula_memory_allocate((others + 1) * sizeof *model->declarations);
    model->org_ids = naula_memory_allocate((others + 1) * sizeof *model->org_ids);
    model->layout_repos = naula_memory_allocate((model->repo_count + 1) * sizeof *model->layout_repos);
    if (model->declarations == NULL || model->org_ids == NULL || model->layout_repos == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < others; index++) {
        model->declarations[index] = *model->orgs[index + 1].declaration;
        model->org_ids[index] = model->orgs[index + 1].id;
    }
    for (size_t index = 0; index < model->repo_count; index++) {
        model->layout_repos[index] = model->repos[index].layout;
    }
    input->root = request->root;
    input->top = model->orgs[0].declaration;
    input->top_repository = &model->orgs[0].id;
    input->orgs = model->declarations;
    input->org_repositories = model->org_ids;
    input->org_count = others;
    input->dropped = (const char *const *)request->root_file.dropped;
    input->dropped_count = request->root_file.dropped_count;
    input->repos = model->layout_repos;
    input->repo_count = model->repo_count;
    input->extra = request->root_file.extra;
    input->extra_count = request->root_file.extra_count;
    input->extra_orgs = (const char *const *)request->root_file.extra_orgs;
    input->existing_links = model->links.links;
    input->existing_link_count = model->links.count;
    input->owned_accounts = model->owned;
    input->owned_account_count = model->owned_count;
    naula_memory_release(model->accepted);
    return sync_gate_accepted_list(request->gate, &model->accepted, &input->accepted_account_count) == NAULA_OK
               ? (input->accepted_accounts = model->accepted, NAULA_OK)
               : NAULA_OUT_OF_MEMORY;
}

naula_status sync_scan_checkouts(sync_model *model, const char *root) {
    return scan_checkouts(model, root, 0);
}
