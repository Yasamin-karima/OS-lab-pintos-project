#ifndef FILESYS_CACHE_H
#define FILESYS_CACHE_H

#include <stddef.h>
#include "devices/block.h"
#include "filesys/off_t.h"

#define CACHE_SIZE 64

void cache_init (void);
void cache_done (void);
void cache_read (block_sector_t sector, void *dst, off_t ofs, size_t size);
void cache_write (block_sector_t sector, const void *src, off_t ofs, size_t size);
void cache_flush (void);

#endif /**< filesys/cache.h */
