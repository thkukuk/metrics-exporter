// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-json.h>
#include <systemd/sd-varlink.h>

#include "basics.h"
#include "log_msg.h"
#include "metrics-varlink.h"
#include "upower-metrics.h"

#ifdef WITH_UPOWER_GLIB
#include <upower.h>

struct battery_info {
  gchar *native_path;
  gchar *vendor;
  gchar *model;
  guint state;
  gdouble percentage;
  gdouble energy;
  gdouble energy_full;
  gdouble energy_design;
  gint charge_cycles;
};

/* batteries is a calloc'd array terminated by a zeroed entry (native_path == NULL) */
static void
battery_info_freep(struct battery_info **array)
{
  struct battery_info *batteries = *array;

  if (!batteries)
    return;

  for (size_t i = 0; batteries[i].native_path; i++)
    {
      g_free(batteries[i].native_path);
      g_free(batteries[i].vendor);
      g_free(batteries[i].model);
    }

  free(batteries);
  *array = NULL;
}

static const char*
battery_state_to_str(guint state)
{
  switch (state)
    {
    case UP_DEVICE_STATE_CHARGING:          return "Charging";
    case UP_DEVICE_STATE_DISCHARGING:       return "Discharging";
    case UP_DEVICE_STATE_FULLY_CHARGED:     return "Fully Charged";
    case UP_DEVICE_STATE_EMPTY:             return "Empty";
    case UP_DEVICE_STATE_PENDING_CHARGE:    return "Pending Charge";
    case UP_DEVICE_STATE_PENDING_DISCHARGE: return "Pending Discharge";
    default:                                return "Unknown";
    }
}

#endif

static int
metrics_battery_count_generate(const MetricFamily _unused_(*mf),
			       sd_varlink _unused_(*link),
			       void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  size_t count;

  for (count = 0; bi[count].native_path; count++)
    ;

  return metric_build_send_unsigned(mf, link, NULL, count, NULL);
#else
  return 0;
#endif

}

static int
metrics_battery_vendor_generate(const MetricFamily _unused_(*mf),
				sd_varlink _unused_(*link),
				void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  int r;

  for (uint32_t i = 0; bi[i].native_path; i++)
    {
      if (isempty(bi[i].vendor))
	  continue;
      r = metric_build_send_string(mf, link, bi[i].native_path, bi[i].vendor, NULL);
      if (r < 0)
	return r;
    }
#endif
  return 0;
}

static int
metrics_battery_model_generate(const MetricFamily _unused_(*mf),
			       sd_varlink _unused_(*link),
			       void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  int r;

  for (uint32_t i = 0; bi[i].native_path; i++)
    {
      if (isempty(bi[i].model))
	  continue;
      r = metric_build_send_string(mf, link, bi[i].native_path, bi[i].model, NULL);
      if (r < 0)
	return r;
    }
#endif
  return 0;
 }

static int
metrics_battery_status_generate(const MetricFamily _unused_(*mf),
				sd_varlink _unused_(*link),
				void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  int r;

  for (uint32_t i = 0; bi[i].native_path; i++)
    {
      r = metric_build_send_string(mf, link, bi[i].native_path,
				   battery_state_to_str(bi[i].state), NULL);
      if (r < 0)
	return r;
    }
#endif
  return 0;
}

static int
metrics_battery_charge_percentage_generate(const MetricFamily _unused_(*mf),
					   sd_varlink _unused_(*link),
					   void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  int r;

  for (uint32_t i = 0; bi[i].native_path; i++)
    {
      r = metric_build_send_unsigned(mf, link, bi[i].native_path, bi[i].percentage, NULL);
      if (r < 0)
	return r;
    }
#endif
  return 0;
}

static int
metrics_battery_energy_generate(const MetricFamily _unused_(*mf),
				sd_varlink _unused_(*link),
				void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  int r;

  for (uint32_t i = 0; bi[i].native_path; i++)
    {
      r = metric_build_send_double(mf, link, bi[i].native_path, bi[i].energy, NULL);
      if (r < 0)
	return r;
    }
#endif
  return 0;
}

static int
metrics_battery_energy_full_generate(const MetricFamily _unused_(*mf),
				     sd_varlink _unused_(*link),
				     void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  int r;

  for (uint32_t i = 0; bi[i].native_path; i++)
    {
      r = metric_build_send_double(mf, link, bi[i].native_path, bi[i].energy_full, NULL);
      if (r < 0)
	return r;
    }
#endif
  return 0;
}

static int
metrics_battery_energy_design_generate(const MetricFamily _unused_(*mf),
				       sd_varlink _unused_(*link),
				       void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  int r;

  for (uint32_t i = 0; bi[i].native_path; i++)
    {
      r = metric_build_send_double(mf, link, bi[i].native_path, bi[i].energy_design, NULL);
      if (r < 0)
	return r;
    }
#endif
  return 0;
}

static int
metrics_battery_health_percentage_generate(const MetricFamily _unused_(*mf),
					   sd_varlink _unused_(*link),
					   void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  int r;

  for (uint32_t i = 0; bi[i].native_path; i++)
    {
      /* Design capacity of 0 would mean a division by zero */
      if (bi[i].energy_design <= 0)
	continue;
      r = metric_build_send_double(mf, link, bi[i].native_path,
				   bi[i].energy_full / bi[i].energy_design * 100, NULL);
      if (r < 0)
	return r;
    }
#endif
  return 0;
}

