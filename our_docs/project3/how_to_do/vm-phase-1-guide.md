# راهنمای پیاده‌سازی فاز ۱ حافظه مجازی (Virtual Memory): Frame Table، Supplemental Page Table (SPT) و Lazy Loading

این راهنما مخصوص ساختار کد فعلی شما در پروژه‌های ۱ و ۲ پینتوس نوشته شده است تا گام‌به‌گام پایه سیستم حافظه مجازی (Project 3 - Phase 1) را پیاده‌سازی کنید.

---

## ۱. اهداف فاز و مفاهیم سیستم‌عامل (Phase Goals & OS Concepts)

### چرا رویکرد پروژه ۲ کافی نیست؟
در پیاده‌سازی فعلی پروژه ۲ (`src/userprog/process.c`)، تابع `load_segment()` هنگام اجرای برنامه (`exec`) به‌صورت **Eager (پیش‌بارگذاری کامل)** عمل می‌کند:
1. تمام صفحات کد (`.text`)، داده‌های فقط-خواندنی (`.rodata`)، داده‌های مقداردهی‌شده (`.data`) و ناحیه `.bss` را همان ابتدا از دیسک می‌خواند یا صفر می‌کند.
2. برای تک‌تک آن‌ها بلافاصله یک فریم فیزیکی با `palloc_get_page (PAL_USER)` تخصیص می‌دهد و با `install_page()` وارد Page Table سخت‌افزاری (`pagedir`) می‌کند.

این روش دو مشکل اساسی دارد:
- **هدررفت حافظه و زمان راه‌اندازی:** برنامه‌های بزرگ بخش‌هایی دارند که ممکن است هرگز اجرا یا خوانده نشوند، اما از همان لحظه اول فریم‌های ارزشمند RAM را اشغال می‌کنند.
- **ناتوانی در اجرای برنامه‌های بزرگ‌تر از RAM فیزیکی:** برای مثال، تست `page-linear` یک آرایه سراسری ۲ مگابایتی در `.bss` دارد، در حالی که حافظه پیش‌فرض QEMU در پینتوس ۴ مگابایت است (که نیمی از آن به `kernel_pool` و تنها حدود ۱.۵ مگابایت به `user_pool` می‌رسد). در پروژه ۲، `load()` حتی نمی‌تواند چنین برنامه‌ای را شروع کند.
- **نبود مدیریت متمرکز فریم‌های فیزیکی:** تابع `palloc_get_page (PAL_USER)` فقط فریم آزاد برمی‌گرداند و هیچ جدولی برای ردیابی این‌که هر فریم فیزیکی به کدام صفحه مجازی و کدام پردازه تعلق دارد، نگه نمی‌دارد. این ردیابی برای جایگزینی صفحات (Page Replacement) در فازهای بعدی ضروری است.

### در فاز ۱ چه چیزی می‌سازیم؟
1. **Frame Table (`src/vm/frame.h`, `src/vm/frame.c`):** یک جدول سراسری همگام‌سازی‌شده با `frame_lock` که تمامی فریم‌های کاربر (`PAL_USER`) را ردیابی می‌کند.
2. **Supplemental Page Table / SPT (`src/vm/page.h`, `src/vm/page.c`):** یک جدول درهم‌سازی (`struct hash`) به‌ازای هر پردازه داخل `struct thread` که اطلاعات منطقی هر صفحه مجازی (این‌که آیا از فایل خوانده می‌شود، تماماً صفر است یا در Swap قرار دارد، مجوز نوشتن دارد یا نه و آیا هم‌اکنون در RAM بارگذاری شده یا نه) را نگهداری می‌کند.
3. **Lazy Loading در `load_segment()` (`src/userprog/process.c`):** به‌جای تخصیص فریم و `file_read()` در زمان `load()`، فقط یک ورودی در SPT ثبت می‌شود و صفحه در `pagedir` غایب (`not-present`) باقی می‌ماند.
4. **مدیریت Page Fault (`src/userprog/exception.c`):** هنگام دسترسی واقعی برنامه به صفحه غایب، سخت‌افزار وقفه `#PF` (شماره ۱۴) را با آدرس خطا در ثبات `CR2` صادر می‌کند. `page_fault()` آدرس را به مرز صفحه گرد می‌کند (`pg_round_down`)، در SPT جست‌وجو می‌کند، فریم می‌گیرد، محتوا را بارگذاری می‌کند و `pagedir_set_page()` را صدا می‌زند تا دستور متوقف‌شده دوباره اجرا شود. همچنین نوشتن روی صفحات فقط-خواندنی (Protection Violation) مسدود و پردازه با `exit(-1)` خاتمه می‌یابد.

### نمودار جریان داده در Lazy Loading

```text
  [1] process_execute -> load() -> load_segment()
      +-----------------------------------------------------------------+
      |  No palloc_get_page(), No file_read()!                          |
      |  Only inserts spt_entry (PAGE_FILE or PAGE_ZERO) into t->spt    |
      +-----------------------------------------------------------------+
                                     |
                                     v
  [2] User program accesses virtual address VA (not present in pagedir)
                                     |
                                     v
  [3] CPU raises #PF (CR2 = fault_addr, error_code: PF_P = 0)
                                     |
                                     v
  [4] page_fault() in src/userprog/exception.c
      |-- !not_present (PF_P == 1) ------------------> Kill process (-1)
      |-- fault_addr == NULL || !is_user_vaddr ------> Kill process / Panic
      |-- spt_load_page(&cur->spt, pg_round_down(fault_addr))
             |
             +-- Not found in SPT -------------------> Kill process (-1)
             +-- Found in SPT:
                   1. kpage = frame_alloc(PAL_USER, upage)
                   2. PAGE_ZERO -> zeroed frame
                      PAGE_FILE -> file_read_at() under filesys_lock + zero tail
                   3. pagedir_set_page(cur->pagedir, upage, kpage, writable)
                   4. spte->is_loaded = true, spte->kpage = kpage
                   5. Return from page_fault() -> CPU retries instruction!
```

