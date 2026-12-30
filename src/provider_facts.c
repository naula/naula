#include <string.h>

#include "naula/memory.h"
#include "naula/provider.h"

void naula_name_list_release(char **names, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(names[index]);
    }
    naula_memory_release(names);
}

void naula_public_account_release(naula_public_account *account) {
    naula_memory_release(account->name);
    naula_memory_release(account->address);
    naula_memory_release(account->title);
    naula_memory_release(account->description);
    memset(account, 0, sizeof *account);
}

void naula_public_repository_list_release(naula_public_repository *repositories, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_repository_release(&repositories[index].repository);
        naula_memory_release(repositories[index].address);
        naula_memory_release(repositories[index].description);
        naula_name_list_release(repositories[index].topics, repositories[index].topic_count);
    }
    naula_memory_release(repositories);
}

void naula_public_releases_release(naula_public_releases *releases) {
    for (size_t index = 0; index < releases->count; index++) {
        naula_memory_release(releases->items[index].version);
        naula_memory_release(releases->items[index].address);
    }
    naula_memory_release(releases->items);
    memset(releases, 0, sizeof *releases);
}
