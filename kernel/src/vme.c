#include "klib.h"
#include "vme.h"
#include "proc.h"


#ifndef KALLOC_POISON
#define KALLOC_POISON    1   // 释放时写毒 0xCC（建议调试期开）
#endif

#ifndef KALLOC_PTE_GUARD
#define KALLOC_PTE_GUARD 0   // 空闲页 P=0（访问即 #PF），稳定后再开
#endif


static TSS32 tss;

void init_gdt() {
  static SegDesc gdt[NR_SEG];
  gdt[SEG_KCODE] = SEG32(STA_X | STA_R,   0,     0xffffffff, DPL_KERN);
  gdt[SEG_KDATA] = SEG32(STA_W,           0,     0xffffffff, DPL_KERN);
  gdt[SEG_UCODE] = SEG32(STA_X | STA_R,   0,     0xffffffff, DPL_USER);
  gdt[SEG_UDATA] = SEG32(STA_W,           0,     0xffffffff, DPL_USER);
  gdt[SEG_TSS]   = SEG16(STS_T32A,     &tss,  sizeof(tss)-1, DPL_KERN);
  set_gdt(gdt, sizeof(gdt[0]) * NR_SEG);
  set_tr(KSEL(SEG_TSS));
}

void set_tss(uint32_t ss0, uint32_t esp0) {
  tss.ss0 = ss0;
  tss.esp0 = esp0;
}

static PD kpd;
static PT kpt[PHY_MEM / PT_SIZE] __attribute__((used));

typedef union FreePage {
  union FreePage *next;
  uint8_t _pad[PGSIZE];
} FreePage;

static FreePage *free_list = NULL;

static inline PTE* pte_of_pa(uint32_t pa) {
  return &kpt[ADDR2DIR(pa)].pte[ADDR2TBL(pa)];
}


static inline void guard_mark_free(uint32_t pa) {
#ifdef KALLOC_POISON
  memset((void *)pa, 0xCC, PGSIZE);   // 只写毒，不清 P、不刷 TLB
#else
  (void)pa;
#endif
}

static inline void guard_mark_used(uint32_t pa) {
#ifdef KALLOC_PTE_GUARD
  pte_of_pa(pa)->val |= (PTE_P | PTE_W);
  set_cr3(vm_curr());
#else
  (void)pa;
#endif
}
// WEEK3-virtual-memory

void init_page() {
  extern char end;
  panic_on((size_t)(&end) >= KER_MEM - PGSIZE, "Kernel too big (MLE)");
  static_assert(sizeof(PTE) == 4, "PTE must be 4 bytes");
  static_assert(sizeof(PDE) == 4, "PDE must be 4 bytes");
  static_assert(sizeof(PT) == PGSIZE, "PT must be one page");
  static_assert(sizeof(PD) == PGSIZE, "PD must be one page");


  // WEEK3-virtual-memory: init kpd and kpt, identity mapping of [0 (or 4096), PHY_MEM)
  for (int i = 0; i < NR_PDE; i++) kpd.pde[i].val = 0;

  const int NR_KPT = PHY_MEM / PT_SIZE;
  for (int i = 0; i < NR_KPT; i++) {
    // 注意：等号左边必须是 .val；宏里会自动加 PTE_P
    kpd.pde[i].val = MAKE_PDE(&kpt[i], PTE_W);              // PDE 指向 kpt[i]
    for (int j = 0; j < NR_PTE; j++) {
      uint32_t va = (i << DIR_SHIFT) | (j << TBL_SHIFT);
      kpt[i].pte[j].val = MAKE_PTE(va, PTE_W);              // PTE 恒等到物理页
    }
  }

  kpt[0].pte[0].val = 0;
  set_cr3(&kpd);
  set_cr0(get_cr0() | CR0_PG);


  // WEEK3-virtual-memory: init free memory at [KER_MEM, PHY_MEM), a heap for kernel
  /* ========== 任务2 TODO #1：初始化内核堆（空闲页链表） ========== */
  free_list = NULL;
for (uint32_t pa = KER_MEM; pa + PGSIZE <= PHY_MEM; pa += PGSIZE) {
  FreePage *pg = (FreePage *)pa;

  guard_mark_free(pa);          // 1) 写毒
  pg->next = free_list;         // 2) 连接链表（此时 P 仍=1，安全）
  free_list = pg;

#ifdef KALLOC_PTE_GUARD
  pte_of_pa(pa)->val &= ~PTE_P; // 3) 清 P（不立刻刷）
#endif
}
#ifdef KALLOC_PTE_GUARD
set_cr3(&kpd);                  // 4) 批量改完统一刷一次 TLB
#endif
}

