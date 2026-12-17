# راهنمای پیاده‌سازی فاز ۴ حافظه مجازی (Virtual Memory): فایل‌های نگاشت‌شده در حافظه (`SYS_MMAP` و `SYS_MUNMAP`)

این راهنما فاز نهایی پروژه ۳ پینتوس است و بر پایه کد فعلی شما در `src/threads/`، `src/userprog/` و `src/vm/` نوشته شده است. در این فاز فراخوان‌های سیستمی `mmap` و `munmap` را پیاده‌سازی می‌کنید، تمام موارد مرزی آدرس‌دهی و هم‌پوشانی را بررسی می‌کنید، نوشتن برگشتی (Write-back) صفحات تغییریافته (`Dirty`) را در زمان `munmap`، تخلیه فریم (Eviction) و خروج پردازه (`process_exit`) انجام می‌دهید و ساختار قفل‌ها را به‌گونه‌ای تنظیم می‌کنید که هیچ بن‌بستی بین `frame_lock` و `filesys_lock` رخ ندهد.

---

## ۱. اهداف فاز و مفاهیم سیستم‌عامل (Phase Goals & OS Concepts)

### مفهوم Memory-Mapped Files (`mmap`)
نگاشت حافظه‌ای فایل (`mmap(int fd, void *addr)`) به پردازه کاربر اجازه می‌دهد محتوای یک فایل باز (`fd`) را مستقیماً به بخشی از فضای آدرس مجازی خود متصل کند؛ به‌طوری که با خواندن و نوشتن معمولی در حافظه (بدون فراخوانی‌های مکرر `read` و `write`)، به فایل دسترسی داشته باشد.

ویژگی‌های کلیدی در پینتوس:
1. **بارگذاری تنبل (Lazy Loading):** فراخوانی `SYS_MMAP` نباید بلافاصله فریم تخصیص دهد یا فایل را بخواند؛ بلکه فقط ورودی‌های `PAGE_MMAP` را در SPT ثبت می‌کند و بارگذاری صفحه در اولین Page Fault انجام می‌شود.
2. **استقلال از توصیف‌گر فایل اصلی (`file_reopen`):** در تست‌هایی مثل `mmap-close` و `mmap-remove`، برنامه کاربر بلافاصله پس از `mmap()` توصیف‌گر `fd` را با `close(fd)` می‌بندد یا حتی فایل را `remove()` می‌کند. با فراخوانی `file_reopen()` یک ساختار `struct file *` مستقل برای نگاشت ایجاد می‌شود تا تا زمان `munmap()` یا `process_exit()` معتبر بماند.
3. **پرکردن انتهای صفحه آخر با صفر:** اگر طول فایل مضرب دقیقی از `PGSIZE` (۴۰۹۶ بایت) نباشد، بایت‌های باقی‌مانده در صفحه آخر هنگام بارگذاری صفر می‌شوند (`zero_bytes = PGSIZE - read_bytes`)؛ اما هنگام نوشتن برگشتی روی دیسک (`file_write_at`) **فقط** `read_bytes` بایت نوشته می‌شود تا اندازه فایل تغییر نکند.
4. **نوشتن برگشتی فقط برای صفحات `Dirty`:** با استفاده از `pagedir_is_dirty()`، تنها صفحاتی که واقعاً در حافظه تغییر کرده‌اند روی دیسک نوشته می‌شوند (تست `mmap-clean`). همچنین اگر صفحه تغییریافته `PAGE_MMAP` توسط الگوریتم Clock تخلیه (Evict) شود، به‌جای رفتن به `BLOCK_SWAP` مستقیماً به فایل اصلی بازنویسی می‌شود.
5. **عدم وراثت در `exec()`:** نگاشت‌های `mmap` اختصاصی هر پردازه هستند و پردازه‌های فرزند آن‌ها را به ارث نمی‌برند (تست `mmap-inherit`).

### نمودار چرخه حیات صفحات `PAGE_MMAP` و ترتیب قفل‌ها

