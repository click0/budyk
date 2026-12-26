// SPDX-License-Identifier: BSD-3-Clause
// The GPUs from nvidia-smi's CSV (src/collector/gpu.c): a line's values,
// those a card does not report, lines that are not a GPU's, the totals.

#include "core/sample_c.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>

namespace {

budyk_gpu_c line(const char* s) {
    budyk_gpu_c g{};
    assert(budyk_gpu_line(s, &g) == 1);
    return g;
}

bool is_gpu(const char* s) {
    budyk_gpu_c g{};
    return budyk_gpu_line(s, &g) != 0;
}

} // namespace

int main() {
    constexpr uint64_t kMiB = 1048576;

    // 1. Every value, as `--format=csv,noheader,nounits` prints them: the
    //    memory in MiB, the name last.
    {
        const budyk_gpu_c g = line("0, GPU-6f1e2a34-0000-1111-2222-333344445555, 97, 16384, 8192, "
                                   "71, 65.25, 70.00, 30, Tesla T4");
        assert(g.index == 0 && std::strcmp(g.name, "Tesla T4") == 0);
        assert(std::strcmp(g.uuid, "GPU-6f1e2a34-0000-1111-2222-333344445555") == 0);
        assert(g.found == BUDYK_GPU_ALL);
        assert(g.util_percent == 97.0 && g.celsius == 71.0 && g.fan_percent == 30.0);
        assert(g.memory_total == 16384 * kMiB && g.memory_used == 8192 * kMiB);
        assert(g.power_watts == 65.25 && g.power_limit_watts == 70.0);
        assert(budyk_gpu_memory_percent(&g) == 50.0);
    }

    // 2. What a card does not report is words: not found, and zero. A name
    //    may hold a comma; a carriage return at the line's end is none of
    //    it.
    {
        const budyk_gpu_c g = line("3, [N/A], [Not Supported], [N/A], [N/A], 45, [Unknown Error], "
                                   "N/A, [N/A], Quadro, the old one\r");
        assert(g.index == 3 && g.found == BUDYK_GPU_CELSIUS && g.celsius == 45.0);
        assert(g.uuid[0] == '\0' && std::strcmp(g.name, "Quadro, the old one") == 0);
        assert(g.util_percent == 0.0 && g.memory_total == 0 && g.memory_used == 0);
        assert(g.power_watts == 0.0 && g.fan_percent == 0.0);
        assert(budyk_gpu_memory_percent(&g) == 0.0);
        // A memory total without the used is no reading; nor is a total of 0.
        assert((line("0, G, 1, 100, [N/A], 1, 1, 1, 1, x").found & BUDYK_GPU_MEMORY) == 0);
        assert((line("0, G, 1, 0, 0, 1, 1, 1, 1, x").found & BUDYK_GPU_MEMORY) == 0);
    }

    // 3. Values out of range or not numbers are not readings: over 100 %,
    //    a sign, an exponent, "nan", a temperature no card has (127 and
    //    over, as the other sensors'). The memory used is no more than
    //    there is. A fan may pass 100.
    {
        for (const char* bad : {"101", "-1", "1e1", "nan", "inf", "0x10", "1.2.3", ".", "", "1 2"}) {
            const std::string s = std::string("0, G, ") + bad + ", 10, 5, 50, 1, 1, 1, x";
            assert((line(s.c_str()).found & BUDYK_GPU_UTIL) == 0);
        }
        assert(line("0, G, 100, 10, 5, 50, 1, 1, 1, x").util_percent == 100.0);
        assert((line("0, G, 1, 10, 5, 255, 1, 1, 1, x").found & BUDYK_GPU_CELSIUS) == 0);
        const budyk_gpu_c g = line("0, G, 1, 10, 12, 50, 1, 1, 104, x");
        assert(g.memory_used == g.memory_total && budyk_gpu_memory_percent(&g) == 100.0);
        assert(g.fan_percent == 104.0);
    }

    // 4. Not a GPU's line: what the driver says instead, a header, a line
    //    cut short, nothing.
    {
        assert(!is_gpu("No devices were found"));
        assert(!is_gpu("NVIDIA-SMI has failed because it couldn't communicate with the NVIDIA driver."));
        assert(!is_gpu("index, uuid, utilization.gpu [%], memory.total [MiB]"));
        assert(!is_gpu("0, G, 1, 10, 5, 50, 1, 1, 1"));
        assert(!is_gpu("0") && !is_gpu("") && !is_gpu("   ") && !is_gpu(",,,,,,,,,"));
        assert(!is_gpu("-1, G, 1, 10, 5, 50, 1, 1, 1, x"));
        assert(!is_gpu("99999999, G, 1, 10, 5, 50, 1, 1, 1, x"));
        assert(budyk_gpu_line(nullptr, nullptr) == 0);
    }

    // 5. A name and a uuid longer than their fields are cut, terminated.
    {
        const std::string longish(500, 'n');
        const budyk_gpu_c g = line(("7, " + longish + ", 1, 10, 5, 50, 1, 1, 1, " + longish).c_str());
        assert(std::strlen(g.name) == sizeof(g.name) - 1 && std::strlen(g.uuid) == sizeof(g.uuid) - 1);
    }

    // 6. The totals: the busiest, the fullest (of its own memory) and the
    //    hottest, the watts and the memory summed; a card that does not
    //    report a value is counted and adds nothing.
    {
        budyk_gpus_c t{};
        const budyk_gpu_c a = line("0, A, 10, 1000, 900, 80, 100.5, 250, 1, a");
        const budyk_gpu_c b = line("1, B, 95, 9000, 900, 50, 20.25, 250, 1, b");
        const budyk_gpu_c c = line("2, C, [N/A], [N/A], [N/A], [N/A], [N/A], [N/A], [N/A], c");
        budyk_gpus_add(&t, &a);
        budyk_gpus_add(&t, &b);
        budyk_gpus_add(&t, &c);
        assert(t.count == 3 && t.max_util_percent == 95.0 && t.max_celsius == 80.0);
        assert(t.max_memory_percent == 90.0 && t.power_watts == 120.75);
        assert(t.memory_total == 10000 * kMiB && t.memory_used == 1800 * kMiB);
    }
    return 0;
}
