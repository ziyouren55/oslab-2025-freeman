#include "klib.h"
#include "cte.h"
#include "proc.h"

#define PROC_NUM 64

static __attribute__((used)) int next_pid = 1;

proc_t pcb[PROC_NUM];
static proc_t *curr = &pcb[0];

void init_proc() {
  // WEEK1: init proc status
  pcb[0].pid = 0;
  pcb[0].status = RUNNING;
  // WEEK2: add ctx and kstack for interruption
  pcb[0].kstack = (void *)(KER_MEM - PGSIZE);
  pcb[0].ctx = &pcb[0].kstack->ctx;
  // WEEK3: add pgdir
  pcb[0].pgdir = vm_curr();
  pcb[0].child_num = 0;
  pcb[0].parent = NULL;
  // WEEK5: semaphore
  sem_init(&pcb[0].zombie_sem, 0);

  // WEEK7-thread
  pcb[0].tgid = pcb[0].pid;
  pcb[0].thread_num = 1;
  pcb[0].group_leader = &pcb[0];
  pcb[0].thread_group = NULL;

  pcb[0].joinable = 1;
  pcb[0].detached = 0;
  sem_init(&pcb[0].join_sem, 0);

  // WEEK8-signal
  pcb[0].sigblocked = 0;
  for (int i = 0; i < SIGNAL_NUM; i++) {
    pcb[0].sigaction[i] = handle_signal;
  }
  list_init(&pcb[0].sigpending_queue);
  // Lab2-1, set status and pgdir
  // Lab2-4, init zombie_sem

  // WEEK10-file, set cwd
  pcb[0].cwd = iopen("/", TYPE_NONE);
  assert(pcb[0].cwd);
}

proc_t *proc_alloc() {
  // WEEK1: alloc a new proc, find a unused pcb from pcb[1..PROC_NUM-1], return NULL if no such one
  for(int i = 1;i < PROC_NUM;i++)
  {
    if(pcb[i].status == UNUSED)
    {
      proc_t *p = &pcb[i];
      memset(p, 0,sizeof(pcb[i]));

      p->status = UNINIT;
      p->pid = next_pid++;//todo:考虑要不要维护next_pid溢出

      // 1) 分配独立的页目录（复用低端恒等映射）
      // Log("proc_alloc_vm_alloc\n");
      p->pgdir = vm_alloc();                  // 失败可直接 panic 或返回 NULL，由你风格决定:contentReference[oaicite:8]{index=8}
      // Log("proc_alloc_vm_alloc-after\n");
      // 2) 分配独立内核栈（1 页），并把 ctx 指过去
      p->kstack = (kstack_t *)kalloc();       // 每个进程一页内核栈（用于中断/陷入）:contentReference[oaicite:9]{index=9}
      panic_on(p->kstack == NULL, "kstack alloc fail");
      // Log("proc_alloc_kalloc_after1\n");

      p->ctx = &p->kstack->ctx;

      p->parent = NULL;
      p->child_num = 0;
      sem_init(&p->zombie_sem,0);

      for (int i = 0; i < MAX_USEM; ++i) p->usems[i] = NULL;

      // WEEK7-thread
      p->tgid = p->pid;
      p->thread_num   = 1;
      p->group_leader = p;
      p->thread_group = NULL;

      p->joinable = 1;
      p->detached = 0;
      sem_init(&p->join_sem, 0);

      // WEEK8-signal
      p->sigblocked = 0;
      for (int i = 0; i < SIGNAL_NUM; i++) {
        p->sigaction[i] = handle_signal;
      }
      list_init(&p->sigpending_queue);

      // WEEK9-file
      for (int i = 0; i < MAX_UFILE; i++) {
        p->files[i] = NULL;
      }

      // WEEK10-file
      p->cwd = NULL;

      return &pcb[i];
    }
  }

  return NULL;
}

