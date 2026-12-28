// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include "core/sample.h"
#include "core/sample_c.h"

#include <cstdint>
#include <string>
#include <vector>

namespace budyk {

/// @file
/// The Prometheus export (`GET /metrics`): what budyk read last, in the
/// text exposition format, version 0.0.4, or in OpenMetrics' own,
/// version 1.0.0, whichever the scraper asks for; the series are the
/// same in both. A scrape does not make budyk collect; it is served each
/// group's and each list's newest reading, and
/// `budyk_last_read_timestamp_seconds` says when that was.

/// Every group's and list's newest reading, kept by the serve loop under
/// the hot buffer's lock and copied for a scrape.
struct MetricsSnapshot {
    /// Each group as it was last read: `latest.groups` has those read at
    /// least once (their present flag, where they have one, says whether
    /// the host has the thing).
    Sample   latest{};
    /// When each group was last read (realtime ns), by bit index.
    uint64_t group_ns[32] = {};
    /// When each list was last read (realtime ns), by MetricDetail bit
    /// index, and the lists as then.
    uint64_t list_ns[32] = {};
    std::vector<budyk_core_c>     cores;
    std::vector<budyk_disk_dev_c> disks;
    std::vector<budyk_iface_c>    ifaces;
    std::vector<budyk_mount_c>    mounts;
    std::vector<budyk_pool_c>     pools;
    std::vector<budyk_jail_c>     jails;
    std::vector<budyk_dataset_c>  datasets;
    std::vector<budyk_gpu_c>      gpus;
    std::vector<budyk_zpool_c>    zpools;
    std::vector<budyk_vdev_c>     vdevs;
    std::vector<budyk_dataset_space_c> spaces;
    /// The newest tick's level (Level, or a custom level's id) and time.
    uint8_t  level    = 0;
    uint64_t level_ns = 0;

    /// Takes in a tick: the groups `s` has (s.groups; a baseline is not
    /// a reading) and the lists `d` has (d->collected; d may be NULL).
    /// The top processes are not kept: their pids come and go.
    void update(const Sample& s, const budyk_detail_c* d);
};

/// What the exposition says besides the readings.
struct MetricsInfo {
    const char* version = "";   ///< budyk_build_info's label
    /// A group or list last read longer ago than this (realtime ns before
    /// `now_ns`) is left out, its timestamp kept: the series end in
    /// Prometheus, not repeat a reading budyk no longer takes. 0: none
    /// left out.
    uint64_t max_age_ns = 0;
    uint64_t now_ns     = 0;
};

/// The formats of `GET /metrics`.
enum class MetricsFormat : uint8_t {
    Text,         ///< Prometheus's text format, 0.0.4
    OpenMetrics,  ///< OpenMetrics' text format, 1.0.0
};

/// The format to answer a request's Accept header with: OpenMetrics where
/// it names `application/openmetrics-text` (version 1.0.0, or none given)
/// and does not want `text/plain` more (by q; `text/*` and `*/*` count
/// for it). The text format otherwise: without the header, for a wildcard
/// alone (curl, a browser), for another version of OpenMetrics.
MetricsFormat metrics_format(const std::string& accept);

/// The body of `GET /metrics`, for the content type
/// prometheus_content_type() of the same format. OpenMetrics says more:
/// a counter's and an info's type, each family's unit, and the end
/// (`# EOF`), so a scraper tells a cut-off body from a whole one.
std::string prometheus_text(const MetricsSnapshot& m, const MetricsInfo& info,
                            MetricsFormat format = MetricsFormat::Text);

/// `text/plain; version=0.0.4; charset=utf-8`, or
/// `application/openmetrics-text; version=1.0.0; charset=utf-8`.
const char* prometheus_content_type(MetricsFormat format = MetricsFormat::Text);

/// A label value as the format wants it: valid UTF-8 (a byte that does
/// not start a well-formed sequence becomes U+FFFD), and `\`, `"` and a
/// newline escaped as `\\`, `\"` and `\n`.
std::string prom_label_escape(const std::string& s);

/// The largest interval of any level (L1, L2, L3, a custom level), twice:
/// how long a reading may be served before it is left out.
uint64_t metrics_max_age_ns(int l1_sec, int l2_sec, int l3_sec, int max_custom_ms);

/// The scraper's token, from `web.metrics.token_file`: the file's first
/// line, blanks at its ends removed. 0, or -errno with `*why` saying
/// what is wrong: unreadable, over 4 KiB, or a token under 16 bytes or
/// with a byte outside printable ASCII (it travels in a header).
int load_metrics_token(const char* path, std::string* token, std::string* why);

/// True if `authorization` (the request's Authorization header) is
/// `Bearer <token>` (the scheme in any case) with this token, compared
/// in time that does not depend on where they differ. False for an
/// empty token.
bool bearer_matches(const std::string& authorization, const std::string& token);

} // namespace budyk
