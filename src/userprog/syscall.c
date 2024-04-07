#include "userprog/syscall.h"
#include <stdio.h>
#include <syscall-nr.h>
#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "devices/shutdown.h"
#include "devices/input.h"
#include "userprog/pagedir.h"
#include "userprog/process.h"
#include "filesys/filesys.h"
#include "filesys/file.h"
#include "threads/synch.h"
#include "threads/palloc.h"
#include "threads/malloc.h"
#include <string.h>
#include "filesys/directory.h"
#include "filesys/free-map.h"
#include "filesys/inode.h"


static void syscall_handler (struct intr_frame *);
static void check_below (const void *);
static void halt (void);
static void exit (int);
static pid_t exec (const char *);
static int wait (pid_t);
static bool create (const char *, unsigned);
static bool remove (const char *);
static int open (const char *);
static int filesize (int);
static int read (int, void *, unsigned);
static int write (int, const void *, unsigned);
static void seek (int, unsigned);
static unsigned tell (int);
static void close (int);
static bool chdir (const char *);
static bool mkdir (const char *);
static bool readdir (int, char *);
static bool isdir (int);
static int inumber (int);

static struct opened_file *find_file (int);
static char *rel_to_abs_path (const char *);

static struct lock file_lock;

void
syscall_init (void) 
{
  intr_register_int (0x30, 3, INTR_ON, syscall_handler, "syscall");
  lock_init (&file_lock);
}

/* Checks if ptr is below PHYS_BASE and exits if it is invalid*/
static void
check_below (const void *ptr)
{
  if (ptr == NULL || is_kernel_vaddr (ptr))
    exit (-1);
  if (pagedir_get_page(thread_current()->pagedir, ptr) == NULL)
    exit (-1);
}

/* Reads a byte at user virtual address UADDR.
   UADDR must be below PHYS_BASE.
   Returns the byte value if successful, -1 if a segfault
   occurred. */
static int
get_user (const uint8_t *uaddr)
{
  check_below (uaddr);
  int result;
  asm ("movl $1f, %0; movzbl %1, %0; 1:"
       : "=&a" (result) : "m" (*uaddr));
  return result;
}

// have to check if USCR is below PHYS_BASE
static void
copy_in (void *dst_, const void *uscr_, size_t size)
{
  uint8_t *dst = dst_;
  const uint8_t *uscr = uscr_;
  check_below (uscr);
  for (; size > 0; size--, dst++, uscr++)
    *dst = get_user (uscr);
  
}

static void
syscall_handler (struct intr_frame *f UNUSED) 
{
  // figure out what syscall needs to happen based on syscall_number?
  unsigned syscall_number;
  int args[3];

  copy_in (&syscall_number, f->esp, sizeof syscall_number);

  copy_in (args, (uint32_t *) f->esp + 1, sizeof *args * 3);

  switch (syscall_number) {
    case SYS_HALT: //0
      halt ();
      break;
    case SYS_EXIT: //1
      exit (args[0]);
      break;
    case SYS_EXEC: //2
      f->eax = exec ((const char*) args[0]);
      break;
    case SYS_WAIT: //3
      f->eax = wait (args[0]);
      break;
    case SYS_CREATE: //4
      f->eax = create ((const char*) args[0], args[1]);
      break;
    case SYS_REMOVE: //5
      f->eax = remove ((const char*) args[0]);
      break;
    case SYS_OPEN: //6
      f->eax = open ((const char *) args[0]);
      break;
    case SYS_FILESIZE: //7
      f->eax = filesize (args[0]);
      break;
    case SYS_READ: //8
      f->eax = read (args[0], (void *) args[1], (unsigned) args[2]);
      break;
    case SYS_WRITE: //9
      f->eax = write (args[0], (void *) args[1], (unsigned) args[2]);
      break;
    case SYS_SEEK: //10
      seek (args[0], (unsigned) args[1]);
      break;
    case SYS_TELL: //11
      f->eax = tell (args[0]);
      break;
    case SYS_CLOSE: //12
      close (args[0]);
      break;
    //skip mapping 13 and 14
    case SYS_CHDIR: //15
      f->eax = chdir ((const char *) args[0]);
      break;
    case SYS_MKDIR: //16
      f->eax = mkdir ((const char *) args[0]);
      break;
    case SYS_READDIR: //17
      f->eax = readdir (args[0], (char *) args[1]);
      break;
    case SYS_ISDIR: //18
      f->eax = isdir (args[0]);
      break;
    case SYS_INUMBER: //19
      f->eax = inumber (args[0]);
      break;
  }
}

