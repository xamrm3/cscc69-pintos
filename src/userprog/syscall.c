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
static struct opened_file *find_file (int);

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
 
/* Writes BYTE to user address UDST.
   UDST must be below PHYS_BASE.
   Returns true if successful, false if a segfault occurred. */
static bool
put_user (uint8_t *udst, uint8_t byte)
{
  check_below (udst);
  int error_code;
  asm ("movl $1f, %0; movb %b2, %1; 1:"
       : "=&a" (error_code), "=m" (*udst) : "q" (byte));
  return error_code != -1;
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
  // printf ("syscall number: %u -- should be %u\n", syscall_number, SYS_WRITE);

  copy_in (args, (uint32_t *) f->esp + 1, sizeof *args * 3);
  // printf ("fd: %d -- should be %d\n", args[0], STDOUT_FILENO);
  // printf ("buffer: %p\n", args[1]);
  // printf ("size: %d\n", args[2]);

  //putbuf (args[1], args[2]);

  //f->eax = args[2];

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
exec (const char *cmd_line)//some tests might not work until wait works
{
  check_below (cmd_line); //bound-3 passes test but should fail
  // printf ("exec: %s\n", cmd_line);
  return process_execute (cmd_line);
}

static int
wait (pid_t pid)
{
  printf ("wait: %d\n", pid);
  return process_wait(pid); //have to properly impliment
}

static bool
create (const char *file, unsigned initial_size) //create-empty doesnt complete?
{
  check_below (file);
  bool success;
  lock_acquire(&file_lock);
  success = filesys_create(file, initial_size);
  lock_release(&file_lock);
  return success;
}

static bool
remove (const char *file)
{
  check_below (file);
  bool success;
  lock_acquire(&file_lock);
  success = filesys_remove(file);
  lock_release(&file_lock);
  return success;
}

static int
open (const char *file)
{
  check_below (file);
  //bool = filesys_open(file)
  //if null then exit
  //need to implement child stuff first -actually maybe no
  //assosiate a fd with each opened file
  //threads have list of files. files have to be associated with fd -> data struct of fd and file?
  //first fd is 2. subsequent fds should be 3, 4, ...
  //order files by fd, get last file, new life is last->fd + 1
  //can use list_back on non empty. use list_empty to check
  //track next free fd in thread since each thread has its own fds, init to 2
  //much faster and easier to do
  struct opened_file *new_file = palloc_get_page(0);
  struct thread *cur = thread_current();
  new_file->fd = cur->free_fd;
  cur->free_fd++;
  lock_acquire(&file_lock);
  new_file->file = filesys_open(file);
  lock_release(&file_lock);

  if (new_file->file != NULL)
  {
    list_push_back (&cur->opened_files, &new_file->elem);
    // printf ("opened %d\n", new_file->fd);
    return new_file->fd;
  }
  return -1;
}

static int
filesize (int fd)
{
  //file_length(file) where file is associated with some fd
  //have to have a way to find what file is associated with each fd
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
      //char c = input_getc();
      input_getc();
      //build a string with c and put it in buffer? how?
      //input.c has its own buffer so maybe not? 
    }
  }
  else
  {
    //get open file and use 
    //num_read = file_read(file)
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
  // printf ("fd: %d\n", fd);
  // printf ("buff: %p\n", buffer);

  check_below(buffer);
  unsigned buffer_limit = 300;
  int num_written = 0;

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
    // write to some other file fd
    // get the file associated with fd
    // written = file_write(file, buffer, size)
    struct opened_file *file = find_file (fd);
    if (file == NULL)
      return -1;
    lock_acquire(&file_lock);
    num_written = file_write(file->file, buffer, size);
    lock_release(&file_lock);
    // printf ("wrote %d to file %d\n", num_written, fd);
  }
  return num_written;
}

static void
seek (int fd, unsigned position)
{
  // get file associated with fd
  // file_seek(file, position)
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
  // get file associated with fd
  //return file_tell(file)
  //0 if there is none to read?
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
  //get file associated with fd
  //file_close(file)
  //deassociate fd with file?
  struct opened_file *file = find_file (fd);
  if (file != NULL)
  {
    lock_acquire(&file_lock);
    file_close(file->file);
    lock_release(&file_lock);
    list_remove (&file->elem);
    palloc_free_page(file);
  }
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
