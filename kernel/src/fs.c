#include "klib.h"
#include "fs.h"
#include "disk.h"
#include "proc.h"

#ifdef EASY_FS

#define MAX_FILE (SECTSIZE / sizeof(dinode_t))
#define MAX_DEV 16
#define MAX_INODE (MAX_FILE + MAX_DEV)

// On disk inode
typedef struct dinode
{
  uint32_t start_sect;
  uint32_t length;
  char name[MAX_NAME + 1];
} dinode_t;

// On OS inode, dinode with special info
struct inode
{
  int valid;
  int type;
  int dev; // dev_id if type==TYPE_DEV
  dinode_t dinode;
};

static inode_t inodes[MAX_INODE];

void init_fs()
{
  dinode_t buf[MAX_FILE];
  read_disk(buf, 256);
  for (int i = 0; i < MAX_FILE; ++i)
  {
    inodes[i].valid = 1;
    inodes[i].type = TYPE_FILE;
    inodes[i].dinode = buf[i];
  }
}

inode_t *iopen(const char *path, int type)
{
  for (int i = 0; i < MAX_INODE; ++i)
  {
    if (!inodes[i].valid)
      continue;
    if (strcmp(path, inodes[i].dinode.name) == 0)
    {
      return &inodes[i];
    }
  }
  return NULL;
}

int iread(inode_t *inode, uint32_t off, void *buf, uint32_t len)
{
  assert(inode);
  char *cbuf = buf;
  char dbuf[SECTSIZE];
  uint32_t curr = -1;
  uint32_t total_len = inode->dinode.length;
  uint32_t st_sect = inode->dinode.start_sect;
  int i;
  for (i = 0; i < len && off < total_len; ++i, ++off)
  {
    if (curr != off / SECTSIZE)
    {
      read_disk(dbuf, st_sect + off / SECTSIZE);
      curr = off / SECTSIZE;
    }
    *cbuf++ = dbuf[off % SECTSIZE];
  }
  return i;
}

void iadddev(const char *name, int id)
{
  assert(id < MAX_DEV);
  inode_t *inode = &inodes[MAX_FILE + id];
  inode->valid = 1;
  inode->type = TYPE_DEV;
  inode->dev = id;
  strcpy(inode->dinode.name, name);
}

uint32_t isize(inode_t *inode)
{
  return inode->dinode.length;
}

int itype(inode_t *inode)
{
  return inode->type;
}

uint32_t ino(inode_t *inode)
{
  return inode - inodes;
}

int idevid(inode_t *inode)
{
  return inode->type == TYPE_DEV ? inode->dev : -1;
}

int iwrite(inode_t *inode, uint32_t off, const void *buf, uint32_t len)
{
  panic("write doesn't support");
}

void itrunc(inode_t *inode)
{
  panic("trunc doesn't support");
}

inode_t *idup(inode_t *inode)
{
  return inode;
}

void iclose(inode_t *inode) { /* do nothing */ }

int iremove(const char *path)
{
  panic("remove doesn't support");
}

#else

#define DISK_SIZE (128 * 1024 * 1024)
#define BLK_NUM (DISK_SIZE / BLK_SIZE)

#define NDIRECT 12
#define NINDIRECT (BLK_SIZE / sizeof(uint32_t))

#define IPERBLK (BLK_SIZE / sizeof(dinode_t)) // inode num per blk

#define DINODE_NUM 128

// On disk inode
typedef struct dinode
{
  uint16_t type;       // file type
  uint16_t link_count; // link count for hard link
  union
  {
    uint32_t device; // dev_id for device files
    uint32_t pipe;   // pipe addr for FIFO files
  };
  uint32_t size;               // file size
  uint32_t addrs[NDIRECT + 1]; // data block addresses, 12 direct and 1 first indirect 存的是数据块号，一个数据块=8个扇区，线性排列，从0计数
} dinode_t;

typedef struct dinode_no
{
  dinode_t dinode;
  uint32_t no;
} dinode_no_t;

static dinode_no_t open_dinodes[DINODE_NUM];

