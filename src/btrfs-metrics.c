// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <mntent.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <linux/btrfs.h>

#include <systemd/sd-json.h>
#include <systemd/sd-varlink.h>

#include "basics.h"
#include "log_msg.h"
#include "metrics-varlink.h"
#include "btrfs-metrics.h"

#define BTRFS_SYSFS_GLOB "/sys/fs/btrfs/*-*"
#define BTRFS_SECTOR_SIZE 512
#define BTRFS_MAX_DEVICES 64
#define BTRFS_MAX_LAYOUTS 16
#define BTRFS_MAX_LIST_ENTRIES 256
#define BTRFS_MAX_SEEN_SOURCES 256

/* One block group layout (e.g. "single", "raid1", ...) within a block
 * group type (data/metadata/system). */
struct btrfs_layout {
  char mode[32];
  uint64_t used_bytes;
  uint64_t size_bytes;
  double ratio;
};

struct btrfs_allocation {
  const char *block_group_type; /* "data", "metadata" or "system" */
  uint64_t reserved_bytes;
  struct btrfs_layout layouts[BTRFS_MAX_LAYOUTS];
  size_t n_layouts;
};

struct btrfs_device {
  char name[256];
  char dev_uuid[37];
  uint64_t size_bytes;
  int64_t unused_bytes;
  bool has_unused;
  uint64_t write_errs;
  uint64_t read_errs;
  uint64_t flush_errs;
  uint64_t corruption_errs;
  uint64_t generation_errs;
  bool has_errors;
};

/* Mirrors the information reported by "btrfs quota status <path>". */
struct btrfs_quota {
  bool enabled;
  char mode[32]; /* "qgroup" or "squota"; empty if quota is disabled */
  bool inconsistent;
  bool override_limits;
  uint64_t drop_subtree_threshold;
  uint64_t total_count;
  uint64_t level0_count;
};

struct btrfs_filesystem {
  char uuid[64];
  char label[256];
  uint64_t global_rsv_size_bytes;
  uint64_t commits_total;
  double last_commit_seconds;
  double max_commit_seconds;
  double commit_seconds_total;
  struct btrfs_allocation allocations[3];
  struct btrfs_device devices[BTRFS_MAX_DEVICES];
  size_t n_devices;
  struct btrfs_quota quota;
};

/* filesystems is a calloc'd array terminated by a zeroed entry (uuid[0] == 0) */
static void
btrfs_filesystems_freep(struct btrfs_filesystem **array)
{
  *array = mfree(*array);
}

/* Per-device size and error counters gathered via ioctl, keyed by the
 * undashed, lower-case filesystem id, which is also how they are matched
 * back to the sysfs UUID. */
struct btrfs_ioctl_dev_stat {
  char path[BTRFS_DEVICE_PATH_NAME_MAX];
  char uuid[37];
  uint64_t bytes_used;
  uint64_t total_bytes;
  uint64_t write_errs;
  uint64_t read_errs;
  uint64_t flush_errs;
  uint64_t corruption_errs;
  uint64_t generation_errs;
};

struct btrfs_ioctl_fs_entry {
  char fsid_hex[33];
  struct btrfs_ioctl_dev_stat devices[BTRFS_MAX_DEVICES];
  size_t n_devices;
  struct btrfs_ioctl_fs_entry *next;
};

static char *
trim(char *s)
{
  size_t n = strlen(s);

  while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
      s[n - 1] == ' ' || s[n - 1] == '\t'))
    s[--n] = 0;
  return s;
}

/* Reads a whole small file into buf, trimmed. buf is "" if the file does
 * not exist, matching sysfs's "non-existing files are ignored" behaviour. */
static void
read_file_str(const char *path, char *buf, size_t bufsz)
{
  _cleanup_fclose_ FILE *fp = NULL;
  size_t n;

  buf[0] = 0;
  fp = fopen(path, "re");
  if (fp == NULL)
    return;

  n = fread(buf, 1, bufsz - 1, fp);
  buf[n] = 0;
  trim(buf);
}

static uint64_t
read_file_u64(const char *path)
{
  char buf[64];

  read_file_str(path, buf, sizeof(buf));
  if (buf[0] == 0)
    return 0;
  return strtoull(buf, NULL, 10);
}

static inline void
closedirp(DIR **dp)
{
  if (*dp)
    closedir(*dp);
  *dp = NULL;
}

/* Lists directory entries (excluding "." and "..") into names[][]. Returns
 * the number of entries found, capped at max. */
