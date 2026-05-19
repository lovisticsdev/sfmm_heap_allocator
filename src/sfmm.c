/**
 * Do not submit your assignment with a main function in this file.
 * If you submit with a main function in this file, you will get a zero.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include "debug.h"
#include "sfmm.h"

/* Constants */
#define MIN_BLOCK_SIZE 32
#define ALIGN_SIZE 16
#define HEADER_SIZE 8

/* Bit masks */
#define BLOCK_SIZE_MASK 0xfffffff0
#define PAYLOAD_SIZE_MASK 0xffffffff00000000UL

/* Global variables for statistics */
static size_t total_payload = 0;
static size_t max_aggregate_payload = 0;
static int heap_initialized = 0;

/* Helper function prototypes */
static void init_heap(void);
static size_t get_block_size(sf_block *bp);
static void set_block_size(sf_block *bp, size_t size);
static size_t get_payload_size(sf_block *bp);
static void set_payload_size(sf_block *bp, size_t size);
static int is_allocated(sf_block *bp);
static void set_allocated(sf_block *bp, int alloc);
static int is_in_quick_list(sf_block *bp);
static void set_in_quick_list(sf_block *bp, int in_qklst);
static sf_footer *get_footer(sf_block *bp);
static void set_footer(sf_block *bp);
static sf_block *get_next_block(sf_block *bp);
static sf_block *get_prev_block(sf_block *bp);
static int get_free_list_index(size_t size);
static int get_quick_list_index(size_t size);
static void insert_free_block(sf_block *bp);
static void remove_free_block(sf_block *bp);
static sf_block *coalesce(sf_block *bp);
static sf_block *find_fit(size_t size);
static void split_block(sf_block *bp, size_t size, size_t payload_size);
static int is_valid_pointer(void *ptr);
static size_t align_size(size_t size);
static void flush_quick_list(int index);

/* Initialize heap with prologue and epilogue */
static void init_heap(void) {
    /* Get first page */
    void *page = sf_mem_grow();
    if (page == NULL) {
        return;
    }
    
    /* Initialize free list heads as circular doubly linked lists */
    for (int i = 0; i < NUM_FREE_LISTS; i++) {
        sf_free_list_heads[i].body.links.next = &sf_free_list_heads[i];
        sf_free_list_heads[i].body.links.prev = &sf_free_list_heads[i];
    }
    
    /* Initialize quick lists */
    for (int i = 0; i < NUM_QUICK_LISTS; i++) {
        sf_quick_lists[i].length = 0;
        sf_quick_lists[i].first = NULL;
    }
    
    /* Set up prologue (at offset 8 from start) */
    sf_block *prologue = (sf_block *)((char *)sf_mem_start() + HEADER_SIZE);
    prologue->header = (MIN_BLOCK_SIZE | THIS_BLOCK_ALLOCATED) ^ MAGIC;
    sf_footer *prologue_footer = (sf_footer *)((char *)prologue + MIN_BLOCK_SIZE - HEADER_SIZE);
    *prologue_footer = prologue->header;
    
    /* Set up initial free block */
    sf_block *free_block = (sf_block *)((char *)prologue + MIN_BLOCK_SIZE);
    size_t free_size = PAGE_SZ - MIN_BLOCK_SIZE - HEADER_SIZE - HEADER_SIZE; /* subtract prologue, padding, epilogue */
    free_block->header = free_size ^ MAGIC;
    set_footer(free_block);
    
    /* Set up epilogue */
    sf_block *epilogue = (sf_block *)((char *)sf_mem_end() - HEADER_SIZE);
    epilogue->header = THIS_BLOCK_ALLOCATED ^ MAGIC;
    
    /* Insert free block into appropriate free list */
    insert_free_block(free_block);
    
    heap_initialized = 1;
}

/* Get block size from header (unobfuscated) */
static size_t get_block_size(sf_block *bp) {
    return (bp->header ^ MAGIC) & BLOCK_SIZE_MASK;
}

/* Set block size in header (preserving other bits) */
static void set_block_size(sf_block *bp, size_t size) {
    sf_header deobf = bp->header ^ MAGIC;
    deobf = (deobf & ~BLOCK_SIZE_MASK) | (size & BLOCK_SIZE_MASK);
    bp->header = deobf ^ MAGIC;
}

