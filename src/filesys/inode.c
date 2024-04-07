#include "filesys/inode.h"
#include <list.h>
#include <debug.h>
#include <round.h>
#include <string.h>
#include "filesys/filesys.h"
#include "filesys/free-map.h"
#include "threads/malloc.h"
#include "threads/synch.h"

/* Identifies an inode. */
#define INODE_MAGIC 0x494e4f44

/* Number of pointers per block */
#define NUM_DIRECT 123
#define NUM_INDIRECT 1
#define NUM_DOUBLE_INDIRECT 1

/* On-disk inode.
   Must be exactly BLOCK_SECTOR_SIZE bytes long. */
struct inode_disk
  {
    //start not needed? have pointers so can just get it easily
    // need to change everything that uses start
    //block_sector_t start;               /* First data sector. */
    off_t length;                       /* File size in bytes. */
    unsigned magic;                     /* Magic number. */

    //need direct blocks, indirect and double indirect
    //123 direct, 1 indirect, 1 double? or 122/2/1?
    
    //First 123 are direct blocks, next is indirect, next is double indirect
    block_sector_t block[125];

    //something so signal if this is a dir? need to free a byte
    bool is_dir;  //maybe change
  };

//struct that holds 128 block pointers
struct indirect_block_struct
{
  block_sector_t indirect_blocks[128];
};

//struct that holds 128 block pointers
struct double_indirect_block_struct
{
  block_sector_t double_indirect_blocks[128];
};

/* Returns the number of sectors to allocate for an inode SIZE
   bytes long. */
static inline size_t
bytes_to_sectors (off_t size)
{
  return DIV_ROUND_UP (size, BLOCK_SECTOR_SIZE);
}

/* In-memory inode. */
struct inode 
  {
    struct list_elem elem;              /* Element in inode list. */
    block_sector_t sector;              /* Sector number of disk location. */
    int open_cnt;                       /* Number of openers. */
    bool removed;                       /* True if deleted, false otherwise. */
    int deny_write_cnt;                 /* 0: writes ok, >0: deny writes. */
    struct inode_disk data;             /* Inode content. */
    struct lock inode_lock;             /* Lock for inode operations*/
  };

/* Returns the block device sector that contains byte offset POS
   within INODE.
   Returns -1 if INODE does not contain data for a byte at offset
   POS. */
static block_sector_t
byte_to_sector (const struct inode *inode, off_t pos) 
{
  ASSERT (inode != NULL);
  block_sector_t block_sector = -1;
  if (pos < inode->data.length)
  {
    pos = pos / BLOCK_SECTOR_SIZE;
    if (pos < NUM_DIRECT)
    {
      block_sector = inode->data.block[pos];
      // printf("direct block %d\n", block_sector);
    }
    else if (pos < NUM_DIRECT + 128)
    {
      //get sector of the indirect block and then the sector of pos
      block_sector_t indirect_sector = inode->data.block[NUM_DIRECT];
      struct indirect_block_struct *indirect_block = calloc(1, sizeof *indirect_block);
      block_read(fs_device, indirect_sector, indirect_block);
      block_sector = indirect_block->indirect_blocks[pos - NUM_DIRECT];
      free(indirect_block);
    }

    else if (pos < NUM_DIRECT + 128 + 128 * 128)
    {
      off_t first_pos = (pos - NUM_DIRECT - 128) / 128;
      off_t second_pos = (pos - NUM_DIRECT - 128) % 128;

      block_sector_t double_indirect_sector = inode->data.block[NUM_DIRECT + 1];
      struct double_indirect_block_struct *double_indirect_block = calloc(1, sizeof *double_indirect_block);
      block_read(fs_device, double_indirect_sector, double_indirect_block);
      block_sector_t indirect_sector = double_indirect_block->double_indirect_blocks[first_pos];

      struct indirect_block_struct *indirect_block = calloc(1, sizeof *indirect_block);
      block_read(fs_device, indirect_sector, indirect_block);
      block_sector = indirect_block->indirect_blocks[second_pos];

      free(double_indirect_block);
      free(indirect_block);
    }
  }
  return block_sector;
}

