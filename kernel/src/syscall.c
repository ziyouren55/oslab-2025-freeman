#include "klib.h"
#include "cte.h"
#include "sysnum.h"
#include "vme.h"
#include "serial.h"
#include "loader.h"
#include "proc.h"
#include "timer.h"
#include "file.h"

typedef int (*syshandle_t)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);

extern void *syscall_handle[NR_SYS];

void do_syscall(Context *ctx) {
  // TODO: WEEK2-interrupt call specific syscall handle and set ctx register
  int sysnum = ctx->eax;
  uint32_t arg1 = ctx->ebx;
  uint32_t arg2 = ctx->ecx;
  uint32_t arg3 = ctx->edx;
  uint32_t arg4 = ctx->esi;
  uint32_t arg5 = ctx->edi;
  int res;
  if (sysnum < 0 || sysnum >= NR_SYS) {
    res = -1;
  } else {
    res = ((syshandle_t)(syscall_handle[sysnum]))(arg1, arg2, arg3, arg4, arg5);
  }
  ctx->eax = res;
}

int sys_write(int fd, const void *buf, size_t count) {
  // TODO: rewrite me at Lab3-1
  return serial_write(buf, count);
}

int sys_read(int fd, void *buf, size_t count) {
  // TODO: rewrite me at Lab3-1
  return serial_read(buf, count);
}

int sys_brk(void *addr) {
  // TODO: WEEK3-virtual-memory
  proc_t * proc = proc_curr();// uncomment me in WEEK3-virtual-memory
  size_t brk = proc->brk; // rewrite me
  size_t new_brk = PAGE_UP((size_t)addr); // rewrite me
  if (brk == 0) {
    proc_curr()->brk = new_brk; // uncomment me in WEEK3-virtual-memory
  } else if (new_brk > brk) {
    vm_map(vm_curr(), brk, new_brk - brk, 7);
    proc->brk = new_brk;
    return 0;
  } else if (new_brk < brk) {
    // can just do nothing
    // recover memory, Lab 1 extend
    proc->brk = new_brk;
    return 0;
  }
  return 0;
}

void sys_sleep(int ticks) {
  // TODO(); // WEEK2-interrupt
  uint32_t beg_tick = get_tick();
  while(get_tick() - beg_tick <= ticks){
    // sti(); hlt(); cli(); // chage to me in WEEK2-interrupt
    proc_yield(); // change to me in WEEK4-process-api
    // thread_yield();
  }
  return;
}

int sys_exec(const char *path, char *const argv[]) {
  // TODO(); // WEEK2-interrupt, WEEK3-virtual-memory
  proc_t *proc = proc_curr();

  PD *pd_new = vm_alloc();                 // WEEK2: 还没有虚拟内存，先用 NULL

  if (load_user(pd_new, proc->ctx, path, (char *const *)argv) != 0) {
    // WEEK3-virtual-memory: 如果这里曾经分配过新页目录，记得释放
    vm_teardown(pd_new);
    return -1;
  }
  PD *pd_old = proc->pgdir;
  proc->pgdir = pd_new;
  set_cr3(proc->pgdir); 
  set_tss(KSEL(SEG_KDATA), (uint32_t)proc->kstack + PGSIZE);

  if (pd_old) vm_teardown(pd_old);

  irq_iret(proc->ctx);
  // DEFAULT
  printf("sys_exec is not implemented yet.");
  printf("sys_exec: unreachable\n");

  while(1);
}

int sys_getpid() {
  // WEEK3-virtual-memory
  proc_t *p = proc_curr();
  return p->pid;
}

int sys_gettid() {
  TODO(); // Lab2-1
}

void sys_yield() {
  proc_yield();
}

int sys_fork() {
  // WEEK4-process-api
  proc_t *child = proc_alloc();
  if (!child) return -1;

  proc_copycurr(child);
  proc_addready(child);
  return child->pid;
}

void sys_exit(int status) {
  TODO();
}

void sys_exit_group(int status) {
  // WEEK4 process api
  proc_t *cur = proc_curr();
  // 第一次“死亡”：转僵尸，不在此时释放资源（仍在使用自己的地址空间/内核栈）
  proc_makezombie(cur, status);

  // 主动让度到调度：以后不再被调度（READY/ RUNNING 之外），执行流终结
  INT(0x81);
  assert(0 && "unreachable after exit_group");
}

int sys_wait(int *status) {
  // WEEK4 process api
  proc_t *cur = proc_curr();

  // 若没有任何子进程，直接返回 -1
  if (cur->child_num == 0) return -1;

  // 用信号量等待“至少一个子变僵尸”
  // 若已有僵尸：P 直接通过（value--）；若没有：P 会阻塞，等子 exit 时 V 唤醒
  sem_p(&cur->zombie_sem);

  // 走到这里，一定存在至少一个僵尸子
  proc_t *z = proc_findzombie(cur);
  assert(z && z->status == ZOMBIE);

  int pid = z->pid;
  if (status) *status = z->exit_code;

  // 回收僵尸进程的资源与 PCB 槽位
  proc_free(z);
  // 父进程子数减一
  if (cur->child_num > 0) cur->child_num--;

  return pid;
}

