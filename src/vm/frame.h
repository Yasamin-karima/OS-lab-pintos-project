#ifndef VM_FRAME_H
#define VM_FRAME_H

#include <list.h>
#include "threads/palloc.h"

/** Represents an allocated physical user frame tracked by the frame table. */
struct frame_entry
  {
    void *kpage;                /**< Kernel virtual address of the physical frame. */
    void *upage;                /**< User virtual page mapped to this frame. */
    struct thread *owner;       /**< Thread that owns this frame. */
    struct list_elem elem;      /**< List element for global frame_table. */
  };

void frame_init (void);
void *frame_alloc (enum palloc_flags flags, void *upage);
void frame_free (void *kpage);

#endif /**< vm/frame.h */
