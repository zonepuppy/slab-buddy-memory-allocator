#include "my_memory.h"

struct free_block {
    struct free_block *next;
};

struct slab_descriptor;

struct slab_class {
    size_t payload_size;
    size_t object_stride;
    size_t total_slots;
    struct slab_descriptor *slabs;
    struct slab_class *next;
};

struct slab_descriptor {
    struct slab_descriptor *next;
    struct slab_class *cls;
    char *slab_payload;
    size_t total_slots;
    size_t free_slots;
    size_t bitmap_words;
    uint64_t bitmap[];
};

struct allocator_state {
    bool initialized;
    enum malloc_type type;
    char *base;
    size_t memory_size;
    size_t header_size;
    size_t min_chunk_size;
    int n_objs_per_slab;
    int max_order;
    int order_count;
    struct free_block **free_lists;
    struct slab_class *slab_classes;
};

static struct allocator_state g_state = {0};

#define HEADER_TAG_MASK ((uint64_t)0x7)
#define HEADER_TAG_BUDDY ((uint64_t)0x1)
#define HEADER_TAG_SLAB_OBJECT ((uint64_t)0x2)

static inline uint64_t pack_buddy_header(int order) {
    return ((uint64_t)order << 3) | HEADER_TAG_BUDDY;
}

static inline int unpack_buddy_order(uint64_t word) {
    return (int)(word >> 3);
}

static inline uint64_t pack_pointer(void *ptr, uint64_t tag) {
    uintptr_t raw = (uintptr_t)ptr;
    raw &= ~((uintptr_t)HEADER_TAG_MASK);
    return ((uint64_t)raw) | tag;
}

static inline void *unpack_pointer(uint64_t word) {
    return (void *)(uintptr_t)(word & ~HEADER_TAG_MASK);
}

static inline bool pointer_within_managed(const char *ptr) {
    return ptr >= g_state.base && ptr < (g_state.base + g_state.memory_size);
}

static inline size_t order_to_size(int order) {
    return g_state.min_chunk_size << order;
}

static int size_to_order(size_t size) {
    size_t chunk = g_state.min_chunk_size;
    int order = 0;
    while (chunk < size && order < g_state.max_order) {
        chunk <<= 1;
        order++;
    }
    return order;
}

static void free_list_insert(int order, struct free_block *node) {
    struct free_block *head = g_state.free_lists[order];
    if (head == NULL || (char *)node < (char *)head) {
        node->next = head;
        g_state.free_lists[order] = node;
        return;
    }

    struct free_block *prev = head;
    struct free_block *curr = head->next;
    while (curr != NULL && (char *)curr < (char *)node) {
        prev = curr;
        curr = curr->next;
    }
    prev->next = node;
    node->next = curr;
}

static struct free_block *free_list_pop_head(int order) {
    struct free_block *head = g_state.free_lists[order];
    if (head != NULL) {
        g_state.free_lists[order] = head->next;
    }
    return head;
}

static struct free_block *free_list_find(int order, char *addr, struct free_block **out_prev) {
    struct free_block *prev = NULL;
    struct free_block *curr = g_state.free_lists[order];
    while (curr != NULL) {
        if ((char *)curr == addr) {
            if (out_prev != NULL) {
                *out_prev = prev;
            }
            return curr;
        }
        prev = curr;
        curr = curr->next;
    }
    if (out_prev != NULL) {
        *out_prev = NULL;
    }
    return NULL;
}

static void free_list_remove_known(int order, struct free_block *node, struct free_block *prev) {
    if (node == NULL) {
        return;
    }
    if (prev == NULL) {
        g_state.free_lists[order] = node->next;
    } else {
        prev->next = node->next;
    }
}

static void store_header_word(char *header_ptr, uint64_t word) {
    memcpy(header_ptr, &word, sizeof(uint64_t));
    if (g_state.header_size > sizeof(uint64_t)) {
        memset(header_ptr + sizeof(uint64_t), 0, g_state.header_size - sizeof(uint64_t));
    }
}

