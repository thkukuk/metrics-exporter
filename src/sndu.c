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
#include <unistd.h>
#include <inttypes.h>
#include <sys/stat.h>
#include <libeconf.h>
#include <libsmartcols.h>

#include "basics.h"
#include "snapshot_data.h"
#include "btrfs-misc.h"
#include "btrfs-quota.h"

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

static inline void
scols_unref_tablep(struct libscols_table **tb)
{
  if (tb && *tb)
    scols_unref_table(*tb);
}

enum {
  COL_NUM = 0,
  COL_TYPE,
  COL_PRE,
  COL_DATE,
  COL_USER,
  COL_USED,
  COL_CLEANUP,
  COL_DESC,
  COL_USERDATA,
  COL_MAX
};

static const struct {
  const char *name;
  double whint;  // width hint: 0 none, <1 fraction of terminal width
  int flags;
} columns[COL_MAX] = {
  [COL_NUM]      = { "#",           0,    SCOLS_FL_RIGHT },
  [COL_TYPE]     = { "Type",        0,    0 },
  [COL_PRE]      = { "Pre #",       0,    SCOLS_FL_RIGHT },
  [COL_DATE]     = { "Date",        0,    0 },
  [COL_USER]     = { "User",        0,    0 },
  [COL_USED]     = { "Used Space",  0,    SCOLS_FL_RIGHT },
  [COL_CLEANUP]  = { "Cleanup",     0,    0 },
  [COL_DESC]     = { "Description", 0.3,  SCOLS_FL_TRUNC },
  [COL_USERDATA] = { "Userdata",    0.2,  SCOLS_FL_TRUNC },
};

static int
print_snapper_config(const struct snapshot_config *sc)
{
  _cleanup_(scols_unref_tablep) struct libscols_table *tb = NULL;
  size_t i;
  int r;

  printf("Config: %s (subvolume: %s)\n", sc->config_name, sc->subvolume);

  if (sc->count == 0)
    {
      printf("  (no snapshots)\n");
      return 0;
    }

  if (sc->quota_enabled)
    printf("qgroup accounting: %s\n",
	   sc->qgroup_inconsistent ? "inconsistent" : "consistent");

  tb = scols_new_table();
  if (!tb)
    return -ENOMEM;

  scols_table_enable_colors(tb, isatty(STDOUT_FILENO));

  for (i = 0; i < COL_MAX; i++)
    if (!scols_table_new_column(tb, columns[i].name, columns[i].whint, columns[i].flags))
      return -ENOMEM;

  for (i = 0; i < sc->count; i++)
    {
      const struct snapshot_info *s = &sc->snapshots[i];
      struct libscols_line *ln;
      char numbuf[32];
      char prebuf[16] = "";
      _cleanup_free_ char *size = NULL;

      snprintf(numbuf, sizeof(numbuf), "%" PRIu64 "%c", s->num, extra_sign(sc, s->num));

      if (s->pre_num)
	snprintf(prebuf, sizeof(prebuf), "%" PRIu64, s->pre_num);

      if (s->referenced == 0) // we don't have disk usage data
	size = strdup("-");
      else
	{
	  r = pretty_size(s->exclusive, &size);
	  if (r < 0)
	    return r;
	}

      ln = scols_table_new_line(tb, NULL);
      if (!ln)
	return -ENOMEM;

      // scols_line_set_data() copies the string
      if ((r = scols_line_set_data(ln, COL_NUM, numbuf)) < 0 ||
	  (r = scols_line_set_data(ln, COL_TYPE, s->type)) < 0 ||
	  (r = scols_line_set_data(ln, COL_PRE, prebuf)) < 0 ||
	  (r = scols_line_set_data(ln, COL_DATE, s->date)) < 0 ||
	  (r = scols_line_set_data(ln, COL_USER, s->user)) < 0 ||
	  (r = scols_line_set_data(ln, COL_USED, size)) < 0 ||
	  (r = scols_line_set_data(ln, COL_CLEANUP, s->cleanup)) < 0 ||
	  (r = scols_line_set_data(ln, COL_DESC, s->description)) < 0 ||
	  (r = scols_line_set_data(ln, COL_USERDATA, s->userdata)) < 0)
	return r;
    }

  r = scols_print_table(tb);
  if (r < 0)
    return r;

  return 0;
}

