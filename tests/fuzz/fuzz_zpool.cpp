// SPDX-License-Identifier: BSD-3-Clause
// What zpool(8) and zfs(8) print (src/daemon/zpool_reader.cpp): the pools
// of `zpool list`, the vdevs of `zpool get`, the rates between two
// readings, and the datasets of `zfs list`. The names in it are anyone's who makes a pool, a vdev's path
// any file's; the program is OpenZFS's, or whatever
// collection.zpool.zpool_path names. The input is four texts between NUL
// bytes: the list, the vdevs, the same vdevs later, the datasets.

#include "core/sample.h"
#include "core/sample_c.h"
#include "daemon/zpool_reader.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>

using namespace budyk;

namespace {

void check(const std::vector<ZpoolVdev>& v) {
    std::set<uint64_t> guids;
    for (size_t i = 0; i < v.size(); ++i) {
        const ZpoolVdev& x = v[i];
        assert(std::memchr(x.v.name, 0, sizeof(x.v.name)) != nullptr);
        assert(std::memchr(x.v.state, 0, sizeof(x.v.state)) != nullptr && x.v.state[0] != 0);
        assert(guids.insert(x.guid).second);
        // Under a vdev before it that is no disk, one level down.
        assert(x.parent < static_cast<int>(i) && (x.parent >= 0) == (x.v.depth > 0));
        if (x.parent >= 0) {
            const ZpoolVdev& up = v[static_cast<size_t>(x.parent)];
            assert(up.v.leaf == 0 && up.v.depth + 1 == x.v.depth && x.v.allocated == 0);
        }
        if (x.v.leaf == 0) for (const uint64_t c : x.c) assert(c == 0);
        assert(!x.virtual_spare || x.v.leaf != 0);
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    std::string part[4];
    size_t k = 0;
    for (size_t i = 0; i < size; ++i) {
        if (data[i] == 0 && k < 3) ++k; else part[k].push_back(static_cast<char>(data[i]));
    }

    const std::vector<budyk_zpool_c> pools = zpool_parse_list(part[0]);
    for (size_t i = 0; i < pools.size(); ++i) {
        const budyk_zpool_c& p = pools[i];
        assert(std::memchr(p.name, 0, sizeof(p.name)) != nullptr && p.name[0] != 0);
        assert(std::memchr(p.state, 0, sizeof(p.state)) != nullptr && p.state[0] != 0);
        assert(i == 0 || std::strcmp(pools[i - 1].name, p.name) < 0);
        assert((p.found & ~(BUDYK_ZPOOL_SPACE | BUDYK_ZPOOL_FRAG)) == 0 && p.allocated <= p.size);
        assert((p.found & BUDYK_ZPOOL_SPACE) != 0 || (p.size | p.allocated | p.free) == 0);
        const double used = budyk_zpool_used_percent(&p);
        assert(used >= 0.0 && used <= 100.0);
        assert(p.fragmentation_percent >= 0.0 && p.fragmentation_percent <= 100.0);
    }

    const std::string pool = pools.empty() ? "tank" : pools[0].name;
    std::vector<ZpoolVdev> a = zpool_parse_vdevs(pool, part[1]), b = zpool_parse_vdevs(pool, part[2]);
    check(a);
    check(b);
    budyk_zpool_c p{};
    if (!pools.empty()) p = pools[0];
    zpool_vdev_rates({}, 0, &a, &p);
    assert(p.reads_per_sec == 0.0 && p.read_bytes_per_sec == 0 && p.write_bytes_per_sec == 0);
    zpool_vdev_rates(a, 2000000000ULL, &b, &p);
    assert((p.found & BUDYK_ZPOOL_VDEVS) != 0 && p.disks <= b.size() && p.disks_unhealthy <= p.disks);
    ZpoolStats t{};
    for (const budyk_zpool_c& x : pools) zpool_totals_add(&t, x);
    zpool_totals_add(&t, p);
    assert(t.count == pools.size() + 1 && t.max_used_percent <= 100.0);
    for (const ZpoolVdev& x : b) {
        assert(std::isfinite(x.v.reads_per_sec) && x.v.reads_per_sec >= 0.0);
        assert(std::isfinite(x.v.writes_per_sec) && x.v.writes_per_sec >= 0.0);
    }
    assert(std::isfinite(p.reads_per_sec) && std::isfinite(p.writes_per_sec));

    const std::vector<budyk_dataset_space_c> d = zfs_parse_list(part[3]);
    for (size_t i = 0; i < d.size(); ++i) {
        assert(std::memchr(d[i].name, 0, sizeof(d[i].name)) != nullptr && d[i].name[0] != 0);
        assert(i == 0 || std::strcmp(d[i - 1].name, d[i].name) < 0);
        const double used = budyk_dataset_used_percent(&d[i]);
        assert(used >= 0.0 && used <= 100.0);
        zfs_totals_add(&t, d[i]);
    }
    assert(t.dataset_count == d.size() && t.max_dataset_used_percent <= 100.0);
    return 0;
}
