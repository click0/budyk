// SPDX-License-Identifier: BSD-3-Clause
// What nvidia-smi prints (src/collector/gpu.c, gpu_parse() in
// src/daemon/gpu_reader.cpp): the GPUs' CSV lines, and the words of the
// driver's that go to the log instead. The program is the driver's, or
// whatever collection.gpu.nvidia_smi names.

#include "core/sample_c.h"
#include "daemon/gpu_reader.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string text(reinterpret_cast<const char*>(data), size);
    static budyk_gpu_c g[BUDYK_MAX_GPUS + 1];
    std::memset(g, 0x5A, sizeof(g));
    std::string other;
    const uint32_t n = budyk::gpu_parse(text, g, BUDYK_MAX_GPUS, &other);
    assert(n <= BUDYK_MAX_GPUS && g[BUDYK_MAX_GPUS].index == 0x5A5A5A5Au);
    size_t lines = 1;
    for (const char c : text) lines += c == '\n';
    assert(n <= lines && other.size() <= 300);
    for (const char c : other) assert(static_cast<unsigned char>(c) >= 0x20 && c != 0x7F);

    budyk_gpus_c t{};
    for (uint32_t i = 0; i < n; ++i) {
        const budyk_gpu_c& x = g[i];
        assert((x.found & ~BUDYK_GPU_ALL) == 0 && x.index <= 65535);
        assert(std::memchr(x.name, 0, sizeof(x.name)) != nullptr);
        assert(std::memchr(x.uuid, 0, sizeof(x.uuid)) != nullptr);
        for (const double v : {x.util_percent, x.celsius, x.power_watts, x.power_limit_watts, x.fan_percent}) {
            assert(std::isfinite(v) && v >= 0.0 && v <= 1e6);
        }
        assert(x.util_percent <= 100.0 && x.memory_used <= x.memory_total);
        assert((x.found & BUDYK_GPU_MEMORY) == 0 || x.memory_total <= (1ULL << 62));
        const double pct = budyk_gpu_memory_percent(&x);
        assert(pct >= 0.0 && pct <= 100.0);
        budyk_gpus_add(&t, &x);
    }
    assert(t.count == n && t.max_util_percent <= 100.0 && t.max_memory_percent <= 100.0);
    assert(t.memory_used <= t.memory_total);
    return 0;
}