static uint64_t load_header_word(const char *header_ptr) {
    uint64_t word = 0;
    memcpy(&word, header_ptr, sizeof(uint64_t));
    return word;
}

static void buddy_reset_free_lists(void) {
    for (int i = 0; i < g_state.order_count; ++i) {
        g_state.free_lists[i] = NULL;
    }
    struct free_block *initial = (struct free_block *)g_state.base;
    initial->next = NULL;
    g_state.free_lists[g_state.max_order] = initial;
}

static void *buddy_allocate(size_t payload_size) {
    if (!g_state.initialized) {
        return NULL;
    }
    if (payload_size == 0) {
        payload_size = 1;
    }

    size_t total = payload_size + g_state.header_size;
    if (total > g_state.memory_size) {
        return NULL;
    }

    int order = size_to_order(total);

    int current_order = order;
    while (current_order <= g_state.max_order && g_state.free_lists[current_order] == NULL) {
        current_order++;
    }

    if (current_order > g_state.max_order) {
        return NULL;
    }

    char *block = (char *)free_list_pop_head(current_order);
    while (current_order > order) {
        current_order--;
        size_t split_size = order_to_size(current_order);
        char *buddy = block + split_size;
        free_list_insert(current_order, (struct free_block *)buddy);
    }

    store_header_word(block, pack_buddy_header(order));
    return block + g_state.header_size;
}

static void buddy_free_payload(char *payload_ptr) {
    if (payload_ptr == NULL) {
        return;
    }
    char *header = payload_ptr - g_state.header_size;
    if (!pointer_within_managed(header)) {
        return;
    }

    uint64_t word = load_header_word(header);
    if ((word & HEADER_TAG_MASK) != HEADER_TAG_BUDDY) {
        return;
    }

    int order = unpack_buddy_order(word);
    if (order < 0 || order > g_state.max_order) {
        return;
    }

    char *block = header;
    size_t block_size = order_to_size(order);

    while (order < g_state.max_order) {
        uintptr_t offset = (uintptr_t)(block - g_state.base);
        uintptr_t buddy_offset = offset ^ block_size;
        char *buddy_addr = g_state.base + buddy_offset;
        if (!pointer_within_managed(buddy_addr)) {
            break;
        }

        struct free_block *prev = NULL;
        struct free_block *buddy_node = free_list_find(order, buddy_addr, &prev);
        if (buddy_node == NULL) {
            break;
        }

        free_list_remove_known(order, buddy_node, prev);
        if (buddy_addr < block) {
            block = buddy_addr;
        }

        order++;
        block_size <<= 1;
    }

    free_list_insert(order, (struct free_block *)block);
}

static struct slab_class *create_slab_class(size_t payload_size) {
    struct slab_class *cls = (struct slab_class *)malloc(sizeof(struct slab_class));
    if (cls == NULL) {
        return NULL;
    }
    memset(cls, 0, sizeof(*cls));
    cls->payload_size = payload_size;
    cls->object_stride = g_state.header_size + payload_size;
    cls->total_slots = (size_t)g_state.n_objs_per_slab;
    cls->slabs = NULL;
    cls->next = NULL;
    return cls;
}

static struct slab_class *get_or_create_slab_class(size_t payload_size) {
    struct slab_class *prev = NULL;
    struct slab_class *curr = g_state.slab_classes;

    while (curr != NULL && curr->payload_size < payload_size) {
        prev = curr;
        curr = curr->next;
    }

    if (curr != NULL && curr->payload_size == payload_size) {
        return curr;
    }

    struct slab_class *cls = create_slab_class(payload_size);
    if (cls == NULL) {
        return NULL;
    }

    if (prev == NULL) {
        cls->next = g_state.slab_classes;
        g_state.slab_classes = cls;
    } else {
        cls->next = prev->next;
        prev->next = cls;
    }

    return cls;
}

static size_t slab_bitmap_bytes(size_t slots) {
    size_t words = (slots + 63u) / 64u;
    return words * sizeof(uint64_t);
}

