#include "api.h"
#include "my_memory.h"

// Interface implementation
// Implement APIs here...

void *my_malloc(int size) {

    if (size < 0) {
        return NULL;
    }
    return allocator_malloc((size_t)size);
}

void my_free(void *ptr) {

    allocator_free(ptr);
}