void proc_free(proc_t *proc) {
  // WEEK3-virtual-memory: free proc's pgdir and kstack and mark it UNUSED
  proc_t *p = proc;


  if (p->pgdir) {
    vm_teardown(p->pgdir);
    p->pgdir = NULL;
  }
  // 2) 回收内核栈
  if (p->kstack) {
    kfree(p->kstack);
    p->kstack = NULL;
  }
  // 3) 清理上下文指针等元数据
  p->ctx       = NULL;
  p->pid       = -1;
  p->brk       = 0;
  p->exit_code = 0;
  p->parent    = NULL;
  p->child_num = 0;

  // WEEK8-signal
  while(!list_empty(&p->sigpending_queue)){
    list_dequeue(&p->sigpending_queue);
  }
  list_init(&p->sigpending_queue);
  p->sigblocked = 0;
  for (int i = 0; i < SIGNAL_NUM; i++) {
    p->sigaction[i] = handle_signal;
  }

  // 4) 最后把状态置 UNUSED，释放 PCB 槽位
  p->status = UNUSED;
}

proc_t *proc_curr() {
  return curr;
}

void proc_run(proc_t *proc) {
  // WEEK1: start os
  proc->status = RUNNING;
  curr = proc;
  set_cr3(proc->pgdir);
  set_tss(KSEL(SEG_KDATA), (uint32_t)STACK_TOP(proc->kstack));
  // WEEK8-signal
  do_signal(proc);
  irq_iret(proc->ctx);
}

void proc_addready(proc_t *proc) {
  // WEEK4-process-api: mark proc READY
  proc->status = READY;
}

void proc_yield() {
  // WEEK4-process-api: mark curr proc READY, then int $0x81
  curr->status = READY;
  INT(0x81);
}

//复制当前进程的地址空间和上下文的状态到proc这个进程中
void proc_copycurr(proc_t *proc) {
  // WEEK4-process-api: copy curr proc
  // WEEK5-semaphore: dup opened usems
  // Lab3-1: dup opened files
  // Lab3-2: dup cwd
  // 1) 基准信息
  proc_t *caller = proc_curr();
  proc_t *parent = caller->group_leader ? caller->group_leader : caller;

  // 2) 复制用户地址空间：把父进程在 [PHY_MEM, USR_MEM) 已映射的页
  //    按相同权限逐页克隆到 child->pgdir
  vm_copycurr(proc->pgdir);

  // 3) 复制“返回用户态”的中断上下文（保存在各自内核栈顶的 Context）
  *proc->ctx = caller->kstack->ctx;//notify:这里引发了bug，详见issue
  proc->ctx->eax = 0;           // 子进程从 fork 返回 0

  // 4) 复制与进程内存相关的元数据（如 brk）
  proc->brk = parent->brk;

  // 5) 父子关系
  proc->parent = parent;
  parent->child_num++;

  // 6) sem拷贝/增加引用值
  for (int i = 0; i < MAX_USEM; ++i) {
    proc->usems[i] = parent->usems[i];
    if (proc->usems[i]) usem_dup(proc->usems[i]);
  }

  // WEEK9-file
  for (int i = 0; i < MAX_UFILE; i++) {
    file_t *f = parent->files[i];
    if (f) {
      proc->files[i] = fdup(f);
    }
  }

  // WEEK10-file
  proc->cwd = parent->cwd ? idup(parent->cwd) : NULL;
}

void proc_makezombie(proc_t *proc, int exitcode) {
  // WEEK4-process-api: mark proc ZOMBIE and record exitcode, set children's parent to NULL

  // WEEK5-semaphore: release parent's semaphore

  // Lab3-1: close opened files
  // Lab3-2: close cwd
  proc->status    = ZOMBIE;
  proc->exit_code = exitcode;

  // WEEK10-file
  if (proc->cwd) {
    iclose(proc->cwd);
    proc->cwd = NULL;
  }

  // 2) 孤儿处理（必做版本：把所有孩子的 parent 置 NULL）
  for (int i = 0; i < PROC_NUM; i++) {
    if (pcb[i].status != UNUSED && pcb[i].parent == proc) {
      pcb[i].parent = NULL;
    }
  }

  //清空usems
  for (int i = 0; i < MAX_USEM; ++i) {
    if (proc->usems[i]) {
      usem_close(proc->usems[i]);
      proc->usems[i] = NULL;
    }
  }

  // WEEK9-file
  for (int i = 0; i < MAX_UFILE; i++) {
    if (proc->files[i]) {
      fclose(proc->files[i]);
      proc->files[i] = NULL;
    }
  }

  //唤醒父进程
  if (proc->parent) {
  sem_v(&proc->parent->zombie_sem);
  }

  // WEEK7-thread: 如果是孤儿进程，交给内核回收
  // 但是，未 detach 的线程即使 parent 为 NULL，也不应该交给内核回收
  // 它们应该等待主线程通过 join 来回收
  if (!proc->parent) {
    proc_t *leader = proc->group_leader ? proc->group_leader : proc;
    // 只有当它是进程（主线程）或者是 detach 的线程时，才交给内核回收
    if (proc == leader || proc->detached) {
      proc_set_kernel_parent(proc);
    }
    // 否则（未 detach 的普通线程），不设置 kernel parent，等待 join 回收
  }

  // WEEK7-thread: 唤醒等待join的线程
  sem_v(&proc->join_sem);
}

