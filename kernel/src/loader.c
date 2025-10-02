#include "klib.h"
#include "vme.h"
#include "cte.h"
#include "loader.h"
#include "disk.h"
#include "fs.h"
#include <elf.h>

uint32_t load_elf(PD *pgdir, const char *name) {
  Elf32_Ehdr elf;
  Elf32_Phdr ph;
  inode_t *inode = iopen(name, TYPE_NONE);
  if (!inode) return -1;
  iread(inode, 0, &elf, sizeof(elf));
  if (*(uint32_t*)(&elf) != 0x464c457f) { // check ELF magic number
    iclose(inode);
    return -1;
  }

  // WEEK3-virtual-memory: Restore cr3 for convenient loading
  PD *old = vm_curr();          // 记住当前页目录
  set_cr3(pgdir);               // 切到目标地址空间（低端 [0,PHY_MEM) 恒等映射保证不会跑飞）:contentReference[oaicite:1]{index=1}

  for (int i = 0; i < elf.e_phnum; ++i) {
    iread(inode, elf.e_phoff + i * sizeof(ph), &ph, sizeof(ph));
    if (ph.p_type == PT_LOAD) {
      // WEEK1: Load segment to physical memory 
      int prot = (ph.p_flags & PF_W) ? 7 : 5;               // 写段=7，只读段=5
      Log("vm_map_in_for\n");
      vm_map(pgdir, (size_t)ph.p_vaddr, (size_t)ph.p_memsz, prot);
      set_cr3(pgdir);
      Log("vm_map_in_for2\n");

      iread(inode, ph.p_offset, (void*)(uintptr_t)ph.p_vaddr, ph.p_filesz);
      Log("vm_map_in_for3\n");
      memset((void*)(uintptr_t)(ph.p_vaddr + ph.p_filesz), 0, ph.p_memsz - ph.p_filesz);


      // WEEK3-virtual-memory: Load segment to virtual memory
      //todo
    }
  }
  
  // TODO: WEEK3-virtual-memory alloc stack memory in pgdir
  // WEEK3-virtual-memory: reset cr3
  // ==== 栈：仍按讲义补一页 [USR_MEM-PGSIZE, USR_MEM)，prot=7 ====
  
  vm_map(pgdir, USR_MEM - PGSIZE, PGSIZE, 7);

  // ==== 切回原来的页目录 ====
  set_cr3(old);

  iclose(inode);
  return elf.e_entry;
}

#define MAX_ARGS_NUM 31

uint32_t load_arg(PD *pgdir, char *const argv[]) {
  // WEEK2: Load argv to user stack directly in physical address
  char *stack_top = (char*)vm_walk(pgdir, USR_MEM - PGSIZE, 7) + PGSIZE;
  // char *stack_top = (char*)vm_walk(pgdir, USR_MEM - PGSIZE, 7) + PGSIZE; // change to me in WEEK3-virtual-memory

  size_t argv_va[MAX_ARGS_NUM + 1];
  int argc;
  for (argc = 0; argv && argv[argc]; ++argc) {
    assert(argc < MAX_ARGS_NUM);
    // WEEK2-interrupt: push the string of argv[argc] to stack, record its va to argv_va[argc]
    // WEEK3-virtual-memory: start virtual memory mechanism
    size_t len = strlen(argv[argc]) + 1;
    stack_top -= len;
    strcpy(stack_top, argv[argc]);
    argv_va[argc] = USR_MEM - PGSIZE + ADDR2OFF(stack_top);

  }
  argv_va[argc] = 0; // set last argv NULL
  stack_top -= ADDR2OFF(stack_top) % 4; // align to 4 bytes
  for (int i = argc; i >= 0; --i) {
    // push the address of argv_va[argc] to stack to make argv array
    stack_top -= sizeof(size_t);
    *(size_t*)stack_top = argv_va[i];
  }

  // WEEK2-interrupt: push the address of the argv array as argument for _start
  // WEEK3-virtual-memory: start virtual memory mechanism
  {
    size_t argv_ptr = (size_t)(USR_MEM - PGSIZE + ADDR2OFF(stack_top));
    stack_top -= sizeof(size_t); // 指向_start的第二个参数char *argv[]
    *(size_t *)stack_top = argv_ptr;
  }
   
  // push argc as argument for _start
  stack_top -= sizeof(size_t);
  *(size_t*)stack_top = argc;
  stack_top -= sizeof(size_t); // a hole for return value (useless but necessary)

  return (uint32_t)(USR_MEM - PGSIZE + ADDR2OFF(stack_top)); 
  // return USR_MEM - PGSIZE + ADDR2OFF(stack_top); // change to me in WEEK3-virtual-memory
}

int load_user(PD *pgdir, Context *ctx, const char *name, char *const argv[]) {
  size_t eip = load_elf(pgdir, name);
  Log("load_user\n");
  if (eip == -1) return -1;
  ctx->cs = USEL(SEG_UCODE);
  ctx->ds = USEL(SEG_UDATA);
  ctx->eip = eip;
  // TODO: WEEK2 init ctx->ss and esp
  ctx->ss = USEL(SEG_UDATA);
  ctx->esp = load_arg(pgdir, argv);
  Log("load_arg_ok\n");
  // TODO: WEEK2 load arguments
  
  ctx->eflags = 0x202; // TODO: WEEK2-interrupt change me to 0x202
  return 0;
}