// System calls

static void
halt (void)
{
  shutdown_power_off ();
}

static void
exit (int status)
{
  thread_current ()->exit_status = status;
  thread_exit ();
}

static pid_t
exec (const char *cmd_line)
{
  check_below (cmd_line);
  return process_execute (cmd_line);
}

static int
wait (pid_t pid)
{
  return process_wait(pid);
}

static bool
create (const char *file, unsigned initial_size)
{
  check_below (file);
  bool success;

  char *path = rel_to_abs_path (file);
  // printf ("absolute path %s\n", path);

  //get the path as tokens
  char *token, *save_ptr, *path_copy;
  char **tokens = (char **) malloc (sizeof(char *) * 100);
  int idx = 0;

  path_copy = (char *) malloc (sizeof(char) * 100);
  strlcpy (path_copy, path, strlen(path) + 1);
  for (token = strtok_r(path_copy, "/", &save_ptr); token != NULL;
       token = strtok_r(NULL, "/", &save_ptr))
  {
    tokens[idx] = token;
    idx++;
  }
  // printf ("idx %d\n", idx);

  //check that the directory path exists not including last token, which is being created
  struct dir *cur_dir = dir_open_root();
  struct inode *inode;
  for (int i = 0; i < idx-1; i++)
  {
    if (!dir_lookup(cur_dir, tokens[i], &inode))
    {
      // printf ("Directory %s not found\n", tokens[i]);
      //no directory found, invalid dir
      dir_close(cur_dir);
      return false;
    }
    dir_close(cur_dir);
    cur_dir = dir_open(inode);
  }

  lock_acquire(&file_lock);
  success = filesys_create_with_dir(tokens[idx-1], initial_size, cur_dir);
  lock_release(&file_lock);

  dir_close(cur_dir);
  return success;
}

static bool
remove (const char *file)
{
  check_below (file);
  bool success;

  char *path = rel_to_abs_path (file);
  // printf ("absolute path %s\n", path);

  //get the path as tokens
  char *token, *save_ptr, *path_copy;
  char **tokens = (char **) malloc (sizeof(char *) * 100);
  int idx = 0;

  path_copy = (char *) malloc (sizeof(char) * 100);
  strlcpy (path_copy, path, strlen(path) + 1);
  for (token = strtok_r(path_copy, "/", &save_ptr); token != NULL;
       token = strtok_r(NULL, "/", &save_ptr))
  {
    tokens[idx] = token;
    idx++;
  }
  // printf ("idx %d\n", idx);

  //check that the directory path exists not including last token, which is being removed
  struct dir *cur_dir = dir_open_root();
  struct inode *inode;
  for (int i = 0; i < idx-1; i++)
  {
    if (!dir_lookup(cur_dir, tokens[i], &inode))
    {
      // printf ("Directory %s not found\n", tokens[i]);
      //no directory found, invalid dir
      dir_close(cur_dir);
      return false;
    }
    dir_close(cur_dir);
    cur_dir = dir_open(inode);
  }

  lock_acquire(&file_lock);
  success = filesys_remove_with_dir(tokens[idx-1], cur_dir);
  lock_release(&file_lock);

  dir_close(cur_dir);
  return success;
}