```text
  User: mapid = mmap(fd, addr)
    |-- Validate: fd >= 2, len > 0, addr != NULL, pg_ofs(addr) == 0,
    |             no overlap with SPT or [PHYS_BASE - STACK_MAX_SIZE, PHYS_BASE)
    |-- file_reopen(fd) under filesys_lock
    |-- Insert PAGE_MMAP entries into cur->spt (lazy, is_loaded = false)
    |-- Append struct mmap_entry to cur->mmap_list
    v
  User accesses addr + ofs -> #PF -> spt_load_page_ex() -> file_read_at()
    |
    +--- Eviction (frame_evict_locked under frame_lock):
    |      dirty? -> acquire filesys_lock -> file_write_at(read_bytes) -> release
    |      clean? -> discard (keep type = PAGE_MMAP, is_loaded = false)
    |
    +--- munmap(mapid) or process_exit():
           for each page:
             pin under frame_lock -> if dirty: file_write_at() under filesys_lock
             -> pagedir_clear_page + frame_free -> remove from SPT
           close reopened file under filesys_lock & free mmap_entry

  Global Lock Order (Strict DAG - NO AB-BA Deadlock):
     frame_lock  --->  filesys_lock  --->  ide_lock (c->lock)
```

---

## ۲. نقشه فایل‌ها و ساختارهای داده (Files & Data Structures Overview)

در فاز ۴ فایل جدیدی ایجاد نمی‌شود؛ تغییرات روی فایل‌های زیر اعمال می‌گردد:

| مسیر فایل | تغییرات و نقش آن‌ها در فاز ۴ |
|---|---|
| `src/threads/thread.h` و `src/threads/thread.c` | تعریف `struct mmap_entry`؛ افزودن `struct list mmap_list` و `int next_mapid` به `struct thread` و مقداردهی اولیه آن‌ها در `init_thread()`. |
| `src/vm/page.h` و `src/vm/page.c` | افزودن `PAGE_MMAP` به `enum page_type`؛ افزودن `spt_insert_mmap()` و `spt_remove_page()`؛ پشتیبانی از `PAGE_MMAP` در `spt_load_page_ex()`. |
| `src/vm/frame.c` | به‌روزرسانی `frame_evict_locked()` برای نوشتن برگشتی صفحات `Dirty` از نوع `PAGE_MMAP` با `file_write_at()` و دور ریختن صفحات تمیز `PAGE_MMAP`. |
| `src/userprog/process.c` | (۱) فراخوانی `syscall_munmap_all()` در `process_exit()` پیش از `spt_destroy()`؛ (۲) آزادسازی `filesys_lock` پیش از `setup_stack()` در `load()` برای حفظ ترتیب قفل `frame_lock -> filesys_lock`. |
| `src/userprog/syscall.h` و `src/userprog/syscall.c` | اعلان `syscall_munmap_all()`؛ پیاده‌سازی `SYS_MMAP` و `SYS_MUNMAP` همراه با بررسی کامل تمام حالات خطا و نوشتن برگشتی صفحات `Dirty`. |

---

## ۳. راهنمای گام‌به‌گام تغییرات کد (Step-by-Step Exact Code Modifications)

### گام ۱: ردیابی نگاشت‌ها در `src/threads/thread.h` و `src/threads/thread.c`

#### فایل: `src/threads/thread.h`

- **محل ۱ — تعریف `struct mmap_entry` (بلافاصله پس از خط ۱۹ در فایل فعلی شما):**

