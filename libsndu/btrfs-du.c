// SPDX-License-Identifier: LGPL-2.1-or-later

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/ioctl.h>

#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>
#include <linux/fiemap.h>
#include <linux/fs.h>

#include "basics.h"
#include "btrfs-du.h"
#include "btrfs-misc.h"

// "btrfs filesystem du -s" style usage calculation 

/*
 * Inline extents don't take data space, delalloc/unknown extents
 * can't be accounted reliably -- same exclusion btrfs-progs uses.
 */
#define DU_SKIP_FLAGS (FIEMAP_EXTENT_UNKNOWN | FIEMAP_EXTENT_DELALLOC | FIEMAP_EXTENT_DATA_INLINE)

/* simple chained hash set of (inode, subvol) pairs for hardlink detection */
struct seen_inode {
  uint64_t ino, subvol;
  struct seen_inode *next;
};

#define SEEN_HASH_BITS 14
#define SEEN_HASH_SIZE (1u << SEEN_HASH_BITS)

struct du_ctxt {
  struct seen_inode *seen[SEEN_HASH_SIZE];
};

static unsigned int
seen_hash(uint64_t ino, uint64_t subvol)
{
  uint64_t h = ino * 0x9E3779B97F4A7C15ULL + subvol;
  return (unsigned int)((h >> (64 - SEEN_HASH_BITS)) & (SEEN_HASH_SIZE - 1));
}

static bool
du_inode_seen_or_mark(struct du_ctxt *ctxt, uint64_t ino, uint64_t subvol)
{
  unsigned int h = seen_hash(ino, subvol);
  struct seen_inode *si;

  for (si = ctxt->seen[h]; si; si = si->next)
    if (si->ino == ino && si->subvol == subvol)
      return true;

  si = malloc(sizeof(*si));
  if (!si)
    { // XXX return error
      // warn("Out of memory!");
      exit(EXIT_FAILURE);
    }
  si->ino = ino;
  si->subvol = subvol;
  si->next = ctxt->seen[h];
  ctxt->seen[h] = si;

  return false;
}

static void
du_ctxt_clear(struct du_ctxt *ctxt)
{
  for (size_t i = 0; i < SEEN_HASH_SIZE; i++)
    {
      struct seen_inode *si = ctxt->seen[i];

      while (si)
	{
	  struct seen_inode *next = si->next;
	  free(si);
	  si = next;
	}
      ctxt->seen[i] = NULL;
    }
}

/*
 * Sum up total and shared bytes of all extents of the regular file
 * open as "fd", the same way btrfs-progs' du_calc_file_space() does.
 */
static int
du_calc_file_space(int fd, uint64_t *ret_total, uint64_t *ret_shared)
{
  char buf[16384];
  struct fiemap *fiemap = (struct fiemap *)buf;
  struct fiemap_extent *fm_ext = fiemap->fm_extents;
  unsigned int count = (sizeof(buf) - sizeof(*fiemap)) / sizeof(struct fiemap_extent);
  uint64_t total = 0, shared = 0;
  bool last = false;

  memset(fiemap, 0, sizeof(*fiemap));

  do
    {
      unsigned int i;

      fiemap->fm_length = ~0ULL;
      fiemap->fm_extent_count = count;

      if (ioctl(fd, FS_IOC_FIEMAP, fiemap) < 0)
	return -errno;

      if (fiemap->fm_mapped_extents == 0)
	break;

      for (i = 0; i < fiemap->fm_mapped_extents; i++)
	{
	  uint64_t ext_len = fm_ext[i].fe_length;
	  uint32_t flags = fm_ext[i].fe_flags;

	  if (flags & FIEMAP_EXTENT_LAST)
	    last = true;

	  if (flags & DU_SKIP_FLAGS)
	    continue;

	  if (ext_len == 0)
	    continue;

	  total += ext_len; // XXX check overflow
	  if (flags & FIEMAP_EXTENT_SHARED)
	    shared += ext_len;
	}

      fiemap->fm_start = fm_ext[fiemap->fm_mapped_extents - 1].fe_logical +
	fm_ext[fiemap->fm_mapped_extents - 1].fe_length;
    }
  while (!last);

  *ret_total = total;
  *ret_shared = shared;

  return 0;
}

/*
 * Recursively walk directory fd (closed by the caller), accumulating
 * total/shared byte counts the way "btrfs filesystem du -s" does.
 */
static int
du_walk_dir(struct du_ctxt *ctxt, int dirfd,
	    uint64_t *ret_total, uint64_t *ret_shared)
{
  _cleanup_closedir_ DIR *dirstream = NULL;
  struct dirent *entry;
  uint64_t total = 0, shared = 0;
  int r = 0;

  dirstream = fdopendir(dirfd);
  if (!dirstream)
    return -errno;

  while ((entry = readdir(dirstream)) != NULL)
    {
      struct stat st;
      uint64_t file_total = 0, file_shared = 0;
      _cleanup_close_ int fd = -EBADF;

      if (streq(entry->d_name, ".") || streq(entry->d_name, ".."))
	continue;

      if (fstatat(dirfd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
	return -errno;

      if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))
	continue;

      fd = openat(dirfd, entry->d_name,
		  (S_ISDIR(st.st_mode) ? O_DIRECTORY : 0) | O_RDONLY | O_NOFOLLOW);
      if (fd < 0)
	return -errno;

      /* BTRFS_EMPTY_SUBVOL_DIR_OBJECTID: no tree behind it, e.g. deleted subvol stub */
      if (st.st_ino != 2)
	{
	  uint64_t subvol;

	  if (btrfs_get_subvol_id(fd, &subvol) == 0)
	    {
	      if (du_inode_seen_or_mark(ctxt, st.st_ino, subvol))
		continue;
	    }
	}

      if (S_ISREG(st.st_mode))
	{
	  r = du_calc_file_space(fd, &file_total, &file_shared);
	  if (r < 0)
	    return r;
	}
      else /* S_ISDIR */
	{
	  r = du_walk_dir(ctxt, fd, &file_total, &file_shared);
	  /* du_walk_dir() takes ownership of fd via fdopendir() */
	  if (r < 0)
	    return r;
	}

      total += file_total;
      shared += file_shared;
    }

  *ret_total = total;
  *ret_shared = shared;

  return 0;
}

int
btrfs_du_size(const char *path, uint64_t *ret_referenced,
              uint64_t *ret_exclusive)
{
  struct du_ctxt ctxt = { { 0 } };
  uint64_t total = 0, shared = 0;
  _cleanup_close_ int fd = -EBADF;
  int r;

  fd = open(path, O_RDONLY | O_DIRECTORY);
  if (fd < 0)
    return -errno;

  r = du_walk_dir(&ctxt, fd, &total, &shared);
  du_ctxt_clear(&ctxt);
  if (r < 0)
    return r;

  if (ret_referenced)
    *ret_referenced = total;

  if (ret_exclusive)
    *ret_exclusive = total - shared;

  return 0;
}
