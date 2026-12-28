#include "vm/frame.h"
#include <stddef.h>
#include "filesys/file.h"
#include "threads/malloc.h"
#include "threads/synch.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "userprog/pagedir.h"
#include "userprog/syscall.h"
#include "vm/page.h"
#include "vm/swap.h"

static struct list frame_table;
static struct lock frame_lock;
static struct list_elem *clock_hand;

static struct frame_entry *select_victim_frame (void);
static void advance_clock_hand (void);
static void detach_frame_entry (struct frame_entry *fe);

/** Initializes the global frame table, clock hand, and frame_lock. */
void
frame_init (void)
{
  list_init (&frame_table);
  lock_init (&frame_lock);
  clock_hand = NULL;
}

/** Advances clock_hand circularly over frame_table (caller holds frame_lock). */
static void
advance_clock_hand (void)
{
  if (list_empty (&frame_table))
    {
      clock_hand = NULL;
      return;
    }
  if (clock_hand == NULL || clock_hand == list_end (&frame_table))
    clock_hand = list_begin (&frame_table);
  else
    {
      clock_hand = list_next (clock_hand);
      if (clock_hand == list_end (&frame_table))
        clock_hand = list_begin (&frame_table);
    }
}

/** Removes FE from frame_table safely, advancing clock_hand if it points to FE.
   Caller must hold frame_lock. */
static void
detach_frame_entry (struct frame_entry *fe)
{
  if (clock_hand == &fe->elem)
    {
      clock_hand = list_next (clock_hand);
      if (clock_hand == list_end (&frame_table))
        clock_hand = list_begin (&frame_table);
    }

  list_remove (&fe->elem);
  if (list_empty (&frame_table))
    clock_hand = NULL;
}

/** Selects a victim frame using the Clock (Second-Chance) algorithm,
   skipping pinned frames. Caller must hold frame_lock. */
static struct frame_entry *
select_victim_frame (void)
{
  size_t n = list_size (&frame_table);
  if (n == 0)
    PANIC ("Frame table is empty during eviction");

  /* At most 2 full passes: pass 1 clears accessed bits, pass 2 picks victim. */
  size_t max_steps = 2 * n + 1;
  size_t step;

  for (step = 0; step < max_steps; step++)
    {
      if (clock_hand == NULL || clock_hand == list_end (&frame_table))
        clock_hand = list_begin (&frame_table);

      struct frame_entry *fe = list_entry (clock_hand, struct frame_entry, elem);
      advance_clock_hand ();

      if (fe->pinned)
        continue;

      uint32_t *pd = fe->owner->pagedir;
      if (pd != NULL && pagedir_is_accessed (pd, fe->upage))
        {
          pagedir_set_accessed (pd, fe->upage, false);
          continue;
        }

      return fe;
    }

  PANIC ("No evictable (unpinned) frames available");
}

/** Evicts one unpinned frame using Clock replacement and frees its physical page.
   Caller must hold frame_lock. */
static bool
frame_evict_locked (void)
{
  struct frame_entry *victim = select_victim_frame ();
  struct thread *owner = victim->owner;
  struct spt_entry *spte = victim->spte;
  void *kpage = victim->kpage;
  void *upage = victim->upage;

  /* Clear PTE and flush TLB BEFORE checking dirty bit so owner cannot
     modify the frame while we decide eviction destination or write to swap. */
  if (owner->pagedir != NULL)
    pagedir_clear_page (owner->pagedir, upage);

  bool dirty = (owner->pagedir != NULL)
               && pagedir_is_dirty (owner->pagedir, upage);

  if (spte->type == PAGE_MMAP)
    {
      if (dirty)
        {
          lock_acquire (&filesys_lock);
          file_write_at (spte->file, kpage, spte->read_bytes, spte->ofs);
          lock_release (&filesys_lock);
          if (owner->pagedir != NULL)
            pagedir_set_dirty (owner->pagedir, upage, false);
        }
      spte->is_loaded = false;
      spte->kpage = NULL;
    }
  else if (spte->type == PAGE_FILE && (!spte->writable || !dirty))
    {
      /* Clean read-only (or unmodified writable) file page: discard and
         re-read from PAGE_FILE on next fault. */
      spte->is_loaded = false;
      spte->kpage = NULL;
    }
  else
    {
      /* Dirty file page, anonymous/BSS/stack page, or previously swapped page:
         write to swap disk and record PAGE_SWAP. */
      size_t slot = swap_out (kpage);
      spte->type = PAGE_SWAP;
      spte->swap_slot = slot;
      spte->is_loaded = false;
      spte->kpage = NULL;
    }

  detach_frame_entry (victim);
  free (victim);
  palloc_free_page (kpage);
  return true;
}