/* Get payload size from header */
static size_t get_payload_size(sf_block *bp) {
    return ((bp->header ^ MAGIC) & PAYLOAD_SIZE_MASK) >> 32;
}

/* Set payload size in header */
static void set_payload_size(sf_block *bp, size_t size) {
    sf_header deobf = bp->header ^ MAGIC;
    deobf = (deobf & ~PAYLOAD_SIZE_MASK) | ((sf_header)size << 32);
    bp->header = deobf ^ MAGIC;
}

/* Check if block is allocated */
static int is_allocated(sf_block *bp) {
    return (bp->header ^ MAGIC) & THIS_BLOCK_ALLOCATED;
}

/* Set allocated bit */
static void set_allocated(sf_block *bp, int alloc) {
    sf_header deobf = bp->header ^ MAGIC;
    if (alloc) {
        deobf |= THIS_BLOCK_ALLOCATED;
    } else {
        deobf &= ~THIS_BLOCK_ALLOCATED;
    }
    bp->header = deobf ^ MAGIC;
}

/* Check if block is in quick list */
static int is_in_quick_list(sf_block *bp) {
    return (bp->header ^ MAGIC) & IN_QUICK_LIST;
}

/* Set in quick list bit */
static void set_in_quick_list(sf_block *bp, int in_qklst) {
    sf_header deobf = bp->header ^ MAGIC;
    if (in_qklst) {
        deobf |= IN_QUICK_LIST;
    } else {
        deobf &= ~IN_QUICK_LIST;
    }
    bp->header = deobf ^ MAGIC;
}

/* Get pointer to footer */
static sf_footer *get_footer(sf_block *bp) {
    size_t size = get_block_size(bp);
    return (sf_footer *)((char *)bp + size - HEADER_SIZE);
}

/* Set footer to match header */
static void set_footer(sf_block *bp) {
    sf_footer *footer = get_footer(bp);
    *footer = bp->header;
}

/* Get next block in heap */
static sf_block *get_next_block(sf_block *bp) {
    return (sf_block *)((char *)bp + get_block_size(bp));
}

/* Get previous block in heap using boundary tag */
static sf_block *get_prev_block(sf_block *bp) {
    sf_footer *prev_footer = (sf_footer *)((char *)bp - HEADER_SIZE);
    size_t prev_size = (*prev_footer ^ MAGIC) & BLOCK_SIZE_MASK;
    return (sf_block *)((char *)bp - prev_size);
}

/* Get free list index for a given size */
static int get_free_list_index(size_t size) {
    /* List 0: blocks of size M (32)
     * List 1: blocks of size (M, 2M]
     * List 2: blocks of size (2M, 4M]
     * ...
     * List 11: blocks > 1024M
     */
    if (size <= MIN_BLOCK_SIZE) return 0;
    
    size_t m = MIN_BLOCK_SIZE;
    for (int i = 1; i < NUM_FREE_LISTS - 1; i++) {
        if (size <= m * 2) return i;
        m *= 2;
    }
    return NUM_FREE_LISTS - 1;
}

/* Get quick list index for a given size */
static int get_quick_list_index(size_t size) {
    /* Quick list 0: 32 bytes
     * Quick list 1: 48 bytes
     * Quick list 2: 64 bytes
     * etc.
     */
    if (size < MIN_BLOCK_SIZE) return -1;
    int index = (size - MIN_BLOCK_SIZE) / ALIGN_SIZE;
    if (index >= NUM_QUICK_LISTS) return -1;
    return index;
}

/* Insert block at front of appropriate free list */
static void insert_free_block(sf_block *bp) {
    int index = get_free_list_index(get_block_size(bp));
    sf_block *head = &sf_free_list_heads[index];
    
    bp->body.links.next = head->body.links.next;
    bp->body.links.prev = head;
    head->body.links.next->body.links.prev = bp;
    head->body.links.next = bp;
}

/* Remove block from free list */
static void remove_free_block(sf_block *bp) {
    bp->body.links.prev->body.links.next = bp->body.links.next;
    bp->body.links.next->body.links.prev = bp->body.links.prev;
}