static struct slab_descriptor *create_slab(struct slab_class *cls) {
    size_t bitmap_bytes = slab_bitmap_bytes(cls->total_slots);
    struct slab_descriptor *desc = (struct slab_descriptor *)malloc(sizeof(struct slab_descriptor) + bitmap_bytes);
    if (desc == NULL) {
        return NULL;
    }

    size_t slab_payload_size = cls->object_stride * cls->total_slots;
    void *slab_payload = buddy_allocate(slab_payload_size);
    if (slab_payload == NULL) {
        free(desc);
        return NULL;
    }

    memset(desc, 0, sizeof(struct slab_descriptor) + bitmap_bytes);
    desc->cls = cls;
    desc->slab_payload = (char *)slab_payload;
    desc->total_slots = cls->total_slots;
    desc->free_slots = cls->total_slots;
    desc->bitmap_words = (size_t)((cls->total_slots + 63u) / 64u);

    memset(desc->bitmap, 0, bitmap_bytes);

    struct slab_descriptor **insert_pos = &cls->slabs;
    while (*insert_pos != NULL && (*insert_pos)->slab_payload < desc->slab_payload) {
        insert_pos = &(*insert_pos)->next;
    }
    desc->next = *insert_pos;
    *insert_pos = desc;

    return desc;
}

static int slab_find_free_slot(struct slab_descriptor *desc) {
    for (size_t word_index = 0; word_index < desc->bitmap_words; ++word_index) {
        uint64_t word = desc->bitmap[word_index];
        if (~word == 0ULL) {
            continue;
        }
        for (int bit = 0; bit < 64; ++bit) {
            size_t slot = word_index * 64u + (size_t)bit;
            if (slot >= desc->total_slots) {
                return -1;
            }
            if ((word & (1ULL << bit)) == 0) {
                return (int)slot;
            }
        }
    }
    return -1;
}

static void slab_set_slot(struct slab_descriptor *desc, size_t slot) {
    size_t word_index = slot / 64u;
    size_t bit_index = slot % 64u;
    desc->bitmap[word_index] |= (1ULL << bit_index);
    desc->free_slots--;
}

static void slab_clear_slot(struct slab_descriptor *desc, size_t slot) {
    size_t word_index = slot / 64u;
    size_t bit_index = slot % 64u;
    desc->bitmap[word_index] &= ~(1ULL << bit_index);
    desc->free_slots++;
}

static void *slab_allocate_object(size_t payload_size) {
    struct slab_class *cls = get_or_create_slab_class(payload_size);
    if (cls == NULL) {
        return NULL;
    }

    struct slab_descriptor *desc = cls->slabs;
    while (desc != NULL && desc->free_slots == 0) {
        desc = desc->next;
    }

    if (desc == NULL) {
        desc = create_slab(cls);
        if (desc == NULL) {
            return NULL;
        }
    }

    int slot_index = slab_find_free_slot(desc);
    if (slot_index < 0) {
        return NULL;
    }

    slab_set_slot(desc, (size_t)slot_index);

    char *slot_header = desc->slab_payload + ((size_t)slot_index * cls->object_stride);
    store_header_word(slot_header, pack_pointer(desc, HEADER_TAG_SLAB_OBJECT));
    return slot_header + g_state.header_size;
}

static size_t slab_pointer_to_slot(struct slab_descriptor *desc, const char *header) {
    const char *objects_base = desc->slab_payload;
    ptrdiff_t diff = header - objects_base;
    if (diff < 0) {
        return (size_t)(-1);
    }
    return (size_t)(diff / (ptrdiff_t)desc->cls->object_stride);
}

static void slab_destroy_descriptor(struct slab_class *cls, struct slab_descriptor *desc, struct slab_descriptor *prev) {
    if (prev == NULL) {
        cls->slabs = desc->next;
    } else {
        prev->next = desc->next;
    }
    buddy_free_payload(desc->slab_payload);
    free(desc);
}