static int
open (const char *file)
{
  check_below (file);

  // printf ("open %s\n", file);
  char *path = rel_to_abs_path (file);
  // printf ("absolute path %s\n", path); //shouldnt this be /a/b?

  //get the path as tokens
  char *token, *save_ptr, *path_copy;
  char **tokens = (char **) malloc (sizeof(char *) * 100);
  int idx = 0;

  path_copy = (char *) malloc (sizeof(char) * 100);
  strlcpy (path_copy, path, strlen(path) + 1);
  for (token = strtok_r(path_copy, "/", &save_ptr); token != NULL;
       token = strtok_r(NULL, "/", &save_ptr))
  {
    tokens[idx] = token;
    idx++;
  }
  // printf ("idx %d\n", idx);

  //check that the directory path exists not including last token, which is being opened
  struct dir *cur_dir = dir_open_root();
  struct inode *inode;
  for (int i = 0; i < idx-1; i++)
  {
    if (!dir_lookup(cur_dir, tokens[i], &inode))
    {
      // printf ("Directory %s not found\n", tokens[i]);
      //no directory found, invalid dir
      dir_close(cur_dir);
      return false;
    }
    dir_close(cur_dir);
    cur_dir = dir_open(inode);
  }

  struct opened_file *new_file = malloc(sizeof(struct opened_file));
  struct thread *cur = thread_current();

  //check if root is being opened
  if (idx == 0)
  {
    lock_acquire(&file_lock);
    new_file->fd = cur->free_fd;
    cur->free_fd++;
    new_file->is_dir = true;
    new_file->file = (struct file *) dir_open_root();
    if (new_file->file != NULL)
    {
      list_push_back (&cur->opened_files, &new_file->elem);
      dir_close (cur_dir);
      lock_release(&file_lock);
      return new_file->fd;
    } 
    free (new_file);
    dir_close(cur_dir);
    lock_release(&file_lock);
    return -1;
  }

  //something else being opened
  lock_acquire(&file_lock);
  new_file->fd = cur->free_fd;
  cur->free_fd++;
  new_file->file = filesys_open_with_dir (tokens[idx-1], cur_dir);
  new_file->is_dir = inode_is_dir(file_get_inode(new_file->file));

  if (new_file->file != NULL)
  {
    list_push_back (&cur->opened_files, &new_file->elem);
    dir_close (cur_dir);
    lock_release(&file_lock);
    return new_file->fd;
  }
  dir_close(cur_dir);
  free (new_file);
  lock_release(&file_lock);
  return -1;
}

static int
filesize (int fd)
{
  struct opened_file *file = find_file (fd);
  int size;
  if (file == NULL)
    return 0;
  lock_acquire(&file_lock);
  size = file_length(file->file);
  lock_release(&file_lock);
  return size;
}

static int
read (int fd, void *buffer, unsigned size)
{
  check_below (buffer);
  unsigned num_read = 0;
  if (fd == 0)
  {
    for (; num_read < size; num_read++)
    {
      input_getc();
    }
  }
  else
  {
    struct opened_file *file = find_file (fd);
    if (file == NULL)
      return -1;
    lock_acquire(&file_lock);
    num_read = file_read(file->file, buffer, size);
    lock_release(&file_lock);
  }
  return num_read;
}

static int
write (int fd, const void *buffer, unsigned size)
{
  check_below(buffer);
  unsigned buffer_limit = 300;
  int num_written = 0;
  // printf ("write %d size %d\n", fd, size);
  if (fd == 1)
  {
    for (; size > buffer_limit; size -= buffer_limit)
    {
      putbuf (buffer, buffer_limit);
      num_written += buffer_limit;
    }
    putbuf (buffer, size);
    num_written += size;
  }
  else
  {
    struct opened_file *file = find_file (fd);
    if (file == NULL || file->is_dir)
      return -1;
    lock_acquire(&file_lock);
    num_written = file_write(file->file, buffer, size);
    lock_release(&file_lock);
  }
  // printf("***num written %d\n", num_written);
  return num_written;
}

static void
seek (int fd, unsigned position)
{
  struct opened_file *file = find_file (fd);
  if (file != NULL)
  {
    lock_acquire(&file_lock);
    file_seek(file->file, position);
    lock_release(&file_lock);
  }
}

