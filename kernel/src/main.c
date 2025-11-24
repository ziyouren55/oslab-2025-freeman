#include "klib.h"
#include "serial.h"
#include "vme.h"
#include "cte.h"
#include "loader.h"
#include "fs.h"
#include "proc.h"
#include "timer.h"
#include "dev.h"

void init_user_and_go();

int main()
{
  init_gdt();
  init_serial();
  init_fs();
  init_page();  // uncomment me at WEEK3-virtual-memory
  init_cte();   // uncomment me at WEEK2-interrupt
  init_timer(); // uncomment me at WEEK2-interrupt
  init_proc();  // uncomment me at WEEK1-os-start
  init_dev(); // uncomment me at Lab3-1
  printf("Hello from OS!\n");
  init_user_and_go();
  panic("should never come back");
}

void init_user_and_go()
{
  // WEEK2: interrupt
  proc_t *proc = proc_alloc();
  assert(proc);

  // WEEK10-file
  proc->cwd = iopen("/", TYPE_NONE);
  assert(proc->cwd);
  
  // 1. without args
  static char *argv[] = {"sh", NULL};
  Log("proc_run_be\n");

  assert(load_user(proc->pgdir, proc->ctx, "sh", argv) == 0);
  proc_addready(proc);
  sti();
  
  // WEEK7-thread: kernel free all isolated processes or detached threads
  proc_t *kernel = proc_curr();
  // infinit loop
  while(1){
    proc_t *proc_child;
    // Don't use zombie_sem cause there should always be one process being runnable.
    cli(); // close interrupt first
    while(!(proc_child = proc_findzombie(kernel))){
      sti();
      proc_yield();
      cli();
    }
    sti();

    // 判断是进程还是线程
    if (proc_child->group_leader == proc_child) {
      // 是进程（主线程），用 proc_free 回收
      proc_free(proc_child);
    } else {
      // 是线程，用 thread_free 回收
      thread_free(proc_child);
    }

    // 内核进程的子数减一
    if (kernel->child_num > 0) kernel->child_num--;
  }
}