static void slab_free_object(char *payload_ptr) {
    if (payload_ptr == NULL) {
        return;
    }

    char *header = payload_ptr - g_state.header_size;
    uint64_t word = load_header_word(header);
    if ((word & HEADER_TAG_MASK) != HEADER_TAG_SLAB_OBJECT) {
        return;
    }

    struct slab_descriptor *desc = (struct slab_descriptor *)unpack_pointer(word);
    if (desc == NULL) {
        return;
    }

    size_t slot = slab_pointer_to_slot(desc, header);
    if (slot >= desc->total_slots) {
        return;
    }

    slab_clear_slot(desc, slot);

    if (desc->free_slots == desc->total_slots) {
        struct slab_descriptor *prev = NULL;
        struct slab_descriptor *iter = desc->cls->slabs;
        while (iter != NULL && iter != desc) {
            prev = iter;
            iter = iter->next;
        }
        if (iter == desc) {
            slab_destroy_descriptor(desc->cls, desc, prev);
        }
    }
}

void allocator_setup(enum malloc_type type, size_t memory_size, void *start_of_memory,
                     size_t header_size, size_t min_mem_chunk_size, int n_objs_per_slab) {
    allocator_cleanup();

    g_state.type = type;
    g_state.base = (char *)start_of_memory;
    g_state.memory_size = memory_size;
    g_state.header_size = header_size;
    g_state.min_chunk_size = min_mem_chunk_size;
    g_state.n_objs_per_slab = n_objs_per_slab;
    g_state.slab_classes = NULL;

    if (g_state.header_size < sizeof(uint64_t)) {
        g_state.header_size = sizeof(uint64_t);
    }

    size_t span = g_state.min_chunk_size;
    int order = 0;
    while (span < g_state.memory_size) {
        span <<= 1;
        order++;
    }
    g_state.max_order = order;
    g_state.order_count = order + 1;

    g_state.free_lists = (struct free_block **)calloc((size_t)g_state.order_count, sizeof(struct free_block *));
    if (g_state.free_lists == NULL) {
        memset(&g_state, 0, sizeof(g_state));
        return;
    }

    buddy_reset_free_lists();
    g_state.initialized = true;
}

void allocator_cleanup(void) {
    if (!g_state.initialized) {
        return;
    }

    if (g_state.type == MALLOC_SLAB) {
        struct slab_class *cls = g_state.slab_classes;
        while (cls != NULL) {
            struct slab_descriptor *desc = cls->slabs;
            while (desc != NULL) {
                struct slab_descriptor *next_desc = desc->next;
                buddy_free_payload(desc->slab_payload);
                free(desc);
                desc = next_desc;
            }
            struct slab_class *next_cls = cls->next;
            free(cls);
            cls = next_cls;
        }
    } else {
        struct slab_class *cls = g_state.slab_classes;
        while (cls != NULL) {
            struct slab_class *next_cls = cls->next;
            free(cls);
            cls = next_cls;
        }
    }

    free(g_state.free_lists);
    memset(&g_state, 0, sizeof(g_state));
}

void *allocator_malloc(size_t payload_size) {
    if (!g_state.initialized || payload_size == 0) {
        if (!g_state.initialized) {
            return NULL;
        }
        payload_size = 1;
    }

    if (g_state.type == MALLOC_BUDDY) {
        return buddy_allocate(payload_size);
    }
    return slab_allocate_object(payload_size);
}

void allocator_free(void *ptr) {
    if (!g_state.initialized || ptr == NULL) {
        return;
    }

    char *payload = (char *)ptr;
    char *header = payload - g_state.header_size;
    if (!pointer_within_managed(header)) {
        return;
    }
    uint64_t word = load_header_word(header);
    uint64_t tag = word & HEADER_TAG_MASK;
    if (tag == HEADER_TAG_BUDDY) {
        buddy_free_payload(payload);
    } else if (tag == HEADER_TAG_SLAB_OBJECT) {
        slab_free_object(payload);
    }
}