/* List of open inodes, so that opening a single inode twice
   returns the same `struct inode'. */
static struct list open_inodes;

/* Initializes the inode module. */
void
inode_init (void) 
{
  list_init (&open_inodes);
}

/* Allocate space for sector in the block */
static bool
allocate_block (block_sector_t *sector)
{
  static char zeros[BLOCK_SECTOR_SIZE];
  if (free_map_allocate (1, sector))
  {
    block_write (fs_device, *sector, zeros);
    return true;
  }
  return false;
}

/* Allocates space for the indirect block */
static bool
allocate_indirect_block (block_sector_t *sector, int num_sectors)
{
  struct indirect_block_struct *indirect_block = NULL;
  bool success = false;
  
  // ASSERT(num_sectors > 0);
    
  indirect_block = calloc (1, sizeof *indirect_block);
  if (indirect_block != NULL)
  {
    for (int i=0; i<128; i++)
      indirect_block->indirect_blocks[i] = *sector;
    if (free_map_allocate (1, sector))
    {
      success = true;
      for (int i = 0; i < num_sectors; i++)
      {
        allocate_block(&indirect_block->indirect_blocks[i]);
      }
      block_write(fs_device, *sector, indirect_block);
    }
  }
  free (indirect_block);
  return success;
}

/* Allocates space for the double indirect block
   Similar to indirect version */
static bool
allocate_double_indirect_block (block_sector_t *sector, int num_sectors)
{
  struct double_indirect_block_struct *double_indirect_block = NULL;
  bool success = false;

  // ASSERT(num_sectors > 0);

  double_indirect_block = calloc (1, sizeof *double_indirect_block);
  if (double_indirect_block != NULL)
  {
    for (int i=0; i<128; i++)
      double_indirect_block->double_indirect_blocks[i] = *sector;
    if (free_map_allocate (1, sector))
    {
      success = true;
      int double_indirect_sectors = DIV_ROUND_UP(num_sectors, 128);
      for (int i = 0; i < double_indirect_sectors; i++)
      {
        int indirect_sectors = i == double_indirect_sectors - 1 ? num_sectors % 128 : 128;
        allocate_indirect_block(&double_indirect_block->double_indirect_blocks[i], indirect_sectors);
      }
      block_write(fs_device, *sector, double_indirect_block);
    }
  }
  free(double_indirect_block);
  return success;
}

/* Initializes an inode with LENGTH bytes of data and
   writes the new inode to sector SECTOR on the file system
   device.
   Returns true if successful.
   Returns false if memory or disk allocation fails. */
