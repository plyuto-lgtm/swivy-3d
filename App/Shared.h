// Swift can't call shm_open, because it takes a variable number of arguments.
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

/// New shared memory without a name, so it is gone as soon as nobody uses it. -1 when there is none.
static inline int openSharedMemory(void) {
  char name[32];
  snprintf(name, sizeof name, "/swivy-%08x%08x", arc4random(), arc4random());
  const int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
  if (fd >= 0) shm_unlink(name);
  return fd;
}