static unsigned
tell (int fd)
{
  struct opened_file *file = find_file (fd);
  int position = 0;
  if (file != NULL)
  {
    lock_acquire(&file_lock);
    position = file_tell(file->file);
    lock_release(&file_lock);
  }
  return position;
}

static void
close (int fd)
{
  struct opened_file *file = find_file (fd);
  if (file != NULL)
  {
    if (file->is_dir)
      dir_close((struct dir *) file->file);
    else
    {
      lock_acquire(&file_lock);
      file_close(file->file);
      lock_release(&file_lock);
    }
    list_remove (&file->elem);
    free(file);
  }
}

static bool
chdir (const char *dir)
{
  check_below (dir);

  char *path = rel_to_abs_path (dir);
  // printf ("absolute path %s\n", path);
  // printf ("cur path %s\n", thread_current()->abs_path);

  if (!strcmp (path, "/"))
  {
    thread_current()->abs_path = "/";
    return true;
  }

  //get the path as tokens
  char *token, *save_ptr, *path_copy;
  char **tokens = (char **) malloc (sizeof(char *) * 100);
  int idx = 0;

  path_copy = (char *) malloc (sizeof(char) * 100);
  strlcpy (path_copy, path, strlen(path) + 1);
  for (token = strtok_r(path_copy, "/", &save_ptr); token != NULL;
       token = strtok_r(NULL, "/", &save_ptr))
  {
    tokens[idx] = token;
    idx++;
  }
  // printf ("idx %d\n", idx);

  //check that the directory exists
  struct dir *cur_dir = dir_open_root();
  struct inode *inode;
  for (int i = 0; i < idx; i++)
  {
    if (!dir_lookup(cur_dir, tokens[i], &inode))
    {
      // printf ("Directory %s not found\n", tokens[i]);
      //no directory found, invalid dir
      dir_close(cur_dir);
      return false;
    }
    dir_close(cur_dir);
    cur_dir = dir_open(inode);
  }
  dir_close(cur_dir);

  //rebuild dir and update
  char *new_path = malloc(sizeof(char) * 100);

  strlcpy (new_path, "/", 2);
  for (int i=0; i<idx; i++)
  {
    if (i != 0)
      strlcat (new_path, "/", strlen(new_path) + strlen("/") + 1);
    strlcat (new_path, tokens[i], strlen(new_path) + strlen(tokens[i]) + 1);
  }
  thread_current()->abs_path = new_path;
  return true;
}

static bool
mkdir (const char *dir)
{
  check_below (dir);
  // printf ("mkdir %s\n", dir);
  char *path = rel_to_abs_path (dir);
  // printf ("absolute path %s\n", path);

  if (!strcmp (path, "/"))
    return false;

  //get the path as tokens
  char *token, *save_ptr, *path_copy;
  char **tokens = (char **) malloc (sizeof(char *) * 100);
  int idx = 0;

  path_copy = (char *) malloc (sizeof(char) * 100);
  strlcpy (path_copy, path, strlen(path) + 1);
  for (token = strtok_r(path_copy, "/", &save_ptr); token != NULL;
       token = strtok_r(NULL, "/", &save_ptr))
  {
    tokens[idx] = token;
    idx++;
  }

  //check if each part of the path exists except for last (thats the dir being made)
  struct dir *cur_dir = dir_open_root();
  struct inode *inode;
  for (int i = 0; i < idx - 1; i++)
  {
    if (!dir_lookup(cur_dir, tokens[i], &inode))
    {
      //no directory found, invalid mkdir
      dir_close(cur_dir);
      return false;
    }
    dir_close(cur_dir);
    cur_dir = dir_open(inode);
  }

  if (dir_lookup(cur_dir, tokens[idx - 1], &inode))
  {
    //dir already exists
    dir_close(cur_dir);
    return false;
  }

  //create dir
  block_sector_t sector;
  if (!free_map_allocate(1, &sector))
  {
    dir_close(cur_dir);
    return false;
  }

  if (!dir_create(sector, 16)) //dir initial size of 16
  {
    free_map_release(sector, 1);
    dir_close(cur_dir);
    return false;
  }

  bool success = dir_add(cur_dir, tokens[idx - 1], sector);

  dir_close(cur_dir);
  return success;
}