---

## ۲. نقشه فایل‌ها و ساختارهای داده (Files & Data Structures Overview)

### فایل‌های جدیدی که باید بسازید
| مسیر فایل | نقش و ساختارهای کلیدی |
|---|---|
| `src/vm/frame.h` و `src/vm/frame.c` | مدیریت جدول سراسری فریم‌های فیزیکی کاربر: ساختار `struct frame_entry` (نگهدارنده `kpage`، `upage`، `owner` و `elem`)، لیست `frame_table` و قفل `frame_lock`؛ توابع `frame_init()`، `frame_alloc()` و `frame_free()`. |
| `src/vm/page.h` و `src/vm/page.c` | مدیریت Supplemental Page Table هر پردازه با `struct hash`: نوع `enum page_type` (`PAGE_ZERO`، `PAGE_FILE`، `PAGE_SWAP`)، ساختار `struct spt_entry`؛ توابع `spt_init()`، `spt_destroy()`، `spt_find_page()`، `spt_insert_file()`، `spt_insert_zero()`، `spt_install_frame()` و `spt_load_page()`. |

### فایل‌های موجودی که باید ویرایش کنید
| مسیر فایل | دلیل تغییر در فاز ۱ |
|---|---|
| `src/Makefile.build` | فعال‌سازی کامپایل و لینک فایل‌های `vm/frame.c` و `vm/page.c` از طریق متغیر `vm_SRC`. (فایل‌های `src/vm/Makefile` و `src/vm/Make.vars` از قبل تنظیم شده‌اند.) |
| `src/threads/init.c` | فراخوانی `frame_init()` در `pintos_init()` هنگام فعال بودن `VM`. |
| `src/threads/thread.h` | افزودن `struct hash spt;` به `struct thread` در بلاک `#ifdef VM`. |
| `src/userprog/process.c` | مقداردهی `spt_init()` در `load()`، بازنویسی `load_segment()` و `setup_stack()` برای ثبت در SPT و استفاده از `frame_alloc()`، و فراخوانی `spt_destroy()` در `process_exit()` پیش از `pagedir_destroy()`. |
| `src/userprog/exception.c` | تکمیل `page_fault()` برای فراخوانی `spt_load_page()` روی صفحات غایبِ معتبر و حفظ رفتار خاتمه (`exit(-1)`) برای خطاهای دسترسی غیرمجاز و نوشتن روی صفحات فقط-خواندنی. |
| `src/userprog/syscall.c` | به‌روزرسانی `validate_user_addr()` و `validate_user_range()` برای بارگذاری تنبل صفحات معتبرِ SPT هنگام ارسال آدرس‌های هنوز-بارگذاری‌نشده (مثل بافر `.bss` در تست `read-boundary`) به System Callها. |

---

## ۳. راهنمای گام‌به‌گام تغییرات کد (Step-by-Step Exact Code Modifications)

### گام ۱: بررسی تنظیمات بیلد و فعال‌سازی `vm_SRC`

