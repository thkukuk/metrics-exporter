// SPDX-License-Identifier: LGPL-2.1-or-later

#include "config.h"

#include <errno.h>
#include <endian.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/ioctl.h>

#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>

#include "basics.h"
#include "btrfs-quota.h"

qgroup_t
calc_qgroup(uint64_t level, uint64_t id)
{
  return (level << BTRFS_QGROUP_LEVEL_SHIFT) | id;
}

/*
 * Generic wrapper around BTRFS_IOC_TREE_SEARCH on the quota tree,
 * invoking "cb" for every item found whose type and offset are
 * within [min_type,max_type] x [min_offset,max_offset].
 */
struct tree_search_opts {
  uint64_t min_offset, max_offset;
  uint32_t min_type, max_type;
  void (*cb)(const struct btrfs_ioctl_search_header *sh, const void *item, void *user);
  void *user;
};

static int
qgroup_tree_search(int fd, const struct tree_search_opts *opts,
		   size_t *ret_found)
{
  struct btrfs_ioctl_search_args args;
  struct btrfs_ioctl_search_key *sk = &args.key;
  size_t found = 0;

  memset(&args, 0, sizeof(args));
  sk->tree_id = BTRFS_QUOTA_TREE_OBJECTID;
  sk->min_objectid = 0;
  sk->max_objectid = BTRFS_LAST_FREE_OBJECTID;
  sk->min_offset = opts->min_offset;
  sk->max_offset = opts->max_offset;
  sk->min_transid = 0;
  sk->max_transid = (uint64_t)-1;
  sk->min_type = opts->min_type;
  sk->max_type = opts->max_type;
  sk->nr_items = 4096;

  for (;;)
    {
      unsigned int i;
      uint64_t off = 0;

      if (ioctl(fd, BTRFS_IOC_TREE_SEARCH, &args) < 0)
	return -errno;

      if (sk->nr_items == 0)
	break;

      for (i = 0; i < sk->nr_items; i++)
	{
	  struct btrfs_ioctl_search_header sh;

	  memcpy(&sh, args.buf + off, sizeof(sh));

	  if (sh.offset >= opts->min_offset && sh.offset <= opts->max_offset &&
	      sh.type >= opts->min_type && sh.type <= opts->max_type)
	    {
	      if (opts->cb)
		opts->cb(&sh, args.buf + off + sizeof(sh), opts->user);
	      found++;
	    }

	  off += sizeof(sh) + sh.len;

	  sk->min_type = sh.type;
	  sk->min_objectid = sh.objectid;
	  sk->min_offset = sh.offset;
	}

      sk->nr_items = 4096;

      if (sk->min_offset < (uint64_t)-1)
	sk->min_offset++;
      else
	break;
    }

  if (ret_found)
    *ret_found = found;

  return 0;
}

static void
qgroup_usage_cb(const struct btrfs_ioctl_search_header *sh,
		const void *item, void *user)
{
	struct qgroup_usage *usage = user;
	struct btrfs_qgroup_info_item info;

	(void)sh;

	memcpy(&info, item, sizeof(info));

	usage->referenced = le64toh(info.rfer);
	usage->exclusive = le64toh(info.excl);
}

/*
 * Query the usage (referenced/exclusive bytes) of a single qgroup.
 * Returns 0 on success, a negative errno otherwise. ENOENT means the
 * qgroup does not exist (e.g. quota is disabled).
 */
int
qgroup_query_usage(int fd, qgroup_t qgroup, struct qgroup_usage *usage)
{
  struct tree_search_opts opts = {
    .min_offset = qgroup,
    .max_offset = qgroup,
    .min_type = BTRFS_QGROUP_INFO_KEY,
    .max_type = BTRFS_QGROUP_INFO_KEY,
    .cb = qgroup_usage_cb,
    .user = usage,
  };
  size_t found;
  int r;

  memset(usage, 0, sizeof(*usage));

  r = qgroup_tree_search(fd, &opts, &found);
  if (r < 0)
    return r;

  if (found == 0)
    return -ENOENT;

  return 0;
}

struct qgroup_status {
  bool found;
  bool enabled;
  bool inconsistent;
};

static void
qgroup_status_cb(const struct btrfs_ioctl_search_header _unused_(*sh),
		 const void *item, void *user)
{
  struct qgroup_status *status = user;
  struct btrfs_qgroup_status_item st;
  uint64_t flags;

  memcpy(&st, item, sizeof(st));

  flags = le64toh(st.flags);

  status->found = true;
  status->enabled = (flags & BTRFS_QGROUP_STATUS_FLAG_ON) != 0;
  status->inconsistent = (flags & BTRFS_QGROUP_STATUS_FLAG_INCONSISTENT) != 0;
}

static int
qgroup_query_status(int fd, struct qgroup_status *status)
{
  struct tree_search_opts opts = {
    .min_offset = 0,
    .max_offset = 0,
    .min_type = BTRFS_QGROUP_STATUS_KEY,
    .max_type = BTRFS_QGROUP_STATUS_KEY,
    .cb = qgroup_status_cb,
    .user = status,
  };

  memset(status, 0, sizeof(*status));

  return qgroup_tree_search(fd, &opts, NULL);
}

/*
 * Returns true if the qgroup accounting is inconsistent,
 * else false. In error case, result is undefined and a
 * negative errno code is returned.
 */
int
qgroup_is_inconsistent(int fd, bool *result)
{
  struct qgroup_status status;
  int r;

  r = qgroup_query_status(fd, &status);
  if (r < 0)
    return r;

  if (!status.found)
    return -ENOENT;

  *result = status.inconsistent;

  return 0;
}

/*
 * Returns true if quota/qgroups are enabled on the filesystem,
 * else false. A missing BTRFS_QGROUP_STATUS_KEY item means quota
 * was never enabled, which is reported as *result = false rather
 * than an error. In error case, result is undefined and a
 * negative errno code is returned.
 */
int
quota_is_enabled(int fd, bool *result)
{
  struct qgroup_status status;
  int r;

  r = qgroup_query_status(fd, &status);
  if (r < 0)
    return r;

  *result = status.found && status.enabled;

  return 0;
}

/*
 * Combined version of quota_is_enabled() and qgroup_is_inconsistent(),
 * using a single BTRFS_IOC_TREE_SEARCH call instead of two. Useful
 * when both pieces of information are needed at once, e.g. to decide
 * which mode to use and whether a rescan is needed for it.
 * In error case, *enabled and *inconsistent are undefined and a
 * negative errno code is returned.
 */
int
qgroup_query_enabled_and_inconsistent(int fd, bool *enabled, bool *inconsistent)
{
  struct qgroup_status status;
  int r;

  r = qgroup_query_status(fd, &status);
  if (r < 0 && r != -ENOENT)
    return r;

  if (r == -ENOENT)
    {
      *enabled = false;
      return 0;
    }

  *enabled = status.found && status.enabled;
  *inconsistent = status.found && status.inconsistent;

  return 0;
}

int
quota_rescan(int fd)
{
  struct btrfs_ioctl_quota_rescan_args args;
  int r;

  memset(&args, 0, sizeof(args));

  for (;;)
    {
      if (ioctl(fd, BTRFS_IOC_QUOTA_RESCAN, &args) == 0)
	break;

      r = -errno;
      if (r == -EINPROGRESS)
	{
	  if (ioctl(fd, BTRFS_IOC_QUOTA_RESCAN_WAIT) < 0)
	    return -errno;

	  continue;
	}
      return r;
    }

  if (ioctl(fd, BTRFS_IOC_QUOTA_RESCAN_WAIT) < 0)
    return -errno;

  return 0;
}
