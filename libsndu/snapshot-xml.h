// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <sys/types.h>

/* Content of a snapshot's info.xml, as written by snapper. */
struct snapshot_xml_info {
  char *type;		/* "single", "pre" or "post" */
  unsigned int pre_num;	/* only valid for type "post", 0 otherwise */
  char *date;		/* as stored in info.xml, "YYYY-MM-DD HH:MM:SS" */
  uid_t uid;
  char *cleanup;
  char *description;
  char *userdata;	/* "key=value, key2=value2", NULL if none */
};

extern int snapshot_xml_read(const char *path, struct snapshot_xml_info *info);
extern void snapshot_xml_info_free(struct snapshot_xml_info *info);
