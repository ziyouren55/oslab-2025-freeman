#include <stdint.h>
#include <stddef.h>
#include <sys/mman.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <assert.h>
#include <libgen.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

__attribute__((noreturn))
void panic(const char *msg) {
  fprintf(stderr, "%s\n", msg);
  exit(1);
}

#define TODO() panic("implement me")

// Disk layout:
//         [ boot.img | kernel.img |                      user.img                      ]
//         [   mbr    |   kernel   | super block | bit map | inode blocks | data blocks ]
// sect    0          1          256           264       272            512        262144
// block   0                      32            33        34             64         32768
// YOUR TASK: build user.img

#define DISK_SIZE (128 * 1024 * 1024) // disk is 128 MiB
#define BLK_SIZE  4096 // combine 8 sects to 1 block
#define BLK_OFF   32 // user img start from 256th sect, i.e. 32th block
#define IMG_SIZE  (DISK_SIZE - BLK_OFF * BLK_SIZE) // size of user.img
#define IMG_BLK   (IMG_SIZE / BLK_SIZE)
#define BLK_NUM   (DISK_SIZE / BLK_SIZE)

#define SUPER_BLK   BLK_OFF        // block no of super block
#define BITMAP_BLK  (BLK_OFF + 1)  // block no of bitmap
#define INODE_START (BLK_OFF + 2)  // start block no of inode blocks
#define DATA_START  (BLK_OFF + 32) // start block no of data blocks

#define IPERBLK   (BLK_SIZE / sizeof(dinode_t)) // inode num per blk
#define INODE_NUM ((DATA_START - INODE_START) * IPERBLK)

#define NDIRECT   12
#define NINDIRECT (BLK_SIZE / sizeof(uint32_t))

#define TYPE_NONE    0
#define TYPE_FILE    1
#define TYPE_DIR     2
#define TYPE_DEV     3
#define TYPE_PIPE    4
#define TYPE_FIFO    5
#define TYPE_SYMLINK 6

#define MIN(a, b) ((a) > (b) ? (b) : (a))
#define MAX(a, b) ((a) < (b) ? (b) : (a))

// block
// 代表一个逻辑块，大小为BLK_SIZE（4KiB）
// 是一个联合体，你可以使用u8buf按字节操作也可以使用u32buf按4字节操作
typedef union {
  uint8_t  u8buf[BLK_SIZE];
  uint32_t u32buf[BLK_SIZE / 4];
} blk_t;

// super block，我们只是用它的前16字节存放数据，其实没什么大用，因为都是定值
typedef struct {
  uint32_t bitmap; // block num of bitmap
  uint32_t istart; // start block no of inode blocks
  uint32_t inum;   // total inode num
  uint32_t root;   // inode no of root dir
} sb_t;

// on-disk inode
// inode在磁盘上的结构，和前面介绍的一致
typedef struct dinode {
  uint16_t type;   // file type
  uint16_t link_count; // link count for hard link
  union {
    uint32_t device;   // dev_id for device files
    uint32_t pipe;     // pipe addr for FIFO files
  };
  uint32_t size;   // file size
  uint32_t addrs[NDIRECT + 1]; // data block addresses, 12 direct and 1 first indirect
} dinode_t;

// directory is a file containing a sequence of dirent structures

#define MAX_NAME  (31 - sizeof(uint32_t))
typedef struct {
  uint32_t inode; // inode no of the file
  char name[MAX_NAME + 1]; // name of the file
} dirent_t;

struct {blk_t blocks[IMG_BLK];} *img; // 指向目标文件映射到的内存地址
sb_t *sb; // 指向super block映射到的内存地址
blk_t *bitmap; // 指向bitmap映射到的内存地址
dinode_t *root; // 指向根目录的inode映射到的内存地址

// get the pointer to the memory of block no
// 返回编号为no的逻辑块映射到的内存地址
static inline blk_t *bget(uint32_t no) {
  assert(no >= BLK_OFF);
  return &(img->blocks[no - BLK_OFF]);
}

// get the pointer to the memory of inode no
// 返回编号为no的inode映射到的内存地址
static inline dinode_t *iget(uint32_t no) {
  return (dinode_t*)&(bget(no/IPERBLK + INODE_START)->u8buf[(no%IPERBLK)*sizeof(dinode_t)]);
}

void init_disk();
uint32_t balloc();
uint32_t ialloc(int type);
blk_t *iwalk(dinode_t *file, uint32_t blk_no);
void iappend(dinode_t *file, const void *buf, uint32_t size);
void add_file(char *path);