static int
process_config(const char *config_name, enum mode mode, bool run_rescan)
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

   r = print_snapper_config(sc);
   if (r < 0)
     {
       warn("Printing snapshots of '%s' failed: %s", config_name, strerror(-r));
       return r;
     }

   if (run_rescan && sc->quota_enabled && sc->qgroup_inconsistent)
     {
       _cleanup_close_ int fd = -EBADF;

       fd = open(sc->subvolume, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
       if (fd < 0)
	 {
	   r = -errno;
	   warn("Cannot open '%s': %s", sc->subvolume, strerror(-r));
	   return r;
	 }

       r = btrfs_sync(fd);
       if (r < 0)
	 {
	   warn("btrfs sync of '%s' failed: %s", sc->subvolume, strerror(-r));
	   return r;
	 }

       r = btrfs_quota_rescan(fd, /* wait= */false);
       if (r < 0)
	 {
	   warn("btrfs quota rescan of '%s' failed: %s", sc->subvolume, strerror(-r));
	   return r;
	 }

       printf("qgroup rescan started in background\n");
     }

   return 0;
}

static int
process_all_configs(enum mode mode, bool run_rescan)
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
      process_config(config, mode, run_rescan); // XXX return value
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
	  "Lists the snapshot information for each Snapper configuration. Provides\n"
	  "various options for calculating the exclusive storage space required by\n"
	  "a snapshot.\n"
	  "\n"
	  "If no configuration is specified on the command line, all configurations\n"
	  "defined in " SYSCONFIG_FILE " are processed.\n"
	  "\n"
	  "Options:\n"
	  "  -m, --mode <method>  Method to be used for getting exclusive disk space usage:\n"
	  "        auto (default) If quota is enabled, use 'qgroup_auto', else 'du'\n"
	  "        du             Calculate the exclusively used disk space directly\n"
	  "        qgroup_auto    Use qgroup data, only rescan if inconsistent flag is set\n"
	  "        qgroup_pure    Use qgroup data, don't rescan, even if inconsistent\n"
	  "        qgroup_rescan  Always do at first a qgroup rescan before using the data\n"
	  "        none           Provide all snapshot data, but no disk usage\n"
	  "  -a, --auto           Shortcut for --mode=auto\n"
	  "  -d, --du             Shortcut for --mode=du\n"
	  "  -q, --qgroup-auto    Shortcut for --mode=qgroup_auto\n"
	  "  -p, --qgroup-pure    Shortcut for --mode=qgroup_pure\n"
	  "  -r, --qgroup-rescan  Shortcut for --mode=qgroup_rescan\n"
	  "  -n, --none           Shortcut for --mode=none\n"
	  "      --rescan         Start rescanning the qgroups in the background at the\n"
	  "                       end if needed\n"
	  "  -h, --help           Print this help and exit\n"
	  "      --version        Print program version\n");
}

static enum mode
get_mode_enum(const char *value)
{
  if (streq(value, "auto"))
    return MODE_AUTO;
  else if (streq(value, "qgroup_pure"))
    return MODE_QGROUP_PURE;
  else if (streq(value, "qgroup_rescan"))
    return MODE_QGROUP_RESCAN;
  else if (streq(value, "qgroup_auto"))
   return  MODE_QGROUP_AUTO;
  else if (streq(value, "du"))
    return MODE_DU;
  else if (streq(value, "none"))
    return MODE_NONE;

  // the default
  return MODE_AUTO;
}

int
main(int argc, char **argv)
{
  enum mode mode = MODE_QGROUP_AUTO;
  static const struct option long_options[] = {
    { "mode",          required_argument,  NULL, 'm'    },
    { "auto",          no_argument,        NULL, 'a'    },
    { "du",            no_argument,        NULL, 'd'    },
    { "qgroup-auto",   no_argument,        NULL, 'q'    },
    { "qgroup-pure",   no_argument,        NULL, 'p'    },
    { "qgroup-rescan", no_argument,        NULL, 'r'    },
    { "none",          no_argument,        NULL, 'n'    },
    { "rescan",        no_argument,        NULL, '\254' },
    { "help",	       no_argument,        NULL, 'h'    },
    { "version",       no_argument,        NULL, '\255' },
    { NULL,            0,                  NULL, 0      },
  };
  int retval = 0;
  bool run_rescan = false;
  int c;
  int r;

  while ((c = getopt_long(argc, argv, "m:adqprnh", long_options, NULL)) != -1)
    {
      switch (c)
	{
	case 'm':
	  mode = get_mode_enum(optarg);
	  break;
	case 'a':
	  mode = MODE_AUTO;
	  break;
	case 'd':
	  mode = MODE_DU;
	  break;
	case 'p':
	  mode = MODE_QGROUP_PURE;
	  break;
	case 'q':
	  mode = MODE_QGROUP_AUTO;
	  break;
	case 'r':
	  mode = MODE_QGROUP_RESCAN;
	  break;
	case 'n':
	  mode = MODE_NONE;
	  break;
	case '\254':
	  run_rescan = true;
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
      r = process_all_configs(mode, run_rescan);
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
	  r = process_config(argv[i], mode, run_rescan);
	  if (r < 0)
	    retval = r;
	}
    }

  return -retval;
}
