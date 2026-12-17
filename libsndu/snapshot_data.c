// SPDX-License-Identifier: LGPL-2.1-or-later

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <getopt.h>
#include <pwd.h>
#include <stdarg.h>
#include <inttypes.h>
#include <sys/stat.h>
#include <libeconf.h>

#include "basics.h"
#include "join_path.h"
#include "btrfs-quota.h"
#include "btrfs-du.h"
#include "btrfs-misc.h"
#include "snapshot_data.h"
#include "snapshot-xml.h"

#define CONFIGS_DIR		"/etc/snapper/configs"
#define SNAPSHOTS_NAME		".snapshots"
#define INFO_XML_NAME		"info.xml"

#define KEY_SUBVOLUME		"SUBVOLUME"
#define KEY_FSTYPE		"FSTYPE"

// Resolve a uid to a user name, falling back to "unknown (<uid>)"
static char *
username_for_uid(uid_t uid)
{
  struct passwd *pw = getpwuid(uid);
  char *name;

  if (pw && pw->pw_name)
    {
      name = strdup(pw->pw_name);
      if (name)
	return name;
    }

  if (asprintf(&name, "unknown (%u)", (unsigned int)uid) < 0)
    return NULL;

  return name;
}

/*
 * Determine the subvolume ids of the currently active (mounted) and
 * default (will be mounted on next boot) snapshot of the btrfs
 * filesystem "subvolume_dir" is on.
 */
static int
get_active_default_ids(const char *subvolume_dir, uint64_t *active_id,
		       uint64_t *default_id)
{
  _cleanup_close_ int fd = -EBADF;
  int r;

  fd = open(subvolume_dir, O_RDONLY | O_DIRECTORY);
  if (fd < 0)
    return -errno;

  r = btrfs_get_subvol_id(fd, active_id);
  if (r < 0)
    return r;

  r = btrfs_get_default_subvol_id(fd, default_id);
  if (r < 0)
    return r;

  return 0;
}

// Parse snappers config file for a snapshot
static int
parse_snapshot_config(const char *config_name,
		      char **subvolume, char **fstype)
{
  _cleanup_(econf_freeFilep) econf_file *ef = NULL;
  _cleanup_free_ char *subvolume_val = NULL;
  _cleanup_free_ char *fstype_val = NULL;
  _cleanup_free_ char *config_path = NULL;
  econf_err error;
  struct stat st;
  int r;

  r = join_path(CONFIGS_DIR, config_name, &config_path);
  if (r < 0)
    return r;

  if (stat(config_path, &st) == -1)
    return -errno;

  if (!S_ISREG(st.st_mode))
    return -EINVAL;

  error = econf_readFile(&ef, config_path, "=", "#");
  if (error)
    return (error == ECONF_NOFILE) ? -ENOENT : -EINVAL;

  error = econf_getStringValue(ef, NULL, KEY_SUBVOLUME, &subvolume_val);
  if (error != ECONF_SUCCESS)
    return -ENOKEY;

  error = econf_getStringValue(ef, NULL, KEY_FSTYPE, &fstype_val);
  if (error != ECONF_SUCCESS)
    return -ENOKEY;

  *subvolume = TAKE_PTR(subvolume_val);
  *fstype = TAKE_PTR(fstype_val);

  return 0;
}

struct snapshot {
  uint64_t num;
  struct snapshot *next;
};

static void
snapshot_freep(struct snapshot ***arrayp)
{
	struct snapshot **array = *arrayp;
	size_t i;

	if (!array)
		return;

	for (i = 0; array[i]; i++)
		free(array[i]);
	free(array);
	*arrayp = NULL;
}

static int
snapshot_cmp(const void *a, const void *b)
{
  uint64_t na = (*(struct snapshot * const *)a)->num;
  uint64_t nb = (*(struct snapshot * const *)b)->num;

  return (na > nb) - (na < nb);
}

/*
 * List all snapshot numbers found below "snapshots_dir" (the
 * ".snapshots" directory), i.e. all purely numeric subdirectories
 * that contain a "snapshot" entry.
 */
static int
list_snapshots(const char *snapshots_dir,
	       struct snapshot ***ret_array, size_t *ret_count)
{
  _cleanup_closedir_ DIR *d = opendir(snapshots_dir);
  struct dirent *entry;
  struct snapshot *list = NULL;
  struct snapshot **array;
  size_t count = 0;
  int r;

  *ret_array = NULL;
  *ret_count = 0;

  if (!d)
    return -ENODATA;

