// SPDX-License-Identifier: Apache-2.0

/*
 * sndu - print snapper snapshot disk usage per configuration
 *
 * For every snapper configuration (as found in /etc/snapper/configs/,
 * same layout snapper itself uses) this tool lists every snapshot
 * together with its exclusively used disk space.
 *
 * This program only reads btrfs metadata, it never modifies a
 * snapshot or subvolume.  Reading qgroup/quota data and FIEMAP
 * information typically requires root privileges.
 */

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <getopt.h>
#include <pwd.h>
#include <stdarg.h>
#include <inttypes.h>
#include <sys/stat.h>
#include <libeconf.h>

#include "basics.h"
#include "snapshot_data.h"

#define SYSCONFIG_FILE          "/etc/sysconfig/snapper"

static void __attribute__((format(printf, 1, 2)))
warn(const char *fmt, ...)
{
  va_list args;

  fflush(stdout);
  va_start(args, fmt);
  vfprintf(stderr, fmt, args);
  va_end(args);
  fprintf(stderr, "\n");
}

// Human readable size, binary units
static int
pretty_size(uint64_t size, char **ret)
{
  static const char *units[] = { "B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB" };
  _cleanup_free_ char *buf;
  double val = (double)size;
  size_t i = 0;

  while (val >= 1024.0 && i < (sizeof(units) / sizeof(units[0])) - 1)
    {
      val /= 1024.0;
      i++;
    }

  if (i == 0)
    {
      if (asprintf(&buf, "%" PRIu64 " %s", size, units[i]) < 0)
	return -ENOMEM;
    }
  else
    {
      if (asprintf(&buf, "%.2f %s", val, units[i]) < 0)
	return -ENOMEM;
    }

  *ret = TAKE_PTR(buf);
  return 0;
}

// Get character to mark a snapshot, if it is default or active
static char
extra_sign(const struct snapshot_config *sc, uint64_t num)
{
  static const char sign[2][2] = { { ' ', '-' }, { '+', '*' } };
  bool is_default = sc->default_num > 0 && sc->default_num == num;
  bool is_active = sc->active_num > 0 && sc->active_num == num;

  return sign[is_default][is_active];
}

static void
print_snapper_config(const struct snapshot_config *sc)
{
  size_t i;
  int r;

  printf("Config: %s (subvolume: %s)\n", sc->config_name, sc->subvolume);

  if (sc->count == 0)
    {
      printf("  (no snapshots)\n");
      return;
    }

  if (sc->quota_enabled)
    printf("qgroup accounting: %s\n",
	   sc->qgroup_inconsistent ? "inconsistent" : "consistent");

  printf("  %7s  %-6s  %5s  %-19s  %-10s  %10s  %-8s  %-30s  %s\n",
	 "#", "Type", "Pre #", "Date", "User", "Used Space", "Cleanup",
	 "Description", "Userdata");

  for (i = 0; i < sc->count; i++)
    {
      const struct snapshot_info *s = &sc->snapshots[i];
      char numbuf[32];
      char prebuf[16] = "";
      _cleanup_free_ char *size = NULL;

      snprintf(numbuf, sizeof(numbuf), "%" PRIu64 "%c", s->num, extra_sign(sc, s->num));

      if (s->error)
	{
	  printf("  %7s  <error: %s>\n", numbuf, s->error);
	  continue;
	}

      if (s->pre_num)
	snprintf(prebuf, sizeof(prebuf), "%" PRIu64, s->pre_num);

      if (s->referenced == 0) // we don't have disk usage data
	size = strdup("-");
      else
	{
	  r = pretty_size(s->exclusive, &size);
	  if (r < 0)
	    {
	      warn("pretty_size() failed: %s", strerror(-r));
	      exit(-r);
	    }
	}
      printf("  %7s  %-6s  %5s  %-19s  %-10s  %10s  %-8s  %-30s  %s\n",
	     numbuf, strempty(s->type), prebuf, strempty(s->date),
	     strempty(s->user), strempty(size), strempty(s->cleanup),
	     strempty(s->description), strempty(s->userdata));
    }
}

static int
process_config(const char *config_name, enum mode mode)
{
  _cleanup_free_ char *errmsg = NULL;
  _cleanup_(snapshot_config_freep) struct snapshot_config *sc = NULL;
  int r;

  r = snapshot_config(config_name, mode, &sc, &errmsg);
  if (r < 0)
    {
      warn("snapshot_config(%s) failed: %s", config_name,
           errmsg?errmsg:strerror(-r));
      return r;
    }

   print_snapper_config(sc);

   return 0;
}

