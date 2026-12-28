#ifndef USERPROG_SYSCALL_H
#define USERPROG_SYSCALL_H

#include "threads/synch.h"

extern struct lock filesys_lock;

void syscall_init (void);

#ifdef VM
void syscall_munmap_all (void);
#endif

#endif /**< userprog/syscall.h */