  while ((entry = readdir(d)) != NULL)
    {
      const char *p = entry->d_name;
      char *endptr;
      uint64_t num;
      _cleanup_free_ char *subvol_path = NULL;
      _cleanup_free_ char *tmp = NULL;
      struct stat st;

      if (p[0] == '.')
	continue;

      errno = 0;
      num = strtoul(p, &endptr, 10);
      if (errno == ERANGE || *endptr != '\0' || endptr == p)
	continue;

      r = join_path(snapshots_dir, p, &subvol_path);
      if (r < 0)
	return r;

      r = join_path(subvol_path, "snapshot", &tmp);
      if (r < 0)
	return r;

      if (stat(tmp, &st) == 0 && S_ISDIR(st.st_mode))
	{
	  struct snapshot *s = malloc(sizeof(*s));
	  if (!s)
	    return -ENOMEM;
	  s->num = num;
	  s->next = list;
	  list = s;
	  count++;
	}
    }

  /* allocate one extra slot as a NULL sentinel for snapshot_freep() */
  array = calloc(count + 1, sizeof(*array));
  if (!array)
    return -ENOMEM;

  size_t i = 0;
  while (list)
    {
      struct snapshot *next = list->next;
      array[i++] = list;
      list = next;
    }

  qsort(array, count, sizeof(*array), snapshot_cmp);

  *ret_count = count;
  *ret_array = array;

  return 0;
}

void
snapshot_config_free(struct snapshot_config *var)
{
  size_t i;

  for (i = 0; i < var->count; i++)
    {
      free(var->snapshots[i].type);
      free(var->snapshots[i].date);
      free(var->snapshots[i].user);
      free(var->snapshots[i].cleanup);
      free(var->snapshots[i].description);
      free(var->snapshots[i].userdata);
    }
  var->count = 0;
  var->snapshots = mfree(var->snapshots);
  var->subvolume = mfree(var->subvolume);
}

void
snapshot_config_freep(struct snapshot_config **var)
{
  if (!var || !*var)
    return;

  snapshot_config_free(*var);
  *var = mfree(*var);
}

int
snapshot_config(const char *config_name, enum mode mode,
		struct snapshot_config **ret_sc, char **errmsg)
{
  _cleanup_(snapshot_config_freep) struct snapshot_config *sc = NULL;
  _cleanup_free_ char *fstype = NULL;
  _cleanup_free_ char *snapshots_dir = NULL;
  _cleanup_(snapshot_freep) struct snapshot **snapshots = NULL;
  _cleanup_close_ int snapshots_dir_fd = -EBADF;
  size_t count, i;
  int r;

  sc = calloc(1, sizeof(struct snapshot_config));
  sc->config_name = config_name;

  r = parse_snapshot_config(config_name, &(sc->subvolume), &fstype);
  if (r < 0)
    {
      if (asprintf(errmsg, "Cannot read config '%s': %s",
		   config_name, strerror(-r)) < 0)
	return -ENOMEM;
      return r;
    }

  if (isempty(sc->subvolume))
    {
      if (asprintf(errmsg, "Config '%s' has no %s entry, skipping", config_name, KEY_SUBVOLUME) < 0)
	return -ENOMEM;
      return -ENODATA;
    }

  if (isempty(fstype) || !streq(fstype, "btrfs"))
    {
      if (asprintf(errmsg, "Config '%s' is not of fstype btrfs (%s), skipping",
		   config_name, strna(fstype)) < 0)
	return -ENOMEM;
      return -EINVAL;
    }

  r = join_path(sc->subvolume, SNAPSHOTS_NAME, &snapshots_dir);
  if (r < 0)
    return r;

  r = list_snapshots(snapshots_dir, &snapshots, &count);
  if (r == -ENODATA || count == 0)
    {
      if (ret_sc)
	*ret_sc = TAKE_PTR(sc);
      return 0;
    }
  if (r < 0)
    {
      if (asprintf(errmsg, "Cannot access '%s': %s", snapshots_dir, strerror(-r)) < 0)
	return -ENOMEM;
      return r;
    }

  snapshots_dir_fd = open(snapshots_dir, O_RDONLY | O_DIRECTORY);
  if (snapshots_dir_fd < 0)
    {
      r = -errno;
      if (asprintf(errmsg, "Cannot open '%s': %s", snapshots_dir, strerror(-r)) < 0)
	return -ENOMEM;
      return r;
    }

  r = qgroup_query_enabled_and_inconsistent(snapshots_dir_fd, &(sc->quota_enabled),
					    &(sc->qgroup_inconsistent));
  if (r < 0)
    {
      if (asprintf(errmsg, "Query qgroup status failed: %s\n", strerror(-r)) < 0)
	return -ENOMEM;
      return r;
    }

  if (mode == MODE_AUTO)
    mode = sc->quota_enabled ? MODE_QGROUP_AUTO : MODE_DU;

