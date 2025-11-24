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
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  
  file_t *file = proc_getfile(cur, fd);
  if (!file) return -1;
    
  return fwrite(file, buf, count);
}

int sys_read(int fd, void *buf, size_t count) {
  // TODO: rewrite me at Lab3-1
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  
  file_t *file = proc_getfile(cur, fd);
  if (!file) return -1;
  
  // fread 内部已经检查了 buf 是否可写
  return fread(file, buf, count);
}

int sys_brk(void *addr) {
  // TODO: WEEK3-virtual-memory
  proc_t *leader = proc_curr()->group_leader;// uncomment me in WEEK3-virtual-memory
  size_t brk = leader->brk; // rewrite me
  size_t new_brk = PAGE_UP((size_t)addr); // rewrite me
  if (brk == 0) {
    leader->brk = new_brk; // uncomment me in WEEK3-virtual-memory
  } else if (new_brk > brk) {
    vm_map(vm_curr(), brk, new_brk - brk, 7);
    leader->brk = new_brk;
    return 0;
  } else if (new_brk < brk) {
    // can just do nothing
    // recover memory, Lab 1 extend
    leader->brk = new_brk;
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
  proc_t *cur = proc_curr();
  proc_t *leader = cur->group_leader ? cur->group_leader : cur;

  // 若在非主线程上调用 exec：交换内核栈，使“正在运行的栈”归属主线程
  if (cur != leader) {
    kstack_t *ks_cur = cur->kstack, *ks_leader = leader->kstack;
    cur->kstack = ks_leader;
    leader->kstack = ks_cur;
    cur->ctx = &cur->kstack->ctx;
    leader->ctx = &leader->kstack->ctx;
  }
  
  // WEEK2: 还没有虚拟内存，先用 NULL
  PD *pd_new = vm_alloc();
  if (!pd_new) return -1;

  if (load_user(pd_new, leader->ctx, path, (char *const *)argv) != 0) {
    // WEEK3-virtual-memory: 如果这里曾经分配过新页目录，记得释放
    vm_teardown(pd_new);
    return -1;
  }

  // 切换到新页表，再销毁旧页表
  PD *pd_old = leader->pgdir;
  leader->pgdir = pd_new;
  set_cr3(leader->pgdir);
  set_tss(KSEL(SEG_KDATA), (uint32_t)STACK_TOP(leader->kstack));
  if (pd_old) vm_teardown(pd_old);

  // 一次性销毁除主线程外的所有线程
  for (proc_t *th = leader->thread_group; th; ) {
    proc_t *next = th->thread_group;
    thread_free(th);
    th = next;
  }
  leader->thread_group = NULL;
  leader->thread_num = 1;

  // 进入新程序
  proc_run(leader);  // 不返回
  // DEFAULT
  printf("sys_exec is not implemented yet.");
  printf("sys_exec: unreachable\n");

  while(1);
}

int sys_getpid() {
  // WEEK3-virtual-memory
  proc_t *p = proc_curr();
  return p->tgid;
}

int sys_gettid() {
  proc_t *p = proc_curr();
  return p->pid; // Lab2-1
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
  proc_t *cur = proc_curr();
  proc_t *leader = cur->group_leader ? cur->group_leader : cur;

  if (cur != leader) {
    // 普通线程：只退出自己
    if (cur->detached) {
      // detach 的线程：从线程链表中删除，交给内核回收
      // 从 leader 的线程链表中摘除
      proc_t **pp = &leader->thread_group;
      while (*pp) {
        if (*pp == cur) {
          *pp = cur->thread_group;  // 跳过当前节点
          break;
        }
        pp = &(*pp)->thread_group;
      }
      if (leader->thread_num > 0) leader->thread_num--;
      proc_set_kernel_parent(cur);  // 交给内核回收
      proc_makezombie(cur, status);
      INT(0x81);
      assert(0 && "unreachable after detached thread_exit");
    } else {
      // 未 detach 的普通线程：正常退出，等主线程回收
      if (leader->thread_num > 0) leader->thread_num--;
      proc_makezombie(cur, status);  // 这里唤醒 join_sem
      INT(0x81);
      assert(0 && "unreachable after thread_exit");
    }
  } else {
    // 主线程：需要等所有其它线程都退出后再统一回收
    while (leader->thread_num > 1) {
      proc_yield();
    }
    // 此时仅剩主线程自己
    // 回收进程（主线程）资源并变僵尸
    proc_makezombie(leader, status);
    INT(0x81);
    assert(0 && "unreachable after main thread_exit");
  }
}

void sys_exit_group(int status) {
  // WEEK4 process api
  proc_t *cur = proc_curr();
  proc_t *leader = cur->group_leader ? cur->group_leader : cur;
  // 回收所有其它线程（不包含 leader）
  for (proc_t *th = leader->thread_group; th; ) {
    proc_t *next = th->thread_group;
    thread_free(th);
    th = next;
  }

  // 回收进程（主线程）资源并变僵尸
  proc_makezombie(leader, status);

  // 主动让度到调度：以后不再被调度（READY/ RUNNING 之外），执行流终结
  INT(0x81);
  assert(0 && "unreachable after exit_group");
}

int sys_wait(int *status) {
  // WEEK4 process api
  proc_t *cur = proc_curr();
  proc_t *leader = cur->group_leader ? cur->group_leader : cur;

  // 若没有任何子进程，直接返回 -1
  if (leader->child_num == 0) return -1;

  // 用信号量等待“至少一个子变僵尸”
  // 若已有僵尸：P 直接通过（value--）；若没有：P 会阻塞，等子 exit 时 V 唤醒
  sem_p(&leader->zombie_sem);

  // 走到这里，一定存在至少一个僵尸子
  proc_t *z = proc_findzombie(leader);
  assert(z && z->status == ZOMBIE);

  int pid = z->pid;
  if (status) *status = z->exit_code;

  // 回收僵尸进程的资源与 PCB 槽位
  proc_free(z);
  // 父进程子数减一
  if (leader->child_num > 0) leader->child_num--;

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
  proc_t *leader = cur->group_leader ? cur->group_leader : cur;
  leader->usems[id] = u;  // 资源挂到主线程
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
  proc_t *leader = cur->group_leader ? cur->group_leader : cur;
  leader->usems[sem_id] = NULL;
  return 0;
}

int sys_open(const char *path, int mode) {
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  
  int fd = proc_allocfile(cur);
  if (fd < 0) return -1;
  
  file_t *file = fopen(path, mode);
  if (!file) return -1;
  
  proc_t *leader = cur->group_leader ? cur->group_leader : cur;
  leader->files[fd] = file;
  
  return fd;
}

int sys_close(int fd) {
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  
  file_t *file = proc_getfile(cur, fd);
  if (!file) return -1;
  
  fclose(file);
  
  proc_t *leader = cur->group_leader ? cur->group_leader : cur;
  leader->files[fd] = NULL;
  
  return 0;
}

int sys_dup(int fd) {
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  
  file_t *file = proc_getfile(cur, fd);
  if (!file) return -1;
  
  int new_fd = proc_allocfile(cur);
  if (new_fd < 0) return -1;
  
  file_t *dup_file = fdup(file);
  if (!dup_file) return -1;
  
  proc_t *leader = cur->group_leader ? cur->group_leader : cur;
  leader->files[new_fd] = dup_file;
  
  return new_fd;
}

uint32_t sys_lseek(int fd, uint32_t off, int whence) {
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  
  file_t *file = proc_getfile(cur, fd);
  if (!file) return -1;
  
  return fseek(file, off, whence);
}

int sys_fstat(int fd, struct stat *st) {
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  
  file_t *file = proc_getfile(cur, fd);
  if (!file) return -1;
    
  if (file->type == TYPE_FILE) {
    st->type = itype(file->inode);
    st->size = isize(file->inode);
    st->node = ino(file->inode);
  } else if (file->type == TYPE_DEV) {
    st->type = TYPE_DEV;
    st->size = 0;
    st->node = 0;
  } else {
    return -1;
  }
  
  return 0;
}

// 是改变当前进程的cwd为path这一路径指向的目录，成功返回0，失败返回-1
int sys_chdir(const char *path) {
  // WEEK10-file
  if (!path) return -1;

  inode_t *ip = iopen(path, TYPE_NONE);
  Log("iopen_in_sys_chdir\n");
  if (!ip) return -1;
  if (itype(ip) != TYPE_DIR) {
    iclose(ip);
    return -1;
  }

  proc_t *cur = proc_curr();
  proc_t *leader = (cur && cur->group_leader) ? cur->group_leader : cur;
  if (!leader) {
    iclose(ip);
    return -1;
  }

  if (leader->cwd) {
    iclose(leader->cwd);
  }
  leader->cwd = ip;
  return 0;
}

int sys_unlink(const char *path) {
  return iremove(path);
}

// optional syscall

void *sys_mmap() {
  PD *pgdir = vm_curr();
  for (uintptr_t va = USR_MEM; va < VIR_MEM; va += PGSIZE) {
    PTE *pte = vm_walkpte(pgdir, va, 0);
    if (!pte || !pte->present) {
      // 为该虚拟页分配物理页并建立映射（用户可读写）
      vm_map(pgdir, va, PGSIZE, 7);
      return (void *)va;
    }
  }
  return NULL;  // 没有空位
}

void sys_munmap(void *addr) {
  PD *pgdir = vm_curr();
  uintptr_t va = (uintptr_t)addr & ~(PGSIZE - 1);
  vm_unmap(pgdir, va, PGSIZE);  // 内部会触发相应的 kfree/引用计数--
}

int sys_clone(int (*entry)(void*), void *stack, void *arg, void (*ret_entry)(void)){
  // 1) 分配一个新的控制块
  proc_t *cur = proc_curr();
  proc_t *leader = cur->group_leader;
  proc_t *th = proc_alloc();
  if (!th) return -1;

  // 2) 线程与进程组关系：共享同一进程（线程组）资源
  th->tgid = leader->tgid;
  th->group_leader = leader;
  th->thread_group = leader->thread_group; // 头插到线程链表
  leader->thread_group = th;
  leader->thread_num++;

  // 只有主线程的parent有效，普通线程parent设为NULL
  th->parent = NULL;

  // 同步一些进程级元数据（如brk），真实使用以leader为准
  th->brk = leader->brk;

  // 3) 线程共享地址空间：使用主线程的页表
  //    proc_alloc()里给th分配了独立pgdir，这里按要求改为共享leader->pgdir。
  //    注意：后续线程回收时，不能误释放共享pgdir；该策略在join/detach中处理。
  if (th->pgdir) {
    vm_teardown(th->pgdir);
  }
  th->pgdir = leader->pgdir;

  // 4) 构造用户栈：
  //    目标：从entry直接进入时，栈顶布局应为：
  //      [esp]     = ret_entry
  //      [esp + 4] = arg
  //    因此，我们先“压”arg，再“压”ret_entry，最终esp = stack - 8
  {
    uintptr_t va;

    // push arg
    va = (uintptr_t)stack - sizeof(uint32_t);
    uint32_t *pa_arg = (uint32_t *)vm_walk(leader->pgdir, va, 7);
    if (!pa_arg) return -1;
    *pa_arg = (uint32_t)(uintptr_t)arg;

    // push ret_entry
    va = (uintptr_t)stack - 2 * sizeof(uint32_t);
    uint32_t *pa_ret = (uint32_t *)vm_walk(leader->pgdir, va, 7);
    if (!pa_ret) return -1;
    *pa_ret = (uint32_t)(uintptr_t)ret_entry;

    // 5) 构造中断上下文：让线程从entry以用户态开始执行
    Context *ctx = th->ctx;
    memset(ctx, 0, sizeof(*ctx));
    ctx->cs = USEL(SEG_UCODE);
    ctx->ds = USEL(SEG_UDATA);
    ctx->ss = USEL(SEG_UDATA);
    ctx->eip = (uint32_t)(uintptr_t)entry;
    ctx->esp = (uint32_t)va; // 指向ret_entry
    ctx->eflags = 0x202;
  }

  // 6) 就绪
  proc_addready(th);
  return th->pid;
}

int sys_join(int tid, void **retval) {

  proc_t *caller = proc_curr();
  
  Log("[DEBUG] sys_join: caller=%d, tid=%d, retval=%p\n", 
      caller->pid, tid, retval);
  
  proc_t *target = pid2proc(tid);

  Log("[DEBUG] sys_join: pid2proc(%d) returned %p\n", tid, target);

  // 检查目标线程是否存在
  if (!target) return 3;  // ESRCH

  Log("[DEBUG] sys_join: target found, pid=%d, status=%d, joinable=%d\n",
    target->pid, target->status, target->joinable);

  // 不能 join 自己
  if (target == caller) return 3;  // ESRCH

  // 检查是否可以 join
  if (!target->joinable) return 3;  // ESRCH

  // 设置为不可 join（每个线程只能被 join 一次）
  target->joinable = 0;

  // 等待目标线程结束（P 操作会阻塞直到 target 退出时 V）
  sem_p(&target->join_sem);

  Log("[DEBUG] sys_join: thread %d finished, exit_code=%d, target->pid=%d\n",
    tid, target->exit_code, target->pid);

  // 设置返回值 - 直接写入用户空间（与 sys_wait 一致）
  if (retval) {
    Log("[DEBUG] sys_join: writing to retval=%p, value=%p\n", 
      retval, (void *)(uintptr_t)target->exit_code);
    *retval = (void *)(uintptr_t)target->exit_code;
  }
  return 0;
}

int sys_detach(int tid) {
  return thread_detach(tid);
}

int sys_kill(int pid, int signo) {
  // proc_t *target = pid2proc(pid);
  // if (!target) return -1;

  // // 只能 kill 进程（主线程），不能 kill 线程
  // if (target->group_leader != target) {
  //   return -1;  // 不是主线程
  // }

  // // 释放进程拥有的所有线程
  // for (proc_t *th = target->thread_group; th; ) {
  //   proc_t *next = th->thread_group;
  //   thread_free(th);
  //   th = next;
  // }
  // target->thread_group = NULL;
  // target->thread_num = 1;

  // // 标记为 ZOMBIE，退出码为 9（与 Linux 对齐）
  // proc_makezombie(target, 9);

  // // 如果杀死的进程正在运行，需要调度
  // if (target == proc_curr()) {
  //   INT(0x81);
  // }

  // return 0;

  // WEEK8-signal
  proc_t *target = pid2proc(pid);
  if (!target) return 3;                  // ESRCH

  if (signo < 0 || signo >= SIGNAL_NUM) return 22;  // EINVAL

  void (*handler)(int, proc_t *) = target->sigaction[signo];
  if (!handler) handler = handle_signal;

  if (signo == SIGSTOP || signo == SIGCONT || signo == SIGKILL) {
    handler(signo, target);
    return 0;
  }

  list_t *head = &target->sigpending_queue;
  for (list_t *node = head->next; node != head; node = node->next) {
    if ((int)(uintptr_t)node->ptr == signo) return 0;   // 已掛起就不重複入隊
  }
  list_enqueue(head, (void *)(uintptr_t)signo);
  return 0;
}

int sys_sigaction(int signo, const void *act, void **oldact){
  // WEEK8-signal: set new signal action handler
  if (signo < 0 || signo >= SIGNAL_NUM) return 22;           // EINVAL

  proc_t *proc = proc_curr();
  if (!proc) return -1;

  if (oldact) {
    *oldact = (void *)proc->sigaction[signo];
  }

  if (act) {
    proc->sigaction[signo] = (void (*)(int, proc_t *))act;
  } else {
    proc->sigaction[signo] = handle_signal;
  }
  return 0;
}

int sys_sigprocmask(int how, const int set, int *oldset){
  // WEEK8-signal: set new signal action handler
  if (how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK) return 22;

  proc_t *proc = proc_curr();
  if (!proc) return -1;

  if (oldset) {
    *oldset = proc->sigblocked;
  }

  const int unblockable = (1 << SIGSTOP) | (1 << SIGCONT) | (1 << SIGKILL);
  int mask = set & ~unblockable;

  switch (how) {
    case SIG_BLOCK:
      proc->sigblocked |= mask;
      break;
    case SIG_UNBLOCK:
      proc->sigblocked &= ~mask;
      break;
    case SIG_SETMASK:
      proc->sigblocked = mask;
      break;
  }

  proc->sigblocked &= ~unblockable;
  return 0;
}

int sys_cv_open() {
    // 创建条件变量，等价于创建一个初始值为0的用户信号量
  proc_t *cur = proc_curr();
  if (!cur) return -1;
  int id = proc_allocusem(cur);
  if (id < 0) return -1;

  usem_t *cv = usem_alloc(0); // 初始值为0，用作条件变量
  if (!cv) return -1;
  cur->usems[id] = cv;
  return id;
}

int sys_cv_wait(int cv_id, int sem_id) {
  // 释放互斥锁 sem_id，在条件变量 cv_id 上等待；醒来后重新获取 sem_id
  proc_t *cur = proc_curr();
  if (!cur) return -1;

  usem_t *cv = proc_getusem(cur, cv_id);
  usem_t *mutex = proc_getusem(cur, sem_id);
  if (!cv || !mutex) return -1;

  sem_v(&mutex->sem);  // 释放互斥锁
  sem_p(&cv->sem);     // 等待条件变量
  sem_p(&mutex->sem);  // 被唤醒后重新获得锁
  return 0;
}

int sys_cv_sig(int cv_id) {
  // 唤醒一个等待在该条件变量上的进程
  proc_t *cur = proc_curr();
  if (!cur) return -1;

  usem_t *cv = proc_getusem(cur, cv_id);
  if (!cv) return -1;

  sem_v(&cv->sem);
  return 0;
}

int sys_cv_sigall(int cv_id) {
  proc_t *cur = proc_curr();
  if (!cur) return -1;

  usem_t *cv = proc_getusem(cur, cv_id);
  if (!cv) return -1;

  // 当 sem->value < 0 时，表示有等待者
  while (cv->sem.value < 0) {
    sem_v(&cv->sem);
  }
  return 0;
}

int sys_cv_close(int cv_id) {
  // 关闭条件变量
  proc_t *cur = proc_curr();
  if (!cur) return -1;

  usem_t *cv = proc_getusem(cur, cv_id);
  if (!cv) return -1;

  usem_close(cv);
  cur->usems[cv_id] = NULL;
  return 0;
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

  // WEEK8-signal
  [SYS_sigaction] = sys_sigaction,
  [SYS_sigprocmask] = sys_sigprocmask,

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
