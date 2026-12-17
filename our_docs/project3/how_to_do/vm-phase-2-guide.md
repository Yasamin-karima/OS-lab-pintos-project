# راهنمای پیاده‌سازی فاز ۲ حافظه مجازی (Virtual Memory): Dynamic Stack Growth و اعتبارسنجی آگاه از VM در System Callها

این راهنما ادامه مستقیم فاز ۱ است و بر پایه کد فعلی شما در `src/threads/` و `src/userprog/` (و فایل‌های `src/vm/page.h` و `src/vm/page.c` از فاز ۱) نوشته شده است تا رشد خودکار پشته (Dynamic Stack Growth) تا سقف ۸ مگابایت و اعتبارسنجی امن اشاره‌گرهای کاربر در `syscall.c` را پیاده‌سازی کنید.

---

## ۱. اهداف فاز و مفاهیم سیستم‌عامل (Phase Goals & OS Concepts)

### چرا رویکرد فاز ۱ و پروژه ۲ کافی نیست؟
در پایان فاز ۱، پشته کاربر تنها **یک صفحه ۴ کیلوبایتی** در بالای فضای کاربر (`PHYS_BASE - PGSIZE` تا `PHYS_BASE`) دارد که در `setup_stack()` ایجاد شده است. این وضعیت دو محدودیت جدی ایجاد می‌کند:
1. **عدم پشتیبانی از متغیرهای محلی بزرگ و فراخوانی‌های عمیق:** اگر برنامه‌ای یک آرایه ۶۴ کیلوبایتی روی پشته تعریف کند (مثل تست `pt-big-stk-obj`) یا دستور `PUSHA` را درست در کف صفحه فعلی پشته اجرا کند (مثل `pt-grow-pusha` که ۳۲ بایت پایین‌تر از `esp` می‌نویسد)، آدرس دسترسی زیر `PHYS_BASE - PGSIZE` قرار می‌گیرد و هنوز در SPT ثبت نشده است؛ در نتیجه برنامه با `-1` کشته می‌شود.
2. **مشکل `esp` هنگام Page Fault در Kernel Mode:** وقتی برنامه کاربر یک System Call (مثل `read(fd, buf, size)` در تست `pt-grow-stk-sc`) را روی بافری داخل پشتهِ هنوز-تخصیص‌نیافته صدا می‌زند:
   - در معماری x86، تغییر سطح دسترسی از Ring 3 به Ring 0 فقط هنگام ورود به `syscall_handler()` رخ می‌دهد و `f->esp` مقدار واقعی `esp` کاربر را دارد.
   - اما اگر داخل کرنل (Ring 0 -> Ring 0) یک Page Fault رخ دهد، پردازنده `esp` و `ss` کاربر را روی پشته کرنل پوش نمی‌کند؛ بنابراین `f->esp` داخل `page_fault()` دیگر به پشته کاربر اشاره نمی‌کند! به همین دلیل باید `user_esp` را در لحظه ورود به `syscall_handler()` داخل `struct thread` ذخیره کنیم.
3. **اعتبارسنجی اشاره‌گرها در `syscall.c`:** توابع اعتبارسنجی (`validate_user_addr`، `validate_user_range` و `validate_user_string`) باید علاوه بر بررسی `pagedir` و SPT، دسترسی‌های معتبر رشد پشته را نیز بشناسند و صفحه لازم را تخصیص دهند، اما همچنان دسترسی به `NULL`، آدرس‌های `>= PHYS_BASE`، آدرس‌های نامعتبر پایین‌تر از پشته (مثل `pt-bad-addr` و `pt-bad-read`) و نوشتن روی صفحات فقط-خواندنی را با `exit(-1)` متوقف کنند.