/* Coalesce block with adjacent free blocks */
static sf_block *coalesce(sf_block *bp) {
    sf_block *prev = get_prev_block(bp);
    sf_block *next = get_next_block(bp);
    
    int prev_alloc = is_allocated(prev);
    if (is_in_quick_list(prev)) prev_alloc = 1; /* Treat quick list as allocated */
    
    int next_alloc = is_allocated(next);
    if (is_in_quick_list(next)) next_alloc = 1; /* Treat quick list as allocated */
    
    size_t size = get_block_size(bp);
    
    if (prev_alloc && next_alloc) {
        /* No coalescing needed */
        return bp;
    }
    else if (prev_alloc && !next_alloc) {
        /* Coalesce with next block */
        remove_free_block(next);
        size += get_block_size(next);
        set_block_size(bp, size);
        set_footer(bp);
    }
    else if (!prev_alloc && next_alloc) {
        /* Coalesce with previous block */
        remove_free_block(prev);
        size += get_block_size(prev);
        set_block_size(prev, size);
        set_footer(prev);
        bp = prev;
    }
    else {
        /* Coalesce with both */
        remove_free_block(prev);
        remove_free_block(next);
        size += get_block_size(prev) + get_block_size(next);
        set_block_size(prev, size);
        set_footer(prev);
        bp = prev;
    }
    
    return bp;
}

/* Flush a quick list, coalescing and moving blocks to main free lists */
static void flush_quick_list(int index) {
    sf_block *bp = sf_quick_lists[index].first;
    sf_quick_lists[index].first = NULL;
    sf_quick_lists[index].length = 0;
    
    while (bp != NULL) {
        sf_block *next = bp->body.links.next;
        
        /* Clear quick list bit and allocated bit */
        set_in_quick_list(bp, 0);
        set_allocated(bp, 0);
        set_footer(bp);
        
        /* Coalesce and insert into main free list */
        bp = coalesce(bp);
        insert_free_block(bp);
        
        bp = next;
    }
}

/* Find a free block that fits the requested size */
static sf_block *find_fit(size_t size) {
    /* Start from the appropriate free list */
    int index = get_free_list_index(size);
    
    for (int i = index; i < NUM_FREE_LISTS; i++) {
        sf_block *head = &sf_free_list_heads[i];
        sf_block *bp = head->body.links.next;
        
        while (bp != head) {
            if (get_block_size(bp) >= size) {
                return bp;
            }
            bp = bp->body.links.next;
        }
    }
    
    return NULL;
}

/* Split a block if possible (no splinters) */
static void split_block(sf_block *bp, size_t size, size_t payload_size) {
    size_t old_size = get_block_size(bp);
    size_t remainder = old_size - size;
    
    if (remainder >= MIN_BLOCK_SIZE) {
        /* Split the block */
        set_block_size(bp, size);
        set_allocated(bp, 1);
        set_in_quick_list(bp, 0);
        set_payload_size(bp, payload_size);
        set_footer(bp);
        
        /* Create remainder block */
        sf_block *rem = get_next_block(bp);
        rem->header = remainder ^ MAGIC;
        set_allocated(rem, 0);
        set_in_quick_list(rem, 0);
        set_footer(rem);
        
        /* Insert remainder into free list */
        insert_free_block(rem);
    } else {
        /* No split - use entire block */
        set_allocated(bp, 1);
        set_in_quick_list(bp, 0);
        set_payload_size(bp, payload_size);
        set_footer(bp);
    }
}

/* Validate a pointer for free/realloc */
static int is_valid_pointer(void *ptr) {
    if (ptr == NULL) return 0;
    
    /* Check 16-byte alignment */
    if ((size_t)ptr % ALIGN_SIZE != 0) return 0;
    
    /* Get block pointer */
    sf_block *bp = (sf_block *)((char *)ptr - HEADER_SIZE);
    
    /* Check block size */
    size_t size = get_block_size(bp);
    if (size < MIN_BLOCK_SIZE) return 0;
    if (size % ALIGN_SIZE != 0) return 0;
    
    /* Check bounds */
    sf_block *prologue = (sf_block *)((char *)sf_mem_start() + HEADER_SIZE);
    sf_block *first_block = (sf_block *)((char *)prologue + MIN_BLOCK_SIZE);
    if (bp < first_block) return 0;
    
    sf_footer *footer = get_footer(bp);
    if ((char *)footer >= (char *)sf_mem_end() - HEADER_SIZE) return 0;
    
    /* Check allocated bit */
    if (!is_allocated(bp)) return 0;
    
    /* Check in_quick_list bit (should be 0 for valid allocated block) */
    if (is_in_quick_list(bp)) return 0;
    
    return 1;
}

