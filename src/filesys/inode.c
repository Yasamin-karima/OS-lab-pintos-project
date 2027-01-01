#include "filesys/inode.h"
#include <list.h>
#include <debug.h>
#include <round.h>
#include <stdint.h>
#include <string.h>
#include "filesys/cache.h"
#include "filesys/filesys.h"
#include "filesys/free-map.h"
#include "threads/malloc.h"

/** Identifies an inode. */
#define INODE_MAGIC 0x494e4f44

#define DIRECT_BLOCKS 123
#define PTRS_PER_BLOCK (BLOCK_SECTOR_SIZE / sizeof (block_sector_t))
#define MAX_DIRECT_SECTORS DIRECT_BLOCKS
#define MAX_INDIRECT_SECTORS (MAX_DIRECT_SECTORS + PTRS_PER_BLOCK)
#define MAX_FILE_SECTORS (MAX_DIRECT_SECTORS + PTRS_PER_BLOCK \
                          + PTRS_PER_BLOCK * PTRS_PER_BLOCK)

/** On-disk inode.
   Must be exactly BLOCK_SECTOR_SIZE bytes long. */
struct inode_disk
  {
    off_t length;                       /**< File size in bytes. */
    unsigned magic;                     /**< Magic number. */
    uint32_t is_dir;                    /**< Reserved for Phase 3 (0 = file). */
    block_sector_t direct[DIRECT_BLOCKS]; /**< Direct sector pointers. */
    block_sector_t indirect;            /**< Single indirect sector pointer. */
    block_sector_t doubly_indirect;     /**< Doubly indirect sector pointer. */
  };

/** Returns the number of sectors to allocate for an inode SIZE
   bytes long. */
static inline size_t
bytes_to_sectors (off_t size)
{
  return DIV_ROUND_UP (size, BLOCK_SECTOR_SIZE);
}

/** In-memory inode. */
struct inode 
  {
    struct list_elem elem;              /**< Element in inode list. */
    block_sector_t sector;              /**< Sector number of disk location. */
    int open_cnt;                       /**< Number of openers. */
    bool removed;                       /**< True if deleted, false otherwise. */
    int deny_write_cnt;                 /**< 0: writes ok, >0: deny writes. */
    struct inode_disk data;             /**< Inode content. */
  };

/** Allocates a single free sector, zeroes it through the buffer cache,
   and stores its sector number in *SECTORP. */
static bool
inode_alloc_zero_sector (block_sector_t *sectorp)
{
  static const char zeros[BLOCK_SECTOR_SIZE];

  if (!free_map_allocate (1, sectorp))
    return false;
  cache_write (*sectorp, zeros, 0, BLOCK_SECTOR_SIZE);
  return true;
}

/** Ensures data sector IDX exists in DISK_INODE, allocating and zeroing
   data and intermediate pointer blocks as needed. Rolls back newly
   allocated metadata sectors on failure. Sets *DISK_DIRTY if a field
   inside DISK_INODE itself was modified. */