bool
inode_create (block_sector_t sector, off_t length, bool is_dir)
{
  struct inode_disk *disk_inode = NULL;
  bool success = false;

  ASSERT (length >= 0);
  // printf("create sector %d length %d\n", sector, length);  
  /* If this assertion fails, the inode structure is not exactly
     one sector in size, and you should fix that. */
  ASSERT (sizeof *disk_inode == BLOCK_SECTOR_SIZE);

  disk_inode = calloc (1, sizeof *disk_inode);
  if (disk_inode != NULL)
    {
      size_t sectors = bytes_to_sectors (length);

      //check if the number of sectors is too large
      if (sectors > NUM_DIRECT + 128 + 128*128)
        return false;

      disk_inode->length = length;
      disk_inode->magic = INODE_MAGIC;
      disk_inode->is_dir = is_dir;

      //dont need free_map_allocate as it looks for consecutive
      //probably still need block_write
      //need to figure out where the sectors are, inf just direct or if in indirect, 2indirect

      //initially set blocks to sector. usefull for close to know if block has been allocated since it would be sector
      for (int i=0; i<125; i++)
        disk_inode->block[i] = sector;

      if (sectors > 0)
      {
        // printf ("sectors %d\n", sectors);
        //determine how many direct sectors will be needed
        int direct_sectors = sectors > NUM_DIRECT ? NUM_DIRECT : sectors;
        // printf ("direct sectors %d\n", direct_sectors);
        //allocate space for direct blocks
        for (int i = 0; i < direct_sectors; i++)
        {
          // disk_inode->block[i] = sector;
          // printf ("direct sector %d\n", i);
          allocate_block(&disk_inode->block[i]);
          // printf ("direct sector %d\n", i);
        }
        //how many sectors left over after doing direct blocks
        sectors -= direct_sectors;
        // printf("done direct\n");
        // if (sectors == 0){
        //   // printf("only direct %d\n", direct_sectors);
        //   printf ("direct %d - writing sector %d length %d size %d\n", direct_sectors, sector, disk_inode->length, sizeof disk_inode);
        //   block_write (fs_device, sector, disk_inode);
        //   free (disk_inode);
        //   // struct inode_disk *test = calloc (1, sizeof *test);
        //   // block_read (fs_device, sector, test);
        //   // printf ("read sector %d length %d\n", sector, test->length);
        //   // free (test);

        //   return true;
        // }

        //determine how many indirect sectors will be needed
        int indirect_sectors = sectors > 128 ? 128 : sectors;
        // printf ("indirect sector %d\n", disk_inode->block[NUM_DIRECT]);
        if (indirect_sectors != 0)
          allocate_indirect_block(&disk_inode->block[NUM_DIRECT], indirect_sectors);
        // printf ("indirect sector %d\n", disk_inode->block[NUM_DIRECT]);

        //how many sectors left over after doing indirect blocks
        sectors -= indirect_sectors;
        // printf("done indirect\n");
        // if (sectors == 0){
        //   // printf("direct and indirect %d\n", direct_sectors+indirect_sectors);
        //   block_write (fs_device, sector, disk_inode);
        //   free (disk_inode);
        //   return true;
        // }

        //remaining sectors are double indirect sectors
        int double_indirect_sectors = sectors;
        // printf ("double indirect sectors %d\n", double_indirect_sectors);
        // printf ("double indirect sector %d\n", disk_inode->block[NUM_DIRECT + 1]);
        if (double_indirect_sectors != 0)
          allocate_double_indirect_block(&disk_inode->block[NUM_DIRECT + 1], double_indirect_sectors);
        // printf ("double indirect sector %d\n", disk_inode->block[NUM_DIRECT + 1]);
        // printf ("end - writing sector %d length %d size %d\n", sector, disk_inode->length, sizeof disk_inode);
      }
      block_write (fs_device, sector, disk_inode);
      success = true;
      free (disk_inode);
    }
  return success;
}

/* Reads an inode from SECTOR
   and returns a `struct inode' that contains it.
   Returns a null pointer if memory allocation fails. */
struct inode *
inode_open (block_sector_t sector)
{
  struct list_elem *e;
  struct inode *inode;

  /* Check whether this inode is already open. */
  for (e = list_begin (&open_inodes); e != list_end (&open_inodes);
       e = list_next (e)) 
    {
      inode = list_entry (e, struct inode, elem);
      if (inode->sector == sector) 
        {
          inode_reopen (inode);
          return inode; 
        }
    }

  /* Allocate memory. */
  inode = malloc (sizeof *inode);
  if (inode == NULL)
    return NULL;

  /* Initialize. */
  list_push_front (&open_inodes, &inode->elem);
  inode->sector = sector;
  inode->open_cnt = 1;
  inode->deny_write_cnt = 0;
  inode->removed = false;
  lock_init (&inode->inode_lock);
  block_read (fs_device, inode->sector, &inode->data);
  // printf ("open sector %d length %d\n", sector, inode->data.length);
  return inode;
}

/* Reopens and returns INODE. */
struct inode *
inode_reopen (struct inode *inode)
{
  // printf ("reopen sector %d length %d\n", inode->sector, inode->data.length);
  if (inode != NULL)
    inode->open_cnt++;
  return inode;
}

/* Returns INODE's inode number. */
block_sector_t
inode_get_inumber (const struct inode *inode)
{
  return inode->sector;
}

