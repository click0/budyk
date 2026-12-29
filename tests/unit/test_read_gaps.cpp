// SPDX-License-Identifier: BSD-3-Clause
// ReadGaps: the stretches of a ring a query found unreadable, joined, and
// the search built on them, against a plain walk of the same records.

#include "storage/read_gaps.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace budyk;

namespace {

// xorshift64: the same sequence on every run.
uint64_t next_random(uint64_t* s) {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

void test_join() {
    ReadGaps g;
    assert(g.past(0) == 0 && g.past(1000) == 1000 && g.size() == 0);

    g.add(100, 100 + ReadGaps::kMinRun - 1);   // short: not kept
    g.add(200, 200);
    g.add(300, 200);
    assert(g.size() == 0 && g.past(100) == 100);

    g.add(100, 200);
    assert(g.size() == 1);
    assert(g.past(99) == 99 && g.past(100) == 200 && g.past(199) == 200 && g.past(200) == 200);

    g.add(120, 180);                           // inside it
    assert(g.size() == 1 && g.past(100) == 200);
    g.add(300, 400);                           // apart
    assert(g.size() == 2 && g.past(250) == 250 && g.past(350) == 400);
    g.add(50, 100);                            // ends where it starts
    assert(g.size() == 2 && g.past(50) == 200);
    g.add(200, 220);                           // starts where it ends
    assert(g.size() == 2 && g.past(60) == 220);
    g.add(210, 300);                           // from one into the other
    assert(g.size() == 1 && g.past(50) == 400 && g.past(400) == 400);
    g.add(500, 600);
    g.add(700, 800);
    g.add(20, 1000);                           // over them all
    assert(g.size() == 1 && g.past(19) == 19 && g.past(20) == 1000 && g.past(750) == 1000);
}

// A ring's worth of records, some stretches unreadable: every search from
// any record gives what a plain walk gives, and what was read past in a
// long stretch is not read again.
void test_against_walk() {
    uint64_t seed = 88172645463325252ULL;
    for (int round = 0; round < 200; ++round) {
        const uint64_t n = 1 + next_random(&seed) % 600;
        std::vector<bool> ok(n, true);
        const uint64_t holes = next_random(&seed) % 6;
        for (uint64_t h = 0; h < holes; ++h) {
            const uint64_t at = next_random(&seed) % n, len = 1 + next_random(&seed) % 200;
            for (uint64_t k = at; k < n && k < at + len; ++k) ok[k] = false;
        }
        ReadGaps g;
        std::vector<int> reads(n, 0);
        for (int q = 0; q < 300; ++q) {
            const uint64_t from = next_random(&seed) % (n + 1);
            uint64_t k = from;
            while ((k = g.past(k)) < n) {
                ++reads[k];
                if (ok[k]) break;
                ++k;
            }
            if (k > n) k = n;
            g.add(from, k);
            uint64_t want = from;
            while (want < n && !ok[want]) ++want;
            assert(k == want);
        }
        // A stretch's last records are the short tail a search may read
        // again; every other one is read once.
        for (uint64_t i = 0; i < n; ++i) {
            if (ok[i]) continue;
            uint64_t end = i;
            while (end < n && !ok[end]) ++end;
            if (end - i >= ReadGaps::kMinRun) assert(reads[i] <= 1);
        }
        assert(g.size() <= n / ReadGaps::kMinRun);
    }
}

} // namespace

int main() {
    test_join();
    test_against_walk();
    std::printf("test_read_gaps: OK\n");
    return 0;
}
