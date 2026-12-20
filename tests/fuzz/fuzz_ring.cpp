// SPDX-License-Identifier: BSD-3-Clause
// A ring file as budyk fsck and budyk serve find it, whatever a crash, a
// full disk or another program left there. The first byte picks how the
// input becomes the file: as it is (the header fuzzed too), or as the
// records of a ring with a well-formed header (tier, capacity, write
// index and step back from the input), so the record checks are reached.
// fsck reads it, then repairs it, then reads it again.

#include "core/endian.h"
#include "core/sample.h"
#include "storage/codec.h"
#include "storage/ring_check.h"
#include "storage/ring_file.h"
#include "tmpdir.h"

#include <fcntl.h>
#include <unistd.h>

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace budyk;

namespace {

const std::string& ring_path() {
    static const std::string p = budyk_fuzz::tmpdir("ring") + "/tier1.ring";
    return p;
}

void write_file(const std::vector<uint8_t>& bytes) {
    ::unlink(ring_path().c_str());                    // one name, a regular file
    const int fd = ::open(ring_path().c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    assert(fd >= 0);
    size_t off = 0;
    while (off < bytes.size()) {
        const ssize_t w = ::write(fd, bytes.data() + off, bytes.size() - off);
        assert(w > 0);
        off += static_cast<size_t>(w);
    }
    ::close(fd);
}

uint64_t take_u64(const uint8_t*& p, size_t& n) {
    uint64_t v = 0;
    for (int i = 0; i < 8 && n > 0; ++i, ++p, --n) v |= static_cast<uint64_t>(*p) << (8 * i);
    return v;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const uint8_t mode = data[0];
    const uint8_t* p = data + 1;
    size_t n = size - 1;

    std::vector<uint8_t> file;
    if ((mode & 1) == 0) {
        file.assign(p, p + n);                        // the bytes as the file
    } else {
        // A header fsck takes, the records from the input.
        static const uint8_t kTiers[] = {1, 2, 3, kCustomRingTier, 0, 7};
        const uint8_t  tier = kTiers[(n > 0 ? p[0] : 0) % sizeof kTiers];
        if (n > 0) { ++p; --n; }
        const uint64_t capacity = 1 + (n > 0 ? p[0] % 8 : 0);
        if (n > 0) { ++p; --n; }
        const uint64_t widx = take_u64(p, n) % (4 * capacity + 1);
        const uint64_t back = take_u64(p, n) % (capacity + 2);
        const size_t rec = record_size_for_sample();
        file.assign(64 + rec * capacity, 0);
        std::memcpy(file.data(), "BDYKRB\0\x01", 8);
        le_put_u32(file.data() + 8, 1);
        file[12] = tier;
        le_put_u32(file.data() + 16, static_cast<uint32_t>(rec));
        le_put_u64(file.data() + 20, capacity);
        le_put_u64(file.data() + 28, widx);
        le_put_u64(file.data() + 36, back);
        for (uint64_t i = 0; i < capacity && n > 0; ++i) {
            uint8_t* r = file.data() + 64 + i * rec;
            if ((mode & 2) != 0) {
                // A record budyk writes: its time and level from the
                // input, so the order, level and unindexed checks see
                // records that decode.
                Sample sm{};
                sm.timestamp_nanos = take_u64(p, n);
                const uint8_t lv = n > 0 ? p[0] : 0;
                if (n > 0) { ++p; --n; }
                sm.level  = static_cast<Level>(lv & 0x1f);
                sm.folded = (lv & 0x80) != 0;
                size_t len = 0;
                assert(record_encode(sm, r, rec, &len) == 0);
                continue;
            }
            const size_t take = n < rec ? n : rec;
            std::memcpy(r, p, take);
            p += take;
            n -= take;
            if ((mode & 4) != 0) {                    // its CRC put right
                uint32_t c = crc32c(r, 10);
                c = crc32c(r + kRecordHeaderSize, rec - kRecordHeaderSize, c);
                le_put_u32(r + 10, c);
            }
        }
    }
    write_file(file);

    const uint64_t now = 2000000000ULL * 1000000000ULL;
    RingFile::Header h;
    int err = 0;
    (void)RingFile::read_header(ring_path().c_str(), &h, &err);
    RingCheck before;
    assert(check_ring(ring_path().c_str(), false, now, &before) == 0);
    RingCheck repaired;
    if (check_ring(ring_path().c_str(), true, now, &repaired) == 0 && repaired.header_rc == 0) {
        RingCheck after;
        assert(check_ring(ring_path().c_str(), false, now, &after) == 0);
        assert(after.unindexed == 0 || after.header_rc != 0);   // the repair counted them in
    }
    return 0;
}