static size_t
list_dir(const char *path, char names[][256], size_t max)
{
  _cleanup_(closedirp) DIR *dp = NULL;
  struct dirent *de;
  size_t n = 0;

  dp = opendir(path);
  if (dp == NULL)
    return 0;

  while (n < max && (de = readdir(dp)) != NULL)
    {
      if (streq(de->d_name, ".") || streq(de->d_name, ".."))
	continue;
      strncpy(names[n], de->d_name, 255);
      names[n][255] = 0;
      n++;
    }
  return n;
}

static void
hex_encode(const unsigned char *data, size_t len, char *out)
{
  static const char hexdigits[] = "0123456789abcdef";

  for (size_t i = 0; i < len; i++)
    {
      out[i * 2] = hexdigits[data[i] >> 4];
      out[i * 2 + 1] = hexdigits[data[i] & 0xf];
    }
  out[len * 2] = 0;
}

static void
format_uuid_dashed(const unsigned char *u, char *out)
{
  snprintf(out, 37,
	   "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
	   u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9],
	   u[10], u[11], u[12], u[13], u[14], u[15]);
}

static void
strip_dashes_lower(const char *in, char *out)
{
  int j = 0;

  for (int i = 0; in[i]; i++)
    if (in[i] != '-')
      out[j++] = (char)tolower((unsigned char)in[i]);
  out[j] = 0;
}

/* Matches the block group ratio table used by the kernel/btrfs-progs. */
static double
calc_ratio(const char *mode, size_t dev_count)
{
  if (streq(mode, "single") || streq(mode, "raid0"))
    return 1;
  if (streq(mode, "dup") || streq(mode, "raid1") || streq(mode, "raid10"))
    return 2;
  if (streq(mode, "raid1c3"))
    return 3;
  if (streq(mode, "raid1c4"))
    return 4;
  if (streq(mode, "raid5") && dev_count > 1)
    return (double)dev_count / (double)(dev_count - 1);
  if (streq(mode, "raid6") && dev_count > 2)
    return (double)dev_count / (double)(dev_count - 2);
  return 0;
}

static inline void
endmntentp(FILE **mf)
{
  if (*mf)
    endmntent(*mf);
  *mf = NULL;
}

/* Gathers per-device size and error counters for every mounted Btrfs
 * filesystem via ioctl. Filesystems are keyed by their undashed, lower-case
 * fsid, which is also how the result is matched back to the sysfs UUID. */
static struct btrfs_ioctl_fs_entry *
btrfs_scan_ioctl_stats(void)
{
  struct btrfs_ioctl_fs_entry *list = NULL;
  _cleanup_free_ char (*seen_src)[PATH_MAX] = NULL;
  size_t nseen = 0;
  _cleanup_(endmntentp) FILE *mf = NULL;
  struct mntent *me;

  mf = setmntent("/proc/self/mounts", "re");
  if (mf == NULL)
    return NULL;

  seen_src = calloc(BTRFS_MAX_SEEN_SOURCES, sizeof(*seen_src));
  if (seen_src == NULL)
    return NULL;

  while ((me = getmntent(mf)) != NULL)
    {
      _cleanup_close_ int fd = -EBADF;
      bool dup = false;
      uint64_t id;
      struct btrfs_ioctl_fs_info_args fs_info;
      char fsid_hex[33];
      struct btrfs_ioctl_fs_entry *entry;
      bool already;

      if (!streq(me->mnt_type, "btrfs"))
	continue;

      for (size_t i = 0; i < nseen; i++)
	if (streq(seen_src[i], me->mnt_fsname))
	  {
	    dup = true;
	    break;
	  }
      if (dup)
	continue;
      if (nseen < BTRFS_MAX_SEEN_SOURCES)
	strncpy(seen_src[nseen++], me->mnt_fsname, PATH_MAX - 1);

      fd = open(me->mnt_dir, O_RDONLY|O_CLOEXEC);
      if (fd < 0)
	continue;

      memset(&fs_info, 0, sizeof(fs_info));
      if (ioctl(fd, BTRFS_IOC_FS_INFO, &fs_info) != 0)
	continue;

      hex_encode(fs_info.fsid, 16, fsid_hex);

      already = false;
      for (entry = list; entry != NULL; entry = entry->next)
	if (streq(entry->fsid_hex, fsid_hex))
	  {
	    already = true;
	    break;
	  }
      if (already)
	continue;

      entry = calloc(1, sizeof(*entry));
      if (entry == NULL)
	continue;
      strcpy(entry->fsid_hex, fsid_hex);

      for (id = 0; id <= fs_info.max_id &&
	  (uint64_t)entry->n_devices < fs_info.num_devices &&
	  entry->n_devices < BTRFS_MAX_DEVICES; id++)
	{
	  struct btrfs_ioctl_dev_info_args dev_info;
	  struct btrfs_ioctl_get_dev_stats dstats;
	  struct btrfs_ioctl_dev_stat *d;

	  memset(&dev_info, 0, sizeof(dev_info));
	  dev_info.devid = id;
	  if (ioctl(fd, BTRFS_IOC_DEV_INFO, &dev_info) != 0)
	    /* Device IDs are not contiguous; ENODEV is expected. */
	    continue;

	  memset(&dstats, 0, sizeof(dstats));
	  dstats.devid = id;
	  dstats.nr_items = BTRFS_DEV_STAT_VALUES_MAX;
	  if (ioctl(fd, BTRFS_IOC_GET_DEV_STATS, &dstats) != 0)
	    continue;

	  d = &entry->devices[entry->n_devices++];
	  strncpy(d->path, (const char *)dev_info.path, sizeof(d->path) - 1);
	  format_uuid_dashed(dev_info.uuid, d->uuid);
	  d->bytes_used = dev_info.bytes_used;
	  d->total_bytes = dev_info.total_bytes;
	  d->write_errs = dstats.values[BTRFS_DEV_STAT_WRITE_ERRS];
	  d->read_errs = dstats.values[BTRFS_DEV_STAT_READ_ERRS];
	  d->flush_errs = dstats.values[BTRFS_DEV_STAT_FLUSH_ERRS];
	  d->corruption_errs = dstats.values[BTRFS_DEV_STAT_CORRUPTION_ERRS];
	  d->generation_errs = dstats.values[BTRFS_DEV_STAT_GENERATION_ERRS];
	}

      entry->next = list;
      list = entry;
    }

  return list;
}

