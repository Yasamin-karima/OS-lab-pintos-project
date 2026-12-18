#include "vm/swap.h"
#include <bitmap.h>
#include <debug.h>
#include <stdint.h>
#include "devices/block.h"
#include "threads/synch.h"
#include "threads/vaddr.h"

/** Number of 512-byte disk sectors per 4096-byte page (8 sectors). */
#define SECTORS_PER_PAGE (PGSIZE / BLOCK_SECTOR_SIZE)

static struct block *swap_block;
static struct bitmap *swap_bitmap;
static struct lock swap_lock;

/** Initializes the swap partition bitmap and synchronization lock. */
void
swap_init (void)
{
  lock_init (&swap_lock);
  swap_block = block_get_role (BLOCK_SWAP);
  if (swap_block == NULL)
    {
      swap_bitmap = NULL;
      return;
    }

  size_t swap_slots = block_size (swap_block) / SECTORS_PER_PAGE;
  swap_bitmap = bitmap_create (swap_slots);
  if (swap_bitmap == NULL)
    PANIC ("Failed to allocate swap bitmap");
}

/** Writes the 4096-byte page at KPAGE to a free swap slot on BLOCK_SWAP
   and returns the allocated swap slot index. */
size_t
swap_out (const void *kpage)
{
  if (swap_block == NULL || swap_bitmap == NULL)
    PANIC ("No swap device available");

  lock_acquire (&swap_lock);
  size_t slot = bitmap_scan_and_flip (swap_bitmap, 0, 1, false);
  lock_release (&swap_lock);

  if (slot == BITMAP_ERROR)
    PANIC ("Swap space exhausted");

  size_t i;
  for (i = 0; i < SECTORS_PER_PAGE; i++)
    block_write (swap_block, slot * SECTORS_PER_PAGE + i,
                 (const uint8_t *) kpage + i * BLOCK_SECTOR_SIZE);

  return slot;
}

/** Reads a page from swap SLOT into KPAGE and frees the swap slot. */
void
swap_in (size_t slot, void *kpage)
{
  ASSERT (swap_block != NULL && swap_bitmap != NULL);
  ASSERT (bitmap_test (swap_bitmap, slot));

  size_t i;
  for (i = 0; i < SECTORS_PER_PAGE; i++)
    block_read (swap_block, slot * SECTORS_PER_PAGE + i,
                (uint8_t *) kpage + i * BLOCK_SECTOR_SIZE);

  swap_free (slot);
}

/** Releases swap SLOT back to the free swap bitmap. */
void
swap_free (size_t slot)
{
  if (swap_block == NULL || swap_bitmap == NULL)
    return;

  lock_acquire (&swap_lock);
  ASSERT (bitmap_test (swap_bitmap, slot));
  bitmap_reset (swap_bitmap, slot);
  lock_release (&swap_lock);
}
