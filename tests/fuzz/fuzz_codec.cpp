// SPDX-License-Identifier: BSD-3-Clause
// What a ring holds: a sample's payload (sample_decode(), every codec
// version) and a whole record (record_decode(), its CRC made right for
// the bytes so the decoder past it is reached). A sample that decodes
// encodes to bytes that decode to the same bytes again, and serialises
// to JSON.

#include "core/codec.h"
#include "core/endian.h"
#include "storage/codec.h"
#include "web/json.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace budyk;

namespace {

void round_trip(const Sample& s) {
    std::vector<uint8_t> a(sample_max_encoded_size()), b(sample_max_encoded_size());
    size_t na = 0, nb = 0;
    assert(sample_encode(&s, a.data(), a.size(), &na) == 0);
    Sample again{};
    assert(sample_decode(a.data(), na, &again) == 0);
    assert(sample_encode(&again, b.data(), b.size(), &nb) == 0);
    assert(na == nb && std::memcmp(a.data(), b.data(), na) == 0);
    (void)sample_to_json(again);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    // The payload alone, as it is.
    Sample s{};
    if (sample_decode(data, size, &s) == 0) round_trip(s);

    // A record: the input as its header and payload, its CRC put right.
    if (size >= kRecordHeaderSize) {
        std::vector<uint8_t> rec(data, data + size);
        uint32_t c = crc32c(rec.data(), 10);
        c = crc32c(rec.data() + kRecordHeaderSize, size - kRecordHeaderSize, c);
        le_put_u32(rec.data() + 10, c);
        Sample r{};
        if (record_decode(rec.data(), rec.size(), &r) == 0) {
            round_trip(r);
            std::vector<uint8_t> out(record_size_for_sample());
            size_t n = 0;
            assert(record_encode(r, out.data(), out.size(), &n) == 0);
            Sample back{};
            assert(record_decode(out.data(), n, &back) == 0);
            assert(back.timestamp_nanos == r.timestamp_nanos && back.level == r.level &&
                   back.folded == r.folded);
        }
    }
    return 0;
}