/* Align size to 16-byte boundary, accounting for header and footer */
static size_t align_size(size_t size) {
    /* Block needs: header (8) + payload (size) + footer (8) */
    size_t total = HEADER_SIZE + size + HEADER_SIZE;
    
    /* Round up to multiple of 16 */
    total = (total + ALIGN_SIZE - 1) & ~(ALIGN_SIZE - 1);
    
    /* Ensure minimum block size */
    if (total < MIN_BLOCK_SIZE) {
        total = MIN_BLOCK_SIZE;
    }
    
    return total;
}

void *sf_malloc(size_t size) {
    if (size == 0) {
        return NULL;
    }
    
    /* Initialize heap if needed */
    if (!heap_initialized) {
        init_heap();
        if (!heap_initialized) {
            sf_errno = ENOMEM;
            return NULL;
        }
    }
    
    /* Calculate required block size */
    size_t block_size = align_size(size);
    
    /* Check quick lists first */
    int qindex = get_quick_list_index(block_size);
    if (qindex >= 0 && sf_quick_lists[qindex].length > 0) {
        sf_block *bp = sf_quick_lists[qindex].first;
        sf_quick_lists[qindex].first = bp->body.links.next;
        sf_quick_lists[qindex].length--;
        
        /* Mark as allocated (clear quick list bit) */
        set_in_quick_list(bp, 0);
        set_payload_size(bp, size);
        set_footer(bp);
        
        /* Update statistics */
        total_payload += size;
        if (total_payload > max_aggregate_payload) {
            max_aggregate_payload = total_payload;
        }
        
        return bp->body.payload;
    }
    
    /* Search main free lists */
    sf_block *bp = find_fit(block_size);
    
    /* If no fit, grow the heap */
    while (bp == NULL) {
        void *page = sf_mem_grow();
        if (page == NULL) {
            sf_errno = ENOMEM;
            return NULL;
        }
        
        /* Get old epilogue (becomes new block header) */
        sf_block *new_block = (sf_block *)((char *)page - HEADER_SIZE);
        
        /* Set up new block */
        new_block->header = PAGE_SZ ^ MAGIC;
        set_allocated(new_block, 0);
        set_in_quick_list(new_block, 0);
        set_footer(new_block);
        
        /* Set up new epilogue */
        sf_block *epilogue = (sf_block *)((char *)sf_mem_end() - HEADER_SIZE);
        epilogue->header = THIS_BLOCK_ALLOCATED ^ MAGIC;
        
        /* Coalesce with previous block if free */
        new_block = coalesce(new_block);
        insert_free_block(new_block);
        
        bp = find_fit(block_size);
    }
    
    /* Remove block from free list */
    remove_free_block(bp);
    
    /* Split if possible */
    split_block(bp, block_size, size);
    
    /* Update statistics */
    total_payload += size;
    if (total_payload > max_aggregate_payload) {
        max_aggregate_payload = total_payload;
    }
    
    return bp->body.payload;
}

void sf_free(void *pp) {
    if (!is_valid_pointer(pp)) {
        abort();
    }
    
    sf_block *bp = (sf_block *)((char *)pp - HEADER_SIZE);
    size_t size = get_block_size(bp);
    size_t payload = get_payload_size(bp);
    
    /* Update statistics */
    total_payload -= payload;
    
    /* Check if block should go to quick list */
    int qindex = get_quick_list_index(size);
    if (qindex >= 0) {
        /* Check if quick list is at capacity */
        if (sf_quick_lists[qindex].length >= QUICK_LIST_MAX) {
            flush_quick_list(qindex);
        }
        
        /* Insert into quick list */
        set_in_quick_list(bp, 1);
        set_allocated(bp, 1); /* Allocated bit stays set */
        set_footer(bp);
        
        bp->body.links.next = sf_quick_lists[qindex].first;
        sf_quick_lists[qindex].first = bp;
        sf_quick_lists[qindex].length++;
    } else {
        /* Insert into main free list */
        set_allocated(bp, 0);
        set_in_quick_list(bp, 0);
        set_payload_size(bp, 0);
        set_footer(bp);
        
        bp = coalesce(bp);
        insert_free_block(bp);
    }
}

