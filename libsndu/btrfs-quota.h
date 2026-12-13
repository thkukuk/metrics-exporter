// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef uint64_t qgroup_t;

struct qgroup_usage {
  uint64_t referenced;
  uint64_t exclusive;
};

extern int qgroup_is_inconsistent(int fd, bool *result);
extern int btrfs_quota_is_enabled(int fd, bool *result);
extern int qgroup_query_enabled_and_inconsistent(int fd, bool *enabled,
						  bool *inconsistent);
extern int btrfs_quota_rescan(int fd, bool wait);
extern qgroup_t calc_qgroup(uint64_t level, uint64_t id);
extern int qgroup_query_usage(int fd, qgroup_t qgroup,
		              struct qgroup_usage *usage);
