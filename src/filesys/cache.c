#include "filesys/cache.h"
#include <debug.h>
#include <stdint.h>
#include <string.h>
#include "devices/timer.h"
#include "filesys/filesys.h"
#include "threads/interrupt.h"
#include "threads/synch.h"
#include "threads/thread.h"

#define WRITE_BEHIND_INTERVAL_TICKS (5 * TIMER_FREQ)
#define WRITE_BEHIND_SLEEP_SLICE 10
#define RA_QUEUE_SIZE 64

struct cache_entry
  {
    block_sector_t sector;              /**< Cached disk sector number. */
    uint8_t data[BLOCK_SECTOR_SIZE];    /**< Sector bytes. */
    bool valid;                         /**< True if slot holds a sector. */
    bool dirty;                         /**< True if modified since disk sync. */
    bool accessed;                      /**< Second-chance bit for Clock. */
    bool busy;                          /**< True during slot I/O or copy. */
  };

static struct cache_entry cache[CACHE_SIZE];
static size_t clock_hand;
static struct lock cache_lock;
static struct condition cache_cond;

static bool cache_initialized;
static bool wb_stopping;
static bool wb_started;
static struct semaphore wb_done_sema;

static block_sector_t ra_queue[RA_QUEUE_SIZE];
static size_t ra_head;
static size_t ra_tail;
static size_t ra_count;
static struct lock ra_lock;
static struct condition ra_cond;
static bool ra_stopping;
static bool ra_started;
static struct semaphore ra_done_sema;

static struct cache_entry *cache_lookup_locked (block_sector_t sector);
static struct cache_entry *cache_evict_locked (void);
static struct cache_entry *cache_acquire_slot (block_sector_t sector,
                                               bool skip_read);
static void cache_release_slot (struct cache_entry *entry, bool dirty);
static void cache_read_ahead_enqueue (block_sector_t next_sector);
static void cache_prefetch_sector (block_sector_t sector);
static void wb_worker (void *aux UNUSED);
static void ra_worker (void *aux UNUSED);

/** Initializes the buffer cache and starts background workers. */
void
cache_init (void)
{
  size_t i;

  lock_init (&cache_lock);
  cond_init (&cache_cond);
  lock_init (&ra_lock);
  cond_init (&ra_cond);
  sema_init (&wb_done_sema, 0);
  sema_init (&ra_done_sema, 0);

  for (i = 0; i < CACHE_SIZE; i++)
    {
      cache[i].sector = 0;
      cache[i].valid = false;
      cache[i].dirty = false;
      cache[i].accessed = false;
      cache[i].busy = false;
    }

  clock_hand = 0;
  wb_stopping = false;
  ra_stopping = false;
  ra_head = 0;
  ra_tail = 0;
  ra_count = 0;
  cache_initialized = true;

  wb_started = (thread_create ("cache-wb", PRI_DEFAULT,
                               wb_worker, NULL) != TID_ERROR);
  ra_started = (thread_create ("cache-ra", PRI_DEFAULT,
                               ra_worker, NULL) != TID_ERROR);
}

/** Stops background workers, waits for them to exit, and flushes all
   dirty cache entries to disk. */
void
cache_done (void)
{
  if (!cache_initialized || intr_get_level () == INTR_OFF)
    return;

  lock_acquire (&cache_lock);
  wb_stopping = true;
  lock_release (&cache_lock);

  lock_acquire (&ra_lock);
  ra_stopping = true;
  cond_signal (&ra_cond, &ra_lock);
  lock_release (&ra_lock);

  if (wb_started)
    {
      sema_down (&wb_done_sema);
      wb_started = false;
    }
  if (ra_started)
    {
      sema_down (&ra_done_sema);
      ra_started = false;
    }

  cache_flush ();
}

