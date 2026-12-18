#ifndef VM_FRAME_H
#define VM_FRAME_H

#include <list.h>
#include <stdbool.h>
#include "threads/palloc.h"

struct spt_entry;
struct thread;

/** Represents an allocated physical user frame tracked by the frame table. */
struct frame_entry
  {
    void *kpage;                /**< Kernel virtual address of the physical frame. */
    void *upage;                /**< User virtual page mapped to this frame. */
    struct thread *owner;       /**< Thread that owns this frame. */
    struct spt_entry *spte;     /**< Associated SPT entry of owner. */
    bool pinned;                /**< True while frame is pinned against eviction. */
    struct list_elem elem;      /**< List element for global frame_table. */
  };

void frame_init (void);
void *frame_alloc (enum palloc_flags flags, void *upage,
                   struct spt_entry *spte);
void frame_free (void *kpage);
void frame_free_process (struct thread *owner);

bool frame_pin_by_spte (struct spt_entry *spte);
void frame_unpin (void *kpage);

#endif /**< vm/frame.h */