static void
btrfs_free_ioctl_stats(struct btrfs_ioctl_fs_entry *list)
{
  while (list != NULL)
    {
      struct btrfs_ioctl_fs_entry *next = list->next;

      free(list);
      list = next;
    }
}

static struct btrfs_ioctl_fs_entry *
btrfs_find_ioctl_entry(struct btrfs_ioctl_fs_entry *list, const char *uuid)
{
  char uuid_nodash[64];

  strip_dashes_lower(uuid, uuid_nodash);

  for (struct btrfs_ioctl_fs_entry *e = list; e != NULL; e = e->next)
    if (streq(e->fsid_hex, uuid_nodash))
      return e;
  return NULL;
}

/* Mirrors the "commit_stats" file format: "key value" pairs, one per line. */
static void
btrfs_fill_commit_stats(struct btrfs_filesystem *fs, const char *fs_path)
{
  char path[PATH_MAX];
  _cleanup_fclose_ FILE *fp = NULL;
  uint64_t commits = 0, last_ms = 0, max_ms = 0, total_ms = 0;
  char key[64];
  unsigned long long val;

  snprintf(path, sizeof(path), "%s/commit_stats", fs_path);

  fp = fopen(path, "re");
  if (fp != NULL)
    {
      while (fscanf(fp, "%63s %llu", key, &val) == 2)
	{
	  if (streq(key, "commits"))
	    commits = val;
	  else if (streq(key, "last_commit_ms"))
	    last_ms = val;
	  else if (streq(key, "max_commit_ms"))
	    max_ms = val;
	  else if (streq(key, "total_commit_ms"))
	    total_ms = val;
	}
    }

  fs->commits_total = commits;
  fs->last_commit_seconds = last_ms / 1000.0;
  fs->max_commit_seconds = max_ms / 1000.0;
  fs->commit_seconds_total = total_ms / 1000.0;
}

static void
btrfs_fill_allocation(struct btrfs_allocation *alloc, const char *fs_path,
		      const char *block_group_type, size_t dev_count)
{
  char base[PATH_MAX], p[PATH_MAX];
  char names[BTRFS_MAX_LIST_ENTRIES][256];
  size_t n;

  alloc->block_group_type = block_group_type;

  snprintf(base, sizeof(base), "%s/allocation/%s", fs_path, block_group_type);

  snprintf(p, sizeof(p), "%s/bytes_reserved", base);
  alloc->reserved_bytes = read_file_u64(p);

  n = list_dir(base, names, BTRFS_MAX_LIST_ENTRIES);
  for (size_t i = 0; i < n && alloc->n_layouts < BTRFS_MAX_LAYOUTS; i++)
    {
      char layout_path[PATH_MAX], tb_path[PATH_MAX], ub_path[PATH_MAX];
      struct stat st;
      struct btrfs_layout *layout;

      snprintf(layout_path, sizeof(layout_path), "%s/%s", base, names[i]);
      if (stat(layout_path, &st) != 0 || !S_ISDIR(st.st_mode))
	continue;

      snprintf(tb_path, sizeof(tb_path), "%s/total_bytes", layout_path);
      snprintf(ub_path, sizeof(ub_path), "%s/used_bytes", layout_path);

      layout = &alloc->layouts[alloc->n_layouts++];
      strncpy(layout->mode, names[i], sizeof(layout->mode) - 1);
      layout->used_bytes = read_file_u64(ub_path);
      layout->size_bytes = read_file_u64(tb_path);
      layout->ratio = calc_ratio(names[i], dev_count);
    }
}