/* Closes INODE and writes it to disk.
   If this was the last reference to INODE, frees its memory.
   If INODE was also a removed inode, frees its blocks. */
void
inode_close (struct inode *inode) 
{
  /* Ignore null pointer. */
  if (inode == NULL)
    return;
  
  //writes the inode to the disk
  // lock_acquire (&inode->inode_lock);
  // if (inode->sector != 1) 
  // struct dir_entry e2;
  // inode_read_at (inode, &e2, sizeof e2, 0);
  // printf ("close - in use %d e.name %s\n", e2.in_use, e2.name);
  block_write (fs_device, inode->sector, &inode->data);

  // printf ("close sector %d length %d open_cnt %d\n", inode->sector, inode->data.length, inode->open_cnt);
  /* Release resources if this was the last opener. */
  if (--inode->open_cnt == 0)
    {
      /* Remove from inode list and release lock. */
      list_remove (&inode->elem);
      
      //have to one by one free from direct, indirect, 2indirect
      /* Deallocate blocks if removed. */
      if (inode->removed)
        {
          block_sector_t sector = inode->sector;
          free_map_release (sector, 1);
          
          //free direct blocks
          for (int i = 0; i < NUM_DIRECT; i++)
          {
            // printf ("free direct %d\n", inode->data.block[i]);
            if (inode->data.block[i] == sector) //have reached block that wasn't allocated
              break;
            free_map_release (inode->data.block[i], 1);
          }

          //free indirect blocks
          // printf ("sector %d\n", sector);
          // printf ("free indirect %d\n", inode->data.block[NUM_DIRECT]);
          if (inode->data.block[NUM_DIRECT] != sector)
          {
            struct indirect_block_struct *indirect_block = calloc(1, sizeof *indirect_block);
            block_read(fs_device, inode->data.block[NUM_DIRECT], indirect_block);
            for (int i = 0; i < 128; i++)
            {
              if (indirect_block->indirect_blocks[i] == sector)
                break;
              free_map_release (indirect_block->indirect_blocks[i], 1);
            }
            free(indirect_block);
            free_map_release (inode->data.block[NUM_DIRECT], 1);
          }
          
          //free double indirect blocks
          // printf ("free double indirect %d\n", inode->data.block[NUM_DIRECT + 1]);
          if (inode->data.block[NUM_DIRECT + 1] != sector)
          {
            struct double_indirect_block_struct *double_indirect_block = calloc(1, sizeof *double_indirect_block);
            block_read(fs_device, inode->data.block[NUM_DIRECT + 1], double_indirect_block);
            for (int i = 0; i < 128; i++)
            {
              struct indirect_block_struct *indirect_block = calloc(1, sizeof *indirect_block);
              block_read(fs_device, double_indirect_block->double_indirect_blocks[i], &indirect_block);
              if (double_indirect_block->double_indirect_blocks[i] == sector)
                break;
              for (int j = 0; j < 128; j++)
              {
                if (indirect_block->indirect_blocks[j] == sector)
                  break;
                free_map_release (indirect_block->indirect_blocks[j], 1);
              }
              free_map_release (double_indirect_block->double_indirect_blocks[i], 1);
              free(indirect_block);
            }
            free(double_indirect_block);
            free_map_release (inode->data.block[NUM_DIRECT + 1], 1);
          }
          // free_map_release (inode->data.block[NUM_DIRECT + 1], 1);
        }
        // printf ("done if\n");
      // lock_release (&inode->inode_lock);
      free (inode); 
    }
    // printf ("done close\n");
}

/* Marks INODE to be deleted when it is closed by the last caller who
   has it open. */
void
inode_remove (struct inode *inode) 
{
  ASSERT (inode != NULL);
  inode->removed = true;
}

/* Reads SIZE bytes from INODE into BUFFER, starting at position OFFSET.
   Returns the number of bytes actually read, which may be less
   than SIZE if an error occurs or end of file is reached. */
