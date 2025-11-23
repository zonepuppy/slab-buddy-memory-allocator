#include "api.h"
#include "my_memory.h"

void my_setup(enum malloc_type type, int memory_size, void *start_of_memory,
              int header_size, int min_mem_chunk_size, int n_objs_per_slab) {

    allocator_setup(type, (size_t)memory_size, start_of_memory, 
                    (size_t)header_size, (size_t)min_mem_chunk_size, n_objs_per_slab);
}

void my_cleanup() {

    allocator_cleanup();
}