// 打开一个初值为value的用户信号量，成功返回其编号，失败返回-1
int sys_sem_open(int value) {
  // WEEK5-semaphore
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  int id = proc_allocusem(cur);
  if (id < 0) return -1;
  usem_t *u = usem_alloc(value);
  if (!u) return -1;
  cur->usems[id] = u;
  return id;
}

// P编号为sem_id对应的信号量，成功返回0，失败（信号量不存在）返回-1
int sys_sem_p(int sem_id) {
  // WEEK5-semaphore
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  usem_t *u = proc_getusem(cur, sem_id);
  if (!u) return -1;
  sem_p(&u->sem);
  return 0;
}

// 同上，不过是V
int sys_sem_v(int sem_id) {
  // WEEK5-semaphore
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  usem_t *u = proc_getusem(cur, sem_id);
  if (!u) return -1;
  sem_v(&u->sem);
  return 0;
}

// 同上，不过是关闭，关闭后该进程不能再使用该信号量
int sys_sem_close(int sem_id) {
  // WEEK5-semaphore
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  usem_t *u = proc_getusem(cur, sem_id);
  if (!u) return -1;
  usem_close(u);
  cur->usems[sem_id] = NULL;
  return 0;
}

int sys_open(const char *path, int mode) {
  TODO(); // Lab3-1
}

int sys_close(int fd) {
  TODO(); // Lab3-1
}

int sys_dup(int fd) {
  TODO(); // Lab3-1
}

uint32_t sys_lseek(int fd, uint32_t off, int whence) {
  TODO(); // Lab3-1
}

int sys_fstat(int fd, struct stat *st) {
  TODO(); // Lab3-1
}

int sys_chdir(const char *path) {
  TODO(); // Lab3-2
}

int sys_unlink(const char *path) {
  return iremove(path);
}

// optional syscall

void *sys_mmap() {
  TODO();
}

void sys_munmap(void *addr) {
  TODO();
}

int sys_clone(int (*entry)(void*), void *stack, void *arg, void (*ret_entry)(void)){
  TODO();
}

int sys_join(int tid, void **retval) {
  TODO();
}

int sys_detach(int tid) {
  TODO();
}

int sys_kill(int pid) {
  TODO();
}

int sys_cv_open() {
  TODO();
}

int sys_cv_wait(int cv_id, int sem_id) {
  TODO();
}

int sys_cv_sig(int cv_id) {
  TODO();
}

int sys_cv_sigall(int cv_id) {
  TODO();
}

int sys_cv_close(int cv_id) {
  TODO();
}

int sys_pipe(int fd[2]) {
  TODO();
}

int sys_mkfifo(const char *path, int mode){
  TODO();
}

int sys_link(const char *oldpath, const char *newpath) {
  TODO();
}

int sys_symlink(const char *oldpath, const char *newpath) {
  TODO();
}

void *syscall_handle[NR_SYS] = {
  [SYS_write] = sys_write,
  [SYS_read] = sys_read,
  [SYS_brk] = sys_brk,
  [SYS_sleep] = sys_sleep,
  [SYS_exec] = sys_exec,
  [SYS_getpid] = sys_getpid,
  [SYS_gettid] = sys_gettid,
  [SYS_yield] = sys_yield,
  [SYS_fork] = sys_fork,
  [SYS_exit] = sys_exit,
  [SYS_exit_group] = sys_exit_group,
  [SYS_wait] = sys_wait,
  [SYS_sem_open] = sys_sem_open,
  [SYS_sem_p] = sys_sem_p,
  [SYS_sem_v] = sys_sem_v,
  [SYS_sem_close] = sys_sem_close,
  [SYS_open] = sys_open,
  [SYS_close] = sys_close,
  [SYS_dup] = sys_dup,
  [SYS_lseek] = sys_lseek,
  [SYS_fstat] = sys_fstat,
  [SYS_chdir] = sys_chdir,
  [SYS_unlink] = sys_unlink,
  [SYS_mmap] = sys_mmap,
  [SYS_munmap] = sys_munmap,
  [SYS_clone] = sys_clone,
  [SYS_join] = sys_join,
  [SYS_detach] = sys_detach,
  [SYS_kill] = sys_kill,
  [SYS_cv_open] = sys_cv_open,
  [SYS_cv_wait] = sys_cv_wait,
  [SYS_cv_sig] = sys_cv_sig,
  [SYS_cv_sigall] = sys_cv_sigall,
  [SYS_cv_close] = sys_cv_close,
  [SYS_pipe] = sys_pipe,
  [SYS_mkfifo] = sys_mkfifo,
  [SYS_link] = sys_link,
  [SYS_symlink] = sys_symlink,
  // [SYS_spinlock_open] = sys_spinlock_open,
  // [SYS_spinlock_acquire] = sys_spinlock_acquire,
  // [SYS_spinlock_release] = sys_spinlock_release,
  // [SYS_spinlock_close] = sys_spinlock_close,
};