// super block
typedef struct super_block
{
  uint32_t bitmap; // block num of bitmap
  uint32_t istart; // start block no of inode blocks
  uint32_t inum;   // total inode num
  uint32_t root;   // inode no of root dir
} sb_t;


struct inode
{
  int no;
  int ref;
  int del;
  dinode_t *dinode;
};

#define SUPER_BLOCK 32
static sb_t sb;

void init_fs()
{
  bread(&sb, sizeof(sb), SUPER_BLOCK, 0);
}

#define I2BLKNO(no) (sb.istart + no / IPERBLK)
#define I2BLKOFF(no) ((no % IPERBLK) * sizeof(dinode_t))

static void diread(dinode_t *di, uint32_t no)
{
  bread(di, sizeof(dinode_t), I2BLKNO(no), I2BLKOFF(no));
}

static void diwrite(const dinode_t *di, uint32_t no)
{
  bwrite(di, sizeof(dinode_t), I2BLKNO(no), I2BLKOFF(no));
}

static uint32_t dialloc(int type)
{
  // Lab3-2: iterate all dinode, find a empty one (type==TYPE_NONE)
  // set type, clean other infos and return its no (remember to write back)
  // if no empty one, just abort
  // note that first (0th) inode always unused, because dirent's inode 0 mark invalid
  // 从1号inode开始遍历，找到一个空闲的inode，设置类型，清空其他信息，并返回其编号（记得写回磁盘）
  // 如果找不到空闲的inode，就abort
  // 注意第一个（0号）inode总是未使用的，因为dirent的inode 0标记为无效
  dinode_t dinode;
  for (uint32_t i = 1; i < sb.inum; ++i)
  {
    diread(&dinode, i);
    if (dinode.type == TYPE_NONE)
    {
      memset(&dinode, 0, sizeof dinode);
      dinode.type = type;
      dinode.link_count = 1;
      diwrite(&dinode, i);
      return i;
    }
  }
  assert(0);
}

static void difree(uint32_t no)
{
  dinode_t dinode;
  memset(&dinode, 0, sizeof dinode);
  diwrite(&dinode, no);
}

static uint32_t balloc()
{
  // Lab3-2: iterate bitmap, find one free block
  // set the bit, clean the blk (can call bzero) and return its no
  // if no free block, just abort
  uint32_t byte;
  for (int i = 0; i < BLK_NUM / 32; ++i)
  {
    bread(&byte, 4, sb.bitmap, i * 4);
    if (byte != 0xffffffff)
    {
      for (uint32_t bit = 0; bit < 32; ++bit)
      {
        if (byte & (1u << bit))
          continue;
        uint32_t blkno = i * 32 + bit;
        if (blkno < 64 || blkno >= BLK_NUM)
          continue;
        byte |= (1u << bit);
        bwrite(&byte, sizeof byte, sb.bitmap, i * sizeof byte);
        bzero(blkno);
        return blkno;
      }
    }
  }
  assert(0);
}

static void bfree(uint32_t blkno)
{
  // Lab3-2: clean the bit of blkno in bitmap 清除bitmap中blkno的位
  assert(blkno >= 64); // cannot free first 64 block 不能释放前64个块
  uint32_t idx = blkno / 32;
  uint32_t bit = blkno % 32;
  uint32_t byte;
  bread(&byte, sizeof byte, sb.bitmap, idx * sizeof byte);
  byte &= ~(1u << bit);
  bwrite(&byte, sizeof byte, sb.bitmap, idx * sizeof byte);
}

#define INODE_NUM 128
static inode_t inodes[INODE_NUM];

static inode_t *iget(uint32_t no)
{
  // Lab3-2
  // if there exist one inode whose no is just no, inc its ref and return it
  // otherwise, find a empty inode slot, init it and return it
  // if no empty inode slot, just abort
  // 如果存在一个号数为no的inode，增加其引用计数并返回它
  // 否则，找到一个空闲的inode槽，初始化它并返回它
  // 如果找不到空闲的inode槽，就abort
  for (int i = 0; i < INODE_NUM; ++i)
  {
    if (inodes[i].ref > 0 && inodes[i].no == (int)no)
    {
      inodes[i].ref += 1;
      return &inodes[i];
    }
  }
  for (int i = 0; i < INODE_NUM; ++i)
  {
    if (inodes[i].ref == 0)
    {
      inodes[i].no = no;
      inodes[i].ref = 1;
      inodes[i].del = 0;
      open_dinodes[i].no = no;
      diread(&open_dinodes[i].dinode, no);
      inodes[i].dinode = &open_dinodes[i].dinode;
      return &inodes[i];
    }
  }
  assert(0);
}