### قوانین تشخیص رشد معتبر پشته (Stack Growth Heuristics)
در معماری x86، یک دستور ممکن است پیش از به‌روزرسانی `esp` (یا هم‌زمان با آن) تا **۳۲ بایت زیر `esp`** بنویسد (دقیقاً به دلیل دستور `PUSHA` که ۸ ثبات ۳۲ بیتی = ۳۲ بایت را یک‌جا در `[esp - 32, esp - 1]` قرار می‌دهد). بنابراین دسترسی به آدرس `addr` تنها زمانی به‌عنوان رشد معتبر پشته پذیرفته می‌شود که همه شروط زیر برقرار باشند:
1. `addr` و `esp` هر دو در فضای کاربر باشند (`is_user_vaddr`).
2. `addr >= PHYS_BASE - 8 MB` (سقف پشته در پینتوس ۸ مگابایت = `8 * 1024 * 1024` بایت است؛ یعنی پایین‌ترین آدرس مجاز پشته `0xbf800000` است).
3. `esp >= PHYS_BASE - 8 MB` (برای جلوگیری از رشد پشته زمانی که `esp` خودش دستکاری و به آدرس باطلی مثل `0x10` یا `64 MB` پایین‌تر برده شده است).
4. `addr >= esp - 32` (یا بدون خطر سرریز/زیرریز صحیح: `(uintptr_t) addr + 32 >= (uintptr_t) esp`).

### نمودار چیدمان فضای آدرس کاربر و جریان تصمیم‌گیری

```text
  PHYS_BASE (0xc0000000) +-----------------------------------+
                         | Initial Stack Page (setup_stack)  | 4 KB
  PHYS_BASE - 0x1000     +-----------------------------------+
                         |                                   |
                         |  Dynamic Stack Growth Region      | grows downward
                         |  Valid if: addr >= esp - 32       | up to 8 MB
                         |        and addr >= PHYS_BASE - 8M |
                         |                                   |
  0xbf800000 (PHYS_BASE - 8 MB) +----------------------------+
                         |  Unmapped Gap (pt-bad-addr fails) |
                         |  & future mmap region (Phase 4)   |
                         +-----------------------------------+
                         |  .bss / .data (Lazy PAGE_ZERO/FILE)|
                         |  .rodata / .text (Read-only)      |
  0x08048000             +-----------------------------------+

  [Syscall Entry]
  User -> int $0x30 -> syscall_handler(f):
     cur->user_esp = f->esp;  <-- Save true Ring-3 ESP before any kernel work
     validate_user_range_ex(buf, size, write):
        1. In SPT? -> if (write && !spte->writable) exit(-1) -> load if needed
        2. Else if valid stack access (using cur->user_esp)? -> spt_grow_stack()
        3. Else -> exit(-1)
```

---

## ۲. نقشه فایل‌ها و ساختارهای داده (Files & Data Structures Overview)

در فاز ۲ فایل جدیدی ساخته نمی‌شود؛ تمام تغییرات روی ساختارهای فاز ۱ و فایل‌های زیر اعمال می‌گردد:

| مسیر فایل | تغییرات و نقش آن‌ها در فاز ۲ |
|---|---|
| `src/threads/thread.h` | افزودن فیلد `void *user_esp;` داخل بخش `#ifdef VM` در `struct thread` برای نگهداری اشاره‌گر پشته کاربر هنگام ورود به System Call. |
| `src/vm/page.h` و `src/vm/page.c` | تعریف ثابت `STACK_MAX_SIZE` (`8 * 1024 * 1024`) و دو تابع کمکی `spt_is_valid_stack_access()` و `spt_grow_stack()` برای تشخیص و تخصیص تنبل صفحات جدید پشته. |
| `src/userprog/exception.c` | تکمیل `page_fault()` برای استفاده از `user ? f->esp : cur->user_esp` و فراخوانی `spt_grow_stack()` وقتی آدرس در SPT نیست ولی شرط رشد پشته برقرار است. |
| `src/userprog/syscall.c` | ذخیره `cur->user_esp = f->esp;` در ابتدای `syscall_handler()` و ارتقای `ensure_user_page()`، `validate_user_addr()` و `validate_user_range_ex()` برای پشتیبانی از Lazy Loading، رشد پشته و رد کردن نوشتن روی صفحات فقط-خواندنی (`SYS_READ`). |

---

## ۳. راهنمای گام‌به‌گام تغییرات کد (Step-by-Step Exact Code Modifications)

### گام ۱: افزودن `user_esp` به `struct thread`

#### فایل: `src/threads/thread.h` — بخش `struct thread` (خطوط ۱۳۶ تا ۱۴۹ در کد پایه شما)

