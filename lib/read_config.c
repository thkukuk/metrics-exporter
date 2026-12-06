// SPDX-License-Identifier: GPL-2.0-or-later

#include <pwd.h>
#include <ctype.h>
#include <errno.h>
#include <libeconf.h>

#include "basics.h"
#include "read_config.h"

config_t *
struct_config_free(config_t _unused_(*cfg))
{
  cfg->snapper_cache = mfree(cfg->snapper_cache);
  return NULL;
}

static econf_err
get_string_value(econf_file *key_file, const char *group, const char *key, char **result)
{
  econf_err error = econf_getStringValue(key_file, group, key, result);

  if (error == ECONF_SUCCESS || error == ECONF_NOFILE ||
      error == ECONF_NOGROUP || error == ECONF_NOKEY)
    return ECONF_SUCCESS;

  return error;
}

static econf_err
get_bool_value(econf_file *key_file, const char *group, const char *key, bool *result)
{
  // XXX Use getStringValue and check for true/false/on/off/enabled/disabled/...
  econf_err error = econf_getBoolValue(key_file, group, key, result);

  if (error == ECONF_SUCCESS || error == ECONF_NOFILE ||
      error == ECONF_NOGROUP || error == ECONF_NOKEY)
    return ECONF_SUCCESS;

  return error;
}


/* we will read everything and only report the first error */
econf_err
read_config(const char *name, config_t *cfg)
{
  _cleanup_(econf_freeFilep) econf_file *key_file = NULL;
  econf_err error;

  /* This looks for metrics-exporter.conf{.d} in /usr/share/metrics-exporter/
     or /etc/account-utils/ */
  error = econf_readConfig(&key_file,
			   "metrics-exporter", /* project name */
			   "/usr/share",       /* directory below /usr */
			   name,               /* file name without extension */
			   "conf",             /* suffix */
			   "=",                /* delimiter */
			   "#");               /* comment */
  if (error != ECONF_SUCCESS)
    return error;

  error = get_bool_value(key_file, "[Global]", "verbose", &(cfg->verbose));
  if (error)
    return error;
  error = get_bool_value(key_file, "[Global]", "debug", &(cfg->debug));
  if (error)
    return error;
  // if debug is enabled, also print verbose messages
  if (cfg->debug)
    cfg->verbose = true;

  error = get_bool_value(key_file, "[Metrics]", "network", &(cfg->network));
  if (error)
    return error;

  error = get_bool_value(key_file, "[Metrics]", "packages", &(cfg->packages));
  if (error)
    return error;

  error = get_bool_value(key_file, "[Metrics]", "selinux", &(cfg->selinux));
  if (error)
    return error;

  error = get_bool_value(key_file, "[SELinux]", "booleans", &(cfg->selinux_booleans));
  if (error)
    return error;

  error = get_bool_value(key_file, "[Metrics]", "upower", &(cfg->upower));
  if (error)
    return error;

  error = get_bool_value(key_file, "[Metrics]", "snapper", &(cfg->snapper));
  if (error)
    return error;

  error = get_string_value(key_file, "[Snapper]", "cache", &(cfg->snapper_cache));
  if (error)
    return error;

  error = get_bool_value(key_file, "[Snapper]", "disk_usage", &(cfg->snapper_disk_usage));
  if (error)
    return error;

  error = get_bool_value(key_file, "[Metrics]", "btrfs", &(cfg->btrfs));
  if (error)
    return error;

  return ECONF_SUCCESS;
}
