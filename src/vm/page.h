<<<<<<< HEAD
#define STACK_MAX_SIZE (8 * 1024 * 1024)

bool spt_is_valid_stack_access (const void *addr, const void *esp);
bool spt_grow_stack (struct hash *spt, void *addr);
bool spt_insert_mmap (struct hash *spt, void *upage, struct file *file,
                      off_t ofs, uint32_t read_bytes, uint32_t zero_bytes);
void spt_remove_page (struct hash *spt, void *upage);

enum page_type
{
    PAGE_ZERO,
    PAGE_FILE,
    PAGE_SWAP,
    PAGE_MMAP
};
=======
#ifndef VM_PAGE_H
#define VM_PAGE_H

#include <hash.h>
#include <stdbool.h>
#include <stdint.h>
#include "filesys/off_t.h"

struct file;

/** Backing source of a virtual memory page in a process's SPT. */
enum page_type
  {
    PAGE_ZERO,    /**< All-zero page (BSS, stack, or zero-filled segment). */
    PAGE_FILE,    /**< Page backed by a file (executable segment or mmap). */
    PAGE_SWAP     /**< Page swapped out to disk (used in Phase 3). */
  };

/** Supplemental page table entry, keyed by page-aligned user virtual address. */
struct spt_entry
  {
    void *upage;                /**< User virtual page address (page-aligned). */
    enum page_type type;        /**< Backing type of this page. */
    bool writable;              /**< True if writable by user process. */
    bool is_loaded;             /**< True if currently resident in a frame. */
    void *kpage;                /**< Kernel virtual address if is_loaded. */

    /* Backing info for PAGE_FILE. */
    struct file *file;          /**< Backing file pointer. */
    off_t ofs;                  /**< Offset inside file. */
    uint32_t read_bytes;        /**< Bytes to read from file. */
    uint32_t zero_bytes;        /**< Bytes to zero-fill after read_bytes. */

    /* Backing info for PAGE_SWAP (Phase 3). */
    size_t swap_slot;           /**< Swap slot index on BLOCK_SWAP. */

    struct hash_elem hash_elem; /**< Hash table element in thread->spt. */
  };

bool spt_init (struct hash *spt);
void spt_destroy (struct hash *spt);

struct spt_entry *spt_find_page (struct hash *spt, const void *upage);
bool spt_insert_file (struct hash *spt, void *upage, struct file *file,
                      off_t ofs, uint32_t read_bytes, uint32_t zero_bytes,
                      bool writable);
bool spt_insert_zero (struct hash *spt, void *upage, bool writable);
bool spt_install_frame (struct hash *spt, void *upage, void *kpage,
                        bool writable);
bool spt_load_page (struct hash *spt, void *upage);

#endif /**< vm/page.h */
>>>>>>> project3