static void iupdate(inode_t *inode)
{
  // Lab3-2: sync the inode->dinode to disk
  // call me EVERYTIME after you edit inode->dinode
  diwrite(inode->dinode, inode->no);
}


// Copy the next path element from path into name.
// Return a pointer to the element following the copied one.
// The returned path has no leading slashes,
// so the caller can check *path=='\0' to see if the name is the last one.
// If no name to remove, return NULL.
//
// Examples:
//   skipelem("a/bb/c", name) = "bb/c", setting name = "a"
//   skipelem("///a//bb", name) = "bb", setting name = "a"
//   skipelem("a", name) = "", setting name = "a"
//   skipelem("", name) = skipelem("////", name) = NULL
//
static const char *skipelem(const char *path, char *name)
{
  const char *s;
  int len;
  while (*path == '/')
    path++;
  if (*path == 0)
    return 0;
  s = path;
  while (*path != '/' && *path != 0)
    path++;
  len = path - s;
  if (len >= MAX_NAME)
  {
    memcpy(name, s, MAX_NAME);
    name[MAX_NAME] = 0;
  }
  else
  {
    memcpy(name, s, len);
    name[len] = 0;
  }
  while (*path == '/')
    path++;
  return path;
}

static void idirinit(inode_t *inode, inode_t *parent)
{
  // Lab3-2: init the dir inode, i.e. create . and .. dirent
  assert(inode->dinode->type == TYPE_DIR);
  assert(parent->dinode->type == TYPE_DIR); // both should be dir
  assert(inode->dinode->size == 0);         // inode shoule be empty
  dirent_t dirent;
  // set .
  dirent.inode = inode->no;
  strcpy(dirent.name, ".");
  iwrite(inode, 0, &dirent, sizeof dirent);
  // set ..
  dirent.inode = parent->no;
  strcpy(dirent.name, "..");
  iwrite(inode, sizeof dirent, &dirent, sizeof dirent);
}

static inode_t *ilookup(inode_t *parent, const char *name, uint32_t *off, int type)
{
  // Lab3-2: iterate the parent dir, find a file whose name is name
  // if off is not NULL, store the offset of the dirent_t to it
  // if no such file and type == TYPE_NONE, return NULL
  // if no such file and type != TYPE_NONE, create the file with the type
  // 遍历父目录，找到一个名为name的文件
  // 如果off不为NULL，存储dirent_t的偏移量到off
  // 如果找不到这样的文件且type == TYPE_NONE，返回NULL
  // 如果找不到这样的文件且type != TYPE_NONE，创建一个type类型的文件
  assert(parent->dinode->type == TYPE_DIR); // parent must be a dir
  dirent_t dirent;
  uint32_t size = parent->dinode->size, empty = size;
  for (uint32_t i = 0; i < size; i += sizeof dirent)
  {
    // directory is a file containing a sequence of dirent structures
    // 目录是一个包含一系列dirent结构体的文件
    Log("ilookup_before_iread\n");
    iread(parent, i, &dirent, sizeof dirent);
    if (dirent.inode == 0)
    {
      // a invalid dirent, record the offset (used in create file), then skip
      // 一个无效的dirent，记录偏移量（用于创建文件），然后跳过
      if (empty == size)
        empty = i;
      continue;
    }
    // a valid dirent, compare the name
    // 一个有效的dirent，比较名称
    if (strncmp(dirent.name, name, MAX_NAME + 1) == 0)
    {
      if (off)
        *off = i;
      Log("ilookup_before_iget1\n");
      return iget(dirent.inode);
    }
  }
  // not found
  if (type == TYPE_NONE)
    return NULL;
  // need to create the file, first alloc inode, then init dirent, write it to parent
  // if you create a dir, remember to init it's . and ..
  // 翻译：需要创建文件，首先分配inode，然后初始化dirent，写入父目录
  // 如果你创建一个目录，记住初始化它的.和..
  uint32_t ino = dialloc(type);
  Log("ilookup_before_iget2\n");
  inode_t *child = iget(ino);
  dirent_t newent;
  memset(&newent, 0, sizeof newent);
  newent.inode = ino;
  strncpy(newent.name, name, MAX_NAME);
  newent.name[MAX_NAME] = '\0';
  uint32_t target = (empty == size) ? size : empty;
  Log("ilookup_before_iwrite\n");
  iwrite(parent, target, &newent, sizeof newent);
  if (type == TYPE_DIR)
    idirinit(child, parent);
  if (off)
    *off = target;
  return child;
}

