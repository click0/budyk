// SPDX-License-Identifier: BSD-3-Clause
#pragma once
/// @file
/// On-disk record codec — wraps core/codec with CRC32C + level marker.
/// See spec §3.5 for format.

#include "core/sample.h"

#include <cstddef>
#include <cstdint>

namespace budyk {

/// Per-record on-disk layout:
///   u64  timestamp_nanos (LE)
///   u8   level
///   u8   flags              bit 0: kRecordFolded; the other bits are 0
///                           and ignored on read. Before 0.7.0 this byte
///                           was padding, always 0, so old records read
///                           as unflagged and old binaries ignore it.
///   u32  crc32c (LE)        covers everything except the CRC bytes themselves
///   u8[] payload            produced by sample_encode()
constexpr size_t  kRecordHeaderSize = 14;
constexpr uint8_t kRecordFolded     = 0x01;   ///< Sample::folded

size_t record_size_for_sample();

/// Room for a record of this version, with a margin for the next ones'
/// fields; record_encode() refuses a buffer too small.
constexpr size_t kRecordBufSize = 2048;

int record_encode(const Sample& s, void* buf, size_t cap, size_t* out_len);
/// `len` is the size the record was written with: record_size_for_sample()
/// for this version, less for a ring an older budyk wrote (its payload is
/// an older codec version, which sample_decode() still reads; the CRC
/// covers what was written).
int record_decode(const void* buf, size_t len, Sample* out);

uint32_t crc32c(const void* data, size_t len, uint32_t seed = 0);

} // namespace budyk