static int
process_all_configs(enum mode mode)
{
  _cleanup_(econf_freeFilep) econf_file *key_file = NULL;
  _cleanup_free_ char *sysconfig_file = NULL;
  econf_err error;
  _cleanup_free_ char *configs = NULL;

  error = econf_readFile(&key_file, SYSCONFIG_FILE, "=", "#");
  if (error != ECONF_SUCCESS)
    {
      warn("Error reading %s: %s", sysconfig_file, econf_errString(error));
      return -1; // XXX
    }

  error = econf_getStringValue(key_file, NULL, "SNAPPER_CONFIGS", &configs);
  if (error != ECONF_SUCCESS)
    {
      warn("Error reading SNAPPER_CONFIGS: %s\n", econf_errString(error));
      return -1; // XXX
    }

  // Split the string by whitespace (spaces, tabs, newlines)
  char *saveptr = NULL;
  char *config = strtok_r(configs, " \t\n", &saveptr);

  while (config != NULL)
    {
      process_config(config, mode); // XXX return value
      config = strtok_r(NULL, " \t\n", &saveptr);
    }

  return 0;
}

static void
usage(FILE *out)
{
  fprintf(out, "Usage: sndu [options] [config...]\n");
}

static void
help(void)
{
  usage(stdout);
  fprintf(stdout,
	  "\n"
	  "List, for every snapper configuration, all information about\n"
	  "the snapshots. Provides different ways to calculate the used\n"
	  "disk usage of a snapshot.\n"
	  "\n"
	  "If no config is given on the command line, every configuration specified\n"
	  "in " SYSCONFIG_FILE " is processed.\n"
	  "\n"
	  "Options:\n"
	  "  -a, --auto           Rescan qgroup accounting if the inconsistent\n"
	  "                       flag is set, else not (default)\n"
	  "  -q, --qgroup         Use the existing qgroup values, whether they\n"
	  "                       are consistent or not\n"
	  "  -r, --rescan         Unconditionally rescan the qgroup accounting,\n"
	  "                       then read the qgroup values\n"
	  "  -d, --du             Ignore qgroups, calculate the exclusive size\n"
	  "  -n, --none           Don't read exclusively used disk space\n"
	  "  -h, --help           Print this help and exit\n"
	  "      --version        Print program version\n");
}

int
main(int argc, char **argv)
{
  enum mode mode = MODE_QGROUP_AUTO;
  static const struct option long_options[] = {
    { "auto",    no_argument,        NULL, 'a' },
    { "none",    no_argument,        NULL, 'n' },
    { "qgroup",	 no_argument,        NULL, 'q' },
    { "rescan",	 no_argument,        NULL, 'r' },
    { "du",      no_argument,        NULL, 'd' },
    { "help",	 no_argument,        NULL, 'h' },
    { "version", no_argument,        NULL, '\255' },
    { NULL, 0, NULL, 0 },
  };
  int retval = 0;
  int c;
  int r;

  while ((c = getopt_long(argc, argv, "aqrdhn", long_options, NULL)) != -1)
    {
      switch (c)
	{
	case 'a':
	  mode = MODE_QGROUP_AUTO;
	  break;
	case 'n':
	  mode = MODE_NONE;
	  break;
	case 'q':
	  mode = MODE_QGROUP_PURE;
	  break;
	case 'r':
	  mode = MODE_QGROUP_RESCAN;
	  break;
	case 'd':
	  mode = MODE_DU;
	  break;
	case 'h':
	  help();
	  return 0;
	  break;
	case '\255':
	  fprintf(stdout, "sndu (%s) %s\n", PACKAGE, VERSION);
          return 0;
	default:
	  usage(stderr);
	  return EINVAL;
	}
    }

  // No config specified on commandline
  if (optind == argc)
    {
      r = process_all_configs(mode);
      if (r < 0)
	{
	  warn("process_all_configs: %s", strerror(-r));
	  exit(-r);
	}
    }
  else // configs specified on commandline
    {
      int i;

      for (i = optind; i < argc; i++)
	{
	  r = process_config(argv[i], mode);
	  if (r < 0)
	    retval = r;
	}
    }

  return -retval;
}
