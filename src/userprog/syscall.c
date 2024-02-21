#include "userprog/syscall.h"
#include <stdio.h>
#include <syscall-nr.h>
#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "devices/shutdown.h"
#include "userprog/pagedir.h"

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

void
syscall_init (void) 
{
  intr_register_int (0x30, 3, INTR_ON, syscall_handler, "syscall");
}

/* Checks if ptr is below PHYS_BASE*/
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

  //probably have to change most of this, just filler arg passing for now
  switch (syscall_number) {
    case SYS_HALT: //0
      halt ();
      break;
    case SYS_EXIT: //1
      exit (0); //if called from here, its always ok so just 0?
      break;
    case SYS_EXEC: //2
      f->eax = exec (args[0]);
      break;
    case SYS_WAIT: //3
      f->eax = wait (args[0]);
      break;
    case SYS_CREATE: //4
      f->eax = create (args[0], args[1]);
      break;
    case SYS_REMOVE: //5
      f->eax = remove (args[0]);
      break;
    case SYS_OPEN: //6
      f->eax = open (args[0]);
      break;
    case SYS_FILESIZE: //7
      f->eax = filesize (args[0]);
      break;
    case SYS_READ: //8
      f->eax = read (args[0], args[1], args[2]);
      break;
    case SYS_WRITE: //9
      f->eax = write (args[0], (void *) args[1], (unsigned) args[2]);
      break;
    case SYS_SEEK: //10
      seek (args[0], args[1]);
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
exec (const char *cmd_line)
{
  //check cmd_line valid?
  return -1;
}

static int
wait (pid_t pid)
{
  return -1;
}

static bool
create (const char *file, unsigned initial_size)
{
  return false;
}

static bool
remove (const char *file)
{
  return false;
}

static int
open (const char *file)
{
  return -1;
}

static int
filesize (int fd)
{
  return -1;
}

static int
read (int fd, void *buffer, unsigned size)
{
  return -1;
}

static int
write (int fd, const void *buffer, unsigned size)
{
  unsigned buffer_limit = 300;
  int written = 0;

  if (fd == 1)
  {
    for (; size > buffer_limit; size -= buffer_limit)
    {
      putbuf (buffer, buffer_limit);
      written += buffer_limit;
    }
    putbuf (buffer, size);
    written += size;
  }
  else
  {
    // write to some other file fd
  }
  return written;
}

static void
seek (int fd, unsigned position)
{
}

static unsigned
tell (int fd)
{
  return -1;
}

static void
close (int fd)
{
}