**کد فعلی (Before — خطوط ۱۲ تا ۲۰ در [src/threads/thread.h](file:///home/yasamin/pintos/src/threads/thread.h#L12-L20)):**
```c
#ifdef USERPROG
struct fd_entry
  {
    int fd;
    struct file *file;
    struct list_elem elem;
  };
#endif
```

**کد جدید (After):**
```c
#ifdef USERPROG
struct fd_entry
  {
    int fd;
    struct file *file;
    struct list_elem elem;
  };
#endif

#ifdef VM
/** Tracks a memory-mapped file region owned by a user process. */
struct mmap_entry
  {
    int mapid;                  /**< Mapping identifier returned by SYS_MMAP. */
    struct file *file;          /**< Reopened file handle for this mapping. */
    void *addr;                 /**< Page-aligned start user virtual address. */
    size_t page_cnt;            /**< Number of mapped pages. */
    struct list_elem elem;      /**< Element in thread->mmap_list. */
  };
#endif
```

- **محل ۲ — فیلدهای `mmap_list` و `next_mapid` در `struct thread` (خطوط ۱۴۷ تا ۱۵۴ در فایل فعلی شما):**

**کد فعلی (Before — خطوط ۱۴۷ تا ۱۵۴ در [src/threads/thread.h](file:///home/yasamin/pintos/src/threads/thread.h#L147-L154)):**
```c
#ifdef VM
    struct hash spt;
    void *user_esp;
#endif

    /* Owned by thread.c. */
    unsigned magic;                     /**< Detects stack overflow. */
```

**کد جدید (After):**
```c
#ifdef VM
    struct hash spt;                    /**< Supplemental page table. */
    void *user_esp;                     /**< Saved user stack pointer on syscall. */
    struct list mmap_list;              /**< List of active struct mmap_entry. */
    int next_mapid;                     /**< Next mapping ID to assign. */
#endif

    /* Owned by thread.c. */
    unsigned magic;                     /**< Detects stack overflow. */
```

#### فایل: `src/threads/thread.c` — تابع `init_thread()` (خطوط ۶۷۷ تا ۶۹۰ در فایل فعلی شما)

**کد فعلی (Before — خطوط ۶۷۷ تا ۶۹۰ در [src/threads/thread.c](file:///home/yasamin/pintos/src/threads/thread.c#L677-L690)):**
```c
#ifdef USERPROG
  t->pagedir = NULL;
  list_init (&t->children);
  t->cp = NULL;
  t->exit_status = -1;
  list_init (&t->fd_list);
  t->next_fd = 2;
  t->exec_file = NULL;
#endif

  old_level = intr_disable ();
  list_push_back (&all_list, &t->allelem);
  intr_set_level (old_level);
```

**کد جدید (After):**
```c
#ifdef USERPROG
  t->pagedir = NULL;
  list_init (&t->children);
  t->cp = NULL;
  t->exit_status = -1;
  list_init (&t->fd_list);
  t->next_fd = 2;
  t->exec_file = NULL;
#endif

#ifdef VM
  list_init (&t->mmap_list);
  t->next_mapid = 0;
#endif

  old_level = intr_disable ();
  list_push_back (&all_list, &t->allelem);
  intr_set_level (old_level);
```

---

### گام ۲: افزودن `PAGE_MMAP` به `src/vm/page.h` و `src/vm/page.c`

*(توجه: در کد فعلی شما، [src/vm/page.h](file:///home/yasamin/pintos/src/vm/page.h#L1-L4) و [src/vm/page.c](file:///home/yasamin/pintos/src/vm/page.c#L1-L46) هنوز فقط بخش‌های فاز ۲ را دارند و باید با کدهای فاز ۱ و ۳ تکمیل شوند. تغییرات زیر بر پایه ساختار `page.h` و `page.c` از فازهای ۱ تا ۳ نوشته شده است.)*

#### فایل: `src/vm/page.h`

1. مقدار `PAGE_MMAP` را به `enum page_type` اضافه کنید:
```c
enum page_type
  {
    PAGE_ZERO,    /**< All-zero page (BSS, stack, or zero-filled segment). */
    PAGE_FILE,    /**< Page backed by an executable file. */
    PAGE_SWAP,    /**< Page swapped out to disk. */
    PAGE_MMAP     /**< Page backed by a memory-mapped file. */
  };
```

2. اعلان دو تابع زیر را اضافه کنید:
```c
bool spt_insert_mmap (struct hash *spt, void *upage, struct file *file,
                      off_t ofs, uint32_t read_bytes, uint32_t zero_bytes);
void spt_remove_page (struct hash *spt, void *upage);
```

#### فایل: `src/vm/page.c`

1. تابع `spt_insert_mmap()` را برای ثبت صفحات قابل‌نوشتنِ فایل نگاشت‌شده اضافه کنید:
```c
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
```

2. در `spt_load_page_ex()` (بخش `switch (spte->type)` از فاز ۳)، شاخه `case PAGE_MMAP:` را دقیقاً کنار `case PAGE_FILE:` قرار دهید تا منطق بارگذاری آن‌ها مشترک باشد:
```c
    case PAGE_FILE:
    case PAGE_MMAP:
      kpage = frame_alloc (PAL_USER, spte->upage, spte);
      if (kpage == NULL)
        return false;
      ...
```

---

### گام ۳: نوشتن برگشتی صفحات `PAGE_MMAP` در Eviction (`src/vm/frame.c`)

#### فایل: `src/vm/frame.c` — تابع `frame_evict_locked()` (از فاز ۳)

ابتدا `#include "filesys/file.h"` و `#include "userprog/syscall.h"` را به ابتدای `src/vm/frame.c` اضافه کنید، سپس بخش تصمیم‌گیری تخلیه در `frame_evict_locked()` را به‌شکل زیر به‌روزرسانی کنید:

**کد قبلی (After Phase 3):**
```c
  if (spte->type == PAGE_FILE && (!spte->writable || !dirty))
    {
      spte->is_loaded = false;
      spte->kpage = NULL;
    }
  else
    {
      size_t slot = swap_out (kpage);
      spte->type = PAGE_SWAP;
      spte->swap_slot = slot;
      spte->is_loaded = false;
      spte->kpage = NULL;
    }
```

**کد جدید (After):**
```c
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
      spte->is_loaded = false;
      spte->kpage = NULL;
    }
  else
    {
      size_t slot = swap_out (kpage);
      spte->type = PAGE_SWAP;
      spte->swap_slot = slot;
      spte->is_loaded = false;
      spte->kpage = NULL;
    }
```

**چرا این بخش هیچ بن‌بستی با `filesys_lock` ایجاد نمی‌کند؟**
در بخش بعدی (`process.c`) اطمینان حاصل می‌کنیم که `load()` نیز `filesys_lock` را پیش از `setup_stack()` آزاد کند. با این تغییر، در **هیچ نقطه‌ای از کل هسته** کسی `filesys_lock` را نگه نمی‌دارد تا منتظر `frame_lock` بماند؛ در نتیجه سلسله‌مراتب سراسری `frame_lock -> filesys_lock` کاملاً یک‌طرفه (بدون دور) است. همچنین چون `frame_evict_locked()` در طول `file_write_at()` همچنان `frame_lock` را دارد، `munmap()` یا `process_exit()` نمی‌توانند تا پایان نوشتن روی دیسک، `spte->file` را ببندند.

---

### گام ۴: پاک‌سازی `mmap` در `process_exit()` و اصلاح ترتیب قفل در `load()` (`src/userprog/process.c`)

#### فایل: `src/userprog/process.c`

- **محل ۱ — تابع `process_exit()` (خطوط ۲۱۲ تا ۲۲۰ در فایل فعلی شما):**

**کد فعلی (Before — خطوط ۲۱۲ تا ۲۲۰ در [src/userprog/process.c](file:///home/yasamin/pintos/src/userprog/process.c#L212-L220)):**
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
  /* Unmap all remaining mmap regions (writing back dirty pages) BEFORE
     destroying the SPT and pagedir. */
  syscall_munmap_all ();
  spt_destroy (&cur->spt);
#endif

  /* Close all open file descriptors and the executable file. */
  lock_acquire (&filesys_lock);
```

- **محل ۲ — تابع `load()` (خطوط ۴۵۱ تا ۴۷۵ در فایل فعلی شما):**

**کد فعلی (Before — خطوط ۴۵۱ تا ۴۷۵ در [src/userprog/process.c](file:///home/yasamin/pintos/src/userprog/process.c#L451-L475)):**
```c
    }

  /* Set up stack. */
  if (!setup_stack (esp, argc, argv))
    goto done;

  /* Start address. */
  *eip = (void (*) (void)) ehdr.e_entry;

  success = true;

 done:
  /* We arrive here whether the load is successful or not. */
  if (success)
    {
      file_deny_write (file);
      t->exec_file = file;
    }
  else
    {
      file_close (file);
    }
  lock_release (&filesys_lock);
  return success;
}
```

**کد جدید (After):**
```c
    }

  /* Deny writes and release filesys_lock BEFORE setup_stack() so that
     setup_stack() -> frame_alloc() never acquires frame_lock while holding
     filesys_lock (preserving global lock order: frame_lock -> filesys_lock). */
  file_deny_write (file);
  lock_release (&filesys_lock);

  /* Set up stack. */
  if (!setup_stack (esp, argc, argv))
    {
      lock_acquire (&filesys_lock);
      goto done;
    }

  /* Start address. */
  *eip = (void (*) (void)) ehdr.e_entry;
  t->exec_file = file;
  return true;

 done:
  /* We arrive here on failure with filesys_lock held. */
  if (file != NULL)
    file_close (file);
  lock_release (&filesys_lock);
  return false;
}
```

**چرا این تغییر در `load()` امن است؟**
در [src/filesys/file.c](file:///home/yasamin/pintos/src/filesys/file.c#L46-L54)، تابع `file_close()` به‌طور خودکار `file_allow_write(file)` را صدا می‌زند. بنابراین اگر `file_deny_write(file)` را پیش از آزادکردن `filesys_lock` انجام دهیم، فایل اجرایی در حین `setup_stack()` همچنان در برابر نوشتن محافظت می‌شود و در صورت شکست `setup_stack()` با `file_close(file)` مجوز نوشتن هم بازگردانده می‌شود؛ در عین حال `setup_stack()` بدون نگه‌داشتن `filesys_lock` وارد `frame_alloc()` می‌شود.

---

### گام ۵: پیاده‌سازی `SYS_MMAP`، `SYS_MUNMAP` و `syscall_munmap_all()` (`src/userprog/syscall.h` و `src/userprog/syscall.c`)

#### فایل: `src/userprog/syscall.h` (خطوط ۱ تا ۱۰ در فایل فعلی شما)

**کد فعلی (Before — [src/userprog/syscall.h](file:///home/yasamin/pintos/src/userprog/syscall.h#L1-L10)):**
```c
#ifndef USERPROG_SYSCALL_H
#define USERPROG_SYSCALL_H

#include "threads/synch.h"

extern struct lock filesys_lock;

void syscall_init (void);

#endif /**< userprog/syscall.h */
```

**کد جدید (After):**
```c
#ifndef USERPROG_SYSCALL_H
#define USERPROG_SYSCALL_H

#include "threads/synch.h"

extern struct lock filesys_lock;

void syscall_init (void);
#ifdef VM
void syscall_munmap_all (void);
#endif

#endif /**< userprog/syscall.h */
```

#### فایل: `src/userprog/syscall.c`

- **محل ۱ — بخش `#include`ها و پروتوتایپ‌ها (خطوط ۱۱ تا ۲۳ در فایل فعلی شما):**

در بخش `#ifdef VM` فایل `src/userprog/syscall.c` موارد زیر را اضافه کنید:
```c
#ifdef VM
#include <round.h>
#include "vm/frame.h"
#include "vm/page.h"
#endif
```
و در بخش پروتوتایپ‌های `static`:
```c
#ifdef VM
static int sys_mmap (int fd, void *addr);
static void sys_munmap (int mapid);
static struct mmap_entry *get_mmap_entry (int mapid);
static void do_munmap (struct thread *cur, struct mmap_entry *me);
#endif
```

- **محل ۲ — پیاده‌سازی توابع کمکی `mmap` و `munmap` (انتهای فایل `src/userprog/syscall.c`):**

```c
#ifdef VM
static struct mmap_entry *
get_mmap_entry (int mapid)
{
  struct thread *cur = thread_current ();
  struct list_elem *e;

  for (e = list_begin (&cur->mmap_list); e != list_end (&cur->mmap_list);
       e = list_next (e))
    {
      struct mmap_entry *me = list_entry (e, struct mmap_entry, elem);
      if (me->mapid == mapid)
        return me;
    }
  return NULL;
}

static void
do_munmap (struct thread *cur, struct mmap_entry *me)
{
  size_t i;
  for (i = 0; i < me->page_cnt; i++)
    {
      void *upage = (uint8_t *) me->addr + i * PGSIZE;
      struct spt_entry *spte = spt_find_page (&cur->spt, upage);
      if (spte == NULL)
        continue;

      /* Pin if currently loaded so eviction cannot race with write-back. */
      if (frame_pin_by_spte (spte) && spte->kpage != NULL)
        {
          bool dirty = (cur->pagedir != NULL)
                       && pagedir_is_dirty (cur->pagedir, upage);
          if (dirty)
            {
              lock_acquire (&filesys_lock);
              file_write_at (me->file, spte->kpage,
                             spte->read_bytes, spte->ofs);
              lock_release (&filesys_lock);
            }
          if (cur->pagedir != NULL)
            pagedir_clear_page (cur->pagedir, upage);
          frame_free (spte->kpage);
        }

      spt_remove_page (&cur->spt, upage);
    }

  list_remove (&me->elem);
  lock_acquire (&filesys_lock);
  file_close (me->file);
  lock_release (&filesys_lock);
  free (me);
}

static int
sys_mmap (int fd, void *addr)
{
  /* 1. Validate fd (cannot map stdin/stdout) and address alignment/bounds. */
  if (fd < 2 || addr == NULL || !is_user_vaddr (addr) || pg_ofs (addr) != 0)
    return -1;

  struct fd_entry *fde = get_fd_entry (fd);
  if (fde == NULL)
    return -1;

  lock_acquire (&filesys_lock);
  off_t file_len = file_length (fde->file);
  lock_release (&filesys_lock);

  if (file_len <= 0)
    return -1;

  size_t page_cnt = ((size_t) file_len + PGSIZE - 1) / PGSIZE;
  uintptr_t start = (uintptr_t) addr;
  uintptr_t total_bytes = (uintptr_t) page_cnt * PGSIZE;

  /* Check arithmetic wrap-around, kernel space, and stack region boundary. */
  if (total_bytes / PGSIZE != page_cnt
      || start + total_bytes < start
      || start + total_bytes > (uintptr_t) PHYS_BASE - STACK_MAX_SIZE)
    return -1;

  /* 2. Ensure no page in [addr, addr + page_cnt * PGSIZE) overlaps any
        existing SPT entry (code, data, bss, stack, or another mmap). */
  struct thread *cur = thread_current ();
  size_t i;
  for (i = 0; i < page_cnt; i++)
    {
      void *upage = (uint8_t *) addr + i * PGSIZE;
      if (spt_find_page (&cur->spt, upage) != NULL)
        return -1;
    }

  /* 3. Reopen the file so close(fd) does not invalidate the mapping. */
  lock_acquire (&filesys_lock);
  struct file *reopened = file_reopen (fde->file);
  lock_release (&filesys_lock);
  if (reopened == NULL)
    return -1;

  struct mmap_entry *me = malloc (sizeof *me);
  if (me == NULL)
    {
      lock_acquire (&filesys_lock);
      file_close (reopened);
      lock_release (&filesys_lock);
      return -1;
    }

  /* 4. Lazily register all PAGE_MMAP entries in SPT; roll back on OOM. */
  for (i = 0; i < page_cnt; i++)
    {
      void *upage = (uint8_t *) addr + i * PGSIZE;
      off_t ofs = (off_t) (i * PGSIZE);
      uint32_t read_bytes = ((off_t) file_len - ofs >= PGSIZE)
                            ? PGSIZE : (uint32_t) (file_len - ofs);
      uint32_t zero_bytes = PGSIZE - read_bytes;

      if (!spt_insert_mmap (&cur->spt, upage, reopened, ofs,
                            read_bytes, zero_bytes))
        {
          size_t j;
          for (j = 0; j < i; j++)
            spt_remove_page (&cur->spt, (uint8_t *) addr + j * PGSIZE);
          free (me);
          lock_acquire (&filesys_lock);
          file_close (reopened);
          lock_release (&filesys_lock);
          return -1;
        }
    }

  me->mapid = cur->next_mapid++;
  me->file = reopened;
  me->addr = addr;
  me->page_cnt = page_cnt;
  list_push_back (&cur->mmap_list, &me->elem);

  return me->mapid;
}

static void
sys_munmap (int mapid)
{
  struct thread *cur = thread_current ();
  struct mmap_entry *me = get_mmap_entry (mapid);
  if (me != NULL)
    do_munmap (cur, me);
}

/** Unmaps all active memory mappings of the current process on exit. */
void
syscall_munmap_all (void)
{
  struct thread *cur = thread_current ();
  while (!list_empty (&cur->mmap_list))
    {
      struct mmap_entry *me = list_entry (list_front (&cur->mmap_list),
                                          struct mmap_entry, elem);
      do_munmap (cur, me);
    }
}
#endif
```

- **محل ۳ — افزودن `SYS_MMAP` و `SYS_MUNMAP` به `switch` در `syscall_handler()` (خطوط ۳۵۳ تا ۳۵۶ در فایل فعلی شما):**

**کد فعلی (Before — خطوط ۳۵۲ تا ۳۵۷ در [src/userprog/syscall.c](file:///home/yasamin/pintos/src/userprog/syscall.c#L352-L357)):**
```c
    default:
      terminate_invalid_process ();
      break;
    }
}
```

**کد جدید (After):**
```c
#ifdef VM
    case SYS_MMAP:
      validate_user_range ((const uint8_t *) f->esp + 4,
                           sizeof (int) + sizeof (void *));
      {
        int fd = *((int *) f->esp + 1);
        void *addr = (void *) *((uintptr_t *) f->esp + 2);
        f->eax = sys_mmap (fd, addr);
      }
      break;

    case SYS_MUNMAP:
      validate_user_range ((const uint8_t *) f->esp + 4, sizeof (int));
      {
        int mapid = *((int *) f->esp + 1);
        sys_munmap (mapid);
      }
      break;
#endif

    default:
      terminate_invalid_process ();
      break;
    }
}
```

**نکات کلیدی پیاده‌سازی:**
- **چک کردن بازه `PHYS_BASE - STACK_MAX_SIZE` در `sys_mmap()`:** علاوه بر چک کردن `spt_find_page()` برای صفحات فعلی پشته (`mmap-over-stk`)، محدوده رزرو ۸ مگابایتی پشته را هم ممنوع می‌کنیم تا رشد پشته در آینده با یک ناحیه `mmap` برخورد نکند.
- **نکته `validate_user_range` در `SYS_MMAP`:** توجه کنید در `SYS_MMAP` خودِ اشاره‌گر `addr` روی پشته (آرگومان دوم) خوانده می‌شود که با `validate_user_range((const uint8_t *) f->esp + 4, sizeof(int) + sizeof(void *))` اعتبارسنجی شده است؛ اما خود `addr` نباید در `validate_user_range` بررسی شود، چون `addr` قرار است تازه نگاشت شود و هنوز در SPT وجود ندارد (`addr == NULL` یا `addr == 0x10000000` باید `MAP_FAILED = -1` برگرداند، نه `exit(-1)`!).

---

## ۴. تله‌های رایج و نکات خطایابی (Common Pitfalls & Debugging Tips)

1. **بن‌بست AB-BA بین `frame_lock` و `filesys_lock`:**
   - **علت:** اگر در `load()` هنگام صدا زدن `setup_stack()` هنوز `filesys_lock` در اختیار باشد (`filesys_lock -> frame_lock`) و هم‌زمان در `frame_evict_locked()` هنگام تخلیه یک صفحه `PAGE_MMAP` کثیف `filesys_lock` را بگیرید (`frame_lock -> filesys_lock`)، سیستم در تست‌های چندپردازه‌ای (مثل `mmap-exit` یا `page-merge-mm`) قفل می‌شود!
   - **راه‌حل:** آزادسازی `filesys_lock` در `load()` پیش از `setup_stack()` به‌طوری که ترتیب قفل‌ها همیشه `frame_lock -> filesys_lock` بماند.

2. **استفاده از `validate_user_addr(addr)` روی آرگومان `addr` در `SYS_MMAP`:**
   - **علامت خطا:** تست‌های `mmap-null`، `mmap-misalign` یا `mmap-read` به‌جای برگرداندن `-1` (`MAP_FAILED`) یا انجام نگاشت، بلافاصله با `exit(-1)` کشته می‌شوند!
   - **علت:** `addr` در `mmap(fd, addr)` آدرس هدفی است که هنوز در SPT یا `pagedir` وجود ندارد؛ بنابراین فقط باید خود آرگومان‌های روی پشته (`f->esp + 4`) را اعتبارسنجی کنید و سپس مقدار `addr` را داخل `sys_mmap()` با شروط `NULL`، `is_user_vaddr` و `pg_ofs(addr) == 0` بررسی نمایید.

3. **نوشتن برگشتی تمام `PGSIZE` بایت به‌جای `spte->read_bytes` یا بدون بررسی `pagedir_is_dirty()`:**
   - **علامت خطا:** تست `mmap-clean` با پیام `"munmap wrote back clean page"` شکست می‌خورد یا محتوای انتهایی فایل تغییر می‌کند.
   - **راه‌حل:** هم در `do_munmap()` و هم در `frame_evict_locked()` حتماً `pagedir_is_dirty()` را چک کنید و در `file_write_at()` فقط `spte->read_bytes` بایت بنویسید.

4. **بستن فایل یا `remove` پیش از `munmap()` (`mmap-close` و `mmap-remove`):**
   - **علامت خطا:** پس از `close(fd)` یا `remove()`, خواندن از ناحیه `mmap` باعث Kernel Panic یا خواندن بایت‌های اشتباه می‌شود.
   - **راه‌حل:** استفاده از `file_reopen()` در `sys_mmap()`؛ این کار یک `inode` مرجع‌شماری‌شده جدید باز نگه می‌دارد که حتی پس از `remove()` تا زمان `file_close(me->file)` در `munmap()` / `process_exit()` روی دیسک حفظ می‌شود.

---

## ۵. دستورات کامپایل و تست این فاز (Build & Verification Commands)

### ۱. کامپایل در شاخه `src/vm`
```bash
cd /home/yasamin/pintos/src/vm
make clean
make
```

### ۲. اجرای تست‌های هدف فاز ۴ در `src/vm/build`
```bash
cd /home/yasamin/pintos/src/vm/build
make tests/vm/mmap-read.result \
     tests/vm/mmap-write.result \
     tests/vm/mmap-shuffle.result \
     tests/vm/mmap-twice.result \
     tests/vm/mmap-unmap.result \
     tests/vm/mmap-exit.result \
     tests/vm/mmap-clean.result \
     tests/vm/mmap-close.result \
     tests/vm/mmap-remove.result \
     tests/vm/mmap-inherit.result \
     tests/vm/mmap-bad-fd.result \
     tests/vm/mmap-misalign.result \
     tests/vm/mmap-null.result \
     tests/vm/mmap-zero.result \
     tests/vm/mmap-overlap.result \
     tests/vm/mmap-over-code.result \
     tests/vm/mmap-over-data.result \
     tests/vm/mmap-over-stk.result
```

### ۳. اجرای کامل تمام تست‌های پروژه ۳ (`make check`)
پس از پاس شدن تست‌های `mmap-*`، کل مجموعه تست‌های پروژه ۳ (شامل `tests/vm`، `tests/userprog` و `tests/filesys/base`) را اجرا کنید:
```bash
cd /home/yasamin/pintos/src/vm/build
make check
```
یا برای محاسبه نمره نهایی طبق [src/tests/vm/Grading](file:///home/yasamin/pintos/src/tests/vm/Grading):
```bash
cd /home/yasamin/pintos/src/vm/build
make grade
```
