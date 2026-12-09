// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <stdint.h>

extern int btrfs_sync(int fd);
extern int btrfs_get_subvol_id(int fd, uint64_t *id);
extern int btrfs_get_default_subvol_id(int fd, uint64_t *id);
