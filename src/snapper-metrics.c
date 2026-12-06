// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-json.h>
#include <systemd/sd-varlink.h>

#include "basics.h"
#include "log_msg.h"
#include "exec_cmd.h"
#include "import_file.h"
#include "metrics-varlink.h"
#include "snapper-metrics.h"

static int
metric_build_send_snapshot(const MetricFamily *mf, sd_varlink *link,
			   const char *config, sd_json_variant *snapshot)
{
  _cleanup_(sd_json_variant_unrefp) sd_json_variant *fields = NULL;
  sd_json_variant *v;
  const char *description = "";
  const char *type = "";
  const char *date = "";
  const char *user = "";
  const char *cleanup = "";
  uint64_t number = 0;
  int is_default = 0;
  int active = 0;
  int r;

  v = sd_json_variant_by_key(snapshot, "number");
  if (v)
    number = sd_json_variant_unsigned(v);

  v = sd_json_variant_by_key(snapshot, "description");
  if (v && sd_json_variant_is_string(v))
    description = sd_json_variant_string(v);

  v = sd_json_variant_by_key(snapshot, "type");
  if (v && sd_json_variant_is_string(v))
    type = sd_json_variant_string(v);

  v = sd_json_variant_by_key(snapshot, "date");
  if (v && sd_json_variant_is_string(v))
    date = sd_json_variant_string(v);

  v = sd_json_variant_by_key(snapshot, "user");
  if (v && sd_json_variant_is_string(v))
    user = sd_json_variant_string(v);

  v = sd_json_variant_by_key(snapshot, "cleanup");
  if (v && sd_json_variant_is_string(v))
    cleanup = sd_json_variant_string(v);

  v = sd_json_variant_by_key(snapshot, "default");
  if (v)
    is_default = sd_json_variant_boolean(v);

  v = sd_json_variant_by_key(snapshot, "active");
  if (v)
    active = sd_json_variant_boolean(v);

  r = sd_json_buildo(&fields,
		     SD_JSON_BUILD_PAIR_STRING("description", description),
		     SD_JSON_BUILD_PAIR_STRING("type", type),
		     SD_JSON_BUILD_PAIR_CONDITION(!isempty(date), "date",
						  SD_JSON_BUILD_STRING(date)),
		     SD_JSON_BUILD_PAIR_STRING("user", user),
		     SD_JSON_BUILD_PAIR_CONDITION(!isempty(cleanup), "cleanup",
						  SD_JSON_BUILD_STRING(cleanup)),
		     SD_JSON_BUILD_PAIR_BOOLEAN("default", is_default),
		     SD_JSON_BUILD_PAIR_BOOLEAN("active", active));
  if (r < 0)
    return r;

  v = sd_json_variant_by_key(snapshot, "pre-number");
  if (v && !sd_json_variant_is_null(v))
    {
      r = sd_json_variant_set_field_unsigned(&fields, "pre_number",
					     sd_json_variant_unsigned(v));
      if (r < 0)
	return r;
    }

  v = sd_json_variant_by_key(snapshot, "used-space");
  if (v && !sd_json_variant_is_null(v))
    {
      r = sd_json_variant_set_field_unsigned(&fields, "used_space",
					     sd_json_variant_unsigned(v));
      if (r < 0)
	return r;
    }

  return metric_build_send_unsigned(mf, link, config, number, fields);
}

static int
metrics_snapper_config_count_generate(const MetricFamily *mf, sd_varlink *link,
				      void *userdata)
{
  sd_json_variant *top = userdata;

  return metric_build_send_unsigned(mf, link, NULL,
				    sd_json_variant_elements(top) / 2, NULL);
}

static int
metrics_snapper_snapshot_count_generate(const MetricFamily *mf, sd_varlink *link,
					void *userdata)
{
  sd_json_variant *top = userdata;
  size_t n = sd_json_variant_elements(top);
  int r;

  for (size_t i = 0; i < n; i += 2)
    {
      sd_json_variant *key = sd_json_variant_by_index(top, i);
      sd_json_variant *snapshots = sd_json_variant_by_index(top, i + 1);

      r = metric_build_send_unsigned(mf, link, sd_json_variant_string(key),
				     sd_json_variant_elements(snapshots), NULL);
      if (r < 0)
	return r;
    }

  return 0;
}

static int
metrics_snapper_snapshot_generate(const MetricFamily *mf, sd_varlink *link,
				  void *userdata)
{
  sd_json_variant *top = userdata;
  size_t n = sd_json_variant_elements(top);
  int r;

  for (size_t i = 0; i < n; i += 2)
    {
      sd_json_variant *key = sd_json_variant_by_index(top, i);
      sd_json_variant *snapshots = sd_json_variant_by_index(top, i + 1);
      const char *config = sd_json_variant_string(key);
      size_t count = sd_json_variant_elements(snapshots);

      for (size_t j = 0; j < count; j++)
	{
	  r = metric_build_send_snapshot(mf, link, config,
					 sd_json_variant_by_index(snapshots, j));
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
snapper_metrics_list(sd_varlink *link, const char *cache, bool disk_usage)
{
  _cleanup_free_ char *output = NULL;
  _cleanup_(sd_json_variant_unrefp) sd_json_variant *top = NULL;
  int r;

  if (isempty(cache))
    {
      if (disk_usage)
	r = exec_cmd(&output, "snapper", "snapper", "--jsonout", "list", "-a", NULL);
      else
	r = exec_cmd(&output, "snapper", "snapper", "--jsonout", "list", "-a",
		    "--disable-used-space", NULL);
      if (r != 0)
	{
	  log_msg(LOG_DEBUG, "exec_cmd(snapper --jsonout list -a) failed: %s",
		  r < 0 ? strerror(-r) : "command returned non-zero exit code");
	  return 0; // snapper not installed or usable, nothing to report
	}
    }
  else
    {
      r = import_file(cache, &output);
      if (r != 0)
	{
	  log_msg(LOG_ERR, "Importing snapper cache file failed: %s",
		  strerror(-r));
	  return 0; // couldn't read cache, nothing to report
	}
    }

  r = sd_json_parse(output, 0, &top, NULL, NULL);
  if (r < 0)
    {
      log_msg(LOG_ERR, "Failed to parse snapper output: %s", strerror(-r));
      return r;
    }

  if (!sd_json_variant_is_object(top))
    {
      log_msg(LOG_ERR, "Unexpected JSON output from snapper");
      return -EINVAL;
    }

  for (const MetricFamily *mf = snapper_metric_family_table; mf->name; mf++)
    {
      r = mf->generate(mf, link, top);
      if (r < 0)
	{
	  log_msg(LOG_DEBUG, "Failed to list metric family '%s': %s", mf->name, strerror(-r));
	  return r;
	}
    }

  return 0;
}
