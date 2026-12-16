// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

#include <getopt.h>
#include <stdlib.h>
#include <stdbool.h>
#include <libintl.h>
#include <systemd/sd-daemon.h>
#include <systemd/sd-varlink.h>

#include "basics.h"
#include "log_msg.h"
#include "varlink-io.systemd.Metrics.h"
#include "metrics-varlink.h"
#include "read_config.h"

static int
run_varlink(struct config_t *cfg)
{
  _cleanup_(sd_varlink_server_unrefp) sd_varlink_server *varlink_server = NULL;
  int r;

  r = sd_varlink_server_new(&varlink_server, SD_VARLINK_SERVER_INHERIT_USERDATA);
  if (r < 0)
    {
      log_msg(LOG_ERR, "Failed to allocate varlink server: %s",
	      strerror(-r));
      return r;
    }

  r = sd_varlink_server_set_info(varlink_server,
				 "<vendor>", //XXX
				 PACKAGE,
				 VERSION,
				 "https://github.com/thkukuk/metrics-server");
    if (r < 0)
      log_msg(LOG_WARNING, "Failed to set server info (varlink): %s",
	      strerror(-r)); // no real error, only informal data

  sd_varlink_server_set_userdata(varlink_server, cfg);

  r = sd_varlink_server_add_interface(varlink_server, &vl_interface_io_systemd_Metrics);
  if (r < 0)
    {
      log_msg(LOG_ERR, "Failed to add Varlink interface: %s",
	      strerror(-r));
      return r;
    }

  r = sd_varlink_server_bind_method_many(varlink_server,
					 "io.systemd.Metrics.List",     vl_method_metrics_list,
					 "io.systemd.Metrics.Describe", vl_method_metrics_describe);
  if (r < 0)
    {
      log_msg(LOG_ERR, "Failed to bind Varlink methods: %s",
	      strerror(-r));
      return r;
    }

  r = sd_varlink_server_loop_auto(varlink_server);
  if (r < 0)
    {
      log_msg(LOG_ERR, "Failed to run Varlink event loop: %s",
	      strerror(-r));
      return r;
    }

  return 0;
}

static void
print_help(void)
{
  log_msg(LOG_INFO, "metrics-exporter - Export additional metrics for systemd-report");

  log_msg(LOG_INFO, "  -d,--debug        Debug mode, no reboot done");
  log_msg(LOG_INFO, "  -v,--verbose      Verbose logging");
  log_msg(LOG_INFO, "      --dump-config Print the merged configuration and exit");
  log_msg(LOG_INFO, "  -?, --help        Give this help list");
  log_msg(LOG_INFO, "      --version     Print program version");
}

static const char *
snapper_mode_to_str(enum mode mode)
{
  switch (mode)
    {
    case MODE_NONE:
      return "none";
    case MODE_AUTO:
      return "auto";
    case MODE_QGROUP_PURE:
      return "qgroup_pure";
    case MODE_QGROUP_RESCAN:
      return "qgroup_rescan";
    case MODE_QGROUP_AUTO:
      return "qgroup_auto";
    case MODE_DU:
      return "du";
    default:
      return "<ERROR: unknown>";
    }
}

static void
dump_config(const struct config_t *cfg)
{
  printf("[Global]\n");
  printf("debug=%s\n", strbool(cfg->debug));
  printf("verbose=%s\n", strbool(cfg->verbose));
  printf("\n[Metrics]\n");
  printf("network=%s\n", strbool(cfg->network));
#ifdef WITH_LIBRPM
  printf("packages=%s\n", strbool(cfg->packages));
#endif
#ifdef WITH_SELINUX
  printf("selinux=%s\n", strbool(cfg->selinux));
#endif
#ifdef WITH_UPOWER_GLIB
  printf("upower=%s\n", strbool(cfg->upower));
#endif
#ifdef WITH_SNAPPER
  printf("snapper=%s\n", strbool(cfg->snapper));
#endif
  printf("btrfs=%s\n", strbool(cfg->btrfs));
#ifdef WITH_SELINUX
  printf("\n[SELinux]\n");
  printf("booleans=%s\n", strbool(cfg->selinux_booleans));
#endif
#ifdef WITH_SNAPPER
  printf("\n[Snapper]\n");
  printf("disk_usage=%s\n", snapper_mode_to_str(cfg->snapper_disk_usage));
#endif
}

int
main(int argc, char **argv)
{
  // list of installed packages is by default disabled
  _cleanup_(struct_config_free) struct config_t cfg = {
    .debug = false,
    .verbose = true,
    .network = true,
    .packages = false,
    .selinux = true,
    .selinux_booleans = true,
    .upower = true,
    .snapper = true,
    .snapper_disk_usage = MODE_AUTO,
    .btrfs = true};
  econf_err error;

  int r;

  log_init();
  error = read_config("metrics-exporter", &cfg);
  if (error != ECONF_SUCCESS && error != ECONF_NOFILE)
    {
      log_msg(LOG_NOTICE, "Error reading config file: %s",
	      econf_errString(error));
      exit(1);
    }

  bool dump_config_requested = false;

  while (1)
    {
      int c;
      int option_index = 0;
      static struct option long_options[] =
        {
          {"debug", no_argument, NULL, 'd'},
          {"verbose", no_argument, NULL, 'v'},
          {"dump-config", no_argument, NULL, '\254'},
          {"version", no_argument, NULL, '\255'},
          {"usage", no_argument, NULL, '?'},
          {"help", no_argument, NULL, 'h'},
          {NULL, 0, NULL, '\0'}
        };


      c = getopt_long(argc, argv, "dvh?", long_options, &option_index);
      if (c == (-1))
        break;
      switch (c)
        {
        case 'd':
          cfg.debug = true;
	  cfg.verbose = true;
          break;
        case '?':
        case 'h':
          print_help();
          return 0;
        case 'v':
          cfg.verbose = true;
          break;
        case '\254':
          dump_config_requested = true;
          break;
        case '\255':
          fprintf(stdout, "metrics-exporter (%s) %s\n", PACKAGE, VERSION);
          return 0;
        default:
          print_help();
          return 1;
        }
    }

  if (dump_config_requested)
    {
      dump_config(&cfg);
      return 0;
    }

  argc -= optind;
  argv += optind;

  if (argc > 1)
    {
      fprintf(stderr, "Try `metrics-exporter --help' for more information.\n");
      return 1;
    }

  if (cfg.verbose)
    log_msg(LOG_INFO, "Starting metrics-exporter (%s) %s...", PACKAGE, VERSION);

  r = run_varlink(&cfg);
  if (r < 0)
    log_msg(LOG_ERR, "ERROR: running varlink failed: %s", strerror(-r));

  return -r;
}
