#include "boot.h"
#include <assert.h>

// DO NOT DEFINE ANY NON-LOCAL VARIBLE!

void load_kernel()
{
  Elf32_Ehdr *elf = (void *)0x8000;
  copy_from_disk(elf, 255 * SECTSIZE, SECTSIZE);
  Elf32_Phdr *ph, *eph;
  ph = (void *)((uint32_t)elf + elf->e_phoff);
  eph = ph + elf->e_phnum;
  for (; ph < eph; ph++)
  {
    if (ph->p_type == PT_LOAD)
    {
      // TODO: Lab1-2, Load kernel and jump
      void *src = (void *)((uint32_t)elf + ph->p_offset);
      void *dst = (void *)(uint32_t)ph->p_vaddr;

      memcpy(dst, src, ph->p_filesz);

      void *bss = (void *)((uint32_t)dst + ph->p_filesz);
      memset(bss, 0, ph->p_memsz - ph->p_filesz);
    }
  }
  uint32_t entry = elf->e_entry; // change me in WEEK1-os-start
  ((void (*)())entry)();
}
