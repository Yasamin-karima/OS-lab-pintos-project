# راهنمای پیاده‌سازی فاز ۳ حافظه مجازی (Virtual Memory): Swap Partition، الگوریتم Clock و Frame Pinning

این راهنما ادامه فازهای ۱ و ۲ است و بر پایه کد فعلی شما در `src/threads/`، `src/devices/` و `src/userprog/` (و فایل‌های `src/vm/frame.*` و `src/vm/page.*` از فازهای ۱ و ۲) نوشته شده است. در این فاز فضای Swap روی دیسک، الگوریتم جایگزینی صفحات **Clock (Second-Chance)**، مکانیزم **Frame Pinning** هنگام عملیات دیسک و پاک‌سازی بدون نشت حافظه در `process_exit()` را پیاده‌سازی می‌کنید.

---

## ۱. اهداف فاز و مفاهیم سیستم‌عامل (Phase Goals & OS Concepts)

### چرا به Swap و Page Replacement نیاز داریم؟
در پایان فاز ۲، اگر حافظه فیزیکی کاربر (`PAL_USER`) پر شود، `frame_alloc()` مقدار `NULL` برمی‌گرداند و پردازه با شکست مواجه می‌شود. به همین دلیل تست‌هایی مثل `page-linear` (با ۲ مگابایت آرایه در حافظه ۴ مگابایتی QEMU)، `page-parallel` (اجرای هم‌زمان ۴ پردازه سنگین) و تست‌های `page-merge-*` تنها با وجود **Swap** و **Page Replacement** قابل اجرا هستند.

