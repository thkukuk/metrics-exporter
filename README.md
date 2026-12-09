# metrics-exporter

`metrics-exporter` is a [systemd](https://www.freedesktop.org/wiki/Software/systemd/)
socket-activated service which collects additional system metrics and
provides them via a `varlink` interface to
[systemd-report](https://www.freedesktop.org/software/systemd/man/latest/systemd-report.html).

It provides metrics about SELinux, the network using NetworkManager, the
list of installed RPM packages, the batteries known to UPower, btrfs
snapshots managed by `snapper`, and btrfs filesystem, allocation and device
statistics.

`metrics-exporter@.service` is started on demand by `metrics-exporter.socket`
whenever a client connects to the Varlink socket. It is not meant to be
started or enabled manually.

## Usage

```
systemctl enable --now metrics-exporter.socket
```

Alternative: this socket will be auto-activated if
[sd-report-collector-node.timer](https://github.com/thkukuk/sd-report-collector) get's enabled.

### Options

| Option | Description |
| --- | --- |
| `-d`, `--debug` | Enable debug mode. This implies `--verbose`. |
| `-v`, `--verbose` | Enable verbose logging. |
| `-?`, `--help` | Give the help list. |
| `--version` | Print program version. |

## Varlink Interface

`metrics-exporter` implements the `io.systemd.Metrics` Varlink interface,
the interface `systemd-report` uses to query the different services for
their metrics. It is reachable through the socket
`/run/systemd/report/org.openSUSE.Metrics`, which is created by
`metrics-exporter.socket`.

| Method | Description |
| --- | --- |
| `List` | Returns the current value of every metric provided by `metrics-exporter`. |
| `Describe` | Returns the name, description and type (`counter`, `gauge`, `string` or `object`) of every metric family provided by `metrics-exporter`. |

All metric names use the `org.openSUSE.Metrics` prefix.

## Metrics

The following metric families are currently provided:

| Metric | Description |
| --- | --- |
| `org.openSUSE.Metrics.Version` | Version of the running `metrics-exporter`. |
| `org.openSUSE.Metrics.Network.Address` | Per interface metric: configured IP address in CIDR notation, with `family` (`ipv4` or `ipv6`) and `scope` (`global`, `link` or `site`) fields. Loopback addresses are not reported. |
| `org.openSUSE.Metrics.Network.DeviceState` | Per interface metric: state of the network device as seen by `NetworkManager` (for example `Activated (Connected)`, `Disconnected` or `Unmanaged`), with the corresponding numeric NetworkManager device state in the `state` field. Only available if `metrics-exporter` was built with `NetworkManager` support. |
| `org.openSUSE.Metrics.Network.ManagedInterfaces` | The number of network interfaces currently managed by `NetworkManager`. Only available if `metrics-exporter` was built with `NetworkManager` support. |
| `org.openSUSE.Metrics.SELinux.Status` | Whether SELinux is `enabled` or `disabled`. |
| `org.openSUSE.Metrics.SELinux.Mode` | The currently running SELinux mode, `permissive` or `enforcing`. |
| `org.openSUSE.Metrics.SELinux.ConfigfileMode` | The SELinux mode configured in `/etc/selinux/config`. |
| `org.openSUSE.Metrics.SELinux.RootDir` | The SELinux root directory. |
| `org.openSUSE.Metrics.SELinux.Policy` | The name of the loaded SELinux policy. |
| `org.openSUSE.Metrics.SELinux.PolicyMLS` | Whether the loaded policy has MLS support `enabled` or `disabled`. |
| `org.openSUSE.Metrics.SELinux.PolicyDenyUnknown` | Whether unknown permissions are `allowed` or `denied` by the loaded policy. |
| `org.openSUSE.Metrics.SELinux.CheckReqProt` | The memory protection checking mode enforced by the kernel. |
| `org.openSUSE.Metrics.SELinux.MaxKernelPolicyVersion` | The maximum SELinux policy version supported by the running kernel. |
| `org.openSUSE.Metrics.SELinux.PolicyRPMVersion` | Name, version, release and architecture of the installed `selinux-policy` package. |
| `org.openSUSE.Metrics.SELinux.PolicyBooleans` | The current state (`on` or `off`) of every SELinux policy boolean, one metric object per boolean. If the pending value of a boolean differs from its active value, an additional `pending` field is reported. |
| `org.openSUSE.Metrics.Packages` | Per package metric reporting an installed RPM package. Each installed package is reported as a separate metric object named after the package, with the value `epoch:version-release.arch` and `version`, `release`, `arch` and (if non-zero) `epoch` fields. Only available if `metrics-exporter` was built with `librpm` support. |
| `org.openSUSE.Metrics.UPower.Battery.Count` | The number of batteries known to UPower. Only available if `metrics-exporter` was built with `upower-glib` support. |
| `org.openSUSE.Metrics.UPower.Battery.Vendor` | Per battery metric reporting the battery vendor, keyed by the battery's native path. Only available if `metrics-exporter` was built with `upower-glib` support. |
| `org.openSUSE.Metrics.UPower.Battery.Model` | Per battery metric reporting the battery model, keyed by the battery's native path. Only available if `metrics-exporter` was built with `upower-glib` support. |
| `org.openSUSE.Metrics.UPower.Battery.State` | Per battery metric reporting the current battery state (for example `Charging`, `Discharging`, `Fully Charged`, `Empty`, `Pending Charge` or `Pending Discharge`), keyed by the battery's native path. Only available if `metrics-exporter` was built with `upower-glib` support. |
| `org.openSUSE.Metrics.UPower.Battery.Charge` | Per battery metric reporting the current battery charge as a percentage (for example `87.0%`), keyed by the battery's native path. Only available if `metrics-exporter` was built with `upower-glib` support. |
| `org.openSUSE.Metrics.UPower.Battery.Energy` | Per battery metric reporting the current battery energy level in Wh, keyed by the battery's native path. Only available if `metrics-exporter` was built with `upower-glib` support. |
| `org.openSUSE.Metrics.UPower.Battery.EnergyFull` | Per battery metric reporting the battery energy level in Wh when fully charged, keyed by the battery's native path. Only available if `metrics-exporter` was built with `upower-glib` support. |
| `org.openSUSE.Metrics.UPower.Battery.EnergyDesign` | Per battery metric reporting the design energy level in Wh when fully charged, keyed by the battery's native path. Only available if `metrics-exporter` was built with `upower-glib` support. |
| `org.openSUSE.Metrics.UPower.Battery.ChargeCycles` | Per battery metric reporting the number of charge cycles, keyed by the battery's native path. Only reported if the value is known. Only available if `metrics-exporter` was built with `upower-glib` support. |
| `org.openSUSE.Metrics.Snapper.ConfigCount` | The number of configured `snapper` configs. |
| `org.openSUSE.Metrics.Snapper.SnapshotCount` | Per `snapper` config metric reporting the number of snapshots, keyed by the config name. |
| `org.openSUSE.Metrics.Snapper.Snapshot` | Per snapshot metric, keyed by the `snapper` config name, with the snapshot number as value and `description`, `type`, `date`, `user`, `cleanup`, `default`, `active`, `pre_number` and `used_space` fields. One metric object is reported per snapshot. |
| `org.openSUSE.Metrics.Btrfs.Filesystem.Count` | The number of Btrfs filesystems found. |
| `org.openSUSE.Metrics.Btrfs.Filesystem.Label` | Per filesystem metric reporting the Btrfs filesystem label, keyed by the filesystem UUID. |
| `org.openSUSE.Metrics.Btrfs.Filesystem.GlobalReserveSize` | Per filesystem metric reporting the size of the global block reserve, in bytes, keyed by the filesystem UUID. |
| `org.openSUSE.Metrics.Btrfs.Filesystem.CommitsTotal` | Per filesystem metric reporting the total number of transaction commits, keyed by the filesystem UUID. |
| `org.openSUSE.Metrics.Btrfs.Filesystem.LastCommitSeconds` | Per filesystem metric reporting the duration of the most recent transaction commit, in seconds, keyed by the filesystem UUID. |
| `org.openSUSE.Metrics.Btrfs.Filesystem.MaxCommitSeconds` | Per filesystem metric reporting the duration of the slowest transaction commit, in seconds, keyed by the filesystem UUID. |
| `org.openSUSE.Metrics.Btrfs.Filesystem.CommitSecondsTotal` | Per filesystem metric reporting the sum of the duration of all transaction commits, in seconds, keyed by the filesystem UUID. |
| `org.openSUSE.Metrics.Btrfs.Allocation.ReservedBytes` | Per filesystem metric reporting the space reserved for a block group type, in bytes, keyed by the filesystem UUID, with a `block_group_type` (`data`, `metadata` or `system`) field. |
| `org.openSUSE.Metrics.Btrfs.Allocation.UsedBytes` | Per filesystem metric reporting used space, in bytes, keyed by the filesystem UUID, with `block_group_type` and `mode` (for example `single`, `dup`, `raid1`) fields. |
| `org.openSUSE.Metrics.Btrfs.Allocation.SizeBytes` | Per filesystem metric reporting allocated space, in bytes, keyed by the filesystem UUID, with `block_group_type` and `mode` fields. |
| `org.openSUSE.Metrics.Btrfs.Allocation.Ratio` | Per filesystem metric reporting the data allocation ratio, keyed by the filesystem UUID, with `block_group_type` and `mode` fields. |
| `org.openSUSE.Metrics.Btrfs.Device.SizeBytes` | Per device metric reporting the size of a device that is part of a filesystem, in bytes, keyed by the device name, with a `uuid` field (the filesystem UUID) and, if known, a `btrfs_dev_uuid` field. |
| `org.openSUSE.Metrics.Btrfs.Device.UnusedBytes` | Per device metric reporting the unused space on a device, in bytes, keyed by the device name, with `uuid` and (if known) `btrfs_dev_uuid` fields. Only reported if device statistics are available via ioctl. |
| `org.openSUSE.Metrics.Btrfs.Device.ErrorsTotal` | Per device metric reporting the number of errors of a given type, keyed by the device name, with `uuid`, (if known) `btrfs_dev_uuid` and `type` (`write`, `read`, `flush`, `corruption` or `generation`) fields. Only reported if device statistics are available via ioctl. |
| `org.openSUSE.Metrics.Btrfs.Quota` | Per filesystem metric reporting whether qgroup based quotas are enabled (`yes` or `no`), keyed by the filesystem UUID. If enabled, `mode` (for example `qgroup (full accounting)`), `inconsistent`, `override_limits`, `drop_subtree_threshold`, `total_count` and `level_0_count` fields report the qgroup accounting mode, whether a rescan is needed, whether quota limits are overridden, the subtree drop threshold, and the total and level 0 qgroup counts, equivalent to `btrfs quota status`. |

The SELinux metrics are only reported if SELinux support was compiled into
`metrics-exporter`. It can be disabled or restricted via
`metrics-exporter.conf` (see [Configuration](#configuration) below).

The network metrics can be disabled entirely via `metrics-exporter.conf`
(see [Configuration](#configuration) below). The
`org.openSUSE.Metrics.Network.DeviceState` and
`org.openSUSE.Metrics.Network.ManagedInterfaces` metrics are only reported
if `metrics-exporter` was built with `NetworkManager` support.

The `org.openSUSE.Metrics.Packages` metric is disabled by default, since it
lists every installed package, and can be enabled via
`metrics-exporter.conf` (see [Configuration](#configuration) below). It is
only reported if `metrics-exporter` was built with `librpm` support.

The `org.openSUSE.Metrics.UPower.Battery.*` metrics can be disabled via
`metrics-exporter.conf` (see [Configuration](#configuration) below). They
are only reported if `metrics-exporter` was built with `upower-glib` support
and a UPower daemon is running.

The `org.openSUSE.Metrics.Snapper.*` metrics can be disabled via
`metrics-exporter.conf` (see [Configuration](#configuration) below). They
are only reported for the `snapper` configs listed in
`/etc/sysconfig/snapper`.

The `org.openSUSE.Metrics.Btrfs.*` metrics can be disabled via
`metrics-exporter.conf` (see [Configuration](#configuration) below). They
are only reported for filesystems found below `/sys/fs/btrfs/`.

## Configuration

`metrics-exporter` reads its configuration from `metrics-exporter.conf`.

### Locations and precedence

The configuration is read following the [UAPI Configuration Files
Specification](https://uapi-group.org/specifications/specs/configuration_files_specification/).
The main configuration file `metrics-exporter.conf` is looked up in the
`metrics-exporter` namespace below the following directories, listed here
from lowest to highest precedence:

| Directory | Purpose |
| --- | --- |
| `/usr/share/metrics-exporter/` | Vendor defaults shipped by the distribution package. Files here should not be edited by the administrator, as they may be overwritten on package updates. |
| `/etc/metrics-exporter/` | Local administrator configuration. Settings here take precedence over the vendor defaults and are the recommended place for local changes. |

In addition to the main configuration file, drop-in files with a `.conf`
suffix are read from a `metrics-exporter.conf.d/` directory located next to
the main file in each of the directories above (for example
`/etc/metrics-exporter/metrics-exporter.conf.d/` and
`/usr/share/metrics-exporter/metrics-exporter.conf.d/`).

All files are merged into a single configuration.

### File format

The file uses a simple INI-style syntax. It is organized into sections
(groups) and `key=value` assignments. Everything following a `#` character
is treated as a comment and ignored. Leading and trailing whitespace around
values are stripped.

### Sections

| Section | Purpose |
| --- | --- |
| `[Global]` | General options controlling the behaviour of `metrics-exporter` itself. |
| `[Metrics]` | Options controlling which groups of metrics are exported. |
| `[SELinux]` | Options specific to the SELinux metrics. |
| `[Snapper]` | Options specific to the `snapper` metrics. |

#### `[Global]`

| Option | Description |
| --- | --- |
| `debug` | A boolean value which enables debug mode. Enabling debug mode also enables verbose logging. The built-in default is `false`. This is equivalent to the `--debug` command line option. |
| `verbose` | A boolean value which enables verbose logging. The built-in default is `true`. This is equivalent to the `--verbose` command line option. |

#### `[Metrics]`

| Option | Description |
| --- | --- |
| `network` | A boolean value which controls whether the network metrics are exported at all. The built-in default is `true`. |
| `packages` | A boolean value which controls whether the `org.openSUSE.Metrics.Packages` metric listing the installed RPM packages is exported. The built-in default is `false`. |
| `selinux` | A boolean value which controls whether the SELinux metrics are exported at all. The built-in default is `true`. |
| `upower` | A boolean value which controls whether the `org.openSUSE.Metrics.UPower.Battery.*` metrics are exported. The built-in default is `true`. |
| `snapper` | A boolean value which controls whether the `org.openSUSE.Metrics.Snapper.*` metrics are exported. The built-in default is `true`. |
| `btrfs` | A boolean value which controls whether the `org.openSUSE.Metrics.Btrfs.*` metrics are exported. The built-in default is `true`. |

#### `[SELinux]`

| Option | Description |
| --- | --- |
| `booleans` | A boolean value which controls whether the state of the SELinux policy booleans is included in the `org.openSUSE.Metrics.SELinux.PolicyBooleans` metric. The built-in default is `true`. This option has no effect if `selinux` is disabled in the `[Metrics]` section. |

#### `[Snapper]`

| Option | Description |
| --- | --- |
| `disk_usage` | Controls how the exclusive disk usage reported in the `used_space` field of the `org.openSUSE.Metrics.Snapper.Snapshot` metric is calculated. One of `auto` (use qgroups if enabled, else `du`; the built-in default), `qgroup_pure` (use existing qgroup values even if inconsistent), `qgroup_rescan` (always rescan qgroups first), `qgroup_auto` (rescan qgroups only if inconsistent), `du` (ignore qgroups, walk the snapshot directory tree like `btrfs filesystem du -s`) or `none` (no disk usage calculation). |

### Example

`/etc/metrics-exporter/metrics-exporter.conf`:

```ini
[Global]
#debug=false
verbose=true

[Metrics]
# Network, SELinux, UPower, Snapper and Btrfs metrics are enabled per default
network=true
selinux=true
upower=true
snapper=true
btrfs=true
# Listing installed packages is disabled per default
packages=false

[SELinux]
# Do not report the individual SELinux policy booleans
booleans=false

[Snapper]
# Calculating the exclusive disk usage of a snapshot can be expensive;
# "auto" picks qgroups if available, falling back to "du" otherwise
disk_usage=auto
```
