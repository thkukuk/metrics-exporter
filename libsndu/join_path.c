// SPDX-License-Identifier: LGPL-2.1-or-later 

#include "config.h"

#include <errno.h>

#include "basics.h"
#include "join_path.h"
	
int
join_path(const char *a, const char *b, char **ret)
{
  _cleanup_free_ char *val = NULL;
  char *p;

  val = calloc(1, strlen(a) + strlen(b) + 2);
  if (!val)
    return -ENOMEM;

  p = stpcpy(val, a);
  while (p > val && p[-1] == '/')
    {
      p[-1] = '\0';
      p--;
    }
  p = stpcpy(p, "/");
  while (b[0] == '/')
    b++;
  stpcpy(p, b);

  *ret = TAKE_PTR(val);
  return 0;
}
