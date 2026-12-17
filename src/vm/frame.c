#include "vm/frame.h"
#include <stddef.h>
#include "threads/malloc.h"
#include "threads/synch.h"
#include "threads/thread.h"
#include "threads/vaddr.h"

/** Global list of all active user physical frames, protected by frame_lock. */
static struct list frame_table;
static struct lock frame_lock;

/** Initializes the global frame table and its synchronization lock. */
void
frame_init (void)
{
  list_init (&frame_table);
  lock_init (&frame_lock);
}

/** Allocates a physical frame from the user pool for user virtual page UPAGE,
   registers it in the global frame table, and returns its kernel virtual
   address (or NULL on failure). */
void *
frame_alloc (enum palloc_flags flags, void *upage)
{
  ASSERT (pg_ofs (upage) == 0);

  lock_acquire (&frame_lock);

  void *kpage = palloc_get_page (flags | PAL_USER);
  if (kpage == NULL)
    {
      /* Phase 3 will invoke frame eviction here when physical memory is full. */
      lock_release (&frame_lock);
      return NULL;
    }

  struct frame_entry *fe = malloc (sizeof *fe);
  if (fe == NULL)
    {
      palloc_free_page (kpage);
      lock_release (&frame_lock);
      return NULL;
    }

  fe->kpage = kpage;
  fe->upage = upage;
  fe->owner = thread_current ();
  list_push_back (&frame_table, &fe->elem);

  lock_release (&frame_lock);
  return kpage;
}

/** Removes the frame entry associated with KPAGE from the frame table
   and frees the underlying physical page back to palloc. */
void
frame_free (void *kpage)
{
  if (kpage == NULL)
    return;

  struct frame_entry *target = NULL;

  lock_acquire (&frame_lock);
  struct list_elem *e;
  for (e = list_begin (&frame_table); e != list_end (&frame_table);
       e = list_next (e))
    {
      struct frame_entry *fe = list_entry (e, struct frame_entry, elem);
      if (fe->kpage == kpage)
        {
          target = fe;
          list_remove (&fe->elem);
          break;
        }
    }
  lock_release (&frame_lock);

  if (target != NULL)
    free (target);
  palloc_free_page (kpage);
}