int main(int argc, char *argv[]) {
  // argv[1] is target user.img, argv[2..argc-1] are files you need to add
  assert(argc > 2);
  static_assert(BLK_SIZE % sizeof(dinode_t) == 0, "sizeof inode should divide BLK_SIZE");
  char *target = argv[1];
  int tfd = open(target, O_RDWR | O_CREAT | O_TRUNC, 0777);
  if (tfd < 0) panic("open target error");
  if (ftruncate(tfd, IMG_SIZE) < 0) panic("truncate error");
  // map the img to memory, you can edit file by edit memory
  img = mmap(NULL, IMG_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, tfd, 0);
  assert(img != (void*)-1);
  init_disk();
  for (int i = 2; i < argc; ++i) {
    add_file(argv[i]);
  }
  munmap(img, IMG_SIZE);
  close(tfd);
  return 0;
}

void init_disk() {
  sb = (sb_t*)bget(SUPER_BLK);
  sb->bitmap = BITMAP_BLK;
  sb->istart = INODE_START;
  sb->inum = INODE_NUM;
  bitmap = bget(BITMAP_BLK);
  // mark first 64 blocks used
  bitmap->u32buf[0] = bitmap->u32buf[1] = 0xffffffff;
  // alloc and init root inode
  sb->root = ialloc(TYPE_DIR);
  root = iget(sb->root);
  // set root's . and ..
  dirent_t dirent;
  dirent.inode = sb->root;
  strcpy(dirent.name, ".");
  iappend(root, &dirent, sizeof dirent);
  strcpy(dirent.name, "..");
  iappend(root, &dirent, sizeof dirent);
}

// 申请一个空闲的逻辑块，设置bitmap中它的对应位，返回其编号（可以看到是从64号依次申请）
uint32_t balloc() {
  // alloc a unused block, mark it on bitmap, then return its no
  static uint32_t next_blk = 64;
  if (next_blk >= BLK_NUM) panic("no more block");
  bitmap->u8buf[next_blk / 8] |= (1 << (next_blk % 8));
  return next_blk++;
}

// 申请一个空闲的inode，设置其type，返回其编号（可以看到是从1号依次申请）
uint32_t ialloc(int type) {
  // alloc a unused inode, return its no
  // first inode always unused, because dirent's inode 0 mark invalid
  static uint32_t next_inode = 1;
  if (next_inode >= INODE_NUM) panic("no more inode");
  iget(next_inode)->type = type;
  return next_inode++;
}

blk_t *iwalk(dinode_t *file, uint32_t blk_no) {
  // 返回文件数据的第 blk_no 个数据块，若不存在则分配
  if (blk_no < NDIRECT) {
    // 处理直接块
    if (file->addrs[blk_no] == 0) {
      file->addrs[blk_no] = balloc();
      // 为新数据块清零，避免脏数据
      memset(bget(file->addrs[blk_no])->u8buf, 0, BLK_SIZE);
    }
    return bget(file->addrs[blk_no]);
  }
  blk_no -= NDIRECT;
  if (blk_no < NINDIRECT) {
    // 处理一级间接块
    if (file->addrs[NDIRECT] == 0) {
      file->addrs[NDIRECT] = balloc();
      // 新间接表要整块清零，避免随机指针
      memset(bget(file->addrs[NDIRECT])->u8buf, 0, BLK_SIZE);
    }
    blk_t *indirect = bget(file->addrs[NDIRECT]);
    if (indirect->u32buf[blk_no] == 0) {
      indirect->u32buf[blk_no] = balloc();
      memset(bget(indirect->u32buf[blk_no])->u8buf, 0, BLK_SIZE);
    }
    return bget(indirect->u32buf[blk_no]);
  }
  panic("file too big");
}

void iappend(dinode_t *file, const void *buf, uint32_t size) {
  // 将 buf 追加写入文件，注意更新 file->size
  // 循环按块写入，避免一次性跨多个块
  const uint8_t *src = buf;
  while (size > 0) {
    uint32_t blk_idx = file->size / BLK_SIZE;
    uint32_t blk_off = file->size % BLK_SIZE;
    blk_t *blk = iwalk(file, blk_idx);
    uint32_t chunk = MIN(size, BLK_SIZE - blk_off);
    memcpy(blk->u8buf + blk_off, src, chunk);
    src += chunk;
    size -= chunk;
    file->size += chunk;
  }
}

// 是把文件添加到我们磁盘的根目录里
void add_file(char *path) {
  static uint8_t buf[BLK_SIZE];
  FILE *fp = fopen(path, "rb");
  if (!fp) panic("file not exist");
  // 为新文件分配 inode
  uint32_t inode_blk = ialloc(TYPE_FILE);
  dinode_t *inode = iget(inode_blk);
  memset(inode, 0, sizeof *inode);
  inode->type = TYPE_FILE;
  // 将目录项写入根目录
  dirent_t dirent;
  dirent.inode = inode_blk;
  strcpy(dirent.name, basename(path));
  iappend(root, &dirent, sizeof dirent);
  // 循环读取磁盘文件并写入镜像
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
    iappend(inode, buf, (uint32_t)n);
  }
  fclose(fp);
}
