#include "vm/page.h"
#include <stdio.h>
#include <string.h>
#include "filesys/file.h"
#include "threads/malloc.h"
#include "threads/palloc.h"
#include "threads/synch.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "userprog/pagedir.h"
#include "userprog/syscall.h"
#include "vm/frame.h"
#include "vm/swap.h"

static unsigned spt_hash_func (const struct hash_elem *e, void *aux UNUSED);
static bool spt_less_func (const struct hash_elem *a,
                           const struct hash_elem *b, void *aux UNUSED);
static void spt_entry_destructor (struct hash_elem *e, void *aux UNUSED);

/** Hash function for struct spt_entry keyed by upage. */
static unsigned
spt_hash_func (const struct hash_elem *e, void *aux UNUSED)
{
  const struct spt_entry *spte = hash_entry (e, struct spt_entry, hash_elem);
  return hash_bytes (&spte->upage, sizeof spte->upage);
}

/** Comparison function for struct spt_entry keyed by upage. */
static bool
spt_less_func (const struct hash_elem *a, const struct hash_elem *b,
               void *aux UNUSED)
{
  const struct spt_entry *sa = hash_entry (a, struct spt_entry, hash_elem);
  const struct spt_entry *sb = hash_entry (b, struct spt_entry, hash_elem);
  return sa->upage < sb->upage;
}

/** Destructor invoked by hash_destroy() for each spt_entry on process exit. */
static void
spt_entry_destructor (struct hash_elem *e, void *aux UNUSED)
{
  struct spt_entry *spte = hash_entry (e, struct spt_entry, hash_elem);

  if (spte->type == PAGE_SWAP && !spte->is_loaded)
    swap_free (spte->swap_slot);

  if (spte->is_loaded && spte->kpage != NULL)
    {
      struct thread *cur = thread_current ();
      if (cur->pagedir != NULL)
        pagedir_clear_page (cur->pagedir, spte->upage);
      frame_free (spte->kpage);
    }

  free (spte);
}

/** Initializes the supplemental page table SPT. */
bool
spt_init (struct hash *spt)
{
  return hash_init (spt, spt_hash_func, spt_less_func, NULL);
}

/** Destroys SPT, freeing all entries and any resident frames. */
void
spt_destroy (struct hash *spt)
{
  if (spt == NULL || spt->buckets == NULL)
    return;

  /* Detach all physical frames owned by this process under frame_lock
     before destroying SPT entries and pagedir. */
  frame_free_process (thread_current ());

  hash_destroy (spt, spt_entry_destructor);
  spt->buckets = NULL;
  spt->bucket_cnt = 0;
}

/** Looks up the SPT entry covering user address UPAGE.
   Returns NULL if not found. */
struct spt_entry *
spt_find_page (struct hash *spt, const void *upage)
{
  if (spt == NULL || spt->buckets == NULL || upage == NULL)
    return NULL;

  struct spt_entry key;
  key.upage = pg_round_down (upage);

  struct hash_elem *e = hash_find (spt, &key.hash_elem);
  return e != NULL ? hash_entry (e, struct spt_entry, hash_elem) : NULL;
}

/** Registers a lazy-loaded file-backed (or all-zero if read_bytes == 0) page
   in SPT. Returns false on allocation failure or duplicate page. */
bool
spt_insert_file (struct hash *spt, void *upage, struct file *file, off_t ofs,
                 uint32_t read_bytes, uint32_t zero_bytes, bool writable)
{
  ASSERT (pg_ofs (upage) == 0);
  ASSERT (read_bytes + zero_bytes == PGSIZE);

  struct spt_entry *spte = calloc (1, sizeof *spte);
  if (spte == NULL)
    return false;

  spte->upage = upage;
  spte->type = (read_bytes == 0) ? PAGE_ZERO : PAGE_FILE;
  spte->writable = writable;
  spte->is_loaded = false;
  spte->kpage = NULL;
  spte->file = file;
  spte->ofs = ofs;
  spte->read_bytes = read_bytes;
  spte->zero_bytes = zero_bytes;

  if (hash_insert (spt, &spte->hash_elem) != NULL)
    {
      free (spte);
      return false;
    }

  return true;
}

/** Registers an unloaded all-zero page (PAGE_ZERO) in SPT. */
bool
spt_insert_zero (struct hash *spt, void *upage, bool writable)
{
  ASSERT (pg_ofs (upage) == 0);

  struct spt_entry *spte = calloc (1, sizeof *spte);
  if (spte == NULL)
    return false;

  spte->upage = upage;
  spte->type = PAGE_ZERO;
  spte->writable = writable;
  spte->is_loaded = false;
  spte->kpage = NULL;

  if (hash_insert (spt, &spte->hash_elem) != NULL)
    {
      free (spte);
      return false;
    }

  return true;
}