//用于打开path路径指向的文件所在的目录，然后将文件名（即path的最后一部分）记录在name中
static inode_t *iopen_parent(const char *path, char *name)
{
  // Lab3-2: open the parent dir of path, store the basename to name
  // if no such parent, return NULL
  inode_t *ip, *next;
  // set search starting inode
  if (path[0] == '/')
  {
    ip = iget(sb.root);
  }
  else
  {
    Log("iopen_parent idup\n");
    ip = idup(proc_curr()->group_leader->cwd);
  }
  assert(ip);
  while ((path = skipelem(path, name)))
  {
    // curr round: need to search name in ip
    if (ip->dinode->type != TYPE_DIR)
    {
      // not dir, cannot search
      iclose(ip);
      return NULL;
    }
    if (*path == 0)
    {
      // last search, return ip because we just need parent
      return ip;
    }
    // not last search, need to continue to find parent
    next = ilookup(ip, name, NULL, 0);
    if (next == NULL)
    {
      // name not exist
      iclose(ip);
      return NULL;
    }
    iclose(ip);
    ip = next;
  }
  iclose(ip);
  return NULL;
}

inode_t *iopen(const char *path, int type)
{
  // Lab3-2: if file exist, open and return it
  // if file not exist and type==TYPE_NONE, return NULL
  // if file not exist and type!=TYPE_NONE, create the file as type
  // 如果文件存在，打开并返回它
  // 如果文件不存在且type==TYPE_NONE，返回NULL
  // 如果文件不存在且type!=TYPE_NONE，创建一个type类型的文件
  char name[MAX_NAME + 1];
  if (skipelem(path, name) == NULL)
  {
    // no parent dir for path, path is "" or "/"
    // "" is an invalid path, "/" is root dir
    // 没有父目录，path是""或"/"
    // ""是一个无效路径，"/"是根目录
    return path[0] == '/' ? iget(sb.root) : NULL;
  }
  // path do have parent, use iopen_parent and ilookup to open it
  // remember to close the parent inode after you ilookup it
  // 路径有父目录，使用iopen_parent和ilookup来打开它
  // 记住在ilookup之后关闭父inode
  inode_t *parent = iopen_parent(path, name);
  Log("iopen_after_iopen_parent\n");
  if (parent == NULL)
    return NULL;
  Log("iopen_before_ilookup\n");
  inode_t *child = ilookup(parent, name, NULL, type);
  iclose(parent);
  return child;
}

static uint32_t iwalk(inode_t *inode, uint32_t no)
{
  // return the blkno of the file's data's no th block, if no, alloc it
  // 返回文件数据的第no个数据块的块号，如果no为0，分配一个新块
  if (no < NDIRECT)
  {
    // Log("iwalk_in_NDIREC_no<NDIREC\n");
    // direct address
    if (inode->dinode->addrs[no] == 0)
    {
      Log("iwalk_before_balloc\n");
      inode->dinode->addrs[no] = balloc();
      Log("iwalk_before_bzero\n");
      bzero(inode->dinode->addrs[no]);
      // Log("iwalk_before_iupdate\n");
      iupdate(inode);
    }
    return inode->dinode->addrs[no];
  }
  no -= NDIRECT;
  if (no < NINDIRECT)
  {
    // Log("iwalk_in_NDIREC\n");  // 注释掉以节省栈空间（避免 vcprintf 的 512 字节缓冲区）
    // indirect address
    if (inode->dinode->addrs[NDIRECT] == 0)
    {
      // 分配间接块
      inode->dinode->addrs[NDIRECT] = balloc();
      bzero(inode->dinode->addrs[NDIRECT]);
      iupdate(inode);
    }
    // 现在读取间接块中的条目
    uint32_t indirect_entry;
    bread(&indirect_entry, sizeof(uint32_t), 
          inode->dinode->addrs[NDIRECT], no * sizeof(uint32_t));
    if (indirect_entry == 0) {
        indirect_entry = balloc();
        bzero(indirect_entry);
        bwrite(&indirect_entry, sizeof(uint32_t), 
               inode->dinode->addrs[NDIRECT], no * sizeof(uint32_t));
    }
    return indirect_entry;
  }
  assert(0); // file too big, not need to handle this case
}

