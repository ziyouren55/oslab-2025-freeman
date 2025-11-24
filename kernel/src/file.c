#include "klib.h"
#include "file.h"
#include "vme.h"

#define TOTAL_FILE 128

file_t files[TOTAL_FILE];

static int ensure_user_writable(void *buf, uint32_t size) {
  if (size == 0) return 0;
  uintptr_t start = (uintptr_t)buf;
  uintptr_t end = start + size - 1;
  if (end < start) return -1;   // overflow

  PD *pgdir = vm_curr();
  if (!pgdir) return -1;

  uintptr_t page_start = PAGE_DOWN(start);
  uintptr_t page_end   = PAGE_DOWN(end);

  for (uintptr_t addr = page_start; ; addr += PGSIZE) {
    PTE *pte = vm_walkpte(pgdir, addr, 0);
    if (!pte || !(pte->val & PTE_P) || !(pte->val & PTE_U)) return -1;

    if (!(pte->val & PTE_W)) {
      if (!pte->cow) return -1;
      vm_pgfault(addr, 0x2);
      pte = vm_walkpte(pgdir, addr, 0);
      if (!pte || !(pte->val & PTE_W)) return -1;
    }

    if (addr == page_end) break;
  }
  return 0;
}

static file_t *falloc() {
  // Lab3-1: find a file whose ref==0, init it, inc ref and return it, return NULL if none
  for (int i = 0; i < TOTAL_FILE; i++) {
    if (files[i].ref == 0) {
      memset(&files[i], 0, sizeof(file_t));
      files[i].ref = 1;
      return &files[i];
    }
  }
  return NULL;
}

file_t *fopen(const char *path, int mode) {
  file_t *fp = falloc();
  inode_t *ip = NULL;
  if (!fp) goto bad;
  // TODO: Lab3-2, determine type according to mode
  // iopen in Lab3-2: if file exist, open and return it
  //       if file not exist and type==TYPE_NONE, return NULL
  //       if file not exist and type!=TYPE_NONE, create the file as type
  // you can ignore this in Lab3-1
  int open_type = TYPE_NONE;
  if (mode & O_CREATE) {
    open_type = (mode & O_DIR) ? TYPE_DIR : TYPE_FILE;
  }
  ip = iopen(path, open_type);
  Log("iopen_in_fopen\n");
  if (!ip) goto bad;
  int type = itype(ip);
  if (type == TYPE_FILE || type == TYPE_DIR) {
    // TODO: Lab3-2, if type is not DIR, go bad if mode&O_DIR
    if ((mode & O_DIR) && type != TYPE_DIR) goto bad;

    // TODO: Lab3-2, if type is DIR, go bad if mode WRITE or TRUNC
    if (type == TYPE_DIR) {
      if (mode & (O_WRONLY | O_RDWR | O_TRUNC)) goto bad;
    }

    // TODO: Lab3-2, if mode&O_TRUNC, trunc the file
    else if (mode & O_TRUNC) {
      itrunc(ip);
    }

    fp->type = TYPE_FILE; // file_t don't and needn't distingush between file and dir
    fp->inode = ip;
    fp->offset = 0;
  } else if (type == TYPE_DEV) {
    fp->type = TYPE_DEV;
    fp->dev_op = dev_get(idevid(ip));
    iclose(ip);
    ip = NULL;
  } else assert(0);
  fp->readable = !(mode & O_WRONLY);
  fp->writable = (mode & O_WRONLY) || (mode & O_RDWR);
  return fp;
bad:
  if (fp) fclose(fp);
  if (ip) iclose(ip);
  return NULL;
}

int fread(file_t *file, void *buf, uint32_t size) {
  // Lab3-1, distribute read operation by file's type
  // remember to add offset if type is FILE (check if iread return value >= 0!)
  if (!file || !buf) return -1;
  if (!file->readable) return -1;
  if (ensure_user_writable(buf, size) < 0) return -1;
  if (size == 0) return 0;

  int ret = -1;
  switch (file->type) {
    case TYPE_FILE:
      ret = iread(file->inode, file->offset, buf, size);
      if (ret >= 0) file->offset += ret;
      break;
    case TYPE_DEV:
      if (file->dev_op && file->dev_op->read) {
        ret = file->dev_op->read(buf, size);
      }
      break;
    default:
      ret = -1;
  }
  return ret;
}

int fwrite(file_t *file, const void *buf, uint32_t size) {
  // Lab3-1, distribute write operation by file's type
  // remember to add offset if type is FILE (check if iwrite return value >= 0!)
  if (!file || !buf) return -1;
  if (!file->writable) return -1;
  if (size == 0) return 0;

  int ret = -1;
  switch (file->type) {
    case TYPE_FILE:
      ret = iwrite(file->inode, file->offset, buf, size);
      if (ret >= 0) file->offset += ret;
      break;
    case TYPE_DEV:
      if (file->dev_op && file->dev_op->write) {
        ret = file->dev_op->write(buf, size);
      }
      break;
    default:
      ret = -1;
  }
  return ret;
}

uint32_t fseek(file_t *file, uint32_t off, int whence) {
  // Lab3-1, change file's offset, do not let it cross file's size
  if (file->type == TYPE_FILE) {
    uint32_t size = isize(file->inode);
    uint64_t base = 0;
    switch (whence) {
      case SEEK_SET: base = 0; break;
      case SEEK_CUR: base = file->offset; break;
      case SEEK_END: base = size; break;
      default: return -1;
    }
    
    // 将 off 视为有符号数来处理负数偏移
    int32_t signed_off = (int32_t)off;
    int64_t target = (int64_t)base + signed_off;
    
    // 检查边界：不能小于 0，不能大于文件大小
    if (target < 0) target = 0;
    if (target > (int64_t)size) target = size;
    
    file->offset = (uint32_t)target;
    return file->offset;
  }
  return -1;
}

file_t *fdup(file_t *file) {
  // Lab3-1, inc file's ref, then return itself
  if (!file) return NULL;
  file->ref++;
  return file;
}

void fclose(file_t *file) {
  // Lab3-1, dec file's ref, if ref==0 and it's a file, call iclose
  if (!file) return;
  if (--file->ref > 0) return;
  
  if (file->type == TYPE_FILE && file->inode) {
    iclose(file->inode);
    file->inode = NULL;
  }
  file->type = TYPE_NONE;
}