void *sf_realloc(void *pp, size_t rsize) {
    /* Handle NULL pointer - should abort per instructor */
    if (pp == NULL) {
        abort();
    }
    
    /* Validate pointer - should abort per instructor */
    if (!is_valid_pointer(pp)) {
        abort();
    }
    
    /* If size is 0, free and return NULL */
    if (rsize == 0) {
        sf_free(pp);
        return NULL;
    }
    
    sf_block *bp = (sf_block *)((char *)pp - HEADER_SIZE);
    size_t old_size = get_block_size(bp);
    size_t old_payload = get_payload_size(bp);
    size_t new_size = align_size(rsize);
    
    if (new_size > old_size) {
        /* Reallocating to larger size */
        /* Per instructor: realloc is atomic for peak utilization calculation.
         * We subtract old_payload first, then sf_malloc adds new payload.
         * Set block's payload to 0 so sf_free doesn't double-subtract. */
        total_payload -= old_payload;
        set_payload_size(bp, 0);
        set_footer(bp);
        
        void *new_ptr = sf_malloc(rsize);
        if (new_ptr == NULL) {
            /* Restore if malloc failed */
            total_payload += old_payload;
            set_payload_size(bp, old_payload);
            set_footer(bp);
            return NULL;
        }
        
        /* Copy old data */
        memcpy(new_ptr, pp, old_payload);
        
        /* Free old block (payload is 0, so no additional subtraction) */
        sf_free(pp);
        
        return new_ptr;
    } else if (new_size < old_size) {
        /* Reallocating to smaller size */
        size_t remainder = old_size - new_size;
        
        if (remainder >= MIN_BLOCK_SIZE) {
            /* Can split without splinter */
            
            /* Update statistics for payload change */
            total_payload -= old_payload;
            total_payload += rsize;
            if (total_payload > max_aggregate_payload) {
                max_aggregate_payload = total_payload;
            }
            
            /* Update block */
            set_block_size(bp, new_size);
            set_payload_size(bp, rsize);
            set_footer(bp);
            
            /* Create remainder block */
            sf_block *rem = get_next_block(bp);
            rem->header = remainder ^ MAGIC;
            set_allocated(rem, 0);
            set_in_quick_list(rem, 0);
            set_footer(rem);
            
            /* Coalesce remainder and insert into free list */
            rem = coalesce(rem);
            insert_free_block(rem);
        } else {
            /* Would create splinter - don't split */
            
            /* Update statistics for payload change */
            total_payload -= old_payload;
            total_payload += rsize;
            if (total_payload > max_aggregate_payload) {
                max_aggregate_payload = total_payload;
            }
            
            set_payload_size(bp, rsize);
            set_footer(bp);
        }
        
        return pp;
    } else {
        /* Same size - just update payload size */
        total_payload -= old_payload;
        total_payload += rsize;
        if (total_payload > max_aggregate_payload) {
            max_aggregate_payload = total_payload;
        }
        
        set_payload_size(bp, rsize);
        set_footer(bp);
        return pp;
    }
}

double sf_fragmentation() {
    if (!heap_initialized) return 0.0;
    
    size_t total_payload_current = 0;
    size_t total_block_size = 0;
    
    /* Traverse heap to find allocated blocks */
    sf_block *prologue = (sf_block *)((char *)sf_mem_start() + HEADER_SIZE);
    sf_block *bp = (sf_block *)((char *)prologue + MIN_BLOCK_SIZE);
    sf_block *epilogue = (sf_block *)((char *)sf_mem_end() - HEADER_SIZE);
    
    while (bp < epilogue) {
        if (is_allocated(bp) && !is_in_quick_list(bp)) {
            total_payload_current += get_payload_size(bp);
            total_block_size += get_block_size(bp);
        }
        bp = get_next_block(bp);
    }
    
    if (total_block_size == 0) return 0.0;
    
    return (double)total_payload_current / (double)total_block_size;
}

double sf_utilization() {
    if (!heap_initialized) return 0.0;
    
    size_t heap_size = (size_t)((char *)sf_mem_end() - (char *)sf_mem_start());
    if (heap_size == 0) return 0.0;
    
    return (double)max_aggregate_payload / (double)heap_size;
}