/** Allocates a user physical frame for UPAGE/SPTE, evicting an existing frame
   if palloc_get_page() fails. The returned frame starts PINNED (pinned = true)
   so it cannot be evicted while its contents are being loaded; caller must
   call frame_unpin() when loading completes (unless intentionally kept pinned). */
void *
frame_alloc (enum palloc_flags flags, void *upage, struct spt_entry *spte)
{
  ASSERT (pg_ofs (upage) == 0);
  ASSERT (spte != NULL);

  lock_acquire (&frame_lock);

  void *kpage = palloc_get_page (flags | PAL_USER);
  if (kpage == NULL)
    {
      if (frame_evict_locked ())
        kpage = palloc_get_page (flags | PAL_USER);
    }

  if (kpage == NULL)
    {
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
  fe->spte = spte;
  fe->pinned = true;
  list_push_back (&frame_table, &fe->elem);

  lock_release (&frame_lock);
  return kpage;
}

/** Removes the frame entry for KPAGE and frees its physical page. */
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
          detach_frame_entry (fe);
          break;
        }
    }
  lock_release (&frame_lock);

  if (target != NULL)
    free (target);
  palloc_free_page (kpage);
}

/** Atomically detaches and frees all physical frames owned by OWNER during
   process_exit(), preventing concurrent eviction from accessing dying SPT/PD. */
void
frame_free_process (struct thread *owner)
{
  lock_acquire (&frame_lock);
  struct list_elem *e = list_begin (&frame_table);
  while (e != list_end (&frame_table))
    {
      struct frame_entry *fe = list_entry (e, struct frame_entry, elem);
      e = list_next (e);

      if (fe->owner == owner)
        {
          if (owner->pagedir != NULL)
            pagedir_clear_page (owner->pagedir, fe->upage);
          if (fe->spte != NULL)
            {
              fe->spte->is_loaded = false;
              fe->spte->kpage = NULL;
            }
          detach_frame_entry (fe);
          palloc_free_page (fe->kpage);
          free (fe);
        }
    }
  lock_release (&frame_lock);
}

/** Atomically checks under frame_lock whether SPTE is still resident and pins
   its frame. Returns false if SPTE was already evicted. */
bool
frame_pin_by_spte (struct spt_entry *spte)
{
  if (spte == NULL)
    return false;

  lock_acquire (&frame_lock);
  if (!spte->is_loaded || spte->kpage == NULL)
    {
      lock_release (&frame_lock);
      return false;
    }

  struct list_elem *e;
  for (e = list_begin (&frame_table); e != list_end (&frame_table);
       e = list_next (e))
    {
      struct frame_entry *fe = list_entry (e, struct frame_entry, elem);
      if (fe->kpage == spte->kpage)
        {
          fe->pinned = true;
          lock_release (&frame_lock);
          return true;
        }
    }

  lock_release (&frame_lock);
  return false;
}

/** Unpins the frame associated with KPAGE. */
void
frame_unpin (void *kpage)
{
  if (kpage == NULL)
    return;

  lock_acquire (&frame_lock);
  struct list_elem *e;
  for (e = list_begin (&frame_table); e != list_end (&frame_table);
       e = list_next (e))
    {
      struct frame_entry *fe = list_entry (e, struct frame_entry, elem);
      if (fe->kpage == kpage)
        {
          fe->pinned = false;
          break;
        }
    }
  lock_release (&frame_lock);
}