ابتدا بررسی کنید که `src/vm/Make.vars` (خطوط ۱ تا ۷) و `src/vm/Makefile` (خط ۱) از قبل برای بیلد `VM` آماده هستند:
- در [src/vm/Make.vars](file:///home/yasamin/pintos/src/vm/Make.vars#L1-L7) ماکروی `-DVM` روی `DEFINES` تعریف شده و `vm` در `KERNEL_SUBDIRS` و `tests/vm` در `TEST_SUBDIRS` قرار دارد.
- اما در [src/Makefile.build](file:///home/yasamin/pintos/src/Makefile.build#L64-L65)، متغیر `vm_SRC` کامنت شده است و بدون آن فایل‌های جدید پوشه `src/vm/` کامپایل نمی‌شوند.

#### فایل: `src/Makefile.build` — خطوط ۶۴ تا ۶۵

**کد فعلی (Before):**
```makefile
# No virtual memory code yet.
#vm_SRC = vm/file.c			# Some file.
```

**کد جدید (After):**
```makefile
# Virtual memory code.
vm_SRC  = vm/frame.c			# Frame table management.
vm_SRC += vm/page.c			# Supplemental page table.
```

**چرا این تغییر لازم است؟**
در خط ۷۵ همین فایل (`SOURCES = $(foreach dir,$(KERNEL_SUBDIRS),$($(dir)_SRC))`)، سیستم بیلد پینتوس تمام فایل‌های منبع هر زیرشاخه را از متغیر `<dir>_SRC` می‌خواند. تا زمانی که `vm_SRC` تعریف نشود، `vm/frame.c` و `vm/page.c` به `kernel.bin` لینک نخواهند شد.

---

### گام ۲: ایجاد جدول فریم (`src/vm/frame.h` و `src/vm/frame.c`)

#### فایل جدید: `src/vm/frame.h`

```c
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
```

#### فایل جدید: `src/vm/frame.c`

```c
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
```

**نکات طراحی و همگام‌سازی:**
- **ترتیب قفل‌ها (`frame_lock` -> `pool->lock`):** تابع `palloc_get_page()` در [src/threads/palloc.c](file:///home/yasamin/pintos/src/threads/palloc.c#L80-L82) قفل داخلی `pool->lock` را می‌گیرد و هرگز به `frame_lock` وابسته نیست. نگه‌داشتن `frame_lock` در کل `frame_alloc()` در فاز ۱ بی‌خطر است و در فاز ۳ (هنگام افزودن Clock Eviction) از Race Condition بین تخصیص و جایگزینی هم‌زمان جلوگیری می‌کند.
- **جلوگیری از نشت حافظه در خطای `malloc`:** اگر `palloc_get_page` موفق شود اما `malloc(sizeof *fe)` شکست بخورد، بلافاصله `palloc_free_page(kpage)` فراخوانی می‌شود تا فریم فیزیکی نشت نکند.
- **آزادسازی امن در `frame_free()`:** ابتدا `fe` از `frame_table` حذف و قفل آزاد می‌شود، سپس `free(target)` و `palloc_free_page(kpage)` صدا زده می‌شوند تا در صورت بازتخصیص `kpage` توسط نخ دیگر، هیچ ورودی قدیمی‌ای در `frame_table` باقی نمانده باشد.

---

### گام ۳: ایجاد Supplemental Page Table (`src/vm/page.h` و `src/vm/page.c`)

#### فایل جدید: `src/vm/page.h`

```c
#ifndef VM_PAGE_H
#define VM_PAGE_H

#include <hash.h>
#include <stdbool.h>
#include <stdint.h>
#include "filesys/off_t.h"

struct file;

/** Backing source of a virtual memory page in a process's SPT. */
enum page_type
  {
    PAGE_ZERO,    /**< All-zero page (BSS, stack, or zero-filled segment). */
    PAGE_FILE,    /**< Page backed by a file (executable segment or mmap). */
    PAGE_SWAP     /**< Page swapped out to disk (used in Phase 3). */
  };

/** Supplemental page table entry, keyed by page-aligned user virtual address. */
struct spt_entry
  {
    void *upage;                /**< User virtual page address (page-aligned). */
    enum page_type type;        /**< Backing type of this page. */
    bool writable;              /**< True if writable by user process. */
    bool is_loaded;             /**< True if currently resident in a frame. */
    void *kpage;                /**< Kernel virtual address if is_loaded. */

    /* Backing info for PAGE_FILE. */
    struct file *file;          /**< Backing file pointer. */
    off_t ofs;                  /**< Offset inside file. */
    uint32_t read_bytes;        /**< Bytes to read from file. */
    uint32_t zero_bytes;        /**< Bytes to zero-fill after read_bytes. */

    /* Backing info for PAGE_SWAP (Phase 3). */
    size_t swap_slot;           /**< Swap slot index on BLOCK_SWAP. */

    struct hash_elem hash_elem; /**< Hash table element in thread->spt. */
  };

bool spt_init (struct hash *spt);
void spt_destroy (struct hash *spt);

struct spt_entry *spt_find_page (struct hash *spt, const void *upage);
bool spt_insert_file (struct hash *spt, void *upage, struct file *file,
                      off_t ofs, uint32_t read_bytes, uint32_t zero_bytes,
                      bool writable);
bool spt_insert_zero (struct hash *spt, void *upage, bool writable);
bool spt_install_frame (struct hash *spt, void *upage, void *kpage,
                        bool writable);
bool spt_load_page (struct hash *spt, void *upage);

#endif /**< vm/page.h */
```

#### فایل جدید: `src/vm/page.c`

```c
#include "vm/page.h"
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
  struct thread *cur = thread_current ();

  if (spte->is_loaded && spte->kpage != NULL)
    {
      /* Clear PTE before freeing frame so pagedir_destroy() does not
         double-free this user page. */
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

/** Registers an already-allocated and mapped frame KPAGE for UPAGE in SPT
   (used by setup_stack() for the initial stack page). */
bool
spt_install_frame (struct hash *spt, void *upage, void *kpage, bool writable)
{
  ASSERT (pg_ofs (upage) == 0);
  ASSERT (kpage != NULL);

  struct spt_entry *spte = calloc (1, sizeof *spte);
  if (spte == NULL)
    return false;

  spte->upage = upage;
  spte->type = PAGE_ZERO;
  spte->writable = writable;
  spte->is_loaded = true;
  spte->kpage = kpage;

  if (hash_insert (spt, &spte->hash_elem) != NULL)
    {
      free (spte);
      return false;
    }

  return true;
}

/** Loads the page containing UPAGE from its backing source into a physical
   frame and maps it into the current process's page directory. */
bool
spt_load_page (struct hash *spt, void *upage)
{
  struct spt_entry *spte = spt_find_page (spt, upage);
  if (spte == NULL)
    return false;

  if (spte->is_loaded)
    return true;

  void *kpage = NULL;
  switch (spte->type)
    {
    case PAGE_ZERO:
      kpage = frame_alloc (PAL_USER | PAL_ZERO, spte->upage);
      if (kpage == NULL)
        return false;
      break;

    case PAGE_FILE:
      kpage = frame_alloc (PAL_USER, spte->upage);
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
      /* Swap-in will be implemented in Phase 3. */
      return false;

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
  return true;
}
```

**چرا کد به این شکل نوشته شده است؟**
- **استفاده از `file_read_at()` به‌جای `file_read()`:** تابع `file_read_at()` در [src/filesys/file.c](file:///home/yasamin/pintos/src/filesys/file.c#L82-L85) مکان‌نمای `file->pos` را تغییر نمی‌دهد؛ بنابراین ترتیب وقوع Page Faultها روی صفحات مختلف `exec_file` هیچ تداخلی ایجاد نمی‌کند.
- **جلوگیری از Double-Free هنگام خروج پردازه:** در [src/userprog/pagedir.c](file:///home/yasamin/pintos/src/userprog/pagedir.c#L42-L44)، تابع `pagedir_destroy()` برای هر PTE با بیت `PTE_P` فعال، `palloc_free_page()` را صدا می‌زند. اگر در `spt_entry_destructor()` ابتدا `pagedir_clear_page()` را صدا نزنیم و بعد `frame_free()` (که خودش `palloc_free_page()` را صدا می‌زند) را فراخوانی کنیم، در `pagedir_destroy()` کرنل روی همان فریم دوباره `palloc_free_page()` اجرا کرده و دچار Panic در `bitmap_all` می‌شود.
- **محافظت `spt->buckets == NULL`:** اگر فرآیند پیش از فراخوانی `spt_init()` (مثل نخ کرنل یا خطا در `pagedir_create()`) خارج شود، `memset(t, 0, sizeof *t)` در `init_thread()` مقدار `buckets` را `NULL` گذاشته است؛ بررسی `spt->buckets == NULL` در `spt_destroy()` و `spt_find_page()` از کرش جلوگیری می‌کند.

---

### گام ۴: مقداردهی اولیه `frame_init()` و افزودن `spt` به `struct thread`

#### فایل: `src/threads/init.c`
- **محل اول — بخش `#include`ها (خطوط ۲۵ تا ۳۳):**

**کد فعلی (Before):**
```c
#ifdef USERPROG
#include "userprog/process.h"
#include "userprog/exception.h"
#include "userprog/gdt.h"
#include "userprog/syscall.h"
#include "userprog/tss.h"
#else
#include "tests/threads/tests.h"
#endif
```

**کد جدید (After):**
```c
#ifdef USERPROG
#include "userprog/process.h"
#include "userprog/exception.h"
#include "userprog/gdt.h"
#include "userprog/syscall.h"
#include "userprog/tss.h"
#else
#include "tests/threads/tests.h"
#endif
#ifdef VM
#include "vm/frame.h"
#endif
```

- **محل دوم — تابع `pintos_init()` (خطوط ۱۱۳ تا ۱۱۶):**

**کد فعلی (Before):**
```c
#ifdef USERPROG
  exception_init ();
  syscall_init ();
#endif
```

**کد جدید (After):**
```c
#ifdef USERPROG
  exception_init ();
  syscall_init ();
#endif
#ifdef VM
  frame_init ();
#endif
```

#### فایل: `src/threads/thread.h`
- **محل اول — بخش `#include`ها (خطوط ۴ تا ۱۰):**

**کد فعلی (Before):**
```c
#include <debug.h>
#include <list.h>
#include <stdint.h>
#include "threads/synch.h"
```

**کد جدید (After):**
```c
#include <debug.h>
#include <list.h>
#include <stdint.h>
#include "threads/synch.h"
#ifdef VM
#include <hash.h>
#endif
```

- **محل دوم — داخل `struct thread` (خطوط ۱۴۳ تا ۱۴۹):**

**کد فعلی (Before):**
```c
    int next_fd;                        /**< Next fd number to assign (starts at 2). */
    struct file *exec_file;             /**< Open executable file of this process. */
#endif

    /* Owned by thread.c. */
    unsigned magic;                     /**< Detects stack overflow. */
```

**کد جدید (After):**
```c
    int next_fd;                        /**< Next fd number to assign (starts at 2). */
    struct file *exec_file;             /**< Open executable file of this process. */
#endif

#ifdef VM
    /* Owned by vm/page.c. */
    struct hash spt;                    /**< Supplemental page table. */
#endif

    /* Owned by thread.c. */
    unsigned magic;                     /**< Detects stack overflow. */
```

**چرا `spt_init()` را داخل `init_thread()` صدا نمی‌زنیم؟**
در [src/threads/init.c](file:///home/yasamin/pintos/src/threads/init.c#L90-L99)، `thread_init()` (که برای نخ اولیه `init_thread()` را صدا می‌زند) **پیش از** `malloc_init()` اجرا می‌شود. از آن‌جا که `hash_init()` برای تخصیص سطل‌ها `malloc()` را فراخوانی می‌کند، صدا زدن `spt_init()` در `init_thread()` باعث Kernel Panic در زمان بوت می‌شود. بنابراین `spt_init()` باید در `load()` (پس از `pagedir_create()`) اجرا شود.

---

### گام ۵: بازنویسی `process.c` برای Lazy Loading و پاکسازی SPT

#### فایل: `src/userprog/process.c`

- **محل ۱ — بخش `#include`ها (خطوط ۱۸ تا ۲۲):**

**کد فعلی (Before):**
```c
#include "threads/malloc.h"
#include "threads/palloc.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
```

**کد جدید (After):**
```c
#include "threads/malloc.h"
#include "threads/palloc.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#ifdef VM
#include "vm/frame.h"
#include "vm/page.h"
#endif
```

- **محل ۲ — تابع `process_exit()` (خطوط ۲۱۲ تا ۲۲۰):**

**کد فعلی (Before):**
```c
  /* Release filesys_lock if held by current thread to prevent deadlocks. */
  if (lock_held_by_current_thread (&filesys_lock))
    lock_release (&filesys_lock);

  /* Close all open file descriptors and the executable file. */
  lock_acquire (&filesys_lock);
```

**کد جدید (After):**
```c
  /* Release filesys_lock if held by current thread to prevent deadlocks. */
  if (lock_held_by_current_thread (&filesys_lock))
    lock_release (&filesys_lock);

#ifdef VM
  /* Destroy SPT before closing exec_file and destroying pagedir. */
  spt_destroy (&cur->spt);
#endif

  /* Close all open file descriptors and the executable file. */
  lock_acquire (&filesys_lock);
```

**چرا این ترتیب در `process_exit()` مهم است؟**
در این نقطه هم `cur->pagedir` هنوز معتبر است (خط ۲۶۲ آن را آزاد می‌کند)، و هم `cur->exec_file` هنوز بسته نشده است (خط ۲۲۷ آن را می‌بندد). بنابراین `spt_destroy()` می‌تواند به‌درستی `pagedir_clear_page()` و `frame_free()` را اجرا کند و سپس `pagedir_destroy()` تنها جداول صفحات (`pt` و `pd`) را آزاد نماید.

- **محل ۳ — تابع `load()` (خطوط ۳۶۶ تا ۳۷۱):**

**کد فعلی (Before):**
```c
  /* Allocate and activate page directory. */
  t->pagedir = pagedir_create ();
  if (t->pagedir == NULL) 
    return false;
  process_activate ();
```

**کد جدید (After):**
```c
  /* Allocate and activate page directory. */
  t->pagedir = pagedir_create ();
  if (t->pagedir == NULL) 
    return false;
#ifdef VM
  if (!spt_init (&t->spt))
    return false;
#endif
  process_activate ();
```

*(نکته: اگر `spt_init()` شکست بخورد و `false` برگرداند، `start_process()` وارد `thread_exit()` -> `process_exit()` می‌شود و `t->pagedir` را آزاد می‌کند و `spt_destroy()` هم به‌خاطر `buckets == NULL` بی‌خطر رد می‌شود.)*

- **محل ۴ — تابع `load_segment()` (خطوط ۵۴۰ تا ۵۸۳):**

**کد فعلی (Before):**
```c
static bool
load_segment (struct file *file, off_t ofs, uint8_t *upage,
              uint32_t read_bytes, uint32_t zero_bytes, bool writable) 
{
  ASSERT ((read_bytes + zero_bytes) % PGSIZE == 0);
  ASSERT (pg_ofs (upage) == 0);
  ASSERT (ofs % PGSIZE == 0);

  file_seek (file, ofs);
  while (read_bytes > 0 || zero_bytes > 0) 
    {
      /* Calculate how to fill this page.
         We will read PAGE_READ_BYTES bytes from FILE
         and zero the final PAGE_ZERO_BYTES bytes. */
      size_t page_read_bytes = read_bytes < PGSIZE ? read_bytes : PGSIZE;
      size_t page_zero_bytes = PGSIZE - page_read_bytes;

      /* Get a page of memory. */
      uint8_t *kpage = palloc_get_page (PAL_USER);
      if (kpage == NULL)
        return false;

      /* Load this page. */
      if (file_read (file, kpage, page_read_bytes) != (int) page_read_bytes)
        {
          palloc_free_page (kpage);
          return false; 
        }
      memset (kpage + page_read_bytes, 0, page_zero_bytes);

      /* Add the page to the process's address space. */
      if (!install_page (upage, kpage, writable)) 
        {
          palloc_free_page (kpage);
          return false; 
        }

      /* Advance. */
      read_bytes -= page_read_bytes;
      zero_bytes -= page_zero_bytes;
      upage += PGSIZE;
    }
  return true;
}
```

**کد جدید (After):**
```c
static bool
load_segment (struct file *file, off_t ofs, uint8_t *upage,
              uint32_t read_bytes, uint32_t zero_bytes, bool writable) 
{
  ASSERT ((read_bytes + zero_bytes) % PGSIZE == 0);
  ASSERT (pg_ofs (upage) == 0);
  ASSERT (ofs % PGSIZE == 0);

#ifndef VM
  file_seek (file, ofs);
#endif
  while (read_bytes > 0 || zero_bytes > 0) 
    {
      /* Calculate how to fill this page.
         We will read PAGE_READ_BYTES bytes from FILE
         and zero the final PAGE_ZERO_BYTES bytes. */
      size_t page_read_bytes = read_bytes < PGSIZE ? read_bytes : PGSIZE;
      size_t page_zero_bytes = PGSIZE - page_read_bytes;

#ifdef VM
      if (!spt_insert_file (&thread_current ()->spt, upage, file, ofs,
                            page_read_bytes, page_zero_bytes, writable))
        return false;
      ofs += page_read_bytes;
#else
      /* Get a page of memory. */
      uint8_t *kpage = palloc_get_page (PAL_USER);
      if (kpage == NULL)
        return false;

      /* Load this page. */
      if (file_read (file, kpage, page_read_bytes) != (int) page_read_bytes)
        {
          palloc_free_page (kpage);
          return false; 
        }
      memset (kpage + page_read_bytes, 0, page_zero_bytes);

      /* Add the page to the process's address space. */
      if (!install_page (upage, kpage, writable)) 
        {
          palloc_free_page (kpage);
          return false; 
        }
#endif

      /* Advance. */
      read_bytes -= page_read_bytes;
      zero_bytes -= page_zero_bytes;
      upage += PGSIZE;
    }
  return true;
}
```

**نکته مهم:** در هر تکرار حلقه، `ofs += page_read_bytes;` باید اضافه شود تا صفحه بعدی سگمنت دقیقاً از ادامه فایل خوانده شود. همچنین برای صفحاتی که `page_read_bytes == 0` است (مثل صفحات `.bss`)، `spt_insert_file()` به‌طور خودکار نوع آن‌ها را `PAGE_ZERO` ثبت می‌کند.

- **محل ۵ — تابع `setup_stack()` (خطوط ۵۸۸ تا ۶۴۳):**

**کد فعلی (Before — خطوط ۵۸۸ تا ۶۰۰ و ۶۳۹ تا ۶۴۳):**
```c
static bool
setup_stack (void **esp, int argc, char **argv) 
{
  uint8_t *kpage;
  bool success = false;

  kpage = palloc_get_page (PAL_USER | PAL_ZERO);
  if (kpage != NULL) 
    {
      success = install_page (((uint8_t *) PHYS_BASE) - PGSIZE, kpage, true);
      if (success)
        {
          *esp = PHYS_BASE;
          ...
        }
      else
        palloc_free_page (kpage);
    }
  return success;
}
```

**کد جدید (After):**
```c
static bool
setup_stack (void **esp, int argc, char **argv) 
{
  uint8_t *kpage;
  bool success = false;
  void *upage = ((uint8_t *) PHYS_BASE) - PGSIZE;

#ifdef VM
  kpage = frame_alloc (PAL_USER | PAL_ZERO, upage);
#else
  kpage = palloc_get_page (PAL_USER | PAL_ZERO);
#endif
  if (kpage != NULL) 
    {
      success = install_page (upage, kpage, true);
#ifdef VM
      if (success && !spt_install_frame (&thread_current ()->spt, upage,
                                         kpage, true))
        {
          pagedir_clear_page (thread_current ()->pagedir, upage);
          success = false;
        }
#endif
      if (success)
        {
          *esp = PHYS_BASE;
          uintptr_t arg_addrs[128];
          int i;

          /* Push argument strings in reverse order. */
          for (i = argc - 1; i >= 0; i--)
            {
              size_t len = strlen (argv[i]) + 1;
              *esp = (char *) *esp - len;
              memcpy (*esp, argv[i], len);
              arg_addrs[i] = (uintptr_t) *esp;
            }

          /* Word-align to multiple of 4 bytes. */
          *esp = (void *) ((uintptr_t) *esp & ~3);

          /* Null pointer sentinel argv[argc] = NULL. */
          *esp = (char **) *esp - 1;
          *(char **) *esp = NULL;

          /* Push addresses of arguments in reverse order. */
          for (i = argc - 1; i >= 0; i--)
            {
              *esp = (char **) *esp - 1;
              *(char **) *esp = (char *) arg_addrs[i];
            }

          /* Push argv (pointer to argv[0]). */
          char **argv_user = (char **) *esp;
          *esp = (char ***) *esp - 1;
          *(char ***) *esp = argv_user;

          /* Push argc. */
          *esp = (int *) *esp - 1;
          *(int *) *esp = argc;

          /* Push fake return address (NULL). */
          *esp = (void **) *esp - 1;
          *(void **) *esp = NULL;
        }
      else
#ifdef VM
        frame_free (kpage);
#else
        palloc_free_page (kpage);
#endif
    }
  return success;
}
```

**چرا `setup_stack()` همچنان صفحه اول پشته را Eager تخصیص می‌دهد و در SPT ثبت می‌کند؟**
1. چون بلافاصله در خطوط بعدی `argc` و `argv` را روی پشته می‌نویسد، این صفحه باید فوراً در `pagedir` نگاشت شود.
2. گرفتن فریم از `frame_alloc()` و ثبت آن با `spt_install_frame()` تضمین می‌کند که این فریم نیز در `frame_table` و `spt` حضور دارد؛ در نتیجه در فاز ۱ هنگام خروج پردازه به‌درستی با `frame_free()` آزاد می‌شود، و در فازهای ۳ و ۴ قابلیت ردیابی و بررسی تداخل (`mmap-over-stk`) را خواهد داشت.

---

### گام ۶: مدیریت Page Fault در `src/userprog/exception.c`

#### فایل: `src/userprog/exception.c`

- **محل ۱ — بخش `#include`ها (خطوط ۴ تا ۸):**

**کد فعلی (Before):**
```c
#include "userprog/gdt.h"
#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
```

**کد جدید (After):**
```c
#include "userprog/gdt.h"
#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#ifdef VM
#include "vm/page.h"
#endif
```

- **محل ۲ — تابع `page_fault()` (خطوط ۱۴۷ تا ۱۵۷):**

**کد فعلی (Before):**
```c
  /* Determine cause. */
  not_present = (f->error_code & PF_P) == 0;
  write = (f->error_code & PF_W) != 0;
  user = (f->error_code & PF_U) != 0;

  if (user || is_user_vaddr (fault_addr))
    {
      thread_current ()->exit_status = -1;
      thread_exit ();
    }
```

**کد جدید (After):**
```c
  /* Determine cause. */
  not_present = (f->error_code & PF_P) == 0;
  write = (f->error_code & PF_W) != 0;
  user = (f->error_code & PF_U) != 0;

#ifdef VM
  if (not_present && fault_addr != NULL && is_user_vaddr (fault_addr))
    {
      struct thread *cur = thread_current ();
      if (cur->pagedir != NULL
          && spt_load_page (&cur->spt, pg_round_down (fault_addr)))
        return;
    }
#endif

  if (user || is_user_vaddr (fault_addr))
    {
      thread_current ()->exit_status = -1;
      thread_exit ();
    }
```

**تحلیل تمام حالت‌ها:**
- اگر صفحه در `pagedir` غایب باشد (`not_present == true`) و آدرس کاربر معتبری باشد که در `spt` ثبت شده است، `spt_load_page()` آن را بارگذاری می‌کند و با `return;` دستور کاربر از نو اجرا می‌شود.
- اگر کاربر یا کرنل (مثلاً در `read()` روی `test_main` در تست `pt-write-code2`) به صفحه فقط-خواندنی بنویسد، `not_present` برابر `false` است (یا پس از بارگذاریِ فقط-خواندنی، در تلاش دوم `not_present == false` می‌شود)؛ بنابراین شرط `#ifdef VM` رد شده و پردازه با `exit_status = -1` خاتمه می‌یابد (و `process_exit()` قفل `filesys_lock` را در صورت نیاز آزاد می‌کند).
- اگر آدرس اصلاً در SPT نباشد (مثل `esp - 4096` در تست `pt-grow-bad`)، `spt_load_page()` مقدار `false` برمی‌گرداند و پردازه با `-1` متوقف می‌شود.
- اگر خطا در فضای کرنل و روی آدرس کرنل (`!user && !is_user_vaddr(fault_addr)`) رخ دهد، به `kill(f)` می‌رسد و کرنل Panic می‌کند تا باگ کرنل پنهان نماند.

---

### گام ۷: سازگار کردن اعتبارسنجی آدرس‌ها در `src/userprog/syscall.c` برای تست‌های رگرسیون پروژه ۲

در کد فعلی `src/userprog/syscall.c`، توابع `validate_user_addr()` و `validate_user_range()` فقط `pagedir_get_page()` را چک می‌کنند. اما با فعال‌شدن Lazy Loading، ممکن است برنامه کاربر یک بافر `.bss` یا رشته `.rodata` را پیش از آن‌که مستقیماً به آن دست بزند به یک System Call (مثل `read()` در تست رگرسیون `read-boundary`) بفرستد. در این حالت `pagedir_get_page()` مقدار `NULL` برمی‌گرداند و بدون مراجعه به SPT، تست `read-boundary` با `-1` شکست می‌خورد!

#### فایل: `src/userprog/syscall.c`

- **محل ۱ — بخش `#include`ها (خطوط ۱۱ تا ۱۴):**

**کد فعلی (Before):**
```c
#include "threads/vaddr.h"
#include "userprog/pagedir.h"
#include "userprog/process.h"
```

**کد جدید (After):**
```c
#include "threads/vaddr.h"
#include "userprog/pagedir.h"
#include "userprog/process.h"
#ifdef VM
#include "vm/page.h"
#endif
```

- **محل ۲ — توابع `validate_user_addr()` و `validate_user_range()` (خطوط ۵۸ تا ۹۶):**

**کد فعلی (Before):**
```c
static void
validate_user_addr (const void *uaddr)
{
  if (uaddr == NULL || !is_user_vaddr (uaddr))
    terminate_invalid_process ();
  if (pagedir_get_page (thread_current ()->pagedir, uaddr) == NULL)
    terminate_invalid_process ();
}

static void
validate_user_range (const void *uaddr, size_t size)
{
  if (uaddr == NULL)
    terminate_invalid_process ();

  if (size == 0)
    {
      if (!is_user_vaddr (uaddr))
        terminate_invalid_process ();
      return;
    }

  const uint8_t *start = (const uint8_t *) uaddr;
  const uint8_t *end = start + size - 1;

  if (end < start)
    terminate_invalid_process ();

  if (!is_user_vaddr (start) || !is_user_vaddr (end))
    terminate_invalid_process ();

  const uint8_t *page = (const uint8_t *) pg_round_down (start);
  while (page <= end)
    {
      if (pagedir_get_page (thread_current ()->pagedir, page) == NULL)
        terminate_invalid_process ();
      page += PGSIZE;
    }
}
```

**کد جدید (After):**
```c
static void
ensure_user_page (const void *uaddr)
{
  struct thread *cur = thread_current ();
  if (pagedir_get_page (cur->pagedir, uaddr) != NULL)
    return;
#ifdef VM
  if (spt_load_page (&cur->spt, pg_round_down (uaddr)))
    return;
#endif
  terminate_invalid_process ();
}

static void
validate_user_addr (const void *uaddr)
{
  if (uaddr == NULL || !is_user_vaddr (uaddr))
    terminate_invalid_process ();
  ensure_user_page (uaddr);
}

static void
validate_user_range (const void *uaddr, size_t size)
{
  if (uaddr == NULL)
    terminate_invalid_process ();

  if (size == 0)
    {
      if (!is_user_vaddr (uaddr))
        terminate_invalid_process ();
      return;
    }

  const uint8_t *start = (const uint8_t *) uaddr;
  const uint8_t *end = start + size - 1;

  if (end < start)
    terminate_invalid_process ();

  if (!is_user_vaddr (start) || !is_user_vaddr (end))
    terminate_invalid_process ();

  const uint8_t *page = (const uint8_t *) pg_round_down (start);
  while (page <= end)
    {
      ensure_user_page (page);
      page += PGSIZE;
    }
}
```

*(در فاز ۲، پشتیبانی از Stack Growth نیز دقیقاً به همین الگوی اعتبارسنجی در `syscall.c` اضافه خواهد شد.)*

---

## ۴. تله‌های رایج و نکات خطایابی (Common Pitfalls & Debugging Tips)

1. **خطای Double-Free در `pagedir_destroy()` هنگام خروج پردازه (`PANIC` در `bitmap_all`):**
   - **علت:** اگر در `spt_entry_destructor()` فریم فیزیکی را با `frame_free()` آزاد کنید، اما قبل از آن `pagedir_clear_page(cur->pagedir, spte->upage)` را صدا نزنید، تابع `pagedir_destroy()` در `process_exit()` دوباره برای تمام PTEهای حاضر `palloc_free_page()` را اجرا می‌کند و کرنل Panic می‌دهد.
   - **راه‌حل:** همیشه پیش از `frame_free(spte->kpage)` حتماً `pagedir_clear_page()` را اجرا کنید و مطمئن شوید `spt_destroy()` **پیش از** `pagedir_destroy()` صدا زده می‌شود.

2. **فراموش‌کردن ثبت صفحه اولیه پشته در `frame_table` و `spt` داخل `setup_stack()`:**
   - **علت:** اگر در `setup_stack()` هنوز مستقیماً `palloc_get_page()` صدا بزنید یا فریم را در `spt` وارد نکنید، آن فریم هیچ‌وقت در `frame_table` ردیابی نمی‌شود و در فازهای بعدی روی پشته `mmap` انجام می‌شود یا جایگزینی صفحات با خطا مواجه می‌گردد.
   - **راه‌حل:** از `frame_alloc(PAL_USER | PAL_ZERO, upage)` و `spt_install_frame()` استفاده کنید.

3. **فراخوانی `spt_init()` در `init_thread()` پیش از `malloc_init()`:**
   - **علت:** `thread_init()` در `pintos_init()` پیش از `malloc_init()` اجرا می‌شود. اگر `hash_init()` داخل `init_thread()` باشد، سیستم در همان لحظه بوت کرش می‌کند.
   - **راه‌حل:** `spt_init(&t->spt)` را داخل `load()` و پس از `pagedir_create()` اجرا کنید.

4. **تداخل `filesys_lock` در `spt_load_page()` و `load_segment()`:**
   - **علت:** اگر `spt_load_page()` هنگام اجرای یک System Call (در حالی که `filesys_lock` قبلاً گرفته شده بود) صدا زده شود و بدون بررسی دوباره `lock_acquire(&filesys_lock)` بزند، کرنل دچار Self-Deadlock می‌شود.
   - **راه‌حل:** هم `ensure_user_page()` را در `syscall.c` **پیش از** گرفتن `filesys_lock` اجرا کنید، و هم در `spt_load_page()` با `lock_held_by_current_thread(&filesys_lock)` از قفل‌گیری تکراری جلوگیری کنید.

---

## ۵. دستورات کامپایل و تست این فاز (Build & Verification Commands)

تمام دستورات زیر را در مسیر `src/vm/` و `src/vm/build/` اجرا کنید:

### ۱. کامپایل پروژه در شاخه `src/vm`
```bash
cd /home/yasamin/pintos/src/vm
make clean
make
```
اطمینان حاصل کنید هیچ خطای کامپایل یا لینک (`undefined reference to frame_alloc` و ...) وجود ندارد.

### ۲. اجرای تست‌های جدید فاز ۱ در `src/vm/build`
```bash
cd /home/yasamin/pintos/src/vm/build
make tests/vm/pt-grow-bad.result
make tests/vm/pt-write-code.result
make tests/vm/pt-write-code2.result
```

> [!NOTE]
> **نکته مهم درباره تست `page-linear` در پایان فاز ۱:**
> تست `page-linear` یک آرایه ۲ مگابایتی (۵۱۲ صفحه) در `.bss` دارد، در حالی که حافظه پیش‌فرض QEMU در پینتوس ۴ مگابایت است (حدود ۳۸۴ صفحه در `user_pool`). در فاز ۱ بدون داشتن Swap/Eviction (که موضوع فاز ۳ است)، `load()` برای `page-linear` دیگر فوراً شکست نمی‌خورد و برنامه شروع به اجرا و Lazy Loading می‌کند تا زمانی که کل ۳۸۴ فریم فیزیکی پر شود. برای تأیید کامل صحت Lazy Loading و رفتار `PAGE_ZERO` روی کل ۲ مگابایت پیش از رسیدن به فاز ۳، می‌توانید موقتاً حافظه QEMU را ۸ مگابایت تنظیم کنید:
> ```bash
> make tests/vm/page-linear.result PINTOSOPTS="-m 8"
> ```
> (پس از پیاده‌سازی Swap و Clock Eviction در فاز ۳، همین تست با حافظه پیش‌فرض ۴ مگابایت نیز `PASS` خواهد شد.)

### ۳. اجرای تمام تست‌های رگرسیون پروژه ۲ و فایل‌سیستم پایه
برای اطمینان از این‌که هیچ‌یک از قابلیت‌های پروژه ۲ با تغییرات Lazy Loading خراب نشده است:
```bash
cd /home/yasamin/pintos/src/vm/build
for t in $(grep -o 'tests/userprog/[a-z0-9-]*' ../../tests/userprog/Make.tests | sort -u); do
  make ${t}.result
done
cat tests/userprog/*.result
```
و همچنین بررسی وضعیت خلاصه نتایج تست‌های انجام‌شده:
```bash
cat tests/vm/pt-grow-bad.result tests/vm/pt-write-code.result tests/vm/pt-write-code2.result tests/vm/page-linear.result
```
در صورتی که تستی `FAIL` شد، خروجی کامل آن را در فایل‌های `.output` و `.errors` متناظر در `src/vm/build/tests/...` بررسی کنید.
