#include <string.h>

#include "naula/memory.h"
#include "naula/metadata.h"
#include "shape.h"

void naula_metadata_release(naula_metadata *metadata) {
    naula_memory_release(metadata->description);
    for (size_t index = 0; index < metadata->topic_count; index++) {
        naula_memory_release(metadata->topics[index]);
    }
    naula_memory_release(metadata->topics);
    naula_memory_release(metadata->homepage);
    cJSON_Delete(metadata->settings);
    naula_shape_clear(metadata, sizeof *metadata);
}