/* When ioctl stats are available for this filesystem, per-device unused
 * bytes and error counters are filled in too; otherwise only the device
 * size is reported, read straight from sysfs. */
static void
btrfs_fill_devices(struct btrfs_filesystem *fs, const char *fs_path,
		   struct btrfs_ioctl_fs_entry *match)
{
  if (match == NULL)
    {
      char devices_path[PATH_MAX];
      char names[BTRFS_MAX_DEVICES][256];
      size_t n;

      snprintf(devices_path, sizeof(devices_path), "%s/devices", fs_path);
      n = list_dir(devices_path, names, BTRFS_MAX_DEVICES);

      for (size_t i = 0; i < n; i++)
	{
	  char size_path[PATH_MAX];
	  struct btrfs_device *d = &fs->devices[fs->n_devices++];

	  strncpy(d->name, names[i], sizeof(d->name) - 1);
	  snprintf(size_path, sizeof(size_path), "%s/%s/size", devices_path, names[i]);
	  d->size_bytes = read_file_u64(size_path) * BTRFS_SECTOR_SIZE;
	}
      return;
    }

  for (size_t i = 0; i < match->n_devices && fs->n_devices < BTRFS_MAX_DEVICES; i++)
    {
      struct btrfs_ioctl_dev_stat *s = &match->devices[i];
      struct btrfs_device *d = &fs->devices[fs->n_devices++];
      const char *devname = strrchr(s->path, '/');

      devname = devname != NULL ? devname + 1 : s->path;
      strncpy(d->name, devname, sizeof(d->name) - 1);
      strncpy(d->dev_uuid, s->uuid, sizeof(d->dev_uuid) - 1);
      d->size_bytes = s->total_bytes;

      /* While a device is being shrunk its size is already reduced but the
       * extents beyond it are still allocated, so bytes_used can exceed
       * total_bytes; keep this signed instead of wrapping around. */
      d->unused_bytes = (int64_t)s->total_bytes - (int64_t)s->bytes_used;
      d->has_unused = true;

      d->write_errs = s->write_errs;
      d->read_errs = s->read_errs;
      d->flush_errs = s->flush_errs;
      d->corruption_errs = s->corruption_errs;
      d->generation_errs = s->generation_errs;
      d->has_errors = true;
    }
}

/* Mirrors btrfs-progs' "btrfs quota status": quota is considered enabled iff
 * the "qgroups" sysfs directory exists; qgroup directories within it are
 * named "<level>_<id>" (the kernel's on-disk qgroupid encoding), counted
 * in total and separately for level 0 (one per subvolume). */
static void
btrfs_fill_quota(struct btrfs_quota *q, const char *fs_path)
{
  char qgroups_path[PATH_MAX];
  char p[PATH_MAX];
  _cleanup_(closedirp) DIR *dp = NULL;
  struct dirent *de;

  snprintf(qgroups_path, sizeof(qgroups_path), "%s/qgroups", fs_path);

  dp = opendir(qgroups_path);
  if (dp == NULL)
    return;
  q->enabled = true;

  /* The "mode" file was only added in kernel 6.7; before that only the
   * "qgroup" (full accounting) mode existed. */
  snprintf(p, sizeof(p), "%s/mode", qgroups_path);
  read_file_str(p, q->mode, sizeof(q->mode));
  if (q->mode[0] == 0)
    strncpy(q->mode, "qgroup", sizeof(q->mode) - 1);

  snprintf(p, sizeof(p), "%s/inconsistent", qgroups_path);
  q->inconsistent = read_file_u64(p) != 0;

  snprintf(p, sizeof(p), "%s/quota_override", fs_path);
  q->override_limits = read_file_u64(p) != 0;

  snprintf(p, sizeof(p), "%s/drop_subtree_threshold", qgroups_path);
  q->drop_subtree_threshold = read_file_u64(p);

  while ((de = readdir(dp)) != NULL)
    {
      char *underscore = strchr(de->d_name, '_');
      char *end;
      unsigned long level;

      if (underscore == NULL || underscore == de->d_name)
	continue;

      level = strtoul(de->d_name, &end, 10);
      if (end != underscore || !isdigit((unsigned char)underscore[1]))
	continue;
      strtoul(underscore + 1, &end, 10);
      if (*end != 0)
	continue;

      q->total_count++;
      if (level == 0)
	q->level0_count++;
    }
}

