// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <libeconf.h>
#include <systemd/sd-json.h>
#include <systemd/sd-varlink.h>

#include "basics.h"
#include "log_msg.h"
#include "snapshot_data.h"
#include "metrics-varlink.h"
#include "snapper-metrics.h"

#define SYSCONFIG_FILE "/etc/sysconfig/snapper"

typedef struct SnapperConfigs {
  char *configs_str;			/* owned raw SNAPPER_CONFIGS value; config
					   names in list[] point into this buffer */
  struct snapshot_config **list;	/* owned array of owned snapshot_config pointers */
  size_t count;
} SnapperConfigs;

static void
snapper_configs_free(SnapperConfigs *scs)
{
  for (size_t i = 0; i < scs->count; i++)
    snapshot_config_freep(&scs->list[i]);

  scs->list = mfree(scs->list);
  scs->configs_str = mfree(scs->configs_str);
  scs->count = 0;
}

/* Read the list of configured snapper configs from SYSCONFIG_FILE and
   loads each of them via libsndu. */
static int
load_snapper_configs(enum mode mode, SnapperConfigs *ret)
{
  _cleanup_(econf_freeFilep) econf_file *key_file = NULL;
  econf_err error;
  char *saveptr = NULL;
  char *config_name;

  error = econf_readFile(&key_file, SYSCONFIG_FILE, "=", "#");
  if (error != ECONF_SUCCESS)
    {
      log_msg(LOG_DEBUG, "Reading %s failed: %s", SYSCONFIG_FILE,
	      econf_errString(error));
      return 0; // no snapper configs found, nothing to report
    }

  error = econf_getStringValue(key_file, NULL, "SNAPPER_CONFIGS", &ret->configs_str);
  if (error != ECONF_SUCCESS)
    {
      log_msg(LOG_DEBUG, "Reading SNAPPER_CONFIGS from %s failed: %s",
	      SYSCONFIG_FILE, econf_errString(error));
      return 0;
    }

  config_name = strtok_r(ret->configs_str, " \t\n", &saveptr);
  while (config_name != NULL)
    {
      _cleanup_free_ char *errmsg = NULL;
      struct snapshot_config *sc = NULL;
      struct snapshot_config **tmp;
      int r;

      r = snapshot_config(config_name, mode, &sc, &errmsg);
      if (r < 0)
	{
	  log_msg(LOG_DEBUG, "snapshot_config(%s) failed: %s", config_name,
		  errmsg ? errmsg : strerror(-r));
	  config_name = strtok_r(NULL, " \t\n", &saveptr);
	  continue;
	}

      tmp = reallocarray(ret->list, ret->count + 1, sizeof(struct snapshot_config *));
      if (tmp == NULL)
	{
	  snapshot_config_freep(&sc);
	  return -ENOMEM;
	}
      ret->list = tmp;
      ret->list[ret->count++] = sc;

      config_name = strtok_r(NULL, " \t\n", &saveptr);
    }

  return 0;
}

