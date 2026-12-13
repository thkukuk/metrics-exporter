// SPDX-License-Identifier: LGPL-2.1-or-later

#include "config.h"

#ifdef WITH_LIBXML

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <libxml/parser.h>
#include <libxml/tree.h>

#include "basics.h"
#include "snapshot-xml.h"

static char *
xml_child_text(const xmlNode *parent, const char *name)
{
  const xmlNode *n;

  for (n = parent->children; n; n = n->next)
    {
      if (n->type != XML_ELEMENT_NODE || !streq((const char *)n->name, name))
	continue;

      xmlChar *content = xmlNodeGetContent(n);
      char *ret = content ? strdup((char *)content) : NULL;
      xmlFree(content);
      return ret;
    }

  return NULL;
}

static void
xml_add_userdata(struct snapshot_xml_info *info, const xmlNode *userdata_node)
{
  _cleanup_free_ char *key = xml_child_text(userdata_node, "key");
  _cleanup_free_ char *value = xml_child_text(userdata_node, "value");
  char *newstr;

  if (isempty(key))
    return;

  if (asprintf(&newstr, "%s%s%s=%s", info->userdata ? info->userdata : "",
	       info->userdata ? ", " : "", key, strempty(value)) < 0)
    return;

  free(info->userdata);
  info->userdata = newstr;
}

/*
 * Parse a snapper "info.xml" file as found in
 * <config>/.snapshots/<num>/info.xml. Returns 0 on success, a
 * negative errno otherwise.
 */
int
snapshot_xml_read(const char *path, struct snapshot_xml_info *info)
{
  xmlDoc *doc;
  const xmlNode *root;
  const xmlNode *n;
  _cleanup_free_ char *pre_num_str = NULL;
  _cleanup_free_ char *uid_str = NULL;

  memset(info, 0, sizeof(*info));

  doc = xmlReadFile(path, NULL, XML_PARSE_NOBLANKS | XML_PARSE_NONET);
  if (!doc)
    return -ENOENT;

  root = xmlDocGetRootElement(doc);
  if (!root || !streq((const char *)root->name, "snapshot"))
    {
      xmlFreeDoc(doc);
      return -EINVAL;
    }

  info->type = xml_child_text(root, "type");
  info->date = xml_child_text(root, "date");
  info->cleanup = xml_child_text(root, "cleanup");
  info->description = xml_child_text(root, "description");

  pre_num_str = xml_child_text(root, "pre_num");
  if (pre_num_str)
    info->pre_num = (unsigned int)strtoul(pre_num_str, NULL, 10);

  uid_str = xml_child_text(root, "uid");
  if (uid_str)
    info->uid = (uid_t)strtoul(uid_str, NULL, 10);

  for (n = root->children; n; n = n->next)
    {
      if (n->type == XML_ELEMENT_NODE && streq((const char *)n->name, "userdata"))
	xml_add_userdata(info, n);
    }

  xmlFreeDoc(doc);

  return 0;
}

void
snapshot_xml_info_free(struct snapshot_xml_info *info)
{
  info->type = mfree(info->type);
  info->date = mfree(info->date);
  info->cleanup = mfree(info->cleanup);
  info->description = mfree(info->description);
  info->userdata = mfree(info->userdata);
}

#endif