void *kalloc() {
  // WEEK3-virtual-memory: alloc a page from kernel heap, abort when heap empty
  panic_on(free_list == NULL, "kalloc: out of kernel pages");

  FreePage *pg = free_list;
  Log("kalloc_freelist_before\n");
  
  Log("kalloc_freelist_after\n");

  uint32_t pa = (uint32_t)pg;
  guard_mark_used(pa);             // 若启用 P 位防护：先开 P=1|W 并刷新 TLB
  // 可选：为防“脏数据泄露”，把新页清 0；调试期也可以保留 0xCC 让错误更明显
  // memset(pg, 0, PGSIZE);

  free_list = pg->next;
  Log("kalloc_guard-after\n");
  return (void *)pg;
}

void kfree(void *ptr) {
  // WEEK3-virtual-memory: free a page to kernel heap
  // you can just do nothing :)
  uint32_t pa = (uint32_t)ptr;
  // 基本健壮性检查
  panic_on((pa & (PGSIZE - 1)) != 0, "kfree: ptr not page-aligned");
  panic_on(pa < KER_MEM || pa >= PHY_MEM, "kfree: ptr out of kernel heap range");

  FreePage *pg = (FreePage *)pa;

  guard_mark_free(pa);          // 1) 写毒
  pg->next = free_list;         // 2) 连接链表
  free_list = pg;

#ifdef KALLOC_PTE_GUARD
  pte_of_pa(pa)->val &= ~PTE_P; // 3) 清 P
  set_cr3(vm_curr());                // 4) 单页释放：当场刷 TLB
#endif
}

PD *vm_alloc() {
  // WEEK3-virtual-memory: alloc a new pgdir, map memory under PHY_MEM identityly
  PD *pgdir = (PD *)kalloc();
  Log("vm_alloc_kalloc-after\n");
  panic_on(pgdir == NULL, "vm_alloc: no mem");
  memset(pgdir, 0, PGSIZE);

  const int NR_KPT = PHY_MEM / PT_SIZE;
  for (int i = 0; i < NR_KPT; i++) {
    pgdir->pde[i].val = MAKE_PDE(&kpt[i], PTE_W);
  }
  // 其余 PDE 清零（memset 已做）

  return pgdir;  // 按讲义：返回“带内核映射”的空白用户页目录
  // ref: “返回一个用户页目录，并映射 [0, PHY_MEM) 的恒等映射” :contentReference[oaicite:3]{index=3}
}

void vm_teardown(PD *pgdir) {
  // WEEK3-virtual-memory: free all pages mapping above PHY_MEM in pgdir, then free itself
  // you can just do nothing :)
  const int NR_KPT = PHY_MEM / PT_SIZE;
  for (int di = NR_KPT; di < NR_PDE; di++) {
    PDE *pde = &pgdir->pde[di];
    if (pde->val & PTE_P) {
      PT *pt = PDE2PT(*pde);
      for (int ti = 0; ti < NR_PTE; ti++) {
        PTE *pte = &pt->pte[ti];
        if (pte->val & PTE_P) {
          void *page = PTE2PG(*pte);
          pte->val = 0;
          kfree(page);
        }
      }
      pde->val = 0;
      kfree(pt);
    }
  }
  kfree(pgdir);
}

PD *vm_curr() {
  return (PD*)PAGE_DOWN(get_cr3());
}

//返回pgdir这一页目录下，指向va这一虚拟地址对应的PTE的指针
PTE *vm_walkpte(PD *pgdir, size_t va, int prot) {
  // WEEK3-virtual-memory: return the pointer of PTE which match va
  // if not exist (PDE of va is empty) and prot&1, alloc PT and fill the PDE
  // if not exist (PDE of va is empty) and !(prot&1), return NULL
  // remember to let pde's prot |= prot, but not pte
  assert((prot & ~7) == 0);
  int di = ADDR2DIR(va);
  int ti = ADDR2TBL(va);

  PDE *pde = &pgdir->pde[di];
  if (!(pde->val & PTE_P)) {
    if ((prot & 1) == 0) {        // 不允许创建
      return NULL;
    }
    // 懒分配一页页表，并清零
    PT *newpt = (PT *)kalloc();
    panic_on(newpt == NULL, "vm_walkpte: no PT mem");
    memset(newpt, 0, PGSIZE);
    // 用 prot 作为 PDE 的标志位（并置 P=1）
    pde->val = MAKE_PDE(newpt, prot & 7);
  } else {
    if (prot) pde->val |= (prot & 7);   // 完整权限实现：PDE |= prot（可选）
  }

  PT *pt = PDE2PT(*pde);
  return &pt->pte[ti];
}

