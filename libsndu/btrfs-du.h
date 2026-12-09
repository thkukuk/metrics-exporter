// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <stdint.h>

extern int btrfs_du_size(const char *path, uint64_t *ret_refrenced,
                         uint64_t *ret_exclusive);
