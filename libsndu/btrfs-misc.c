// SPDX-License-Identifier: LGPL-2.1-or-later

#include "config.h"

#include <errno.h>
#include <endian.h>
#include <string.h>
#include <stdint.h>
#include <sys/ioctl.h>

#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>

#include "btrfs-misc.h"

int
btrfs_sync(int fd)
{
  if (ioctl(fd, BTRFS_IOC_SYNC) < 0)
    return -errno;

  return 0;
}

/*
 * Returns the id of the subvolume that "fd" (an open directory fd
 * somewhere inside that subvolume, usually its root) belongs to.
 */
int
btrfs_get_subvol_id(int fd, uint64_t *id)
{
  struct btrfs_ioctl_ino_lookup_args args;

  memset(&args, 0, sizeof(args));
  args.treeid = 0;
  args.objectid = BTRFS_FIRST_FREE_OBJECTID;

  if (ioctl(fd, BTRFS_IOC_INO_LOOKUP, &args) < 0)
    return -errno;

  *id = args.treeid;

  return 0;
}

/*
 * Returns the id of the subvolume marked as "default" (the one that
 * will be mounted on next boot unless overridden), by searching the
 * root tree for the "default" dir item below the root tree's top
 * directory, the same way "btrfs subvolume get-default" does
 * internally when libbtrfsutil is unavailable. "fd" may be an open
 * directory fd anywhere on the filesystem in question.
 */
int
btrfs_get_default_subvol_id(int fd, uint64_t *id)
{
  struct btrfs_ioctl_search_args args;
  struct btrfs_ioctl_search_key *sk = &args.key;
  struct btrfs_ioctl_search_header sh;
  struct btrfs_dir_item di;
  const char *name;
  uint16_t name_len;
  static const char default_name[] = "default";

  memset(&args, 0, sizeof(args));
  sk->tree_id = BTRFS_ROOT_TREE_OBJECTID;
  sk->min_objectid = BTRFS_ROOT_TREE_DIR_OBJECTID;
  sk->max_objectid = BTRFS_ROOT_TREE_DIR_OBJECTID;
  sk->min_type = BTRFS_DIR_ITEM_KEY;
  sk->max_type = BTRFS_DIR_ITEM_KEY;
  sk->min_offset = 0;
  sk->max_offset = (uint64_t)-1;
  sk->min_transid = 0;
  sk->max_transid = (uint64_t)-1;
  sk->nr_items = 1;

  if (ioctl(fd, BTRFS_IOC_TREE_SEARCH, &args) < 0)
    return -errno;

  if (sk->nr_items == 0)
    return -ENOENT;

  memcpy(&sh, args.buf, sizeof(sh));
  if (sh.type != BTRFS_DIR_ITEM_KEY)
    return -ENOENT;

  memcpy(&di, args.buf + sizeof(sh), sizeof(di));
  name_len = le16toh(di.name_len);
  name = (const char *)(args.buf + sizeof(sh) + sizeof(di));

  if (name_len != strlen(default_name) ||
      strncmp(name, default_name, name_len) != 0)
    return -ENOENT;

  *id = le64toh(di.location.objectid);

  return 0;
}