  /* A rescan is only possible if quota is enabled, else the
     kernel returns ENOTCONN. Without quota, the qgroup modes
     report 0 for all snapshots. */
  if (sc->quota_enabled &&
      (mode == MODE_QGROUP_RESCAN ||
       (sc->qgroup_inconsistent && mode == MODE_QGROUP_AUTO)))
    {
      r = btrfs_sync(snapshots_dir_fd);
      if (r < 0)
	{
	  if (asprintf(errmsg, "btrfs sync of '%s' failed: %s",
		       snapshots_dir, strerror(-r)) < 0)
	    return -ENOMEM;
	  return r;
	}

      r = btrfs_quota_rescan(snapshots_dir_fd, /* wait= */true);
      if (r < 0)
	{
	  if (asprintf(errmsg, "btrfs quota rescan of '%s' failed: %s",
		       snapshots_dir, strerror(-r)) < 0)
	    return -ENOMEM;
	  return r;
	}

      // re-read inconsistent flag again
      r = qgroup_is_inconsistent(snapshots_dir_fd, &(sc->qgroup_inconsistent));
      if (r < 0)
	{
	  if (asprintf(errmsg, "Query qgroup inconsistent flag failed: %s",
		       strerror(-r)) < 0)
	    return -ENOMEM;
	  return r;
	}
    }

  sc->snapshots = calloc(count, sizeof(*sc->snapshots));
  if (!sc->snapshots)
    return -ENOMEM;
  sc->count = count;

  uint64_t active_id, default_id;
  r = get_active_default_ids(sc->subvolume, &active_id, &default_id);
  if (r < 0)
    {
      if (errmsg)
	{
	  if (asprintf(errmsg, "get_active_default_ids(%s) failed: %s",
		       sc->subvolume, strerror(-r)) < 0)
	    return -ENOMEM;
	}
      return r;
    }

  for (i = 0; i < count; i++)
    {
      uint64_t num = snapshots[i]->num;
      char numbuf[32];
      _cleanup_free_ char *info_dir = NULL;
      _cleanup_free_ char *snapshot_path = NULL;
      _cleanup_close_ int snap_fd = -EBADF;
      uint64_t subvolid = 0;

      sc->snapshots[i].num = num;

      snprintf(numbuf, sizeof(numbuf), "%" PRIu64, num);
      r = join_path(snapshots_dir, numbuf, &info_dir);
      if (r < 0)
	return r;
      r = join_path(info_dir, "snapshot", &snapshot_path);
      if (r < 0)
	return r;

#ifdef WITH_LIBXML
      _cleanup_free_ char *info_xml_path = NULL;
      struct snapshot_xml_info xi;

      r = join_path(info_dir, INFO_XML_NAME, &info_xml_path);
      if (r < 0)
	return r;

      if (snapshot_xml_read(info_xml_path, &xi) == 0)
	{
	  sc->snapshots[i].type = TAKE_PTR(xi.type);
	  sc->snapshots[i].pre_num = xi.pre_num;
	  sc->snapshots[i].date = TAKE_PTR(xi.date);
	  sc->snapshots[i].cleanup = TAKE_PTR(xi.cleanup);
	  sc->snapshots[i].description = TAKE_PTR(xi.description);
	  sc->snapshots[i].userdata = TAKE_PTR(xi.userdata);
	  sc->snapshots[i].user = username_for_uid(xi.uid);
	  if (sc->snapshots[i].user == NULL)
	    return -ENOMEM;
	}
      snapshot_xml_info_free(&xi);
#endif

      snap_fd = open(snapshot_path, O_RDONLY | O_DIRECTORY);
      if (snap_fd < 0)
	{
	  r = -errno;
	  if (asprintf(errmsg, "open() failed: %s", strerror(-r)) < 0)
	    return -ENOMEM;
	  return r;
	}

      r = btrfs_get_subvol_id(snap_fd, &subvolid);
      if (r < 0)
	{
	  if (asprintf(errmsg, "btrfs_get_subvol_id() failed: %s", strerror(-r)) < 0)
	    return -ENOMEM;
	  return r;
	}

      if (active_id > 0 && subvolid == active_id)
	sc->active_num = num;

      if (default_id > 0 && subvolid == default_id)
	sc->default_num = num;

      if (mode == MODE_DU)
	{
	  r = btrfs_du_size(snapshot_path, &sc->snapshots[i].referenced, &sc->snapshots[i].exclusive);
	  if (r < 0)
	    {
	      if (asprintf(errmsg, "btrfs_du_size() failed: %s", strerror(-r)) < 0)
		return -ENOMEM;
	      return r;
	    }
	}
      else if (mode != MODE_NONE)
	{
	  struct qgroup_usage usage;

	  if (sc->quota_enabled)
	    {
	      r = qgroup_query_usage(snapshots_dir_fd, calc_qgroup(0, subvolid), &usage);
	      if (r < 0)
		{
		  if (asprintf(errmsg, "qgroup_query_usage() failed: %s", strerror(-r)) < 0)
		    return -ENOMEM;
		  return r;
		}
	      else
		{
		  sc->snapshots[i].referenced = usage.referenced;
		  sc->snapshots[i].exclusive = usage.exclusive;
		}
	    }
	  else
	    {
	      sc->snapshots[i].referenced = 0;
	      sc->snapshots[i].exclusive = 0;
	    }
	}
    }

  if (ret_sc)
    *ret_sc = TAKE_PTR(sc);

  return 0;
}
