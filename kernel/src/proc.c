#include "klib.h"
#include "cte.h"
#include "proc.h"

#define PROC_NUM 64

static __attribute__((used)) int next_pid = 1;

proc_t pcb[PROC_NUM];
static proc_t *curr = &pcb[0];

void init_proc() {
  // WEEK1: init proc status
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
  // Lab2-1, set status and pgdir
  // Lab2-4, init zombie_sem
  // Lab3-2, set cwd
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
      Log("proc_alloc_vm_alloc\n");
      p->pgdir = vm_alloc();                  // 失败可直接 panic 或返回 NULL，由你风格决定:contentReference[oaicite:8]{index=8}
      Log("proc_alloc_vm_alloc-after\n");
      // 2) 分配独立内核栈（1 页），并把 ctx 指过去
      p->kstack = (kstack_t *)kalloc();       // 每个进程一页内核栈（用于中断/陷入）:contentReference[oaicite:9]{index=9}
      panic_on(p->kstack == NULL, "kstack alloc fail");
      Log("proc_alloc_kalloc_after1\n");

      p->ctx = &p->kstack->ctx;

      p->parent = NULL;
      p->child_num = 0;
      sem_init(&p->zombie_sem,0);

      for (int i = 0; i < MAX_USEM; ++i) p->usems[i] = NULL;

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
  proc_t *parent = proc_curr();

  // 2) 复制用户地址空间：把父进程在 [PHY_MEM, USR_MEM) 已映射的页
  //    按相同权限逐页克隆到 child->pgdir
  vm_copycurr(proc->pgdir);

  // 3) 复制“返回用户态”的中断上下文（保存在各自内核栈顶的 Context）
  *proc->ctx = parent->kstack->ctx;//notify:这里引发了bug，详见issue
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
}

void proc_makezombie(proc_t *proc, int exitcode) {
  // WEEK4-process-api: mark proc ZOMBIE and record exitcode, set children's parent to NULL

  // WEEK5-semaphore: release parent's semaphore

  // Lab3-1: close opened files
  // Lab3-2: close cwd
  proc->status    = ZOMBIE;
  proc->exit_code = exitcode;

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

  //唤醒父进程
  if (proc->parent) {
  sem_v(&proc->parent->zombie_sem);
  }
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
  for (int id = 0; id < MAX_USEM; ++id) {
    if (proc->usems[id] == NULL) return id;
  }
  return -1; // 编号空间满
}

usem_t *proc_getusem(proc_t *proc, int sem_id) {
  // WEEK5: return proc->usems[sem_id], or NULL if sem_id out of bound
  if (!proc || sem_id < 0 || sem_id >= MAX_USEM) return NULL;
  return proc->usems[sem_id];
}

int proc_allocfile(proc_t *proc) {
  // Lab3-1: find a free slot in proc->files, return its index, or -1 if none
  TODO();
}

file_t *proc_getfile(proc_t *proc, int fd) {
  // Lab3-1: return proc->files[fd], or NULL if fd out of bound
  TODO();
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