/** Registers a lazy memory-mapped file page (PAGE_MMAP, writable) in SPT. */
bool
spt_insert_mmap (struct hash *spt, void *upage, struct file *file, off_t ofs,
                 uint32_t read_bytes, uint32_t zero_bytes)
{
  ASSERT (pg_ofs (upage) == 0);
  ASSERT (read_bytes + zero_bytes == PGSIZE);

  struct spt_entry *spte = calloc (1, sizeof *spte);
  if (spte == NULL)
    return false;

  spte->upage = upage;
  spte->type = PAGE_MMAP;
  spte->writable = true;
  spte->is_loaded = false;
  spte->kpage = NULL;
  spte->file = file;
  spte->ofs = ofs;
  spte->read_bytes = read_bytes;
  spte->zero_bytes = zero_bytes;

  if (hash_insert (spt, &spte->hash_elem) != NULL)
    {
      free (spte);
      return false;
    }

  return true;
}

/** Removes and frees the SPT entry at UPAGE (caller must already have
   unmapped and freed any resident frame). */
void
spt_remove_page (struct hash *spt, void *upage)
{
  struct spt_entry *spte = spt_find_page (spt, upage);
  if (spte != NULL)
    {
      hash_delete (spt, &spte->hash_elem);
      free (spte);
    }
}

/** Loads the page containing UPAGE into a physical frame and maps it into
   pagedir. If KEEP_PINNED is true, leaves the frame pinned upon success. */
bool
spt_load_page_ex (struct hash *spt, void *upage, bool keep_pinned)
{
  struct spt_entry *spte = spt_find_page (spt, upage);
  if (spte == NULL)
    return false;

  if (spte->is_loaded)
    {
      if (keep_pinned && frame_pin_by_spte (spte))
        return true;
      if (!keep_pinned)
        return true;
      /* If it was evicted just before pinning, fall through and reload it. */
    }

  void *kpage = NULL;
  switch (spte->type)
    {
    case PAGE_ZERO:
      kpage = frame_alloc (PAL_USER | PAL_ZERO, spte->upage, spte);
      if (kpage == NULL)
        return false;
      break;

    case PAGE_FILE:
    case PAGE_MMAP:
      kpage = frame_alloc (PAL_USER, spte->upage, spte);
      if (kpage == NULL)
        return false;

      {
        bool lock_acquired = false;
        if (!lock_held_by_current_thread (&filesys_lock))
          {
            lock_acquire (&filesys_lock);
            lock_acquired = true;
          }

        off_t bytes_read = file_read_at (spte->file, kpage,
                                         spte->read_bytes, spte->ofs);
        if (lock_acquired)
          lock_release (&filesys_lock);

        if (bytes_read != (off_t) spte->read_bytes)
          {
            frame_free (kpage);
            return false;
          }
      }
      memset (kpage + spte->read_bytes, 0, spte->zero_bytes);
      break;

    case PAGE_SWAP:
      kpage = frame_alloc (PAL_USER, spte->upage, spte);
      if (kpage == NULL)
        return false;
      swap_in (spte->swap_slot, kpage);
      spte->type = PAGE_ZERO;
      break;

    default:
      return false;
    }

  struct thread *cur = thread_current ();
  if (!pagedir_set_page (cur->pagedir, spte->upage, kpage, spte->writable))
    {
      frame_free (kpage);
      return false;
    }

  spte->kpage = kpage;
  spte->is_loaded = true;

  if (!keep_pinned)
    frame_unpin (kpage);

  return true;
}

bool
spt_load_page (struct hash *spt, void *upage)
{
  return spt_load_page_ex (spt, upage, false);
}

bool
spt_is_valid_stack_access (const void *addr, const void *esp)
{
  if (addr == NULL || esp == NULL)
    return false;
  if (!is_user_vaddr (addr) || !is_user_vaddr (esp))
    return false;

  uintptr_t stack_limit = (uintptr_t) PHYS_BASE - STACK_MAX_SIZE;
  uintptr_t uaddr = (uintptr_t) addr;
  uintptr_t uesp = (uintptr_t) esp;

  return (uaddr >= stack_limit
          && uesp >= stack_limit
          && uaddr + 32 >= uesp);
}

/** Grows the user stack by allocating and mapping a zero-filled writable
   page for the page containing ADDR. Returns true on success. */
bool
spt_grow_stack (struct hash *spt, void *addr)
{
  void *upage = pg_round_down (addr);
  if (spt_find_page (spt, upage) != NULL)
    return false;

  if (!spt_insert_zero (spt, upage, true))
    return false;

  if (!spt_load_page (spt, upage))
    {
      /* Roll back the SPT entry if frame allocation/mapping failed. */
      struct spt_entry *spte = spt_find_page (spt, upage);
      if (spte != NULL)
        {
          hash_delete (spt, &spte->hash_elem);
          free (spte);
        }
      return false;
    }

  return true;
}