static bool
inode_ensure_sector (struct inode_disk *disk_inode, size_t idx,
                     block_sector_t *sectorp, bool *disk_dirty)
{
  ASSERT (disk_inode != NULL);
  ASSERT (sectorp != NULL);

  if (idx < MAX_DIRECT_SECTORS)
    {
      if (disk_inode->direct[idx] == 0)
        {
          if (!inode_alloc_zero_sector (&disk_inode->direct[idx]))
            return false;
          if (disk_dirty != NULL)
            *disk_dirty = true;
        }
      *sectorp = disk_inode->direct[idx];
      return true;
    }

  if (idx < MAX_INDIRECT_SECTORS)
    {
      size_t ind_idx = idx - MAX_DIRECT_SECTORS;
      block_sector_t *ptrs;
      bool alloc_ind = false;

      ptrs = malloc (BLOCK_SECTOR_SIZE);
      if (ptrs == NULL)
        return false;

      if (disk_inode->indirect == 0)
        {
          if (!inode_alloc_zero_sector (&disk_inode->indirect))
            {
              free (ptrs);
              return false;
            }
          alloc_ind = true;
          memset (ptrs, 0, BLOCK_SECTOR_SIZE);
        }
      else
        cache_read (disk_inode->indirect, ptrs, 0, BLOCK_SECTOR_SIZE);

      if (ptrs[ind_idx] == 0)
        {
          if (!inode_alloc_zero_sector (&ptrs[ind_idx]))
            {
              if (alloc_ind)
                {
                  free_map_release (disk_inode->indirect, 1);
                  disk_inode->indirect = 0;
                }
              free (ptrs);
              return false;
            }
          cache_write (disk_inode->indirect, ptrs, 0, BLOCK_SECTOR_SIZE);
        }

      if (alloc_ind && disk_dirty != NULL)
        *disk_dirty = true;
      *sectorp = ptrs[ind_idx];
      free (ptrs);
      return true;
    }

  if (idx < MAX_FILE_SECTORS)
    {
      size_t dbl_idx = idx - MAX_INDIRECT_SECTORS;
      size_t l1_idx = dbl_idx / PTRS_PER_BLOCK;
      size_t l2_idx = dbl_idx % PTRS_PER_BLOCK;
      block_sector_t *l1;
      block_sector_t *l2;
      bool alloc_l1 = false;
      bool alloc_l2 = false;

      l1 = malloc (BLOCK_SECTOR_SIZE);
      l2 = malloc (BLOCK_SECTOR_SIZE);
      if (l1 == NULL || l2 == NULL)
        {
          free (l1);
          free (l2);
          return false;
        }

      if (disk_inode->doubly_indirect == 0)
        {
          if (!inode_alloc_zero_sector (&disk_inode->doubly_indirect))
            {
              free (l1);
              free (l2);
              return false;
            }
          alloc_l1 = true;
          memset (l1, 0, BLOCK_SECTOR_SIZE);
        }
      else
        cache_read (disk_inode->doubly_indirect, l1, 0, BLOCK_SECTOR_SIZE);

      if (l1[l1_idx] == 0)
        {
          if (!inode_alloc_zero_sector (&l1[l1_idx]))
            {
              if (alloc_l1)
                {
                  free_map_release (disk_inode->doubly_indirect, 1);
                  disk_inode->doubly_indirect = 0;
                }
              free (l1);
              free (l2);
              return false;
            }
          alloc_l2 = true;
          memset (l2, 0, BLOCK_SECTOR_SIZE);
        }
      else
        cache_read (l1[l1_idx], l2, 0, BLOCK_SECTOR_SIZE);

      if (l2[l2_idx] == 0)
        {
          if (!inode_alloc_zero_sector (&l2[l2_idx]))
            {
              if (alloc_l2)
                {
                  free_map_release (l1[l1_idx], 1);
                  l1[l1_idx] = 0;
                }
              if (alloc_l1)
                {
                  free_map_release (disk_inode->doubly_indirect, 1);
                  disk_inode->doubly_indirect = 0;
                }
              free (l1);
              free (l2);
              return false;
            }
          cache_write (l1[l1_idx], l2, 0, BLOCK_SECTOR_SIZE);
        }

      if (alloc_l2)
        cache_write (disk_inode->doubly_indirect, l1, 0, BLOCK_SECTOR_SIZE);
      if (alloc_l1 && disk_dirty != NULL)
        *disk_dirty = true;
      *sectorp = l2[l2_idx];
      free (l1);
      free (l2);
      return true;
    }

  return false;
}

/** Frees all non-zero data sectors referenced by single indirect sector
   IND_SECTOR, then frees IND_SECTOR itself. */
static void
inode_free_indirect (block_sector_t ind_sector)
{
  block_sector_t *ptrs;
  size_t i;

  if (ind_sector == 0)
    return;

  ptrs = malloc (BLOCK_SECTOR_SIZE);
  if (ptrs == NULL)
    PANIC ("inode_free_indirect: out of memory");

  cache_read (ind_sector, ptrs, 0, BLOCK_SECTOR_SIZE);
  for (i = 0; i < PTRS_PER_BLOCK; i++)
    if (ptrs[i] != 0)
      free_map_release (ptrs[i], 1);
  free (ptrs);

  free_map_release (ind_sector, 1);
}

/** Releases all data and metadata sectors owned by DISK_INODE
   (excluding the inode header sector itself). */
static void
inode_deallocate (struct inode_disk *disk_inode)
{
  size_t i;

  for (i = 0; i < MAX_DIRECT_SECTORS; i++)
    if (disk_inode->direct[i] != 0)
      {
        free_map_release (disk_inode->direct[i], 1);
        disk_inode->direct[i] = 0;
      }

  if (disk_inode->indirect != 0)
    {
      inode_free_indirect (disk_inode->indirect);
      disk_inode->indirect = 0;
    }

  if (disk_inode->doubly_indirect != 0)
    {
      block_sector_t *l1 = malloc (BLOCK_SECTOR_SIZE);
      if (l1 == NULL)
        PANIC ("inode_deallocate: out of memory");

      cache_read (disk_inode->doubly_indirect, l1, 0, BLOCK_SECTOR_SIZE);
      for (i = 0; i < PTRS_PER_BLOCK; i++)
        if (l1[i] != 0)
          inode_free_indirect (l1[i]);
      free (l1);

      free_map_release (disk_inode->doubly_indirect, 1);
      disk_inode->doubly_indirect = 0;
    }
}