static int
metric_build_send_snapshot(const MetricFamily *mf, sd_varlink *link,
			   const struct snapshot_config *sc,
			   const struct snapshot_info *s)
{
  _cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;
  bool is_default = sc->default_num > 0 && sc->default_num == s->num;
  bool is_active = sc->active_num > 0 && sc->active_num == s->num;
  int r;

  r = sd_json_buildo(&fields,
		     SD_JSON_BUILD_PAIR_STRING("description", strempty(s->description)),
		     SD_JSON_BUILD_PAIR_STRING("type", strempty(s->type)),
		     SD_JSON_BUILD_PAIR_CONDITION(!isempty(s->date), "date",
						  SD_JSON_BUILD_STRING(strempty(s->date))),
		     SD_JSON_BUILD_PAIR_STRING("user", strempty(s->user)),
		     SD_JSON_BUILD_PAIR_CONDITION(!isempty(s->cleanup), "cleanup",
						  SD_JSON_BUILD_STRING(strempty(s->cleanup))),
		     SD_JSON_BUILD_PAIR_BOOLEAN("default", is_default),
		     SD_JSON_BUILD_PAIR_BOOLEAN("active", is_active));
  if (r < 0)
    return r;

  if (s->pre_num > 0)
    {
      r = sd_json_variant_set_field_unsigned(&fields, "pre_number", s->pre_num);
      if (r < 0)
	return r;
    }

  if (sc->quota_enabled)
    {
      r = sd_json_variant_set_field_boolean(&fields, "qgroup_inconsistent", sc->qgroup_inconsistent);
      if (r < 0)
	return r;
    }

  /* exclusive size can be zero, but refrenced size should never be if
     size data is available */
  if (s->referenced > 0)
    {
      r = sd_json_variant_set_field_unsigned(&fields, "used_space", s->exclusive);
      if (r < 0)
	return r;
    }

  return metric_build_send_unsigned(mf, link, sc->config_name, s->num, fields);
}

static int
metrics_snapper_config_count_generate(const MetricFamily *mf, sd_varlink *link,
				      void *userdata)
{
  const SnapperConfigs *scs = userdata;

  return metric_build_send_unsigned(mf, link, NULL, scs->count, NULL);
}

static int
metrics_snapper_snapshot_count_generate(const MetricFamily *mf, sd_varlink *link,
					void *userdata)
{
  const SnapperConfigs *scs = userdata;
  int r;

  for (size_t i = 0; i < scs->count; i++)
    {
      const struct snapshot_config *sc = scs->list[i];

      r = metric_build_send_unsigned(mf, link, sc->config_name, sc->count, NULL);
      if (r < 0)
	return r;
    }

  return 0;
}

static int
metrics_snapper_snapshot_generate(const MetricFamily *mf, sd_varlink *link,
				  void *userdata)
{
  const SnapperConfigs *scs = userdata;
  int r;

  for (size_t i = 0; i < scs->count; i++)
    {
      const struct snapshot_config *sc = scs->list[i];

      for (size_t j = 0; j < sc->count; j++)
	{
	  const struct snapshot_info *s = &sc->snapshots[j];

	  if (s->error)
	    {
	      log_msg(LOG_DEBUG, "Skipping snapshot %" PRIu64 " of config '%s': %s",
		      s->num, sc->config_name, s->error);
	      continue;
	    }

	  r = metric_build_send_snapshot(mf, link, sc, s);
	  if (r < 0)
	    return r;
	}
    }

  return 0;
}

static const MetricFamily snapper_metric_family_table[] = {
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Snapper.ConfigCount",
    .description = "Number of configured snapper configs",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_snapper_config_count_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Snapper.SnapshotCount",
    .description = "Per snapper config metric: number of snapshots",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_snapper_snapshot_count_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "Snapper.Snapshot",
    .description = "Per snapshot metric, keyed by the snapper config name, "
                   "with the snapshot number as value and description, type, "
                   "date, user, cleanup, default, active, pre_number and "
                   "used_space fields",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_snapper_snapshot_generate,
  },
  {}
};

int
snapper_metrics_describe(sd_varlink *link)
{
  int r;

  for (const MetricFamily *mf = snapper_metric_family_table; mf->name; mf++)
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
snapper_metrics_list(sd_varlink *link, enum mode disk_usage)
{
  _cleanup_(snapper_configs_free) SnapperConfigs scs = {};
  int r;

  r = load_snapper_configs(disk_usage, &scs);
  if (r < 0)
    return r;

  for (const MetricFamily *mf = snapper_metric_family_table; mf->name; mf++)
    {
      r = mf->generate(mf, link, &scs);
      if (r < 0)
	{
	  log_msg(LOG_DEBUG, "Failed to list metric family '%s': %s", mf->name, strerror(-r));
	  return r;
	}
    }

  return 0;
}