//返回pgdir这一页目录下，va这一虚拟地址对应的物理地址，如果没有被映射返回NULL
void *vm_walk(PD *pgdir, size_t va, int prot) {
  // WEEK3-virtual-memory: translate va to pa
  // if prot&1 and prot voilation ((pte->val & prot & 7) != prot), call vm_pgfault
  // if va is not mapped and !(prot&1), return NULL
  // 1) 找到 PTE：不创建（prot==0 的“探测”语义要靠这一点）
  PTE *pte = vm_walkpte(pgdir, va, 0);
  if (pte == NULL || !(pte->val & PTE_P)) {
    // 没有页表或该页未映射
    if (prot & 1) {                 // 调用方“要求存在”
      vm_pgfault(va, /*errcode*/0); // 触发异常（也可返回 NULL，看你实现选择）
    }
    return NULL;                    // 仅探测时：返回空
  }

  // 2) 可选权限检查（当调用方“要求存在”时才检查）
  //    注意：只检查 PTE 位已经足够用；做得更严格可以把 PDE 位也 AND 上
  if ((prot & 1) && ((pte->val & (prot & 7)) != (prot & 7))) {
    // 例：用户写需要 U=1 且 W=1；用户读需要 U=1；只内核访问只需 P=1
    vm_pgfault(va, /*errcode*/0);
  }

  // 3) 组成物理地址：页框 | 页内偏移
  uintptr_t pa = (uintptr_t)PTE2PG(*pte) | ADDR2OFF(va);
  return (void *)pa;
}

//在pgdir这一页目录下，添加虚拟地址[PAGE_DOWN(va), PAGE_UP(va+len))这一范围的映射，对应物理页通过调用kalloc分配，要求设置这些页的权限为prot。
void vm_map(PD *pgdir, size_t va, size_t len, int prot) {
  // WEEK3-virtual-memory: map [PAGE_DOWN(va), PAGE_UP(va+len)) at pgdir, with prot
  // if have already mapped pages, just let pte->prot |= prot
  assert(prot & PTE_P);
  assert((prot & ~7) == 0);
  size_t start = PAGE_DOWN(va);
  size_t end = PAGE_UP(va + len);
  assert(end >= start);

  for (size_t a = start; a < end; a += PGSIZE) {
    PTE *pte = vm_walkpte(pgdir, a, prot & 7);
    panic_on(pte == NULL, "vm_map: no pte");
    if (pte->val & PTE_P) {
      // 已映射：如果做完整权限，就 pte->val |= prot；否则忽略
      pte->val |= (prot & 7);
    } else {
      void *page = kalloc();
      panic_on(page == NULL, "vm_map: no page");
      // 可选：清 0，避免脏数据泄露
      // memset(page, 0, PGSIZE);
      pte->val = MAKE_PTE(page, prot & 7);
    }
  }
}

//在pgdir这一页目录下，取消[va, va+len)这一范围的映射，并且kfree掉它们映射的物理页。
void vm_unmap(PD *pgdir, size_t va, size_t len) {
  // WEEK3-virtual-memory: unmap and free [va, va+len) at pgdir
  // you can just do nothing :)
  //assert(ADDR2OFF(va) == 0);
  //assert(ADDR2OFF(len) == 0);
  size_t start = va;  // 调用者保证页对齐
  size_t end   = va + len;

  for (size_t a = start; a < end; a += PGSIZE) {
    PTE *pte = vm_walkpte(pgdir, a, 0);
    if (pte && (pte->val & PTE_P)) {
      void *page = PTE2PG(*pte);
      pte->val = 0;
      kfree(page);
    }
  }
  if (pgdir == vm_curr()) set_cr3(vm_curr());
}

// 复制“当前进程”的用户区 [PHY_MEM, USR_MEM) 到新页目录 pgdir
void vm_copycurr(PD *pgdir) {
  // WEEK4-process-api: copy memory mapped in curr pd to pgdir
  PD *src = vm_curr();

  for (size_t va = PHY_MEM; va < USR_MEM; va += PGSIZE) {
    // 1) 在当前(父)页目录中探测该虚拟页是否已映射
    PTE *src_pte = vm_walkpte(src, va, 0);
    if (!src_pte || !(src_pte->val & PTE_P)) continue;

    // 2) 按“相同权限”在子页目录建立映射（vm_map 会新分配物理页）
    int prot = src_pte->val & 7;            // 低 3 位: P/W/U
    vm_map(pgdir, va, PGSIZE, prot);

    // 3) 找到子进程该 VA 的 PTE，取其物理页地址
    PTE *dst_pte = vm_walkpte(pgdir, va, 0);
    panic_on(!dst_pte || !(dst_pte->val & PTE_P), "vm_copycurr: bad dst pte");

    void *dst_pa = PTE2PG(*dst_pte);

    // 4) 逐页拷贝内容：源直接用父进程的 VA（当前 CR3），目的用物理地址（内核恒等映射）
    memcpy(dst_pa, (void *)va, PGSIZE);
  }
}

void vm_pgfault(size_t va, int errcode) {
  printf("pagefault @ 0x%p, errcode = %d\n", va, errcode);
  panic("pgfault");
}

void *mmio_map_region(uint32_t pa, uint32_t size){
  // WEEK12-network
  // Reserve size bytes in the DEVSPACE region.
  // Return the base of the reserved region. size does *not*
  // have to be multiple of PGSIZE.
  return (void*)pa;
}