/** Reads SIZE bytes from SECTOR starting at OFS into DST. */
void
cache_read (block_sector_t sector, void *dst, off_t ofs, size_t size)
{
  struct cache_entry *entry;

  ASSERT (dst != NULL);
  ASSERT (ofs >= 0 && ofs <= BLOCK_SECTOR_SIZE);
  ASSERT (size <= (size_t) (BLOCK_SECTOR_SIZE - ofs));

  if (size == 0)
    return;

  entry = cache_acquire_slot (sector, false);
  memcpy (dst, entry->data + ofs, size);
  cache_release_slot (entry, false);

  if (sector < UINT32_MAX)
    cache_read_ahead_enqueue (sector + 1);
}

/** Writes SIZE bytes from SRC into SECTOR starting at OFS.
   Skips reading the sector from disk on a miss when overwriting the
   entire sector (ofs == 0 && size == BLOCK_SECTOR_SIZE). */
void
cache_write (block_sector_t sector, const void *src, off_t ofs, size_t size)
{
  struct cache_entry *entry;
  bool full_overwrite;

  ASSERT (src != NULL);
  ASSERT (ofs >= 0 && ofs <= BLOCK_SECTOR_SIZE);
  ASSERT (size <= (size_t) (BLOCK_SECTOR_SIZE - ofs));

  if (size == 0)
    return;

  full_overwrite = (ofs == 0 && size == BLOCK_SECTOR_SIZE);
  entry = cache_acquire_slot (sector, full_overwrite);
  memcpy (entry->data + ofs, src, size);
  cache_release_slot (entry, true);
}

/** Writes back all valid dirty entries currently in the cache. */
void
cache_flush (void)
{
  size_t i;

  for (i = 0; i < CACHE_SIZE; i++)
    {
      block_sector_t sector;

      lock_acquire (&cache_lock);
      while (cache[i].busy)
        cond_wait (&cache_cond, &cache_lock);
      if (!cache[i].valid || !cache[i].dirty)
        {
          lock_release (&cache_lock);
          continue;
        }
      sector = cache[i].sector;
      cache[i].busy = true;
      cache[i].dirty = false;
      lock_release (&cache_lock);

      block_write (fs_device, sector, cache[i].data);

      lock_acquire (&cache_lock);
      cache[i].busy = false;
      cond_broadcast (&cache_cond, &cache_lock);
      lock_release (&cache_lock);
    }
}

/** Looks up SECTOR in cache. Caller must hold cache_lock. */
static struct cache_entry *
cache_lookup_locked (block_sector_t sector)
{
  size_t i;

  for (i = 0; i < CACHE_SIZE; i++)
    if (cache[i].valid && cache[i].sector == sector)
      return &cache[i];
  return NULL;
}

/** Selects a free or victim slot using Clock replacement.
   Skips busy entries; returns NULL if all slots are busy.
   Caller must hold cache_lock. */
static struct cache_entry *
cache_evict_locked (void)
{
  size_t i;

  for (i = 0; i < CACHE_SIZE; i++)
    if (!cache[i].valid && !cache[i].busy)
      return &cache[i];

  for (i = 0; i < 2 * CACHE_SIZE; i++)
    {
      struct cache_entry *entry = &cache[clock_hand];
      clock_hand = (clock_hand + 1) % CACHE_SIZE;

      if (entry->busy)
        continue;
      if (entry->accessed)
        entry->accessed = false;
      else
        return entry;
    }

  return NULL;
}

/** Reserves an exclusive slot for SECTOR without holding cache_lock
   during disk I/O. If SKIP_READ is true on a miss, skips block_read. */
