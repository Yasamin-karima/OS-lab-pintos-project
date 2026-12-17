#include <stdio.h>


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