static void
btrfs_fill_filesystem(struct btrfs_filesystem *fs, const char *fs_path,
		      struct btrfs_ioctl_fs_entry *ioctl_list)
{
  char p[PATH_MAX];
  char devices_path[PATH_MAX];
  char dev_names[BTRFS_MAX_DEVICES][256];
  size_t ndevs;

  snprintf(p, sizeof(p), "%s/label", fs_path);
  read_file_str(p, fs->label, sizeof(fs->label));

  /* Falls back to the sysfs directory name when metadata_uuid is empty. */
  snprintf(p, sizeof(p), "%s/metadata_uuid", fs_path);
  read_file_str(p, fs->uuid, sizeof(fs->uuid));
  if (fs->uuid[0] == 0)
    {
      const char *base = strrchr(fs_path, '/');

      base = base != NULL ? base + 1 : fs_path;
      strncpy(fs->uuid, base, sizeof(fs->uuid) - 1);
    }

  snprintf(p, sizeof(p), "%s/allocation/global_rsv_size", fs_path);
  fs->global_rsv_size_bytes = read_file_u64(p);

  btrfs_fill_commit_stats(fs, fs_path);

  snprintf(devices_path, sizeof(devices_path), "%s/devices", fs_path);
  ndevs = list_dir(devices_path, dev_names, BTRFS_MAX_DEVICES);

  btrfs_fill_allocation(&fs->allocations[0], fs_path, "data", ndevs);
  btrfs_fill_allocation(&fs->allocations[1], fs_path, "metadata", ndevs);
  btrfs_fill_allocation(&fs->allocations[2], fs_path, "system", ndevs);

  btrfs_fill_devices(fs, fs_path, btrfs_find_ioctl_entry(ioctl_list, fs->uuid));

  btrfs_fill_quota(&fs->quota, fs_path);
}

/* Scans all Btrfs filesystems known to sysfs into a calloc'd array
 * terminated by a zeroed entry (uuid[0] == 0), or returns NULL if the
 * Btrfs kernel module isn't even loaded / /sys/fs/btrfs doesn't exist. */
static struct btrfs_filesystem *
btrfs_scan(void)
{
  glob_t g;
  int rc;
  struct btrfs_ioctl_fs_entry *ioctl_list;
  struct btrfs_filesystem *filesystems;

  rc = glob(BTRFS_SYSFS_GLOB, 0, NULL, &g);
  if (rc != 0 && rc != GLOB_NOMATCH)
    {
      log_msg(LOG_DEBUG, "glob(%s) failed", BTRFS_SYSFS_GLOB);
      return NULL;
    }

  filesystems = calloc(g.gl_pathc + 1, sizeof(struct btrfs_filesystem));
  if (filesystems == NULL)
    {
      globfree(&g);
      return NULL;
    }

  ioctl_list = btrfs_scan_ioctl_stats();

  for (size_t i = 0; i < g.gl_pathc; i++)
    btrfs_fill_filesystem(&filesystems[i], g.gl_pathv[i], ioctl_list);

  btrfs_free_ioctl_stats(ioctl_list);
  globfree(&g);

  return filesystems;
}

static size_t
btrfs_filesystem_count(struct btrfs_filesystem *fss)
{
  size_t n = 0;

  while (fss[n].uuid[0] != 0)
    n++;
  return n;
}

static int
metrics_btrfs_filesystem_count_generate(const MetricFamily *mf, sd_varlink *link,
					void *userdata)
{
  struct btrfs_filesystem *fss = userdata;

  return metric_build_send_unsigned(mf, link, NULL, btrfs_filesystem_count(fss), NULL);
}

static int
metrics_btrfs_filesystem_label_generate(const MetricFamily *mf, sd_varlink *link,
					void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    {
      if (isempty(fss[i].label))
	continue;
      r = metric_build_send_string(mf, link, fss[i].uuid, fss[i].label, NULL);
      if (r < 0)
	return r;
    }
  return 0;
}

static int
metrics_btrfs_global_reserve_size_generate(const MetricFamily *mf, sd_varlink *link,
					   void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    {
      r = metric_build_send_unsigned(mf, link, fss[i].uuid,
				     fss[i].global_rsv_size_bytes, NULL);
      if (r < 0)
	return r;
    }
  return 0;
}

static int
metrics_btrfs_commits_total_generate(const MetricFamily *mf, sd_varlink *link,
				     void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    {
      r = metric_build_send_unsigned(mf, link, fss[i].uuid, fss[i].commits_total, NULL);
      if (r < 0)
	return r;
    }
  return 0;
}

static int
metrics_btrfs_last_commit_seconds_generate(const MetricFamily *mf, sd_varlink *link,
					   void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    {
      r = metric_build_send_double(mf, link, fss[i].uuid, fss[i].last_commit_seconds, NULL);
      if (r < 0)
	return r;
    }
  return 0;
}

