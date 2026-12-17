#define STACK_MAX_SIZE (8 * 1024 * 1024)

bool spt_is_valid_stack_access (const void *addr, const void *esp);
bool spt_grow_stack (struct hash *spt, void *addr);
bool spt_insert_mmap (struct hash *spt, void *upage, struct file *file,
                      off_t ofs, uint32_t read_bytes, uint32_t zero_bytes);
void spt_remove_page (struct hash *spt, void *upage);

enum page_type
{
    PAGE_ZERO,
    PAGE_FILE,
    PAGE_SWAP,
    PAGE_MMAP
};