off_t
inode_read_at (struct inode *inode, void *buffer_, off_t size, off_t offset) 
{
  uint8_t *buffer = buffer_;
  off_t bytes_read = 0;
  uint8_t *bounce = NULL;
  // printf("read sector %d size %d offset %d\n", inode->sector, size, offset);

  lock_acquire (&inode->inode_lock);
  while (size > 0) 
    {
      // printf ("inode_read_at: size: %d, offset: %d\n", (int) size, (int) offset);
      /* Disk sector to read, starting byte offset within sector. */
      block_sector_t sector_idx = byte_to_sector (inode, offset);
      int sector_ofs = offset % BLOCK_SECTOR_SIZE;

      /* Bytes left in inode, bytes left in sector, lesser of the two. */
      off_t inode_left = inode_length (inode) - offset;
      int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
      int min_left = inode_left < sector_left ? inode_left : sector_left; 

      /* Number of bytes to actually copy out of this sector. */
      int chunk_size = size < min_left ? size : min_left;
      //chunk should be 512 -> size < min_left. sector left should be 512
      // printf("inode left: %d, sector left: %d, min left: %d, chunk size: %d\n", inode_left, sector_left, min_left, chunk_size);

      if (chunk_size <= 0)
        break;

      if (sector_ofs == 0 && chunk_size == BLOCK_SECTOR_SIZE)
        {
          /* Read full sector directly into caller's buffer. */
          block_read (fs_device, sector_idx, buffer + bytes_read);
        }
      else 
        {
          /* Read sector into bounce buffer, then partially copy
             into caller's buffer. */
          if (bounce == NULL) 
            {
              bounce = malloc (BLOCK_SECTOR_SIZE);
              if (bounce == NULL)
                break;
            }
          block_read (fs_device, sector_idx, bounce);
          memcpy (buffer + bytes_read, bounce + sector_ofs, chunk_size);
        }
      
      /* Advance. */
      size -= chunk_size;
      offset += chunk_size;
      bytes_read += chunk_size;
    }
  free (bounce);
  // printf("bytes read: %d\n", bytes_read);
  lock_release (&inode->inode_lock);
  return bytes_read;
}

/* Grow the indirect block to indirect_sectors size, or allocate it if it was never used */
static bool
grow_indirect_block (block_sector_t *sector, block_sector_t *indirect_sector, int num_sectors)
{
  bool success = false;

  //check if indirect was ever used
  if (*sector == *indirect_sector)
    allocate_indirect_block (indirect_sector, num_sectors);
  else
  {
    //get the indirect block and grow it
    struct indirect_block_struct *indirect_block = calloc(1, sizeof *indirect_block);
    block_read(fs_device, *indirect_sector, indirect_block);
    for (int i = 0; i < num_sectors; i++)
    {
      if (indirect_block->indirect_blocks[i] == *sector)
        allocate_block (&indirect_block->indirect_blocks[i]);
    }
    // block_write (fs_device, data->block[NUM_DIRECT], indirect_block);
    free(indirect_block);
  }


  //allocate space if it is not being used
  // for (int i = 0; i < num_sectors; i++)
  // {
  //   if (indirect_block->indirect_blocks[i] == 0)
  //     allocate_block (indirect_block->indirect_blocks[i]);
  // }
  success = true;
  return success;
}

// static bool
// grow_double_indirect_block (struct double_indirect_block_struct *double_indirect_block, int num_sectors)
// {
//   bool success = false;

//   int double_indirect_sectors = DIV_ROUND_UP(num_sectors, 128);
//   //allocate space. grow_indirect_block checks if it is being used
//   //double_indirect_blocks[i] could != 0 but indirect blocks might not be full
//   for (int i = 0; i < double_indirect_sectors; i++)
//   {
//     int indirect_sectors = i == double_indirect_sectors - 1 ? num_sectors % 128 : 128;
//     grow_indirect_block (double_indirect_block->double_indirect_blocks[i], indirect_sectors);
//   }
//   success = true;
//   return success;
// }