static int
metrics_btrfs_max_commit_seconds_generate(const MetricFamily *mf, sd_varlink *link,
					  void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    {
      r = metric_build_send_double(mf, link, fss[i].uuid, fss[i].max_commit_seconds, NULL);
      if (r < 0)
	return r;
    }
  return 0;
}

static int
metrics_btrfs_commit_seconds_total_generate(const MetricFamily *mf, sd_varlink *link,
					    void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    {
      r = metric_build_send_double(mf, link, fss[i].uuid, fss[i].commit_seconds_total, NULL);
      if (r < 0)
	return r;
    }
  return 0;
}

static int
metrics_btrfs_allocation_reserved_bytes_generate(const MetricFamily *mf, sd_varlink *link,
						 void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    for (size_t a = 0; a < 3; a++)
      {
	_cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;
	const struct btrfs_allocation *alloc = &fss[i].allocations[a];

	r = sd_json_buildo(&fields,
			   SD_JSON_BUILD_PAIR_STRING("block_group_type", alloc->block_group_type));
	if (r < 0)
	  return r;

	r = metric_build_send_unsigned(mf, link, fss[i].uuid, alloc->reserved_bytes, fields);
	if (r < 0)
	  return r;
      }
  return 0;
}

static int
btrfs_build_layout_fields(sd_json_variant **fields, const char *block_group_type,
			  const char *mode)
{
  return sd_json_buildo(fields,
			SD_JSON_BUILD_PAIR_STRING("block_group_type", block_group_type),
			SD_JSON_BUILD_PAIR_STRING("mode", mode));
}

static int
metrics_btrfs_allocation_used_bytes_generate(const MetricFamily *mf, sd_varlink *link,
					     void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    for (size_t a = 0; a < 3; a++)
      {
	const struct btrfs_allocation *alloc = &fss[i].allocations[a];

	for (size_t l = 0; l < alloc->n_layouts; l++)
	  {
	    _cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;

	    r = btrfs_build_layout_fields(&fields, alloc->block_group_type,
					  alloc->layouts[l].mode);
	    if (r < 0)
	      return r;

	    r = metric_build_send_unsigned(mf, link, fss[i].uuid,
					   alloc->layouts[l].used_bytes, fields);
	    if (r < 0)
	      return r;
	  }
      }
  return 0;
}

static int
metrics_btrfs_allocation_size_bytes_generate(const MetricFamily *mf, sd_varlink *link,
					     void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    for (size_t a = 0; a < 3; a++)
      {
	const struct btrfs_allocation *alloc = &fss[i].allocations[a];

	for (size_t l = 0; l < alloc->n_layouts; l++)
	  {
	    _cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;

	    r = btrfs_build_layout_fields(&fields, alloc->block_group_type,
					  alloc->layouts[l].mode);
	    if (r < 0)
	      return r;

	    r = metric_build_send_unsigned(mf, link, fss[i].uuid,
					   alloc->layouts[l].size_bytes, fields);
	    if (r < 0)
	      return r;
	  }
      }
  return 0;
}

static int
metrics_btrfs_allocation_ratio_generate(const MetricFamily *mf, sd_varlink *link,
					void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    for (size_t a = 0; a < 3; a++)
      {
	const struct btrfs_allocation *alloc = &fss[i].allocations[a];

	for (size_t l = 0; l < alloc->n_layouts; l++)
	  {
	    _cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;

	    r = btrfs_build_layout_fields(&fields, alloc->block_group_type,
					  alloc->layouts[l].mode);
	    if (r < 0)
	      return r;

	    r = metric_build_send_double(mf, link, fss[i].uuid,
					 alloc->layouts[l].ratio, fields);
	    if (r < 0)
	      return r;
	  }
      }
  return 0;
}

static int
btrfs_build_device_fields(sd_json_variant **fields, const char *uuid,
			  const char *dev_uuid)
{
  return sd_json_buildo(fields,
			SD_JSON_BUILD_PAIR_STRING("uuid", uuid),
			SD_JSON_BUILD_PAIR_CONDITION(!isempty(dev_uuid), "btrfs_dev_uuid",
						     SD_JSON_BUILD_STRING(dev_uuid)));
}

static int
metrics_btrfs_device_size_bytes_generate(const MetricFamily *mf, sd_varlink *link,
					 void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    for (size_t d = 0; d < fss[i].n_devices; d++)
      {
	_cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;
	const struct btrfs_device *dev = &fss[i].devices[d];

	r = btrfs_build_device_fields(&fields, fss[i].uuid, dev->dev_uuid);
	if (r < 0)
	  return r;

	r = metric_build_send_unsigned(mf, link, dev->name, dev->size_bytes, fields);
	if (r < 0)
	  return r;
      }
  return 0;
}