proc_t *proc_findzombie(proc_t *proc) {
  // WEEK4-process-api: find a ZOMBIE whose parent is proc, return NULL if none
  for (int i = 0; i < PROC_NUM; i++) {
    if (pcb[i].status == ZOMBIE && pcb[i].parent == proc) {
      return &pcb[i];
    }
  }
  return NULL;
}

void proc_block() {
  // WEEK4-process-api: mark curr proc BLOCKED, then int $0x81
  curr->status = BLOCKED;
  INT(0x81);
}

int proc_allocusem(proc_t *proc) {
  // WEEK5: find a free slot in proc->usems, return its index, or -1 if none
  proc_t *leader = proc && proc->group_leader ? proc->group_leader : proc;
  if (!leader) return -1;
  for (int id = 0; id < MAX_USEM; ++id) {
    if (leader->usems[id] == NULL) return id;
  }
  return -1; // 编号空间满
}

usem_t *proc_getusem(proc_t *proc, int sem_id) {
  // WEEK5: return proc->usems[sem_id], or NULL if sem_id out of bound
  proc_t *leader = proc && proc->group_leader ? proc->group_leader : proc;
  if (!leader || sem_id < 0 || sem_id >= MAX_USEM) return NULL;
  return leader->usems[sem_id];
}

int proc_allocfile(proc_t *proc) {
  // Lab3-1: find a free slot in proc->files, return its index, or -1 if none
  proc_t *leader = (proc && proc->group_leader) ? proc->group_leader : proc;
  if (!leader) return -1;
  for (int fd = 0; fd < MAX_UFILE; fd++) {
    if (leader->files[fd] == NULL) return fd;
  }
  return -1;
}

file_t *proc_getfile(proc_t *proc, int fd) {
  // Lab3-1: return proc->files[fd], or NULL if fd out of bound
  proc_t *leader = (proc && proc->group_leader) ? proc->group_leader : proc;
  if (!leader) return NULL;
  if (fd < 0 || fd >= MAX_UFILE) return NULL;
  return leader->files[fd];
}

void schedule(Context *ctx) {
  // WEEK4-process-api: save ctx to curr->ctx, then find a READY proc and run it
  proc_t *curr = proc_curr();
  curr->ctx = (void *)ctx;

// 2) 在线内轮询找下一个 READY 的进程（从 c 的后一项开始）
  proc_t *next = curr;
  int cur_idx = (int)(curr - pcb);                  // c 在 pcb[] 中的下标
  if (cur_idx < 0 || cur_idx >= PROC_NUM) cur_idx = 0;  // 兜底

  for (int step = 1; step <= PROC_NUM; ++step) {
    int idx = (cur_idx + step) % PROC_NUM;
    proc_t *p = &pcb[idx];
    if (p != curr && p->status == READY) {
      next = p;
      break;
    }
  }

  // 3) 没有可切换对象：继续当前（iret 回到 int$0x81 的下一条）
  if (next == curr) {
    curr->status = RUNNING;
    // Log("running");
    return;
  }

  // 4) 切换到 next：标记 RUNNING，然后用它的 ctx 直接 iret（不返回）
  next->status = RUNNING;
  proc_run(next);   // 内部已 set_cr3 / set_tss / irq_iret；不会返回

  __builtin_unreachable();
}