int iread(inode_t *inode, uint32_t off, void *buf, uint32_t len)
{
  // Lab3-2: read the inode's data [off, MIN(off+len, size)) to buf
  // use iwalk to get the blkno and read blk by blk
  // 读取inode的数据[off, MIN(off+len, size))到buf
  // 使用iwalk获取数据块的块号并按块读取
  if (!inode || !buf || len == 0)
    return 0;
  uint32_t size = inode->dinode->size;
  if (off >= size)
    return 0;
  uint32_t to_read = MIN(len, size - off);
  uint8_t *dst = buf;
  uint32_t done = 0;
  while (done < to_read)
  {
    uint32_t cur = off + done;
    uint32_t blk_idx = cur / BLK_SIZE;
    uint32_t blk_off = cur % BLK_SIZE;
    uint32_t chunk = MIN(BLK_SIZE - blk_off, to_read - done);
    Log("iread_before_iwalk\n");
    uint32_t blkno = iwalk(inode, blk_idx);
    Log("iread_before_bread\n");
    bread(dst + done, chunk, blkno, blk_off);
    done += chunk;
  }
  return (int)done;
}

int iwrite(inode_t *inode, uint32_t off, const void *buf, uint32_t len)
{
  // Lab3-2: write buf to the inode's data [off, off+len)
  // if off>size, return -1 (can not cross size before write)
  // if off+len>size, update it as new size (but can cross size after write)
  // use iwalk to get the blkno and read blk by blk
  // 写入buf到inode的数据[off, off+len)
  // 如果off>size，返回-1（不能超过size写入）
  // 如果off+len>size，更新size为off+len（但可以超过size写入）
  // 使用iwalk获取数据块的块号并按块写入
  if (!inode || !buf)
    return -1;
  if (off > inode->dinode->size)
    return -1;
  if (len == 0)
    return 0;
  const uint8_t *src = buf;
  uint32_t done = 0;
  while (done < len)
  {
    uint32_t cur = off + done;
    uint32_t blk_idx = cur / BLK_SIZE;
    uint32_t blk_off = cur % BLK_SIZE;
    uint32_t chunk = MIN(BLK_SIZE - blk_off, len - done);
    uint32_t blkno = iwalk(inode, blk_idx);
    bwrite(src + done, chunk, blkno, blk_off);
    done += chunk;
  }
  uint64_t end64 = (uint64_t)off + len;
  if (end64 > UINT32_MAX)
    return -1;
  uint32_t end = (uint32_t)end64;
  if (end > inode->dinode->size)
  {
    inode->dinode->size = end;
    iupdate(inode);
  }
  return (int)done;
}

void itrunc(inode_t *inode)
{
  // Lab3-2: free all data block used by inode (direct and indirect)
  // mark all address of inode 0 and mark its size 0
  // 释放inode使用的所有数据块（直接和间接）
  // 将inode的所有地址标记为0并将其大小标记为0
  if (!inode || !inode->dinode)
    return;
  for (int i = 0; i < NDIRECT; ++i)
  {
    if (inode->dinode->addrs[i])
    {
      bfree(inode->dinode->addrs[i]);
      inode->dinode->addrs[i] = 0;
    }
  }
  if (inode->dinode->addrs[NDIRECT])
  {
    uint32_t indirect_entry;
    for (int i = 0; i < NINDIRECT; ++i)
    {
      bread(&indirect_entry, sizeof(uint32_t), 
            inode->dinode->addrs[NDIRECT], i * sizeof(uint32_t));
      if (indirect_entry)
        bfree(indirect_entry);
    }
    bfree(inode->dinode->addrs[NDIRECT]);
    inode->dinode->addrs[NDIRECT] = 0;
  }
  inode->dinode->size = 0;
  iupdate(inode);
}