/** Returns the block device sector that contains byte offset POS
   within INODE.
   Returns 0 if POS falls in an unallocated sparse hole within
   [0, length), or (block_sector_t) -1 if POS is out of range or
   memory allocation fails. */
static block_sector_t
byte_to_sector (const struct inode *inode, off_t pos) 
{
  size_t idx;
  block_sector_t *ptrs;
  block_sector_t result;

  ASSERT (inode != NULL);
  if (pos < 0 || pos >= inode->data.length)
    return (block_sector_t) -1;

  idx = (size_t) (pos / BLOCK_SECTOR_SIZE);

  if (idx < MAX_DIRECT_SECTORS)
    return inode->data.direct[idx];

  if (idx < MAX_INDIRECT_SECTORS)
    {
      if (inode->data.indirect == 0)
        return 0;

      ptrs = malloc (BLOCK_SECTOR_SIZE);
      if (ptrs == NULL)
        return (block_sector_t) -1;
      cache_read (inode->data.indirect, ptrs, 0, BLOCK_SECTOR_SIZE);
      result = ptrs[idx - MAX_DIRECT_SECTORS];
      free (ptrs);
      return result;
    }

  if (idx < MAX_FILE_SECTORS)
    {
      size_t dbl_idx = idx - MAX_INDIRECT_SECTORS;
      size_t l1_idx = dbl_idx / PTRS_PER_BLOCK;
      size_t l2_idx = dbl_idx % PTRS_PER_BLOCK;
      block_sector_t l2_sec;

      if (inode->data.doubly_indirect == 0)
        return 0;

      ptrs = malloc (BLOCK_SECTOR_SIZE);
      if (ptrs == NULL)
        return (block_sector_t) -1;

      cache_read (inode->data.doubly_indirect, ptrs, 0, BLOCK_SECTOR_SIZE);
      l2_sec = ptrs[l1_idx];
      if (l2_sec == 0)
        {
          free (ptrs);
          return 0;
        }

      cache_read (l2_sec, ptrs, 0, BLOCK_SECTOR_SIZE);
      result = ptrs[l2_idx];
      free (ptrs);
      return result;
    }

  return (block_sector_t) -1;
}

/** List of open inodes, so that opening a single inode twice
   returns the same `struct inode'. */
static struct list open_inodes;

/** Initializes the inode module. */
void
inode_init (void) 
{
  list_init (&open_inodes);
}

/** Initializes an inode with LENGTH bytes of data and
   writes the new inode to sector SECTOR on the file system
   device.
   Returns true if successful.
   Returns false if memory or disk allocation fails. */
bool
inode_create (block_sector_t sector, off_t length)
{
  struct inode_disk *disk_inode = NULL;
  bool success = false;

  ASSERT (length >= 0);

  /* If this assertion fails, the inode structure is not exactly
     one sector in size, and you should fix that. */
  ASSERT (sizeof *disk_inode == BLOCK_SECTOR_SIZE);

  disk_inode = calloc (1, sizeof *disk_inode);
  if (disk_inode != NULL)
    {
      size_t sectors = bytes_to_sectors (length);
      size_t i;

      if (sectors <= MAX_FILE_SECTORS)
        {
          disk_inode->length = length;
          disk_inode->magic = INODE_MAGIC;
          disk_inode->is_dir = 0;

          success = true;
          for (i = 0; i < sectors; i++)
            {
              block_sector_t data_sector;
              if (!inode_ensure_sector (disk_inode, i, &data_sector, NULL))
                {
                  inode_deallocate (disk_inode);
                  success = false;
                  break;
                }
            }

          if (success)
            cache_write (sector, disk_inode, 0, BLOCK_SECTOR_SIZE);
        }
      free (disk_inode);
    }
  return success;
}

/** Reads an inode from SECTOR
   and returns a `struct inode' that contains it.
   Returns a null pointer if memory allocation fails. */
struct inode *
inode_open (block_sector_t sector)
{
  struct list_elem *e;
  struct inode *inode;

  /* Check whether this inode is already open. */
  for (e = list_begin (&open_inodes); e != list_end (&open_inodes);
       e = list_next (e)) 
    {
      inode = list_entry (e, struct inode, elem);
      if (inode->sector == sector) 
        {
          inode_reopen (inode);
          return inode; 
        }
    }

  /* Allocate memory. */
  inode = malloc (sizeof *inode);
  if (inode == NULL)
    return NULL;

  /* Initialize. */
  list_push_front (&open_inodes, &inode->elem);
  inode->sector = sector;
  inode->open_cnt = 1;
  inode->deny_write_cnt = 0;
  inode->removed = false;
  cache_read (inode->sector, &inode->data, 0, BLOCK_SECTOR_SIZE);
  return inode;
}

/** Reopens and returns INODE. */
struct inode *
inode_reopen (struct inode *inode)
{
  if (inode != NULL)
    inode->open_cnt++;
  return inode;
}