static int
metrics_btrfs_device_unused_bytes_generate(const MetricFamily *mf, sd_varlink *link,
					   void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    for (size_t d = 0; d < fss[i].n_devices; d++)
      {
	_cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;
	_cleanup_(sd_json_variant_unrefp) sd_json_variant *value = NULL;
	const struct btrfs_device *dev = &fss[i].devices[d];

	if (!dev->has_unused)
	  continue;

	r = btrfs_build_device_fields(&fields, fss[i].uuid, dev->dev_uuid);
	if (r < 0)
	  return r;

	r = sd_json_variant_new_integer(&value, dev->unused_bytes);
	if (r < 0)
	  return r;

	r = metric_build_send(mf, link, dev->name, value, fields);
	if (r < 0)
	  return r;
      }
  return 0;
}

static int
metrics_btrfs_device_errors_total_generate(const MetricFamily *mf, sd_varlink *link,
					   void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  static const struct {
    const char *type;
    size_t offset;
  } error_types[] = {
    { "write",       offsetof(struct btrfs_device, write_errs) },
    { "read",        offsetof(struct btrfs_device, read_errs) },
    { "flush",       offsetof(struct btrfs_device, flush_errs) },
    { "corruption",  offsetof(struct btrfs_device, corruption_errs) },
    { "generation",  offsetof(struct btrfs_device, generation_errs) },
  };

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    for (size_t d = 0; d < fss[i].n_devices; d++)
      {
	const struct btrfs_device *dev = &fss[i].devices[d];

	if (!dev->has_errors)
	  continue;

	for (size_t t = 0; t < sizeof(error_types) / sizeof(error_types[0]); t++)
	  {
	    _cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;
	    uint64_t value = *(const uint64_t *)((const char *)dev + error_types[t].offset);

	    r = sd_json_buildo(&fields,
			       SD_JSON_BUILD_PAIR_STRING("uuid", fss[i].uuid),
			       SD_JSON_BUILD_PAIR_CONDITION(!isempty(dev->dev_uuid), "btrfs_dev_uuid",
							    SD_JSON_BUILD_STRING(dev->dev_uuid)),
			       SD_JSON_BUILD_PAIR_STRING("type", error_types[t].type));
	    if (r < 0)
	      return r;

	    r = metric_build_send_unsigned(mf, link, dev->name, value, fields);
	    if (r < 0)
	      return r;
	  }
      }
  return 0;
}

static const char *
btrfs_quota_mode_description(const char *mode)
{
  if (streq(mode, "qgroup"))
    return "full accounting";
  if (streq(mode, "squota"))
    return "simplified accounting";
  return "unknown mode";
}

static int
metrics_btrfs_quota_generate(const MetricFamily *mf, sd_varlink *link, void *userdata)
{
  struct btrfs_filesystem *fss = userdata;
  int r;

  for (size_t i = 0; fss[i].uuid[0] != 0; i++)
    {
      _cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;
      _cleanup_free_ char *mode = NULL;
      const struct btrfs_quota *q = &fss[i].quota;

      if (q->enabled && asprintf(&mode, "%s (%s)", q->mode,
				 btrfs_quota_mode_description(q->mode)) < 0)
	return -ENOMEM;

      r = sd_json_buildo(&fields,
			 SD_JSON_BUILD_PAIR_CONDITION(q->enabled, "mode",
						      SD_JSON_BUILD_STRING(mode)),
			 SD_JSON_BUILD_PAIR_CONDITION(q->enabled, "inconsistent",
						      SD_JSON_BUILD_BOOLEAN(q->inconsistent)),
			 SD_JSON_BUILD_PAIR_CONDITION(q->enabled, "override_limits",
						      SD_JSON_BUILD_BOOLEAN(q->override_limits)),
			 SD_JSON_BUILD_PAIR_CONDITION(q->enabled, "drop_subtree_threshold",
						      SD_JSON_BUILD_UNSIGNED(q->drop_subtree_threshold)),
			 SD_JSON_BUILD_PAIR_CONDITION(q->enabled, "total_count",
						      SD_JSON_BUILD_UNSIGNED(q->total_count)),
			 SD_JSON_BUILD_PAIR_CONDITION(q->enabled, "level_0_count",
						      SD_JSON_BUILD_UNSIGNED(q->level0_count)));
      if (r < 0)
	return r;

      r = metric_build_send_string(mf, link, fss[i].uuid, q->enabled ? "yes" : "no", fields);
      if (r < 0)
	return r;
    }
  return 0;
}

