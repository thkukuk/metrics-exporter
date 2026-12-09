// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <stdint.h>

enum mode {
  MODE_NONE,           /* Don't provide disk usage at all */
  MODE_AUTO,           /* If qgroups is enabled, use MODE_QGROUP_AUTO,
			  else MODE_DU */
  MODE_QGROUP_PURE,    /* Use existing qgroup values, even if inconsistent */
  MODE_QGROUP_RESCAN,  /* Always rescan before reading qgroups */
  MODE_QGROUP_AUTO,    /* Rescan if qgroups are inconsistent */
  MODE_DU,             /* "btrfs filesystem du -s" style based calculation */
};

/* Collected result for a single snapshot, filled in while processing
 * and only turned into output once a config has been fully handled. */
struct snapshot_info
{
  uint64_t num;
  uint64_t exclusive;	/* Exclusive used size of snapshot */
  uint64_t referenced;  /* Referenced size of snapshot*/
  char *error;		/* Error description; NULL on success */
  char *type;		/* Can be "single", "pre" or "post" */
  uint64_t pre_num;	/* Only valid for type "post", 0 otherwise */
  char *date;		/* Timestamp when the snapshot was created */
  char *user;		/* Resolved from info.xml's uid */
  char *cleanup;	/* Snapper cleanup algorithm, may be NULL */
  char *description;	/* Snapshot description, may be NULL */
  char *userdata;	/* Additional userdata, may be NULL */
};

/* Collected result for a whole config, filled in while processing and
 * printed in one go at the end of process_config(). */
struct snapshot_config
{
  const char *config_name;
  char *subvolume;            /* path to subvolume with snapshots */
  bool quota_enabled;         /* If qgroups are enabled */
  bool qgroup_inconsistent;   /* Status if qgroups are inconsistent or not */
  uint64_t active_num;        /* number of the currently active snapshot, 0 means none */
  uint64_t default_num;       /* number of the default snapshot, 0 means none */
  struct snapshot_info *snapshots;
  size_t count;
};

extern void snapshot_config_free(struct snapshot_config *var);
extern void snapshot_config_freep(struct snapshot_config **var);

extern int snapshot_config(const char *config_name, enum mode mode,
			   struct snapshot_config **ret_sc, char **errmsg);