### مفاهیم کلیدی فاز ۳
1. **Swap Partition (`src/vm/swap.h`, `src/vm/swap.c`):**
   - پینتوس یک دیسک بلوکی اختصاصی با نقش `BLOCK_SWAP` دارد که توسط `locate_block_devices()` در [src/threads/init.c](file:///home/yasamin/pintos/src/threads/init.c#L400-L402) شناسایی می‌شود.
   - هر سکتور دیسک در [src/devices/block.h](file:///home/yasamin/pintos/src/devices/block.h#L11) برابر `BLOCK_SECTOR_SIZE = 512` بایت است و هر صفحه حافظه `PGSIZE = 4096` بایت است؛ بنابراین هر **Swap Slot** معادل **۸ سکتور متوالی** (`4096 / 512 = 8`) روی دیسک است.
   - وضعیت آزاد/اشغال بودن اسلات‌ها با `struct bitmap` در [src/lib/kernel/bitmap.h](file:///home/yasamin/pintos/src/lib/kernel/bitmap.h) و قفل `swap_lock` مدیریت می‌شود.

2. **الگوریتم جایگزینی Clock (Second-Chance):**
   - لیست `frame_table` به‌عنوان یک ساعت دایره‌ای همراه با اشاره‌گر `clock_hand` پیمایش می‌شود.
   - برای هر فریم غیر-Pinned، بیت دسترسی سخت‌افزاری آن با `pagedir_is_accessed()` بررسی می‌شود:
     - اگر `1` باشد: به آن «شانس دوم» می‌دهیم، بیت را با `pagedir_set_accessed(..., false)` صفر می‌کنیم و عقربه را جلو می‌بریم.
     - اگر `0` باشد: این فریم به‌عنوان **قربانی (Victim)** انتخاب می‌شود.
   - **مقصد تخلیه (Eviction Destination):**
     - صفحات **فقط-خواندنیِ تمیز** از نوع `PAGE_FILE` (مثل `.text` و `.rodata`) و صفحات `.data` تغییرنیافته (`!pagedir_is_dirty()`) نیازی به نوشتن در Swap ندارند؛ کافی است دور ریخته شوند تا در مراجعه بعدی دوباره از `PAGE_FILE` خوانده شوند.
     - صفحات **تغییریافته (Dirty)**، صفحات ناشناس (`.bss` / `PAGE_ZERO`)، صفحات پشته و صفحاتی که قبلاً نوع `PAGE_SWAP` داشته‌اند، با `swap_out()` روی دیسک Swap نوشته می‌شوند و نوعشان در SPT به `PAGE_SWAP` تغییر می‌کند.

3. **Frame Pinning (سنجاق‌کردن فریم‌ها):**
   - فرض کنید Thread A در حال بارگذاری یک صفحه از دیسک (`file_read_at` یا `swap_in`) یا اجرای `file_read()` / `file_write()` در یک System Call روی بافر کاربر است. اگر هم‌زمان Thread B حافظه را پر ببیند و همان فریم را وسط انتقال دیسک Evict کند، داده‌ها خراب می‌شوند یا کرنل Panic می‌دهد!
   - با افزودن فیلد `bool pinned` به `struct frame_entry`، الگوریتم Clock از روی فریم‌های `pinned == true` عبور می‌کند تا پس از اتمام I/O آزاد (`unpin`) شوند.

### نمودار چرخه حیات یک صفحه در فاز ۳

```text
   +-------------+   frame_alloc() + spt_load_page()   +-------------------+
   | PAGE_FILE / | ----------------------------------> | Resident in RAM   |
   | PAGE_ZERO   |     (pinned = true during load,     | (in frame_table,  |
   +-------------+      then unpinned after set_page)  |  is_loaded = true)|
         ^                                             +-------------------+
         |                                                |             |
         | Clean & !dirty PAGE_FILE                       | Dirty /     |
         | (discarded on eviction)                        | Anonymous / |
         +------------------------------------------------+ Stack       |
                                                          | swap_out()  v
                                                       +-------------------+
                                  swap_in() on #PF     |     PAGE_SWAP     |
                       <------------------------------ | (8 sectors/slot   |
                                                       |  on BLOCK_SWAP)   |
                                                       +-------------------+
```

---

## ۲. نقشه فایل‌ها و ساختارهای داده (Files & Data Structures Overview)

### فایل‌های جدیدی که باید بسازید
| مسیر فایل | نقش و ساختارهای کلیدی |
|---|---|
| `src/vm/swap.h` و `src/vm/swap.c` | مدیریت پارتیشن Swap (`BLOCK_SWAP`) با `struct bitmap *swap_bitmap` و `struct lock swap_lock`؛ توابع `swap_init()`، `swap_out()`، `swap_in()` و `swap_free()`. |

### فایل‌های موجودی که باید ویرایش کنید
| مسیر فایل | تغییرات فاز ۳ |
|---|---|
| `src/Makefile.build` | افزودن `vm/swap.c` به `vm_SRC`. |
| `src/threads/init.c` | فراخوانی `swap_init()` در `pintos_init()` **پس از** `locate_block_devices()` و `filesys_init()`. |
| `src/vm/frame.h` و `src/vm/frame.c` | افزودن `bool pinned` و `struct spt_entry *spte` به `struct frame_entry`؛ پیاده‌سازی `clock_hand` و `frame_evict()`؛ افزودن `frame_pin_by_spte()`، `frame_unpin()` و `frame_free_process()` برای پاک‌سازی بدون رقابت هنگام خروج پردازه. |
| `src/vm/page.h` و `src/vm/page.c` | پشتیبانی از `PAGE_SWAP` در `spt_load_page_ex()` (با قابلیت `keep_pinned` برای Pinning بدون پنجره رقابتی)، آزادسازی تمام فریم‌های پردازه در `spt_destroy()` و آزادسازی اسلات‌های `PAGE_SWAP` با `swap_free()`. |
| `src/userprog/syscall.c` | افزودن `pin_user_range()` و `unpin_user_range()` و فراخوانی آن‌ها پیش و پس از `file_read()` و `file_write()` در `SYS_READ` و `SYS_WRITE`. |

---

## ۳. راهنمای گام‌به‌گام تغییرات کد (Step-by-Step Exact Code Modifications)

### گام ۱: اضافه کردن `vm/swap.c` به بیلد و مقداردهی `swap_init()`

#### فایل: `src/Makefile.build` — خطوط ۶۴ تا ۶۶ (پس از تغییر فاز ۱)

**کد قبلی (After Phase 1):**
```makefile
# Virtual memory code.
vm_SRC  = vm/frame.c			# Frame table management.
vm_SRC += vm/page.c			# Supplemental page table.
```

**کد جدید (After):**
```makefile
# Virtual memory code.
vm_SRC  = vm/frame.c			# Frame table management.
vm_SRC += vm/page.c			# Supplemental page table.
vm_SRC += vm/swap.c			# Swap partition management.
```

#### فایل: `src/threads/init.c`

- **محل ۱ — بخش `#include`ها (خطوط ۳۴ تا ۴۰ در کد پایه شما):**

**کد پایه فعلی (Before):**
```c
#ifdef FILESYS
#include "devices/block.h"
#include "devices/ide.h"
#include "filesys/filesys.h"
#include "filesys/fsutil.h"
#endif
```

**کد جدید (After):**
```c
#ifdef FILESYS
#include "devices/block.h"
#include "devices/ide.h"
#include "filesys/filesys.h"
#include "filesys/fsutil.h"
#endif
#ifdef VM
#include "vm/swap.h"
#endif
```

- **محل ۲ — تابع `pintos_init()` (خطوط ۱۲۳ تا ۱۲۹ در کد پایه شما):**

**کد پایه فعلی (Before):**
```c
#ifdef FILESYS
  /* Initialize file system. */
  ide_init ();
  locate_block_devices ();
  filesys_init (format_filesys);
#endif
```

**کد جدید (After):**
```c
#ifdef FILESYS
  /* Initialize file system. */
  ide_init ();
  locate_block_devices ();
  filesys_init (format_filesys);
#ifdef VM
  swap_init ();
#endif
#endif
```

**چرا `swap_init()` باید بعد از `locate_block_devices()` باشد؟**
تابع `locate_block_devices()` (خط ۱۲۶) دستگاه‌های بلوکی از جمله `BLOCK_SWAP` را کشف و ثبت می‌کند. اگر `swap_init()` را کنار `frame_init()` (خط ۱۱۶) بگذارید، `block_get_role(BLOCK_SWAP)` مقدار `NULL` برمی‌گرداند!

---

### گام ۲: پیاده‌سازی ماژول Swap (`src/vm/swap.h` و `src/vm/swap.c`)

#### فایل جدید: `src/vm/swap.h`

```c
#ifndef VM_SWAP_H
#define VM_SWAP_H

#include <stddef.h>

void swap_init (void);
size_t swap_out (const void *kpage);
void swap_in (size_t slot, void *kpage);
void swap_free (size_t slot);

#endif /**< vm/swap.h */
```

#### فایل جدید: `src/vm/swap.c`

```c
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
```

**نکته همگام‌سازی:**
قفل `swap_lock` فقط برای دسترسی به `swap_bitmap` گرفته می‌شود و بلافاصله قبل از حلقه `block_read()` / `block_write()` آزاد می‌گردد؛ زیرا درایور دیسک در [src/devices/ide.c](file:///home/yasamin/pintos/src/devices/ide.c#L345-L377) قفل کانال (`c->lock`) خودش را دارد و دو نخ مختلف می‌توانند روی اسلات‌های مجزا بدون بلاک‌کردن بیت‌مپ عملیات I/O انجام دهند.

---

### گام ۳: ارتقای Frame Table با الگوریتم Clock و Pinning (`src/vm/frame.h` و `src/vm/frame.c`)

#### فایل: `src/vm/frame.h` (به‌روزرسانی از فاز ۱)

```c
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
```

#### فایل: `src/vm/frame.c` (به‌روزرسانی از فاز ۱)

```c
#include "vm/frame.h"
#include <stddef.h>
#include "threads/malloc.h"
#include "threads/synch.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "userprog/pagedir.h"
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

  if (spte->type == PAGE_FILE && (!spte->writable || !dirty))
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
```

**چرا جزئیات بالا بحرانی هستند؟**
1. **ذخیره مستقیم `fe->spte`:** الگوریتم تخلیه دیگر نیازی به صدا زدن `hash_find(&owner->spt, ...)` ندارد؛ بنابراین حتی اگر `owner` هم‌زمان جدول هش خود را `rehash()` کند، هیچ مسابقه‌ای پیش نمی‌آید.
2. **ترتیب `pagedir_clear_page()` پیش از `pagedir_is_dirty()`:** ابتدا صفحه را از جدول صفحه مالک غیرفعال (`PTE_P = 0`) و TLB را Flush می‌کنیم تا نخ مالک دیگر نتواند روی فریم بنویسد؛ سپس بیت `PTE_D` را می‌خوانیم. این کار جلوی تغییر داده‌ها بعد از بررسی `dirty` را می‌گیرد.
3. **شروع فریم جدید با `fe->pinned = true`:** فریمِ تازه‌گرفته‌شده تا زمانی که `swap_in()` یا `file_read_at()` و `pagedir_set_page()` تمام نشوند، نباید توسط نخ دیگری تخلیه شود.
4. **به‌روزرسانی `clock_hand` در `detach_frame_entry()`:** هرگاه فریمی که `clock_hand` به آن اشاره دارد آزاد شود، `clock_hand` اول به عنصر بعدی منتقل می‌شود تا اشاره‌گر معلق (Dangling Pointer) ایجاد نشود.
5. **`frame_free_process()` در `process_exit()`:** پیش از نابودسازی `spt` و `pagedir`، تمام فریم‌های متعلق به نخ در حال خروج را زیر `frame_lock` از `frame_table` خارج می‌کنیم تا هیچ نخ دیگری در `frame_evict_locked()` به `pagedir` یا `spte` آزادشده دسترسی پیدا نکند.

---

### گام ۴: به‌روزرسانی `src/vm/page.h`، `src/vm/page.c` و `src/userprog/process.c`

#### فایل: `src/vm/page.h` (به‌روزرسانی از فاز ۱ و ۲)

اعلان `spt_load_page_ex()` را به `src/vm/page.h` اضافه کنید (و `spt_load_page()` را به‌صورت یک تابع پوششی یا کنار آن نگه دارید):

```c
bool spt_load_page (struct hash *spt, void *upage);
bool spt_load_page_ex (struct hash *spt, void *upage, bool keep_pinned);
```

#### فایل: `src/vm/page.c` (به‌روزرسانی از فاز ۱ و ۲)

- `#include "vm/swap.h"` را به ابتدای `src/vm/page.c` اضافه کنید.
- توابع `spt_entry_destructor()`، `spt_destroy()`، `spt_load_page_ex()`، `spt_load_page()` و `spt_grow_stack()` را به‌شکل زیر به‌روزرسانی کنید (توجه: در `spt_load_page_ex()` هنگام فراخوانی `frame_alloc()` باید `spte` را به‌عنوان آرگومان سوم پاس دهید):

```c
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
```

و در `spt_load_page_ex()` و `spt_load_page()`:

```c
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
```

> [!IMPORTANT]
> **یادآوری برای `setup_stack()` در `src/userprog/process.c`:**
> چون امضای `frame_alloc()` در فاز ۳ تغییر کرده و `spte` می‌گیرد، در `setup_stack()` (خطوط ۵۸۸–۶۴۳ در کد پایه [src/userprog/process.c](file:///home/yasamin/pintos/src/userprog/process.c#L588-L643)) بهتر است به‌جای `frame_alloc(..., NULL)` ابتدا `spt_insert_zero(&cur->spt, upage, true)` و سپس `spt_load_page(&cur->spt, upage)` را صدا بزنید (تا فریم با `spte` معتبر تخصیص داده شود و پس از بارگذاری به‌طور خودکار `unpin` شود)!
> شکل تمیز `setup_stack()` با تغییرات فاز ۳:
> ```c
> #ifdef VM
>   void *upage = ((uint8_t *) PHYS_BASE) - PGSIZE;
>   struct thread *cur = thread_current ();
>   if (spt_insert_zero (&cur->spt, upage, true)
>       && spt_load_page (&cur->spt, upage))
>     {
>       success = true;
>       ... /* push argv, argc, NULL return address */
>     }
> #endif
> ```
> در این حالت حتی `spt_install_frame()` هم دیگر لازم نیست و `frame_alloc()` همیشه یک `spte != NULL` دریافت می‌کند!

---

### گام ۵: Frame Pinning در `SYS_READ` و `SYS_WRITE`

#### فایل: `src/userprog/syscall.c`

- **محل ۱ — افزودن `#include "vm/frame.h"` (خطوط ۱۱ تا ۱۴ در کد پایه شما):**

**کد جدید (After):**
```c
#ifdef VM
#include "vm/frame.h"
#include "vm/page.h"
#endif
```

- **محل ۲ — توابع `ensure_user_page_ex()`، `pin_user_range()` و `unpin_user_range()` (خطوط ۵۸ تا ۱۱۲ در کد پایه شما):**

در تابع `ensure_user_page` (از فاز ۲)، یک نسخه `ensure_user_page_ex(const void *uaddr, bool write, bool keep_pinned)` اضافه کنید تا هم بارگذاری/رشد پشته انجام دهد و هم فریم را در حالت `pinned` نگه دارد، و سپس دو تابع زیر را تعریف کنید:

```c
static void
ensure_user_page_ex (const void *uaddr, bool write, bool keep_pinned)
{
  struct thread *cur = thread_current ();

#ifdef VM
  void *upage = pg_round_down (uaddr);
  struct spt_entry *spte = spt_find_page (&cur->spt, upage);
  if (spte != NULL)
    {
      if (write && !spte->writable)
        terminate_invalid_process ();
      if (spte->is_loaded)
        {
          if (!keep_pinned || frame_pin_by_spte (spte))
            return;
        }
      if (spt_load_page_ex (&cur->spt, upage, keep_pinned))
        return;
      terminate_invalid_process ();
    }

  if (pagedir_get_page (cur->pagedir, upage) != NULL)
    return;

  if (spt_is_valid_stack_access (uaddr, cur->user_esp)
      && spt_grow_stack (&cur->spt, upage))
    {
      if (!keep_pinned)
        return;
      spte = spt_find_page (&cur->spt, upage);
      if (spte != NULL
          && (frame_pin_by_spte (spte)
              || spt_load_page_ex (&cur->spt, upage, true)))
        return;
    }

  terminate_invalid_process ();
#else
  if (pagedir_get_page (cur->pagedir, uaddr) == NULL)
    terminate_invalid_process ();
#endif
}

static void
ensure_user_page (const void *uaddr, bool write)
{
  ensure_user_page_ex (uaddr, write, false);
}

#ifdef VM
static void
pin_user_range (const void *uaddr, size_t size, bool write)
{
  if (size == 0)
    return;

  const uint8_t *start = (const uint8_t *) uaddr;
  const uint8_t *end = start + size - 1;
  const uint8_t *page = (const uint8_t *) pg_round_down (start);

  while (page <= end)
    {
      const void *check_addr = (page < start) ? start : page;
      ensure_user_page_ex (check_addr, write, true);
      page += PGSIZE;
    }
}

static void
unpin_user_range (const void *uaddr, size_t size)
{
  if (size == 0)
    return;

  struct thread *cur = thread_current ();
  const uint8_t *start = (const uint8_t *) uaddr;
  const uint8_t *end = start + size - 1;
  const uint8_t *page = (const uint8_t *) pg_round_down (start);

  while (page <= end)
    {
      struct spt_entry *spte = spt_find_page (&cur->spt, page);
      if (spte != NULL && spte->is_loaded && spte->kpage != NULL)
        frame_unpin (spte->kpage);
      page += PGSIZE;
    }
}
#endif
```

- **محل ۳ — اطراف `file_read()` در `SYS_READ` (خطوط ۲۵۳ تا ۲۶۴ در کد پایه شما):**

**کد پایه فعلی (Before):**
```c
          else
            {
              struct fd_entry *entry = get_fd_entry (fd);
              if (entry == NULL)
                {
                  f->eax = -1;
                  break;
                }
              lock_acquire (&filesys_lock);
              f->eax = file_read (entry->file, buffer, size);
              lock_release (&filesys_lock);
            }
```

**کد جدید (After):**
```c
          else
            {
              struct fd_entry *entry = get_fd_entry (fd);
              if (entry == NULL)
                {
                  f->eax = -1;
                  break;
                }
#ifdef VM
              pin_user_range (buffer, size, true);
#endif
              lock_acquire (&filesys_lock);
              f->eax = file_read (entry->file, buffer, size);
              lock_release (&filesys_lock);
#ifdef VM
              unpin_user_range (buffer, size);
#endif
            }
```

- **محل ۴ — اطراف `file_write()` در `SYS_WRITE` (خطوط ۲۹۲ تا ۳۰۳ در کد پایه شما):**

**کد پایه فعلی (Before):**
```c
          else
            {
              struct fd_entry *entry = get_fd_entry (fd);
              if (entry == NULL)
                {
                  f->eax = -1;
                  break;
                }
              lock_acquire (&filesys_lock);
              f->eax = file_write (entry->file, buffer, size);
              lock_release (&filesys_lock);
            }
```

**کد جدید (After):**
```c
          else
            {
              struct fd_entry *entry = get_fd_entry (fd);
              if (entry == NULL)
                {
                  f->eax = -1;
                  break;
                }
#ifdef VM
              pin_user_range (buffer, size, false);
#endif
              lock_acquire (&filesys_lock);
              f->eax = file_write (entry->file, buffer, size);
              lock_release (&filesys_lock);
#ifdef VM
              unpin_user_range (buffer, size);
#endif
            }
```

**چرا `pin_user_range()` باید پیش از `lock_acquire(&filesys_lock)` اجرا شود؟**
این ترتیب دقیقاً سلسله‌مراتب قفل‌ها را رعایت می‌کند:
1. `pin_user_range()` ممکن است برای بارگذاری بافر نیاز به `spt_load_page_ex()` و خواندن از فایل اجرایی (`filesys_lock`) یا خواندن از دیسک Swap (`frame_lock -> swap_lock -> ide_lock`) داشته باشد.
2. اگر `pin_user_range()` را **بعد از** `lock_acquire(&filesys_lock)` صدا بزنید، و صفحه بافر خودِ فایل اجرایی باشد که `spt_load_page_ex()` دوباره بخواهد `filesys_lock` بگیرد (یا یک نخ دیگر منتظر باشد)، نظم قفل‌ها پیچیده می‌شود.
3. اما وقتی `pin_user_range()` پیش از `filesys_lock` انجام می‌شود، تمام صفحات بافر از قبل در RAM بارگذاری و Pin شده‌اند و `file_read()` / `file_write()` بدون هیچ Page Fault یا Eviction اجرا می‌شوند.

---

## ۴. تله‌های رایج و نکات خطایابی (Common Pitfalls & Debugging Tips)

1. **فراموش‌کردن Pin نگه‌داشتن فریمِ تازه‌تخصیص‌یافته در `frame_alloc()`:**
   - **علامت خطا:** در تست `page-parallel` یا `page-merge-par` یکی از پردازه‌های فرزند داده‌های خراب می‌خواند یا وسط `swap_in()` کرش می‌کند.
   - **علت:** بین لحظه‌ای که `frame_alloc()` فریم را برمی‌گرداند تا لحظه‌ای که `swap_in()` یا `file_read_at()` تمام می‌شود، نخ دیگری وارد `frame_evict_locked()` شده و همین فریم نیمه‌بارگذاری‌شده را تخلیه می‌کند!
   - **راه‌حل:** فریم جدید باید در `frame_alloc()` با `fe->pinned = true` ساخته شود و تنها پس از `pagedir_set_page()` و `spte->is_loaded = true` با `frame_unpin()` آزاد شود.

2. **به‌روزرسانی نکردن `clock_hand` هنگام حذف فریم (`detach_frame_entry()`):**
   - **علامت خطا:** Kernel Panic یا حلقه بی‌نهایت در `select_victim_frame()` به‌محض این‌که یکی از پردازه‌های `page-parallel` یا `page-merge-seq` خارج شود.
   - **علت:** وقتی `frame_free()` یا `frame_free_process()` عنصری را از `frame_table` حذف می‌کند که `clock_hand` دقیقاً به آن اشاره می‌کرده، در چرخه بعدی `clock_hand` به حافظه آزادشده (`free(fe)`) اشاره دارد!

3. **فراخوانی `swap_init()` پیش از `locate_block_devices()` در `init.c`:**
   - **علامت خطا:** `PANIC ("No swap device available")` حتی وقتی `--swap-size=4` به QEMU داده شده است!
   - **علت:** نقش `BLOCK_SWAP` تازه در خط ۱۲۶ [src/threads/init.c](file:///home/yasamin/pintos/src/threads/init.c#L126) داخل `locate_block_devices()` مقداردهی می‌شود.

4. **رقابت مرگبار در `process_exit()` هنگام تخلیه فریمِ یک پردازه در حال خروج:**
   - **علامت خطا:** `PANIC` تصادفی در `pagedir_is_accessed()` یا `hash_destroy()` در تست‌های چندپردازه‌ای (`page-parallel`, `page-merge-par`).
   - **علت:** Thread A در `frame_evict_locked()` فریم متعلق به Thread B را انتخاب می‌کند درست در همان لحظه‌ای که Thread B در `process_exit()` در حال آزادسازی `B->spt` و `B->pagedir` است.
   - **راه‌حل:** استفاده از `frame_free_process(thread_current())` زیر `frame_lock` در ابتدای `spt_destroy()` پیش از حذف `spte`ها و پیش از `pagedir_destroy()`.

5. **نشت Swap Slot هنگام خروج پردازه:**
   - **علامت خطا:** تست‌های تکی پاس می‌شوند، اما در `page-merge-seq` یا `page-merge-par` که ۱۶ یا چند پردازه پشت‌سرهم اجرا می‌شوند، پس از چند فرزند خطای `Swap space exhausted` رخ می‌دهد.
   - **علت:** فراموش‌کردن فراخوانی `swap_free(spte->swap_slot)` در `spt_entry_destructor()` برای صفحاتی که در زمان خروج پردازه روی دیسک Swap (`type == PAGE_SWAP && !is_loaded`) بوده‌اند.

---

## ۵. دستورات کامپایل و تست این فاز (Build & Verification Commands)

### ۱. کامپایل در شاخه `src/vm`
```bash
cd /home/yasamin/pintos/src/vm
make clean
make
```

### ۲. اجرای تست‌های هدف فاز ۳ (به همراه `page-linear` که اکنون با ۴ مگابایت RAM عادی هم پاس می‌شود)
```bash
cd /home/yasamin/pintos/src/vm/build
make tests/vm/page-linear.result
make tests/vm/page-shuffle.result
make tests/vm/page-parallel.result
make tests/vm/page-merge-seq.result
make tests/vm/page-merge-par.result
make tests/vm/page-merge-stk.result
make tests/vm/page-merge-mm.result
```

### ۳. مشاهده خلاصه نتایج
```bash
cat tests/vm/page-linear.result \
    tests/vm/page-shuffle.result \
    tests/vm/page-parallel.result \
    tests/vm/page-merge-seq.result \
    tests/vm/page-merge-par.result \
    tests/vm/page-merge-stk.result \
    tests/vm/page-merge-mm.result
```
همه تست‌های بالا (از جمله `page-linear` بدون نیاز به افزایش RAM) باید `PASS` شوند. در صورت خطای timeout در تست‌های سنگین مثل `page-merge-par`، فایل `.output` و `.errors` مربوطه را بررسی کنید (در [src/tests/vm/Make.tests](file:///home/yasamin/pintos/src/tests/vm/Make.tests#L93-L97) تایم‌اوت این تست‌ها از پیش تا ۶۰۰ ثانیه افزایش داده شده است).