/* Grows the inode to new_length */
static bool 
inode_grow (struct inode_disk *data, block_sector_t *sector, off_t new_length)
{
  bool success = false;
  size_t sectors = bytes_to_sectors (new_length);

  //check if the number of sectors is too large
  if (sectors > NUM_DIRECT + 128 + 128*128)
    return false;
  
  //determine how many direct sectors will be needed
  int direct_sectors = sectors > NUM_DIRECT ? NUM_DIRECT : sectors;
  // printf ("grow sector %d length %d sectors %d\n", *sector, new_length, sectors);
  //if there is space in the direct pointers to grow, then allocate new space
  for (int i=0; i<direct_sectors; i++)
  {
    if (data->block[i] == *sector)
      {
        // printf ("allocate %d\n", i);
        allocate_block (&data->block[i]);
      }
  }

  //determine how many left over after direct blocks
  sectors -= direct_sectors;

  if (sectors == 0)
  {
    block_write (fs_device, *sector, data);
    return true;
  }

  //determine how many indirect sectors will be needed
  int indirect_sectors = sectors > 128 ? 128 : sectors;
  // printf ("indirect sectors %d\n", indirect_sectors);
  grow_indirect_block (sector, &data->block[NUM_DIRECT], indirect_sectors);

  //check if indirect was ever used
  // if (data->block[NUM_DIRECT] == 0)
  //   allocate_indirect_block (data->block[NUM_DIRECT], indirect_sectors);
  // else
  // {
  //   //get the indirect block and grow it
  //   struct indirect_block_struct *indirect_block = calloc(1, sizeof *indirect_block);
  //   block_read(fs_device, data->block[NUM_DIRECT], indirect_block);
  //   grow_indirect_block (indirect_block, indirect_sectors);
  //   // block_write (fs_device, data->block[NUM_DIRECT], indirect_block);
  //   free(indirect_block);
  // }

  //determine how many left over after indirect blocks
  sectors -= indirect_sectors;

  if (sectors == 0)
  {
    block_write (fs_device, *sector, data);
    return true;
  }

  //determine how many double indirect sectors will be needed
  int double_indirect_sectors = sectors;

  //check if double indirect was ever used
  if (data->block[NUM_DIRECT + 1] == *sector)
    allocate_double_indirect_block (&data->block[NUM_DIRECT + 1], double_indirect_sectors);
  else
  {
    //get the double indirect block and grow it
    struct double_indirect_block_struct *double_indirect_block = calloc(1, sizeof *double_indirect_block);
    int double_indirect_max_idx = DIV_ROUND_UP(double_indirect_sectors, 128);
    block_read(fs_device, data->block[NUM_DIRECT + 1], double_indirect_block);
    for (int i=0; i<double_indirect_max_idx; i++)
    {
      int indirect_sectors = i == double_indirect_max_idx - 1 ? double_indirect_sectors % 128 : 128;
      grow_indirect_block (sector, &double_indirect_block->double_indirect_blocks[i], indirect_sectors);
      // if (double_indirect_block->double_indirect_blocks[i].indirect_blocks == 0)
      //   allocate_indirect_block (double_indirect_block->double_indirect_blocks[i].indirect_blocks, indirect_sectors);
      // else
      // {
      //   struct indirect_block_struct *indirect_block = calloc(1, sizeof *indirect_block);
      //   block_read(fs_device, double_indirect_block->double_indirect_blocks[i].indirect_blocks, indirect_block);
      //   grow_indirect_block (indirect_block, indirect_sectors);
      //   // block_write (fs_device, double_indirect_block->double_indirect_blocks[i].indirect_blocks, indirect_block);
      //   free(indirect_block);
      // }
    }
    free(double_indirect_block);
  }
  block_write (fs_device, *sector, data);
  success = true;
  return success;
}

/* Writes SIZE bytes from BUFFER into INODE, starting at OFFSET.
   Returns the number of bytes actually written, which may be
   less than SIZE if end of file is reached or an error occurs.
   (Normally a write at end of file would extend the inode, but
   growth is not yet implemented.) */