static const MetricFamily btrfs_metric_family_table[] = {
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Filesystem.Count",
    .description = "Number of Btrfs filesystems",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_filesystem_count_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Filesystem.Label",
    .description = "Per filesystem metric: Btrfs filesystem label, keyed by the filesystem UUID",
    .type = METRIC_FAMILY_TYPE_STRING,
    .generate = metrics_btrfs_filesystem_label_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Filesystem.GlobalReserveSize",
    .description = "Per filesystem metric: size of the global block reserve, in bytes",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_global_reserve_size_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Filesystem.CommitsTotal",
    .description = "Per filesystem metric: total number of transaction commits",
    .type = METRIC_FAMILY_TYPE_COUNTER,
    .generate = metrics_btrfs_commits_total_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Filesystem.LastCommitSeconds",
    .description = "Per filesystem metric: duration of the most recent transaction commit, in seconds",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_last_commit_seconds_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Filesystem.MaxCommitSeconds",
    .description = "Per filesystem metric: duration of the slowest transaction commit, in seconds",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_max_commit_seconds_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Filesystem.CommitSecondsTotal",
    .description = "Per filesystem metric: sum of the duration of all transaction commits, in seconds",
    .type = METRIC_FAMILY_TYPE_COUNTER,
    .generate = metrics_btrfs_commit_seconds_total_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Allocation.ReservedBytes",
    .description = "Per filesystem and block group type metric: space reserved for that data type, in bytes",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_allocation_reserved_bytes_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Allocation.UsedBytes",
    .description = "Per filesystem, block group type and layout mode metric: used space, in bytes",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_allocation_used_bytes_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Allocation.SizeBytes",
    .description = "Per filesystem, block group type and layout mode metric: allocated space, in bytes",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_allocation_size_bytes_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Allocation.Ratio",
    .description = "Per filesystem, block group type and layout mode metric: data allocation ratio",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_allocation_ratio_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Device.SizeBytes",
    .description = "Per device metric: size of a device that is part of the filesystem, in bytes, "
                   "keyed by the device name, with uuid and (if known) btrfs_dev_uuid fields",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_device_size_bytes_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Device.UnusedBytes",
    .description = "Per device metric: unused space on a device that is part of the filesystem, in bytes, "
                   "keyed by the device name, with uuid and (if known) btrfs_dev_uuid fields. "
                   "Only reported if device statistics are available via ioctl.",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_btrfs_device_unused_bytes_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Device.ErrorsTotal",
    .description = "Per device metric: number of errors reported for a device, keyed by the device name, "
                   "with uuid, (if known) btrfs_dev_uuid and type (write, read, flush, corruption or "
                   "generation) fields. Only reported if device statistics are available via ioctl.",
    .type = METRIC_FAMILY_TYPE_COUNTER,
    .generate = metrics_btrfs_device_errors_total_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Btrfs.Quota",
    .description = "Per filesystem metric: whether qgroup based quotas are enabled, keyed by the "
                   "filesystem UUID. If enabled, mode, inconsistent, override_limits, "
                   "drop_subtree_threshold, total_count and level_0_count fields report the "
                   "qgroup accounting mode, whether a rescan is needed, whether quota limits are "
                   "overridden, the subtree drop threshold, and the total and level 0 qgroup counts.",
    .type = METRIC_FAMILY_TYPE_STRING,
    .generate = metrics_btrfs_quota_generate,
  },
  {}
};

int
btrfs_metrics_describe(sd_varlink *link)
{
  int r;

  for (const MetricFamily *mf = btrfs_metric_family_table; mf->name; mf++)
    {
      _cleanup_(sd_json_variant_unrefp) sd_json_variant *v = NULL;

      r = sd_json_buildo(&v,
			 SD_JSON_BUILD_PAIR_STRING("name", mf->name),
			 SD_JSON_BUILD_PAIR_STRING("description", mf->description),
			 SD_JSON_BUILD_PAIR_STRING("type", metric_family_type_to_str(mf->type)));
      if (r < 0)
	return r;

      r = sd_varlink_reply(link, v);
      if (r < 0)
	return r;
    }

  return 0;
}

int
btrfs_metrics_list(sd_varlink *link)
{
  _cleanup_(btrfs_filesystems_freep) struct btrfs_filesystem *filesystems = NULL;
  int r;

  filesystems = btrfs_scan();
  if (filesystems == NULL)
    return 0; // Btrfs not usable, nothing to report

  for (const MetricFamily *mf = btrfs_metric_family_table; mf->name; mf++)
    {
      r = mf->generate(mf, link, filesystems);
      if (r < 0)
	{
	  log_msg(LOG_DEBUG, "Failed to list metric family '%s': %s", mf->name, strerror(-r));
	  return r;
	}
    }

  return 0;
}
