#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <pthread.h>
#include <unistd.h>

#include "api.h"

// Core allocator entry points used by init.c and interface.c
void allocator_setup(enum malloc_type type, size_t memory_size, void *start_of_memory,
                     size_t header_size, size_t min_mem_chunk_size, int n_objs_per_slab);

void allocator_cleanup(void);

void *allocator_malloc(size_t payload_size);

void allocator_free(void *ptr);