در کد پایه فعلی شما، خطوط ۱۳۶ تا ۱۴۹ [src/threads/thread.h](file:///home/yasamin/pintos/src/threads/thread.h#L136-L149) به‌صورت زیر است (در فاز ۱، `struct hash spt;` را در بلاک `#ifdef VM` اضافه کرده‌اید):

**کد پایه فعلی (Before — به همراه `spt` از فاز ۱):**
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

**کد جدید (After):**
```c
    int next_fd;                        /**< Next fd number to assign (starts at 2). */
    struct file *exec_file;             /**< Open executable file of this process. */
#endif

#ifdef VM
    /* Owned by vm/page.c and userprog/syscall.c. */
    struct hash spt;                    /**< Supplemental page table. */
    void *user_esp;                     /**< Saved user stack pointer on syscall entry. */
#endif

    /* Owned by thread.c. */
    unsigned magic;                     /**< Detects stack overflow. */
```

**چرا؟**
در [src/threads/thread.c](file:///home/yasamin/pintos/src/threads/thread.c#L666)، تابع `init_thread()` کل `struct thread` را با `memset (t, 0, sizeof *t);` صفر می‌کند، بنابراین `t->user_esp` به‌طور پیش‌فرض `NULL` است. برای هر نخ کاربر، هنگام ورود به `syscall_handler()` مقدار `f->esp` در `cur->user_esp` ذخیره می‌شود تا در طول اجرای System Call در کرنل در دسترس باشد.

---

### گام ۲: افزودن منطق رشد پشته به `src/vm/page.h` و `src/vm/page.c`

#### فایل: `src/vm/page.h` (ایجادشده در فاز ۱)

ثابت `STACK_MAX_SIZE` و اعلان دو تابع جدید را به `src/vm/page.h` اضافه کنید:

**کد جدید (After — افزودن به انتهای اعلان‌های `src/vm/page.h` پیش از `#endif`):**
```c
/** Maximum user stack size (8 MB). */
#define STACK_MAX_SIZE (8 * 1024 * 1024)

bool spt_is_valid_stack_access (const void *addr, const void *esp);
bool spt_grow_stack (struct hash *spt, void *addr);
```

#### فایل: `src/vm/page.c` (ایجادشده در فاز ۱)

دو تابع زیر را به `src/vm/page.c` اضافه کنید:

**کد جدید (After):**
```c
/** Returns true if ADDR represents a valid stack growth access given the
   user stack pointer ESP (within 8 MB below PHYS_BASE and at most 32 bytes
   below ESP to accommodate PUSHA). */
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
```

**چرا این پیاده‌سازی امن و دقیق است؟**
1. **جلوگیری از Integer Underflow در `esp - 32`:** اگر کاربرِ مخرب مقدار `esp` را عددی کوچک (مثلاً `0x10`) بگذارد، محاسبه `esp - 32` سرریز منفی شده و به `0xfffffffe` تبدیل می‌شود! اما ما هم `uesp >= stack_limit` را چک می‌کنیم و هم به‌جای تفریق `uesp - 32` از `uaddr + 32 >= uesp` استفاده می‌کنیم (چون `addr < PHYS_BASE = 0xc0000000` است، جمع `uaddr + 32` هرگز سرریز ۳۲ بیتی ندارد).
2. **چک کردن `uesp >= stack_limit`:** در تست‌هایی مثل `sc-bad-sp` (یا اگر `esp` به آدرسی پایین‌تر از ۸ مگابایت برده شود)، اجازه نمی‌دهد پشته رشد کند.
3. **پاک‌سازی در صورت شکست `spt_load_page()`:** اگر حافظه پر شده باشد و `frame_alloc()` شکست بخورد، ورودی نیمه‌کاره از `spt` حذف و آزاد می‌شود تا جدول صفحات تکمیلی ناسازگار نماند.

---

### گام ۳: رشد خودکار پشته در `page_fault()`

#### فایل: `src/userprog/exception.c` — تابع `page_fault()` (خطوط ۱۴۷ تا ۱۶۶ در کد پایه شما)

در کد فعلی [src/userprog/exception.c](file:///home/yasamin/pintos/src/userprog/exception.c#L147-L166):

**کد پایه فعلی (Before — بدون بخش `#ifdef VM` فاز ۱):**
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

**کد جدید (After — تکمیل‌شده برای فاز ۱ + فاز ۲):**
```c
  /* Determine cause. */
  not_present = (f->error_code & PF_P) == 0;
  write = (f->error_code & PF_W) != 0;
  user = (f->error_code & PF_U) != 0;

#ifdef VM
  if (not_present && fault_addr != NULL && is_user_vaddr (fault_addr))
    {
      struct thread *cur = thread_current ();
      if (cur->pagedir != NULL)
        {
          if (spt_load_page (&cur->spt, pg_round_down (fault_addr)))
            return;

          void *esp = user ? f->esp : cur->user_esp;
          if (spt_is_valid_stack_access (fault_addr, esp)
              && spt_grow_stack (&cur->spt, fault_addr))
            return;
        }
    }
#endif

  if (user || is_user_vaddr (fault_addr))
    {
      thread_current ()->exit_status = -1;
      thread_exit ();
    }
```

**چرا کد به این ترتیب است؟**
- **اولویت بررسی `spt_load_page()` پیش از رشد پشته:** اگر صفحه قبلاً در SPT وجود داشته باشد (مثلاً صفحه `.bss` یا در فاز ۳ یک صفحه پشته که به Swap رفته)، ابتدا از همان‌جا بارگذاری می‌شود و نیاز به ایجاد صفحه صفر جدید نیست.
- **انتخاب `esp` درست (`user ? f->esp : cur->user_esp`):** همان‌طور که در [src/threads/interrupt.h](file:///home/yasamin/pintos/src/threads/interrupt.h#L49-L56) دیده می‌شود، فیلد `f->esp` در `struct intr_frame` فقط زمانی توسط CPU روی پشته ذخیره می‌شود که وقفه از User Mode (`CPL 3`) به Kernel Mode (`CPL 0`) رخ داده باشد. اگر Page Fault داخل کرنل (`user == false`) اتفاق بیفتد، باید از `cur->user_esp` (که هنگام ورود به `syscall_handler()` ذخیره شده) استفاده کنیم.
- **برخورد با `pt-grow-bad` و `pt-bad-addr`:** در `pt-grow-bad` دستور `movl -4096(%esp), %eax` رخ می‌دهد (`fault_addr == esp - 4096`). شرط `uaddr + 32 >= uesp` برقرار نیست، پس `spt_is_valid_stack_access()` مقدار `false` برمی‌گرداند و پردازه با `exit_status = -1` متوقف می‌شود.

---

### گام ۴: ذخیره `user_esp` و به‌روزرسانی اعتبارسنجی آدرس‌ها در `src/userprog/syscall.c`

بیایید دقیقاً کد فعلی [src/userprog/syscall.c](file:///home/yasamin/pintos/src/userprog/syscall.c#L17-L120) و [خط ۲۳۲](file:///home/yasamin/pintos/src/userprog/syscall.c#L225-L239) را ببینیم.

#### فایل: `src/userprog/syscall.c`

- **محل ۱ — پروتوتایپ‌ها و توابع اعتبارسنجی (خطوط ۱۷ تا ۲۲ و ۵۸ تا ۱۱۲):**

**کد پایه فعلی (Before — خطوط ۱۷ تا ۲۲):**
```c
static void syscall_handler (struct intr_frame *);
static void terminate_invalid_process (void) NO_RETURN;
static void validate_user_addr (const void *uaddr);
static void validate_user_range (const void *uaddr, size_t size);
static void validate_user_string (const char *str);
static struct fd_entry *get_fd_entry (int fd);
```

**کد پایه فعلی (Before — خطوط ۵۸ تا ۱۱۲):**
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

static void
validate_user_string (const char *str)
{
  if (str == NULL)
    terminate_invalid_process ();

  const char *p = str;
  while (true)
    {
      validate_user_addr (p);
      if (*p == '\0')
        break;
      p++;
    }
}
```

**کد جدید (After — خطوط ۱۷ تا ۲۲):**
```c
static void syscall_handler (struct intr_frame *);
static void terminate_invalid_process (void) NO_RETURN;
static void ensure_user_page (const void *uaddr, bool write);
static void validate_user_addr (const void *uaddr);
static void validate_user_range (const void *uaddr, size_t size);
static void validate_user_range_ex (const void *uaddr, size_t size, bool write);
static void validate_user_string (const char *str);
static struct fd_entry *get_fd_entry (int fd);
```

**کد جدید (After — خطوط ۵۸ تا ۱۱۲):**
```c
/** Ensures that the user page containing UADDR is valid, present in pagedir
   (via lazy loading from SPT or valid stack growth), and writable if WRITE
   is true. Terminates the process with exit(-1) otherwise. */
static void
ensure_user_page (const void *uaddr, bool write)
{
  struct thread *cur = thread_current ();

#ifdef VM
  void *upage = pg_round_down (uaddr);
  struct spt_entry *spte = spt_find_page (&cur->spt, upage);
  if (spte != NULL)
    {
      if (write && !spte->writable)
        terminate_invalid_process ();
      if (pagedir_get_page (cur->pagedir, upage) != NULL)
        return;
      if (spt_load_page (&cur->spt, upage))
        return;
      terminate_invalid_process ();
    }

  if (pagedir_get_page (cur->pagedir, upage) != NULL)
    return;

  if (spt_is_valid_stack_access (uaddr, cur->user_esp)
      && spt_grow_stack (&cur->spt, upage))
    return;

  terminate_invalid_process ();
#else
  if (pagedir_get_page (cur->pagedir, uaddr) == NULL)
    terminate_invalid_process ();
#endif
}

static void
validate_user_addr (const void *uaddr)
{
  if (uaddr == NULL || !is_user_vaddr (uaddr))
    terminate_invalid_process ();
  ensure_user_page (uaddr, false);
}

static void
validate_user_range_ex (const void *uaddr, size_t size, bool write)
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
      const void *check_addr = (page < start) ? start : page;
      ensure_user_page (check_addr, write);
      page += PGSIZE;
    }
}

static void
validate_user_range (const void *uaddr, size_t size)
{
  validate_user_range_ex (uaddr, size, false);
}

static void
validate_user_string (const char *str)
{
  if (str == NULL)
    terminate_invalid_process ();

  const char *p = str;
  while (true)
    {
      validate_user_addr (p);
      if (*p == '\0')
        break;
      p++;
    }
}
```

- **محل ۲ — ذخیره `user_esp` در ابتدای `syscall_handler()` (خطوط ۱۱۴ تا ۱۲۰):**

**کد پایه فعلی (Before):**
```c
static void
syscall_handler (struct intr_frame *f) 
{
  validate_user_range (f->esp, sizeof (uint32_t));
  int syscall_num = *(int *) f->esp;
```

**کد جدید (After):**
```c
static void
syscall_handler (struct intr_frame *f) 
{
#ifdef VM
  thread_current ()->user_esp = f->esp;
#endif
  validate_user_range (f->esp, sizeof (uint32_t));
  int syscall_num = *(int *) f->esp;
```

- **محل ۳ — بررسی قابلیت نوشتن برای بافر `SYS_READ` (خطوط ۲۲۵ تا ۲۳۸):**

**کد پایه فعلی (Before):**
```c
    case SYS_READ:
      validate_user_range ((const uint8_t *) f->esp + 4, sizeof (int) + sizeof (void *) + sizeof (unsigned));
      {
        int fd = *((int *) f->esp + 1);
        void *buffer = (void *) *((uintptr_t *) f->esp + 2);
        unsigned size = *((unsigned *) f->esp + 3);

        validate_user_range (buffer, size);
```

**کد جدید (After):**
```c
    case SYS_READ:
      validate_user_range ((const uint8_t *) f->esp + 4, sizeof (int) + sizeof (void *) + sizeof (unsigned));
      {
        int fd = *((int *) f->esp + 1);
        void *buffer = (void *) *((uintptr_t *) f->esp + 2);
        unsigned size = *((unsigned *) f->esp + 3);

        validate_user_range_ex (buffer, size, true);
```

**چرا طراحی `ensure_user_page` و `validate_user_range_ex` به این صورت است؟**
1. **بررسی مجوز نوشتن (`write == true`) در `SYS_READ`:** تست‌هایی مانند `pt-write-code2` تلاش می‌کنند با `read(fd, test_main, 1)` روی سگمنت فقط-خواندنی کد بنویسند. با پاس دادن `write = true` در `SYS_READ`، `ensure_user_page()` همان ابتدا `!spte->writable` را تشخیص داده و پیش از گرفتن `filesys_lock` پردازه را با `-1` متوقف می‌کند. در مقابل، `SYS_WRITE` از بافر می‌خواند، پس `validate_user_range` با `write = false` اجازه خواندن از `.rodata` را می‌دهد.
2. **نکته ظریف درباره `page` در حلقه `validate_user_range_ex()`:**
   در حلقه `while (page <= end)`، متغیر `page` بر `PGSIZE` بخش‌پذیر است (با `pg_round_down(start)` شروع می‌شود و هر بار `PGSIZE` اضافه می‌شود). اگر `start` و `end` در یک صفحه باشند، `page` برابر `pg_round_down(start)` است. دقت کنید: در صفحه اول بازه، اگر `start` در وسط صفحه باشد (مثلاً `buf2 + 32768` با `pg_ofs != 0`)، مقدار `page` تا ۴۰۹۵ بایت کوچک‌تر از `start` است!
   **لحظه‌ای صبر کنید و این حالت مرزی را چک کنید!**
   فرض کنید `cur->user_esp` برابر `0xbfffeff0` (۱۶ بایت پایین‌تر از مرز صفحه `0xbffff000`) باشد و کاربر بافری به آدرس `start = 0xbffff000` (یا `0xbfffefe0`) بفرستد:
   - برای `start = 0xbfffefe0`: `page = pg_round_down(start) = 0xbffff000 - 4096 = 0xbfffe000`!
   - اکنون `page` (`0xbfffe000`) برابر با `cur->user_esp - 0xff0` (حدود ۴ کیلوبایت کمتر از `user_esp`!) است، در حالی که `start` واقعی (`0xbfffefe0`) فقط ۱۶ بایت زیر `user_esp` بود!
   - اگر `spt_is_valid_stack_access(page, cur->user_esp)` را با `page` (گردشده به پایین) صدا بزنیم به‌جای آدرس واقعی داخل بازه (`addr_to_check = (page < start) ? start : page`)، ممکن است برای یک `start` کاملاً معتبر در ابتدای پشته که نزدیک `esp - 16` است، `page` به اشتباه رد شود!
   - **راه‌حل دقیق و تمیز:** داخل حلقه `validate_user_range_ex`، در اولین صفحه از `start` استفاده کنید و برای صفحات بعدی از `page`:
     ```c
     const uint8_t *page = (const uint8_t *) pg_round_down (start);
     while (page <= end)
       {
         const void *check_addr = (page < start) ? start : page;
         ensure_user_page (check_addr, write);
         page += PGSIZE;
       }
     ```
     و داخل `ensure_user_page`: برای `spt_find_page` و `pagedir_get_page` از `upage = pg_round_down(uaddr)` استفاده می‌کنیم، و برای `spt_is_valid_stack_access` از خود `uaddr` (`check_addr`)!
     این‌گونه هم `start = user_esp - 16` به‌درستی رشد داده می‌شود، و هم `pt-bad-read` (`start = &handle - 4096`) همچنان رد می‌شود!
3. **پشتیبانی خودکار در `validate_user_string()`:** چون `validate_user_string()` برای هر کاراکتر `validate_user_addr(p)` را صدا می‌زند (که از `ensure_user_page(p, false)` استفاده می‌کند)، رشته‌هایی که روی صفحات رشدیافته پشته یا صفحات Lazy قرار دارند بدون مشکل اعتبارسنجی می‌شوند.

*(به یاد داشته باشید کد حلقه `validate_user_range_ex` را دقیقاً با همین `check_addr = (page < start) ? start : page` وارد کنید تا حالت مرزی `start` در وسط صفحه زیر `user_esp` کاملاً بی‌نقص کار کند.)*

---

## ۴. تله‌های رایج و نکات خطایابی (Common Pitfalls & Debugging Tips)

1. **استفاده از `f->esp` داخل `page_fault()` هنگام وقوع خطا در Kernel Mode (`user == false`):**
   - **علامت خطا:** تست `pt-grow-stk-sc` با `exit(-1)` شکست می‌خورد، در حالی که `pt-grow-stack` و `pt-big-stk-obj` پاس می‌شوند.
   - **علت:** هنگام وقوع `#PF` در Ring 0، پردازنده `esp` کاربر را در `f->esp` قرار نمی‌دهد و `f->esp` مقدار نامعتبری دارد. اگر `cur->user_esp` را ابتدای `syscall_handler()` ذخیره نکنید و در `page_fault()` شرط `user ? f->esp : cur->user_esp` را نگذارید، بررسی `addr >= esp - 32` شکست می‌خورد.

2. **استفاده از `pg_round_down(start)` به‌جای `start` هنگام چک کردن شرط `esp - 32` در `validate_user_range_ex()`:**
   - **علامت خطا:** وقتی بافری در `[esp - 32, esp]` به یک System Call داده شود که در نیمه بالایی یک صفحه جدید است، `pg_round_down(start)` می‌تواند تا ۴۰۹۵ بایت زیر `esp` برود و اشتباهاً `exit(-1)` بدهد.
   - **راه‌حل:** استفاده از `check_addr = (page < start) ? start : page` هنگام فراخوانی `ensure_user_page()`.

3. **سرریز/زیرریز صحیح در `esp - 32`:**
   - **علت:** اگر کاربر `esp` را دستکاری کرده و زیر `32` بگذارد (مثلاً `esp = 0x10`)، عبارت `(uintptr_t) esp - 32` به عدد بسیار بزرگ `0xfffffffe` زیرریز می‌کند، یا برعکس در مقایسه علامت‌دار باگ ایجاد می‌شود.
   - **راه‌حل:** همیشه پیش از مقایسه، هر دو شرط `uaddr >= PHYS_BASE - STACK_MAX_SIZE` و `uesp >= PHYS_BASE - STACK_MAX_SIZE` را بررسی کنید و از `uaddr + 32 >= uesp` استفاده کنید.

4. **سوراخ امنیتی در `pt-bad-read` یا `pt-write-code2`:**
   - **علت ۱:** فراموش‌کردن بررسی `write && !spte->writable` در `SYS_READ` یا اجازه دادن به رشد پشته برای آدرس‌های پایین‌تر از `esp - 32` باعث می‌شود تست‌های `pt-bad-read` یا `pt-write-code2` به‌جای `exit(-1)` زنده بمانند.
   - **علت ۲:** در [src/userprog/process.c](file:///home/yasamin/pintos/src/userprog/process.c#L213-L214)، `process_exit()` قفل `filesys_lock` را در صورت نگه‌داشته‌شدن آزاد می‌کند، اما با بررسی `write && !spte->writable` در `ensure_user_page()` پیش از گرفتن `filesys_lock`، کرنل حتی وارد مرحله I/O هم نمی‌شود.

---

## ۵. دستورات کامپایل و تست این فاز (Build & Verification Commands)

### ۱. کامپایل در شاخه `src/vm`
```bash
cd /home/yasamin/pintos/src/vm
make clean
make
```

### ۲. اجرای تست‌های هدف فاز ۲ در `src/vm/build`
```bash
cd /home/yasamin/pintos/src/vm/build
make tests/vm/pt-grow-stack.result
make tests/vm/pt-grow-pusha.result
make tests/vm/pt-big-stk-obj.result
make tests/vm/pt-grow-stk-sc.result
make tests/vm/pt-bad-addr.result
make tests/vm/pt-bad-read.result
```

### ۳. بررسی خروجی نتایج
```bash
cat tests/vm/pt-grow-stack.result \
    tests/vm/pt-grow-pusha.result \
    tests/vm/pt-big-stk-obj.result \
    tests/vm/pt-grow-stk-sc.result \
    tests/vm/pt-bad-addr.result \
    tests/vm/pt-bad-read.result
```
همه ۶ تست بالا باید نتیجه `PASS` بدهند. همچنین پیشنهاد می‌شود پس از اعمال تغییرات `syscall.c` و `exception.c`، تست‌های فاز ۱ (`pt-grow-bad`، `pt-write-code`، `pt-write-code2`) و تست‌های رگرسیون `tests/userprog/` (به‌خصوص `sc-bad-sp`، `read-boundary`، `read-bad-ptr`) را دوباره اجرا کنید تا از نبود هیچ رگرسیونی مطمئن شوید:
```bash
make tests/vm/pt-grow-bad.result tests/vm/pt-write-code.result tests/vm/pt-write-code2.result
make tests/userprog/sc-bad-sp.result tests/userprog/read-boundary.result tests/userprog/read-bad-ptr.result
```