inode_t *idup(inode_t *inode)
{
  assert(inode);
  inode->ref += 1;
  return inode;
}

void iclose(inode_t *inode)
{
  assert(inode);
  if (inode->ref == 1 && inode->del) {
    itrunc(inode);
    difree(inode->no);
    for(int i = 0; i < DINODE_NUM; i++){ // 在活动dinode数组中找到对应的项并释放它
      if(&(open_dinodes[i].dinode) == inode->dinode){
        open_dinodes[i].no = 0;
        inode->dinode = NULL;
      }
    }
  }
  inode->ref -= 1;
}

uint32_t isize(inode_t *inode)
{
  return inode->dinode->size;
}

int itype(inode_t *inode)
{
  return inode->dinode->type;
}

uint32_t ino(inode_t *inode)
{
  return inode->no;
}

int idevid(inode_t *inode)
{
  return itype(inode) == TYPE_DEV ? inode->dinode->device : -1;
}

void iadddev(const char *name, int id)
{
  inode_t *ip = iopen(name, TYPE_DEV);
  Log("iopen_in_iadddev\n");
  assert(ip);
  ip->dinode->device = id;
  iupdate(ip);
  iclose(ip);
}

static int idirempty(inode_t *inode)
{
  // Lab3-2: return whether the dir of inode is empty
  // the first two dirent of dir must be . and ..
  // you just need to check whether other dirent are all invalid
  // 返回inode的目录是否为空
  // 目录的第一个两个dirent必须是.和..
  // 你只需要检查其他dirent是否都无效
  assert(inode->dinode->type == TYPE_DIR);
  dirent_t dirent;
  for (uint32_t off = 2 * sizeof dirent; off < inode->dinode->size; off += sizeof dirent)
  {
    iread(inode, off, &dirent, sizeof dirent);
    if (dirent.inode != 0)
      return 0;
  }
  return 1;
}

int iremove(const char *path)
{
  // Lab3-2: remove the file, return 0 on success, otherwise -1
  // first open its parent, if no parent, return -1
  // then find file in parent, if not exist, return -1
  // if the file need to remove is a dir, only remove it when it's empty
  // . and .. cannot be remove, so check name set by iopen_parent
  // remove a file just need to clean the dirent points to it and set its inode's del
  // the real remove will be done at iclose, after everyone close it
  // 删除文件，成功返回0，否则返回-1
  // 首先打开它的父目录，如果没有父目录，返回-1
  // 然后在父目录中找到文件，如果不存在，返回-1
  // 如果需要删除的文件是一个目录，只有在它为空时才能删除
  // .和..不能被删除，所以检查iopen_parent设置的名称
  // 删除文件只需要清理指向它的dirent并将其inode的del标记为1
  // 真正的删除将在iclose之后完成，当所有关闭它的人完成
  char name[MAX_NAME + 1];
  inode_t *parent = iopen_parent(path, name);
  if (!parent)
    return -1;
  if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
  {
    iclose(parent);
    return -1;
  }
  uint32_t off = 0;
  inode_t *target = ilookup(parent, name, &off, TYPE_NONE);
  if (!target)
  {
    iclose(parent);
    return -1;
  }
  if (target->dinode->type == TYPE_DIR && !idirempty(target))
  {
    iclose(target);
    iclose(parent);
    return -1;
  }
  dirent_t dirent;
  memset(&dirent, 0, sizeof dirent);
  iwrite(parent, off, &dirent, sizeof dirent);
  if (target->dinode->link_count > 0)
  {
    target->dinode->link_count -= 1;
    iupdate(target);
  }
  target->del = 1;
  iclose(target);
  iclose(parent);
  return 0;
}

#endif
