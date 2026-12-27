// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "core/alert_event.h"
#include "core/json_text.h"
#include "core/sample.h"
#include "core/sample_c.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace budyk {

/// @file
/// JSON helpers for the embedded HTTP server.
///
/// Hand-rolled rather than pulling in a third-party JSON lib because (a)
/// the surface is tiny, (b) the daemon already aggressively avoids
/// dynamic allocation, and (c) every produced field is one of {string,
/// integer, double} — the corner cases (UTF-8 escapes, Unicode planes)
/// don't apply to numeric metric fields. Strings we emit (data_dir,
/// version, status) come from trusted sources.

/// Serialise one Sample as a JSON object: ts, level, "folded":true on a
/// record folded from finer samples (TierAggregator), groups (the names of
/// the groups the sample has: those its level collected), baseline (when
/// not empty: those read for the first time, a rate from the next tick), cpu, mem, swap,
/// load, disk, net, proc, entropy, self, thermal, file_watch, tcp, udp,
/// icmp, fs, clock, cgroup, zfs, jails, gpu, zpool, uptime_seconds. No trailing newline.
std::string sample_to_json(const Sample& s);

/// The per-entity detail of the newest sample: {"collected":[...],
/// "cores":[...],"disks":[...],"interfaces":[...],"filesystems":[...],
/// "processes":[...],"pools":[...],"jails":[...],"datasets":[...],
/// "gpus":[...],"zpools":[...],"vdevs":[...],"dataset_space":[...]}, names
/// escaped. "collected" names the lists the sample's level read
/// ("cpu.cores", "disk.devices", "net.interfaces", "fs.mounts",
/// "proc.top", "zfs.pools", "jails.list", "zfs.datasets",
/// "gpu.devices", "zpool.pools", "zpool.vdevs", "zpool.datasets"), and
/// "baseline" (when not empty) those read for the first time in a row;
/// the lists not collected are empty.
std::string detail_to_json(const budyk_detail_c& d);

/// A tick's lists, for append_detail_lists(): the live detail's or a
/// stored tick's (DetailStore).
struct DetailLists {
    const budyk_core_c*     cores  = nullptr;  ///< `ncores` of them
    size_t                  ncores = 0;
    const budyk_disk_dev_c* disks  = nullptr;
    size_t                  ndisks = 0;
    const budyk_iface_c*    ifaces = nullptr;
    size_t                  nifaces = 0;
    const budyk_mount_c*    mounts = nullptr;
    size_t                  nmounts = 0;
    const budyk_process_c*  procs  = nullptr;
    size_t                  nprocs = 0;
    const budyk_pool_c*     pools  = nullptr;
    size_t                  npools = 0;
    const budyk_jail_c*     jails  = nullptr;
    size_t                  njails = 0;
    const budyk_dataset_c*  datasets  = nullptr;
    size_t                  ndatasets = 0;
    const budyk_gpu_c*      gpus   = nullptr;
    size_t                  ngpus  = 0;
    const budyk_zpool_c*    zpools = nullptr;
    size_t                  nzpools = 0;
    const budyk_vdev_c*     vdevs  = nullptr;
    size_t                  nvdevs = 0;
    const budyk_dataset_space_c* spaces = nullptr;
    size_t                  nspaces = 0;
};

/// Appends `"cores":[...],"disks":[...],"interfaces":[...],`
/// `"filesystems":[...],"processes":[...],"pools":[...],"jails":[...],`
/// `"datasets":[...],"gpus":[...],"zpools":[...],"vdevs":[...],`
/// `"dataset_space":[...]` (no braces) to `*out`, each entry as detail_to_json() writes it.
void append_detail_lists(std::string* out, const DetailLists& l);

/// Serialise a span of samples as the body of /api/samples:
/// `{"count":N,"samples":[<obj>,<obj>,...]}`, plus `"detail":<detail_json>`
/// when that is given and not empty (the newest sample's detail).
std::string samples_to_json(const Sample* samples, size_t n,
                            const std::string* detail_json = nullptr);

/// Alerts as the body of /api/alerts and as a WebSocket frame:
/// {"count":N,"alerts":[{"ts","severity","rule","message"},...]}, the
/// strings escaped, oldest first. With `max_bytes`, the newest that fit
/// in it, and `"omitted":K` for the K older ones left out (they are in
/// the log, and the last kRecentAlerts in /api/alerts).
std::string alerts_to_json(const AlertEvent* alerts, size_t n,
                           size_t max_bytes = SIZE_MAX);

/// The WebSocket alerts frame's `max_bytes`: a tick's alerts (256 at
/// most, a message up to 4 KiB, six bytes for each control byte
/// escaped) came to 6 MiB, far over a client's backlog. The dashboard
/// shows the newest 20.
constexpr size_t kMaxAlertsFrameBytes = 256 * 1024;

/// Pull the value of a top-level string field out of a small JSON
/// object: `"<key>" : "<value>"`, with the value's escapes decoded.
/// Enough for the login form's {"password": "..."}; this is not a JSON
/// parser. Returns false if the key is missing or the value isn't a
/// string.
bool json_get_string(const std::string& body, const char* key, std::string* out);

} // namespace budyk