static struct cache_entry *
cache_acquire_slot (block_sector_t sector, bool skip_read)
{
  struct cache_entry *entry;

  lock_acquire (&cache_lock);
  for (;;)
    {
      entry = cache_lookup_locked (sector);
      if (entry != NULL)
        {
          if (entry->busy)
            {
              cond_wait (&cache_cond, &cache_lock);
              continue;
            }
          entry->busy = true;
          entry->accessed = true;
          lock_release (&cache_lock);
          return entry;
        }

      entry = cache_evict_locked ();
      if (entry == NULL)
        {
          cond_wait (&cache_cond, &cache_lock);
          continue;
        }

      if (entry->valid && entry->dirty)
        {
          block_sector_t old_sector = entry->sector;
          entry->busy = true;
          entry->dirty = false;
          lock_release (&cache_lock);

          block_write (fs_device, old_sector, entry->data);

          lock_acquire (&cache_lock);
          if (cache_lookup_locked (sector) != NULL)
            {
              entry->busy = false;
              cond_broadcast (&cache_cond, &cache_lock);
              continue;
            }
        }

      entry->sector = sector;
      entry->valid = true;
      entry->dirty = false;
      entry->accessed = true;
      entry->busy = true;
      lock_release (&cache_lock);

      if (!skip_read)
        block_read (fs_device, sector, entry->data);
      return entry;
    }
}

/** Releases a reserved slot and wakes waiters. */
static void
cache_release_slot (struct cache_entry *entry, bool dirty)
{
  lock_acquire (&cache_lock);
  if (dirty)
    entry->dirty = true;
  entry->accessed = true;
  entry->busy = false;
  cond_broadcast (&cache_cond, &cache_lock);
  lock_release (&cache_lock);
}

/** Non-blockingly queues NEXT_SECTOR for asynchronous read-ahead. */
static void
cache_read_ahead_enqueue (block_sector_t next_sector)
{
  if (next_sector >= block_size (fs_device))
    return;

  lock_acquire (&ra_lock);
  if (!ra_stopping && ra_count < RA_QUEUE_SIZE)
    {
      ra_queue[ra_tail] = next_sector;
      ra_tail = (ra_tail + 1) % RA_QUEUE_SIZE;
      ra_count++;
      cond_signal (&ra_cond, &ra_lock);
    }
  lock_release (&ra_lock);
}

/** Loads SECTOR into the cache if not already present, without
   triggering further read-ahead. */
static void
cache_prefetch_sector (block_sector_t sector)
{
  struct cache_entry *entry;

  if (sector >= block_size (fs_device))
    return;

  lock_acquire (&cache_lock);
  if (cache_lookup_locked (sector) != NULL)
    {
      lock_release (&cache_lock);
      return;
    }
  lock_release (&cache_lock);

  entry = cache_acquire_slot (sector, false);
  cache_release_slot (entry, false);
}

/** Periodic write-behind worker using sliced timer_sleep() so shutdown
   completes promptly without busy-waiting. */
static void
wb_worker (void *aux UNUSED)
{
  int elapsed = 0;

  for (;;)
    {
      bool stop;

      timer_sleep (WRITE_BEHIND_SLEEP_SLICE);

      lock_acquire (&cache_lock);
      stop = wb_stopping;
      lock_release (&cache_lock);
      if (stop)
        break;

      elapsed += WRITE_BEHIND_SLEEP_SLICE;
      if (elapsed >= WRITE_BEHIND_INTERVAL_TICKS)
        {
          elapsed = 0;
          cache_flush ();
        }
    }

  sema_up (&wb_done_sema);
}

/** Asynchronous read-ahead worker fed by the bounded ra_queue. */
static void
ra_worker (void *aux UNUSED)
{
  for (;;)
    {
      block_sector_t sector;

      lock_acquire (&ra_lock);
      while (ra_count == 0 && !ra_stopping)
        cond_wait (&ra_cond, &ra_lock);
      if (ra_stopping)
        {
          lock_release (&ra_lock);
          break;
        }
      sector = ra_queue[ra_head];
      ra_head = (ra_head + 1) % RA_QUEUE_SIZE;
      ra_count--;
      lock_release (&ra_lock);

      cache_prefetch_sector (sector);
    }

  sema_up (&ra_done_sema);
}