/** Returns INODE's inode number. */
block_sector_t
inode_get_inumber (const struct inode *inode)
{
  return inode->sector;
}

/** Closes INODE and writes it to disk.
   If this was the last reference to INODE, frees its memory.
   If INODE was also a removed inode, frees its blocks. */
void
inode_close (struct inode *inode) 
{
  /* Ignore null pointer. */
  if (inode == NULL)
    return;

  /* Release resources if this was the last opener. */
  if (--inode->open_cnt == 0)
    {
      /* Remove from inode list and release lock. */
      list_remove (&inode->elem);
 
      /* Deallocate blocks if removed. */
      if (inode->removed) 
        {
          inode_deallocate (&inode->data);
          free_map_release (inode->sector, 1);
        }

      free (inode); 
    }
}

/** Marks INODE to be deleted when it is closed by the last caller who
   has it open. */
void
inode_remove (struct inode *inode) 
{
  ASSERT (inode != NULL);
  inode->removed = true;
}

/** Reads SIZE bytes from INODE into BUFFER, starting at position OFFSET.
   Returns the number of bytes actually read, which may be less
   than SIZE if an error occurs or end of file is reached. */
off_t
inode_read_at (struct inode *inode, void *buffer_, off_t size, off_t offset) 
{
  uint8_t *buffer = buffer_;
  off_t bytes_read = 0;

  if (offset < 0 || size <= 0)
    return 0;

  while (size > 0) 
    {
      /* Bytes left in inode, bytes left in sector, lesser of the two. */
      int sector_ofs = offset % BLOCK_SECTOR_SIZE;
      off_t inode_left = inode_length (inode) - offset;
      int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
      int min_left = inode_left < sector_left ? inode_left : sector_left;

      /* Number of bytes to actually copy out of this sector. */
      int chunk_size = size < min_left ? size : min_left;
      block_sector_t sector_idx;

      if (chunk_size <= 0)
        break;

      sector_idx = byte_to_sector (inode, offset);
      if (sector_idx == (block_sector_t) -1)
        break;
      else if (sector_idx == 0)
        memset (buffer + bytes_read, 0, chunk_size);
      else
        cache_read (sector_idx, buffer + bytes_read, sector_ofs, chunk_size);

      /* Advance. */
      size -= chunk_size;
      offset += chunk_size;
      bytes_read += chunk_size;
    }

  return bytes_read;
}

/** Writes SIZE bytes from BUFFER into INODE, starting at OFFSET.
   Returns the number of bytes actually written, which may be
   less than SIZE if end of file is reached or an error occurs.
   (Normally a write at end of file would extend the inode, but
   growth is not yet implemented.) */
off_t
inode_write_at (struct inode *inode, const void *buffer_, off_t size,
                off_t offset) 
{
  const uint8_t *buffer = buffer_;
  off_t bytes_written = 0;
  bool disk_dirty = false;

  if (inode->deny_write_cnt || offset < 0 || size <= 0)
    return 0;

  while (size > 0) 
    {
      size_t sector_num = (size_t) (offset / BLOCK_SECTOR_SIZE);
      int sector_ofs = offset % BLOCK_SECTOR_SIZE;
      int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
      int chunk_size = size < sector_left ? size : sector_left;
      block_sector_t sector_idx;

      if (sector_num >= MAX_FILE_SECTORS || chunk_size <= 0)
        break;

      if (!inode_ensure_sector (&inode->data, sector_num,
                                &sector_idx, &disk_dirty))
        break;

      cache_write (sector_idx, buffer + bytes_written, sector_ofs, chunk_size);

      /* Advance. */
      size -= chunk_size;
      offset += chunk_size;
      bytes_written += chunk_size;
      if (offset > inode->data.length)
        {
          inode->data.length = offset;
          disk_dirty = true;
        }
    }

  if (disk_dirty)
    cache_write (inode->sector, &inode->data, 0, BLOCK_SECTOR_SIZE);

  return bytes_written;
}

/** Disables writes to INODE.
   May be called at most once per inode opener. */
void
inode_deny_write (struct inode *inode) 
{
  inode->deny_write_cnt++;
  ASSERT (inode->deny_write_cnt <= inode->open_cnt);
}

/** Re-enables writes to INODE.
   Must be called once by each inode opener who has called
   inode_deny_write() on the inode, before closing the inode. */
void
inode_allow_write (struct inode *inode) 
{
  ASSERT (inode->deny_write_cnt > 0);
  ASSERT (inode->deny_write_cnt <= inode->open_cnt);
  inode->deny_write_cnt--;
}

/** Returns the length, in bytes, of INODE's data. */
off_t
inode_length (const struct inode *inode)
{
  return inode->data.length;
}