static bool
readdir (int fd, char *name)
{
  struct opened_file *file = find_file (fd);
  if (file == NULL || !file->is_dir)
    return false;
  return dir_readdir((struct dir *) file->file, name);
}

static bool
isdir (int fd)
{
  struct opened_file *file = find_file (fd);
  if (file == NULL)
    return false;
  return file->is_dir;
}

static int
inumber (int fd)
{
  struct opened_file *file = find_file (fd);
  if (file == NULL)
    return -1;
  struct inode *inode = file_get_inode(file->file);
  if (inode == NULL)
    return -1;
  return inode_get_inumber(inode);
}

// Helpers
static struct opened_file *
find_file (int fd)
{
  struct thread *cur = thread_current();
  struct list_elem *e;
  for (e = list_begin (&cur->opened_files); e != list_end (&cur->opened_files);
       e = list_next (e))
    {
      struct opened_file *file = list_entry (e, struct opened_file, elem);
      if (file->fd == fd)
        return file;
    } 
  return NULL;
}

/* Translates the relative path into an absolute path*/
static char *
rel_to_abs_path (const char *rel_path)
{
  //check if the ralative path is an absolute path
  if (rel_path[0] == '/')
    return (char *) rel_path;

  // printf ("rel path %s, cur_path %s\n", rel_path, thread_current()->abs_path);

  char *token, *save_ptr;
  
  //get tokens of rel_path 
  char *rel_path_copy = (char *) malloc (sizeof(char) * 100); //idk how much space to give so start with 100 chars
  char **rel_path_tokens = (char **) malloc (sizeof(char *) * 100);
  int rel_idx = 0;

  strlcpy (rel_path_copy, rel_path, strlen(rel_path) + 1);
  // printf ("rel path copy %s\n", rel_path_copy);
  for(token = strtok_r(rel_path_copy, "/", &save_ptr); token != NULL; 
      token = strtok_r(NULL, "/", &save_ptr))
  {
    rel_path_tokens[rel_idx] = token;
    rel_idx++;
  }

  //get tokens of current thready path
  char *cur_path_copy = (char *) malloc (sizeof(char) * 100);
  char **cur_path_tokens = (char **) malloc (sizeof(char *) * 100);
  int cur_idx = 0;

  strlcpy (cur_path_copy, thread_current()->abs_path, strlen(thread_current()->abs_path) + 1);
  // printf ("cur path copy %s\n", cur_path_copy);
  for(token = strtok_r(cur_path_copy, "/", &save_ptr); token != NULL;
      token = strtok_r(NULL, "/", &save_ptr))
  {
    cur_path_tokens[cur_idx] = token;
    cur_idx++;
  }

  //rel_idx and cur_idx are now length of each respective tokens

  //build the absolute path tokens by adding rel_path_copy to end of cur_path_copy
  for (int i=0; i<rel_idx; i++)
  {
    if (strcmp(rel_path_tokens[i], "..") == 0)
    {
      cur_idx--;
      if (cur_idx < 0)
        return NULL;
    }
    else if (strcmp(rel_path_tokens[i], ".") != 0)
    {
      cur_path_tokens[cur_idx] = rel_path_tokens[i];
      cur_idx++;
    }
  }

  //build the absolute path
  char *abs_path = (char *) malloc (sizeof(char) * cur_idx);
  strlcpy (abs_path, "/", 2);
  for (int i=0; i<cur_idx; i++)
  {
    if (i != 0)
      strlcat (abs_path, "/", strlen(abs_path) + strlen("/") + 1);
    strlcat (abs_path, cur_path_tokens[i], strlen(abs_path) + strlen(cur_path_tokens[i]) + 1);
    // printf ("abs path %s\n", abs_path);
  }
  return abs_path;
}