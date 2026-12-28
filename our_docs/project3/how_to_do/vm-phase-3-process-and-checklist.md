# راهنمای تغییرات `process.c` و نیازمندی‌های تکمیلی برای پاس کردن تست‌های فاز ۳ (Swap، Clock Eviction و Frame Pinning)

این سند دقیقاً بر اساس وضعیت فعلی کد شما (پس از اتمام و تست فاز ۱ و ۲) نوشته شده است تا توضیح دهد در فایل `src/userprog/process.c` چه تغییراتی لازم است، **چرا** این تغییرات ضروری‌اند، و سایر فایل‌هایی که برای پاس شدن تست‌های فاز ۳ باید تغییر کنند کدام‌ها هستند.

---

## بخش اول: دقیقاً در `src/userprog/process.c` چه باید کرد و چرا؟

در کد فعلی [src/userprog/process.c](file:///home/yasamin/pintos/src/userprog/process.c)، بخش‌های `load()` و `load_segment()` از قبل با فاز ۳ سازگار هستند، اما تابع `setup_stack()` (خطوط ۶۰۸ تا ۶۸۰) و `install_page()` (خطوط ۴۹۴ و ۶۹۱ تا ۷۰۴) باید اصلاح شوند و همچنین باید نقش `process_exit()` در پاک‌سازی Swap و فریم‌ها را دقیق بشناسید.

### ۱. تغییر ضروری در `setup_stack()` (خطوط ۶۰۸ تا ۶۸۰)

**وضعیت فعلی در `src/userprog/process.c` (خطوط ۶۱۱ تا ۶۸۰):**
```c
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
```

**مشکل این کد در فاز ۳ چیست؟**
۱. **نیاز `frame_alloc()` به `struct spt_entry *spte`:**
   در فاز ۳ هنگام اجرای الگوریتم تخلیه (Clock Eviction)، وقتی یک نخ دیگر مجبور به تخلیه یک فریم از جدول `frame_table` می‌شود، باید ورودیِ SPT همان فریم را تغییر دهد (`spte->type = PAGE_SWAP`، `spte->swap_slot = slot`، `spte->is_loaded = false`).
   اگر آن نخ بخواهد با `hash_find(&owner->spt, ...)` دنبال `spte` بگردد، هم‌زمان با `rehash()` شدن جدول هشِ `owner` دچار Race Condition می‌شود. بنابراین در فاز ۳ هر `struct frame_entry` باید اشاره‌گر مستقیم `struct spt_entry *spte;` را نگه دارد و تابع `frame_alloc()` آن را به‌عنوان آرگومان سوم می‌گیرد:
   `frame_alloc (enum palloc_flags flags, void *upage, struct spt_entry *spte)`
   اما در `setup_stack()` فعلی شما، ابتدا `frame_alloc()` صدا زده می‌شود و بعد `spt_install_frame()` ساخته می‌شود؛ یعنی در لحظه صدا زدن `frame_alloc()` هنوز `spte` وجود ندارد!

۲. **مکانیزم Pinning فریمِ تازه‌تخصیص‌یافته:**
   در فاز ۳، `frame_alloc()` فریم جدید را در حالت **`pinned = true`** تحویل می‌دهد تا تا قبل از پایان `pagedir_set_page()` توسط نخ دیگری تخلیه نشود، و سپس `spt_load_page_ex()` آن را `unpin` می‌کند. اگر `setup_stack()` مستقیماً `frame_alloc()` را صدا بزند و `frame_unpin(kpage)` را صدا نزند، اولین صفحه پشته برای همیشه سنجاق‌شده (`pinned`) می‌ماند و هرگز قابل Swap شدن نیست!

**راه‌حل تمیز برای `setup_stack()` (خطوط ۶۰۸ تا ۶۸۰):**
به‌جای صدا زدن مستقیم `frame_alloc()` و `install_page()` در حالت `VM`، صفحه اول پشته را هم مثل بقیه صفحات پشته از مسیر استاندارد SPT (`spt_insert_zero()` + `spt_load_page_ex()`) بسازید و تا پایان نوشتن `argc`/`argv` روی پشته آن را Pin نگه دارید، سپس Unpin کنید:

```c
static bool
setup_stack (void **esp, int argc, char **argv) 
{
  bool success = false;
  void *upage = ((uint8_t *) PHYS_BASE) - PGSIZE;

#ifdef VM
  struct thread *cur = thread_current ();
  if (spt_insert_zero (&cur->spt, upage, true))
    {
      /* Keep the initial stack frame pinned while pushing argv/argc so
         another thread cannot evict it mid-setup. */
      if (spt_load_page_ex (&cur->spt, upage, true))
        success = true;
      else
        {
          struct spt_entry *spte = spt_find_page (&cur->spt, upage);
          if (spte != NULL)
            {
              hash_delete (&cur->spt, &spte->hash_elem);
              free (spte);
            }
        }
    }
#else
  uint8_t *kpage = palloc_get_page (PAL_USER | PAL_ZERO);
  if (kpage != NULL) 
    {
      success = install_page (upage, kpage, true);
      if (!success)
        palloc_free_page (kpage);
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

#ifdef VM
      /* Unpin the initial stack frame now that stack setup is complete. */
      struct spt_entry *spte = spt_find_page (&cur->spt, upage);
      if (spte != NULL && spte->kpage != NULL)
        frame_unpin (spte->kpage);
#endif
    }

  return success;
}
```

> [!NOTE]
> **جلوگیری از Warning کامپایلر برای `install_page()`:**
> با تغییر بالا، تابع `install_page()` در خطوط ۴۹۴ و ۶۹۱ تا ۷۰۴ فایل `src/userprog/process.c` دیگر در حالت `VM` فراخوانی نمی‌شود؛ بنابراین هم پروتوتایپ خط ۴۹۴ و هم بدنه خطوط ۶۹۱ تا ۷۰۴ را داخل `#ifndef VM ... #endif` قرار دهید تا کامپایلر هشدار `unused function 'install_page'` ندهد.

---

### ۲. وضعیت `process_exit()` و `load()` در `src/userprog/process.c`

1. **`process_exit()` (خطوط ۲۲۰ تا ۲۲۳):**
   در کد فعلی شما خط ۲۲۲ از قبل `spt_destroy (&cur->spt);` را **پیش از** بستن `exec_file` (خط ۲۳۶) و **پیش از** `pagedir_destroy(pd)` (خط ۲۷۱) صدا می‌زند.
   بنابراین در فاز ۳ نیاز نیست خط جدیدی به `process_exit()` اضافه کنید — اما **کارهایی که `spt_destroy()` در `src/vm/page.c` انجام می‌دهد باید در فاز ۳ تکمیل شوند** (توضیح دقیق در بخش دوم آمده است).
   *(تنها در فاز ۴ که `mmap` اضافه می‌شود، قبل از `spt_destroy()` باید `syscall_munmap_all()` صدا زده شود.)*

2. **`load()` (خطوط ۴۶۹ تا ۴۷۷):**
   در کد فعلی شما `file_deny_write (file); lock_release (&filesys_lock);` از قبل **پیش از** `setup_stack()` قرار دارد! این بسیار خوب است چون باعث می‌شود هیچ‌گاه هنگام نگه‌داشتن `filesys_lock` قفل `frame_lock` گرفته نشود و نظم قفل‌ها حفظ بماند.

3. **`load_segment()` (خطوط ۵۵۲ تا ۶۰۳):**
   هیچ تغییری در فاز ۳ نیاز ندارد و همان ثبت تنبل `spt_insert_file()` باقی می‌ماند.

---

## بخش دوم: سایر تغییرات ضروری در بقیه فایل‌ها برای پاس کردن تست‌های فاز ۳

علاوه بر اصلاح `setup_stack()` و `#ifndef VM` برای `install_page()` در `src/userprog/process.c`، برای پاس شدن تست‌های فاز ۳ (`page-linear` با ۴ مگابایت RAM، `page-shuffle`، `page-parallel`، `page-merge-seq`، `page-merge-par`، `page-merge-stk`، `page-merge-mm`) تمام موارد زیر لازم است:

### ۱. ساخت ماژول Swap و اضافه کردن به بیلد
- **`src/vm/swap.h` و `src/vm/swap.c` (فایل جدید):**
  - با `block_get_role(BLOCK_SWAP)` دستگاه Swap را بگیرد و با `struct bitmap` اسلات‌های ۴۰۹۶ بایتی (هر اسلات = `PGSIZE / BLOCK_SECTOR_SIZE = 8` سکتور ۵۱۲ بایتی) را مدیریت کند.
  - توابع `swap_init()`، `swap_out(kpage)`، `swap_in(slot, kpage)` و `swap_free(slot)` را با قفل `swap_lock` پیاده‌سازی کند (`swap_lock` فقط دور دسترسی به `swap_bitmap` گرفته می‌شود و نه دور `block_read`/`block_write`).
- **`src/Makefile.build` (خط ۶۵–۶۷):**
  - افزودن `vm_SRC += vm/swap.c` تا فایل جدید کامپایل و لینک شود.
- **`src/threads/init.c` (خط ۳۶ و خط ۱۳۳):**
  - افزودن `#include "vm/swap.h"` و فراخوانی `swap_init ();` **حتماً بعد از** `locate_block_devices ();` و `filesys_init (format_filesys);` (خط ۱۳۳)، چون `BLOCK_SWAP` تازه در خط ۱۳۲ کشف می‌شود.

### ۲. ارتقای Frame Table (`src/vm/frame.h` و `src/vm/frame.c`)
در فایل فعلی `src/vm/frame.c` هیچ الگوریتم تخلیه و Pinning وجود ندارد. تغییرات لازم:
- افزودن `struct spt_entry *spte;` و `bool pinned;` به `struct frame_entry`.
- تغییر امضای `frame_alloc(enum palloc_flags flags, void *upage, struct spt_entry *spte)` طوری که:
  - اگر `palloc_get_page()` مقدار `NULL` داد، `frame_evict_locked()` را با الگوریتم **Clock (Second-Chance)** صدا بزند (`pagedir_is_accessed()` / `pagedir_set_accessed()` و رد شدن از روی `fe->pinned == true`).
  - **نکته بسیار مهم در `frame_evict_locked()`:**
    1. ابتدا `pagedir_clear_page(owner->pagedir, upage)` را صدا بزنید و بعد `pagedir_is_dirty(owner->pagedir, upage)` را بخوانید تا پردازه مالک بین چک کردن `dirty` و نوشتن در Swap نتواند صفحه را تغییر دهد.
    2. اگر صفحه `PAGE_FILE` تمیز و فقط-خواندنی (یا `.data` تغییرنیافته) است: نیازی به Swap نیست، فقط دور ریخته می‌شود (`spte->is_loaded = false`) تا در Fault بعدی دوباره از `PAGE_FILE` خوانده شود.
    3. در غیر این صورت (صفحات Dirty، `PAGE_ZERO`، پشته، یا `PAGE_SWAP` قبلی): با `swap_out(kpage)` در دیسک ذخیره شود و `spte->type = PAGE_SWAP;` و `spte->swap_slot = slot;` ثبت گردد.
    4. فریم جدید از `frame_alloc()` با `fe->pinned = true` برگردانده شود.
- افزودن `detach_frame_entry()` تا هنگام حذف یک فریم، اگر `clock_hand` به آن اشاره می‌کرد، به عنصر بعدی منتقل شود (جلوگیری از کرش و حلقه بی‌نهایت).
- افزودن `frame_pin_by_spte()`, `frame_unpin()` و `frame_free_process(struct thread *owner)`.

### ۳. به‌روزرسانی SPT (`src/vm/page.h` و `src/vm/page.c`)
- تغییر `spt_load_page()` به `spt_load_page_ex(struct hash *spt, void *upage, bool keep_pinned)` (و نگه داشتن `spt_load_page()` به‌عنوان wrapper با `keep_pinned = false`):
  - در شاخه `case PAGE_SWAP:` به‌جای `return false;`، فریم بگیرید و `swap_in(spte->swap_slot, kpage)` را اجرا کنید.
  - به تمام فراخوانی‌های `frame_alloc(...)` آرگومان `spte` را بدهید.
  - پس از `pagedir_set_page()` و تنظیم `spte->is_loaded = true`، اگر `!keep_pinned` بود حتماً `frame_unpin(kpage)` را صدا بزنید.
- **پاک‌سازی کامل در `spt_destroy()` و `spt_entry_destructor()`:**
  - در `spt_destroy()` **پیش از** `hash_destroy()`, تابع `frame_free_process(thread_current())` را صدا بزنید تا تمام فریم‌های پردازه در حال خروج به‌صورت اتمیک زیر `frame_lock` از `frame_table` خارج شوند و دیگر هیچ نخ هم‌زمانی در `frame_evict_locked()` نتواند به `pagedir` یا `spte`های این پردازه دست بزند (رفع کرش‌های تصادفی در `page-parallel` و `page-merge-par`).
  - در `spt_entry_destructor()` برای ورودی‌هایی که روی Swap هستند (`spte->type == PAGE_SWAP && !spte->is_loaded`)، حتماً `swap_free(spte->swap_slot)` را صدا بزنید تا فضای Swap تمام نشود.

### ۴. Frame Pinning در `src/userprog/syscall.c`
در فایل فعلی `src/userprog/syscall.c` خطوط ۳۱۷ (`SYS_READ`) و ۳۵۶ (`SYS_WRITE`)، قبل و بعد از `file_read()` و `file_write()` فریم‌های بافر کاربر Pin نمی‌شوند:
- بدون Pin کردن بافر کاربر، اگر وسط `file_read()` یا `file_write()` پردازه دیگری حافظه را پر کند و فریمِ بافر را تخلیه کند، داده خراب می‌شود یا کرنل دچار خطای هم‌زمانی می‌شود.
- با افزودن `ensure_user_page_ex(..., keep_pinned)`، `pin_user_range()` و `unpin_user_range()`:
  - در `SYS_READ` (پیش از `lock_acquire(&filesys_lock)` در خط ۳۱۷): `pin_user_range(buffer, size, true);` و پس از `lock_release(&filesys_lock);`: `unpin_user_range(buffer, size);`.
  - در `SYS_WRITE` (پیش از `lock_acquire(&filesys_lock)` در خط ۳۵۶): `pin_user_range(buffer, size, false);` و پس از `lock_release(&filesys_lock);`: `unpin_user_range(buffer, size);`.
- **توضیح مهم ترتیب قفل:** `pin_user_range()` باید **پیش از** گرفتن `filesys_lock` صدا زده شود تا اگر بارگذاری یکی از صفحات بافر خودش نیاز به خواندن فایل و گرفتن `filesys_lock` داشت، تداخل قفل ایجاد نشود.

### ۵. فایل‌هایی که در فاز ۳ نیازی به تغییر ندارند
- **`src/userprog/exception.c`:** خطوط ۱۵۲ تا ۱۶۳ از قبل ترتیب درست را دارند (`spt_load_page()` پیش از `spt_is_valid_stack_access()` اجرا می‌شود؛ پس اگر یک صفحه پشته به `PAGE_SWAP` رفته باشد، هنگام خطای مجدد دوباره از Swap خوانده می‌شود).
- **`src/threads/thread.h` و `src/threads/thread.c`:** در فاز ۳ نیازی به فیلد جدیدی ندارند.

---

## بخش سوم: چک‌لیست تست‌های فاز ۳

پس از اعمال تغییرات بالا در `src/vm/`، `src/Makefile.build`، `src/threads/init.c`، `src/userprog/process.c` و `src/userprog/syscall.c`:

```bash
cd /home/yasamin/pintos/src/vm
make clean
make

cd /home/yasamin/pintos/src/vm/build
export PATH="/home/yasamin/pintos/src/utils:$PATH"
make tests/vm/page-linear.result \
     tests/vm/page-shuffle.result \
     tests/vm/page-parallel.result \
     tests/vm/page-merge-seq.result \
     tests/vm/page-merge-par.result \
     tests/vm/page-merge-stk.result \
     tests/vm/page-merge-mm.result
```
دقت کنید که در فاز ۳ تست `page-linear` باید **بدون** نیاز به `PINTOSOPTS="-m 8"` و با همان حافظه پیش‌فرض ۴ مگابایتی QEMU نتیجه `PASS` بدهد.
