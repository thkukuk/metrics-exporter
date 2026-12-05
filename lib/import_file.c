// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "basics.h"
#include "import_file.h"

int
import_file(const char *path, char **result)
{
  _cleanup_close_ int fd = -EBADF;

  fd = open(path, O_RDONLY);
  if (fd < 0)
    return -errno;

  struct stat st;
  if (fstat(fd, &st) < 0)
    return -errno;

  if (!S_ISREG(st.st_mode) || st.st_size < 0)
    {
      /* st_size may be 0 or unreliable on /proc, /sys, FIFOs, or sockets */
      return -EINVAL;
    }

  size_t size = (size_t)st.st_size;
  _cleanup_free_ char *buf = malloc(size + 1);
  if (!buf)
    return -ENOMEM;

  size_t total = 0;
  while (total < size)
    {
      ssize_t n = read(fd, buf + total, size - total);
      if (n < 0)
	{
	  if (errno == EINTR)
	    continue;
	  return -errno;
        }
      if (n == 0)
	break; /* File shrank while reading */
      total += (size_t)n;
    }

  buf[total] = '\0';
  *result = TAKE_PTR(buf);
  return 0;
}