void thread_free(proc_t *thread) {
  if (!thread) return;

  proc_t *leader = thread->group_leader ? thread->group_leader : thread;

  // 不在这里回收 leader（leader 代表进程，资源都挂在 leader）
  if (thread == leader) return;

  // 从 leader 的线程链表中摘除
  proc_t **pp = &leader->thread_group;
  while (*pp) {
    if (*pp == thread) {
      *pp = thread->thread_group;  // 跳过当前节点
      break;
    }
    pp = &(*pp)->thread_group;
  }

  // 线程数减一（保护性写法）
  if (leader->thread_num > 0) leader->thread_num--;

  // WEEK8-signal
  while(!list_empty(&thread->sigpending_queue)){
    list_dequeue(&thread->sigpending_queue);
  }
  list_init(&thread->sigpending_queue);
  thread->sigblocked = 0;
  for (int i = 0; i < SIGNAL_NUM; i++) {
    thread->sigaction[i] = handle_signal;
  }

  // 回收该线程的内核栈与清理控制块；不动 pgdir/usems 等进程资源
  if (thread->kstack) {
    kfree(thread->kstack);
    thread->kstack = NULL;
  }

  thread->ctx          = NULL;
  thread->parent       = NULL;
  thread->child_num    = 0;
  thread->exit_code    = 0;

  // 线程归属信息清空
  thread->tgid         = 0;
  thread->group_leader = NULL;
  thread->thread_group = NULL;

  // 不释放线程的 pgdir（与 leader 共享）
  // 将 PCB 槽位标记为空闲
  thread->pid    = -1;
  thread->status = UNUSED;
}

int thread_detach(int tid) {
  proc_t *thread = pid2proc(tid);
  if (!thread) return -1;

  // 只能 detach 线程，不能 detach 主线程（进程）
  if (thread->group_leader && thread->group_leader == thread) {
    return -1;  // 主线程不能被 detach
  }

  thread->detached = 1;
  thread->joinable = 0;  // detach 后不能再 join
  return 0;
}

void proc_set_kernel_parent(proc_t *proc) {
  proc_t *kernel = &pcb[0];  // 内核进程是 pcb[0]
  proc->parent = kernel;
  kernel->child_num++;
}

proc_t *pid2proc(int pid) {
  Log("[DEBUG] pid2proc: searching for pid=%d\n", pid);
  for (int i = 0; i < PROC_NUM; i++) {
    if (pcb[i].pid == pid) {
      Log("[DEBUG] pid2proc: found pid=%d at pcb[%d], status=%d\n", 
          pid, i, pcb[i].status);
      return &pcb[i];
    }
  }
  Log("[DEBUG] pid2proc: pid=%d not found\n", pid);
  return NULL;
}

void do_signal(proc_t *proc) {
  if (!proc) return;

  list_t *head = &proc->sigpending_queue;
  for (list_t *node = head->next; node != head; node = node->next) {
    int signo = (int)(uintptr_t)node->ptr;
    if (signo < 0 || signo >= SIGNAL_NUM) {
      list_t *bad = node;
      node = node->prev;
      list_remove(head, bad);
      continue;
    }
    if ((proc->sigblocked >> signo) & 1) continue;

    list_remove(head, node);
    void (*handler)(int, proc_t *) = proc->sigaction[signo];
    if (!handler) handler = handle_signal;
    handler(signo, proc);
    break;
  }
}

void handle_signal(int signo, proc_t *proc) {
  assert(signo >= 0 && signo < SIGNAL_NUM);
  switch (signo) {
    case SIGSTOP:
      proc->status = BLOCKED;
      if (proc == proc_curr()) {
        INT(0x81);
      }
      break;
    case SIGCONT:
      if(proc->status == BLOCKED) {
        proc_addready(proc);
      }
      break;
    case SIGKILL:
      proc_t *leader = proc->group_leader ? proc->group_leader : proc;
      for (proc_t *th = leader->thread_group; th; ) {
        proc_t *next = th->thread_group;
        thread_free(th);
        th = next;
      }
      leader->thread_group = NULL;
      leader->thread_num = 1;
      proc_makezombie(leader, 9);   // 与先前版本一致

      proc_t *current = proc_curr();
      if (current == leader || current->group_leader == leader) {
        INT(0x81);
      }
      break;
    case SIGUSR1:
      printf("Signal SIGUSR1 in proc %d is not defined.\n", proc_curr()->tgid);
      break;
    case SIGUSR2:
      printf("Signal SIGUSR2 in proc %d is not defined.\n", proc_curr()->tgid);
      break;
    case SIGUSR3:
      printf("Signal SIGUSR3 in proc %d is not defined.\n", proc_curr()->tgid);
      break;
    default:
      printf("Received an invalid signal number: %d\n", signo);
      panic("Signal error");
      break;
  }
}