off_t
inode_write_at (struct inode *inode, const void *buffer_, off_t size,
                off_t offset) 
{
  const uint8_t *buffer = buffer_;
  off_t bytes_written = 0;
  uint8_t *bounce = NULL;
  
  // printf("write sector %d size %d offset %d\n", inode->sector, (int) size, (int) offset);
  
  lock_acquire (&inode->inode_lock);
  if (inode->deny_write_cnt)
    {
      lock_release (&inode->inode_lock);
      return 0;
    }
  
  //want to write at/past EOF
  if (offset >= inode_length (inode))
  {
    // printf("grow from length %d to off %d + size %d = %d\n", inode_length(inode), offset, size, offset+size);
    //grow file
    //would this just recopy everything but with more room?
    //no its empty -> make function with similar code or refactor create?
    if (!inode_grow(&inode->data, &inode->sector, offset + size))
    {
      lock_release (&inode->inode_lock);
      // printf ("fail\n");
      return 0;
    }
    inode->data.length = offset + size;
    // printf ("new length %d\n", inode_length (inode));  
  }

  while (size > 0) 
    {
      // printf ("inode_write_at: size: %d, offset: %d\n", (int) size, (int) offset);
      /* Sector to write, starting byte offset within sector. */
      block_sector_t sector_idx = byte_to_sector (inode, offset);
      int sector_ofs = offset % BLOCK_SECTOR_SIZE;

      /* Bytes left in inode, bytes left in sector, lesser of the two. */
      off_t inode_left = inode_length (inode) - offset;

      int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
      int min_left = inode_left < sector_left ? inode_left : sector_left; //like in read changed inode_left to size -> broke creating inode

      /* Number of bytes to actually write into this sector. */
      int chunk_size = size < min_left ? size : min_left;

      // printf("inode left: %d, sector left: %d, min left: %d, chunk size: %d\n", inode_left, sector_left, min_left, chunk_size);

      if (chunk_size <= 0)
        break;

      if (sector_ofs == 0 && chunk_size == BLOCK_SECTOR_SIZE)
        {
          /* Write full sector directly to disk. */
          block_write (fs_device, sector_idx, buffer + bytes_written);
        }
      else 
        {
          /* We need a bounce buffer. */
          if (bounce == NULL) 
            {
              bounce = malloc (BLOCK_SECTOR_SIZE);
              if (bounce == NULL)
                break;
            }

          /* If the sector contains data before or after the chunk
             we're writing, then we need to read in the sector
             first.  Otherwise we start with a sector of all zeros. */
          if (sector_ofs > 0 || chunk_size < sector_left) 
            block_read (fs_device, sector_idx, bounce);
          else
            memset (bounce, 0, BLOCK_SECTOR_SIZE);
          memcpy (bounce + sector_ofs, buffer + bytes_written, chunk_size);
          block_write (fs_device, sector_idx, bounce);
          // printf ("else - write sector %d\n", sector_idx);
        }

      /* Advance. */
      size -= chunk_size;
      offset += chunk_size;
      bytes_written += chunk_size;
      // printf ("bytes_written %d\n", bytes_written);
    }
  free (bounce);
  lock_release (&inode->inode_lock);
  return bytes_written;
}

/* Disables writes to INODE.
   May be called at most once per inode opener. */
void
inode_deny_write (struct inode *inode) 
{
  inode->deny_write_cnt++;
  ASSERT (inode->deny_write_cnt <= inode->open_cnt);
}

/* Re-enables writes to INODE.
   Must be called once by each inode opener who has called
   inode_deny_write() on the inode, before closing the inode. */
void
inode_allow_write (struct inode *inode) 
{
  ASSERT (inode->deny_write_cnt > 0);
  ASSERT (inode->deny_write_cnt <= inode->open_cnt);
  inode->deny_write_cnt--;
}

/* Returns the length, in bytes, of INODE's data. */
off_t
inode_length (const struct inode *inode)
{
  return inode->data.length;
}

/* returns if the inode is a directory*/
bool
inode_is_dir (struct inode *inode)
{
  return inode->data.is_dir;
}