static int
metrics_battery_charge_cycles_generate(const MetricFamily _unused_(*mf),
				       sd_varlink _unused_(*link),
				       void _unused_(*userdata))
{
#ifdef WITH_UPOWER_GLIB
  struct battery_info *bi = userdata;
  int r;

  for (uint32_t i = 0; bi[i].native_path; i++)
    {
      /* -1 means unknown or not applicable for this battery */
      if (bi[i].charge_cycles < 0)
	continue;
      r = metric_build_send_unsigned(mf, link, bi[i].native_path, bi[i].charge_cycles, NULL);
      if (r < 0)
	return r;
    }
#endif
  return 0;
}

static const MetricFamily upower_metric_family_table[] = {
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.Count",
    .description = "Number of batteries",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_battery_count_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.Vendor",
    .description = "Battery Vendor",
    .type = METRIC_FAMILY_TYPE_STRING,
    .generate = metrics_battery_vendor_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.Model",
    .description = "Battery Model",
    .type = METRIC_FAMILY_TYPE_STRING,
    .generate = metrics_battery_model_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.Status",
    .description = "Battery Charging Status",
    .type = METRIC_FAMILY_TYPE_STRING,
    .generate = metrics_battery_status_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.ChargePercentage",
    .description = "Battery Charge Level in Percent",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_battery_charge_percentage_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.Energy",
    .description = "Current Battery Energy in Wh",
    .type = METRIC_FAMILY_TYPE_STRING,
    .generate = metrics_battery_energy_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.EnergyFull",
    .description = "Full Battery Energy in Wh",
    .type = METRIC_FAMILY_TYPE_STRING,
    .generate = metrics_battery_energy_full_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.EnergyDesign",
    .description = "Full Battery Energy (Design) in Wh",
    .type = METRIC_FAMILY_TYPE_STRING,
    .generate = metrics_battery_energy_design_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.HealthPercent",
    .description = "Full charge capacity relative to the design capacity, in percent",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_battery_health_percentage_generate,
  },
  {
    .name = METRIC_ORG_OPENSUSE_METRICS_PREFIX "UPower.Battery.ChargeCycles",
    .description = "Number of charge cycles of the battery",
    .type = METRIC_FAMILY_TYPE_GAUGE,
    .generate = metrics_battery_charge_cycles_generate,
  },
  {}
};

int
upower_metrics_describe(sd_varlink *link)
{
  int r;

  for (const MetricFamily *mf = upower_metric_family_table; mf->name; mf++)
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
upower_metrics_list(sd_varlink _unused_(*link))
{
#ifdef WITH_UPOWER_GLIB
  _cleanup_(battery_info_freep) struct battery_info *batteries = NULL;
  g_autoptr(GError) error = NULL;
  g_autoptr(GPtrArray) devices = NULL;
  g_autoptr(UpClient) client = NULL;
  uint32_t battery_count = 0;
  int r;

  client = up_client_new_full(NULL, &error);
  if (!client)
    {
      log_msg(LOG_ERR, "Failed to connect to the UPower daemon: %s", error->message);
      return 0; // No daemon, nothing to send.
    }

  // Get an array of all UPower devices
  devices = up_client_get_devices2(client);
  if (!devices)
    {
      log_msg(LOG_ERR, "UPower: failed to get devices, is the upower package installed?");
      return 0; // No devices, nothing to send.
    }

  // No devices, quit
  if (devices->len == 0)
    return 0;

  for (guint i = 0; i < devices->len; i++)
    {
      guint kind;
      UpDevice *device = g_ptr_array_index(devices, i);

      // Retrieve the kind of device first
      g_object_get(device, "kind", &kind, NULL);

      // Filter for batteries only
      if (kind == UP_DEVICE_KIND_BATTERY)
	battery_count++;
    }

  // No batteries, quit
  if (battery_count == 0)
    return 0;

  batteries = calloc(battery_count+1, sizeof(struct battery_info));
  if (!batteries)
    return -ENOMEM;

  for (guint i = 0, bi = 0; i < devices->len; i++)
    {
      guint kind;
      UpDevice *device = g_ptr_array_index(devices, i);

      // Retrieve the kind of device first
      g_object_get(device, "kind", &kind, NULL);

      // Filter for batteries only
      if (kind != UP_DEVICE_KIND_BATTERY)
	continue;

	      // Get relevant properties
      g_object_get(device,
		   "native-path", &batteries[bi].native_path,
		   "vendor", &batteries[bi].vendor,
		   "model", &batteries[bi].model,
		   "state", &batteries[bi].state,
		   "percentage", &batteries[bi].percentage,
		   "energy", &batteries[bi].energy,
		   "energy-full", &batteries[bi].energy_full,
		   "energy-full-design", &batteries[bi].energy_design,
		   "charge-cycles", &batteries[bi].charge_cycles,
		   NULL);
      bi++;
    }

  for (const MetricFamily *mf = upower_metric_family_table; mf->name; mf++)
    {
      r = mf->generate(mf, link, batteries);
      if (r < 0)
	{
	  log_msg(LOG_DEBUG, "Failed to list metric family '%s': %s", mf->name, strerror(-r));
	  return r;
	}
    }
#endif
  return 0;
}
