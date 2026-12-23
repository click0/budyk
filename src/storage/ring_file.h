// SPDX-License-Identifier: BSD-3-Clause
#pragma once
#include <atomic>
#include <cstdint>
#include <cstddef>

namespace budyk {

/// Header tier byte of a custom-level ring (the built-ins use 1..3).
constexpr uint8_t kCustomRingTier = 0x80;

/// On-disk ring-buffer file with fixed-size records.
/// Header: 64 bytes (magic, version, tier, record_size, capacity, write_idx).
/// Records: [0..capacity-1], each record_size bytes.
class RingFile {
public:
    int  open(const char* path, uint8_t tier, uint32_t record_size, uint64_t capacity);
    /// An existing ring, for reading only (fsck, suggest-rules): nothing
    /// is created or written, the header is mapped read-only, append()
    /// and advance_write_index() fail. Same checks and codes as open().
    int  open_read_only(const char* path, uint8_t tier, uint32_t record_size,
                        uint64_t capacity);
    /// open_read_only() of `name` in the directory `dirfd` (AT_FDCWD:
    /// the working directory): fsck and suggest-rules in capability mode,
    /// which reach the data_dir by its descriptor alone.
    int  open_read_only_at(int dirfd, const char* name, uint8_t tier, uint32_t record_size,
                           uint64_t capacity);
    /// open() of a ring that is there, `name` in the directory `dirfd`:
    /// nothing is made (no O_CREAT, which capability mode allows only to
    /// a descriptor with the right to make files): an empty file is -6
    /// and a blank header -8, not a ring made anew. `fsck --repair`.
    int  open_existing_at(int dirfd, const char* name, uint8_t tier, uint32_t record_size,
                          uint64_t capacity);
    void close();
    int  append(const void* record, size_t len);
    /// fsync(2) of the ring through its own descriptor: 0 or -errno.
    int  sync();
    int  read_at(uint64_t index, void* out, size_t len) const;
    /// Counts `n` more records as written: records already in their slots
    /// that write_idx never reached (a crash between the pwrite and the
    /// index update). 0, or -1 if the ring is not open for writing.
    int  advance_write_index(uint64_t n);
    uint64_t write_index() const;
    /// One past the last record whose write has begun: write_index(), or
    /// one more while append() is between its pwrite and the index update.
    /// A reader that read slot `logical % capacity()` and finds
    /// write_begun() > logical + capacity() may hold the newer record
    /// written over it.
    uint64_t write_begun() const;
    /// The logical index of the newest record stamped earlier than the
    /// record written before it, 0 if none: a clock step back, or a
    /// previous lap's records left under the write index by a power loss.
    /// The live records (from write_index() - count()) are in time order
    /// while it is no more than the oldest of them. The header keeps it
    /// (+36); append() and advance_write_index() keep it up, and an open
    /// for writing also looks over the newest kStepBackScan records, for
    /// a ring an older budyk wrote or a power loss.
    uint64_t step_back_index() const;
    /// How many of the newest records an open for writing looks over for
    /// a step back the header does not have.
    static constexpr uint64_t kStepBackScan = 1024;
    uint64_t count() const;
    uint64_t capacity() const;
    uint8_t  tier() const;
    /// The size of this ring's records, as opened (an older ring's are
    /// smaller than record_size_for_sample()).
    uint32_t record_size() const;
    /// Records read with read_at() since open(): the tests see how much
    /// of a ring a query walked.
    uint64_t reads() const;

    /// What a ring file's header says, read without opening it for
    /// writing (fsck learns tier, record size and capacity from it).
    struct Header {
        uint8_t  tier        = 0;
        uint32_t record_size = 0;
        uint64_t capacity    = 0;
        uint64_t write_idx   = 0;
    };
    /// 0, or an open() code: -3 open failed / -4 fstat failed (errno in
    /// *err), -15 an empty file, -13 shorter than a header, -16 a header
    /// of zero bytes, -8 bad magic, -9 version, -6 file size does not
    /// match record size x capacity. open() makes the first two of those
    /// anew (-16: and the records after it are counted in on start).
    static int read_header(const char* path, Header* out, int* err);
    /// read_header() of `name` in the directory `dirfd`.
    static int read_header_at(int dirfd, const char* name, Header* out, int* err);

    /// Why the last open() failed. describe() turns an open() return
    /// code into words; last_errno() is the errno of the failed syscall
    /// behind -3/-4/-5/-7/-14 (0 for the format mismatches), and of the
    /// write behind a failed append() (-3). Together they give an
    /// operator "open failed: Permission denied" rather than "rc=-3".
    /// A new ring's header goes in with pwrite (-14 if it cannot: the
    /// file is left empty); a ring file of the right size whose header is
    /// all zero bytes (a start that died before writing it) is made anew.
    static const char* describe(int rc);
    int                last_errno() const;

private:
    /// What open(), open_read_only() and their _at forms do: `path` in
    /// the directory `dirfd`, made when `create` (open() alone).
    int  open_impl(int dirfd, const char* path, uint8_t tier, uint32_t record_size,
                   uint64_t capacity, bool read_only, bool create);
    /// The timestamp at the head of the record at `logical`, read as it
    /// lies (no CRC check; not counted in reads()).
    bool raw_ts(uint64_t logical, uint64_t* ts) const;
    /// Looks over the records [from, to) for a step back, and takes the
    /// newest one's timestamp as the one the next append follows.
    void scan_order(uint64_t from, uint64_t to);
    /// Records a step back at `logical`, in the header too.
    void note_step_back(uint64_t logical);

    int       fd_ = -1;
    bool      read_only_ = false;
    uint8_t   tier_ = 0;
    int       last_errno_ = 0;
    void*     mmap_base_ = nullptr;
    size_t    mmap_len_ = 0;
    uint32_t  record_size_ = 0;
    uint64_t  capacity_ = 0;
    /// The write index, for the threads of this process: the header's
    /// field sits at +28, not 8-byte aligned, and an atomic there faults
    /// on arm64 (SIGBUS). The writer stores each new value into the
    /// header too (append(), advance_write_index()).
    std::atomic<uint64_t> widx_{0};
    std::atomic<uint64_t> begun_{0};   ///< write_begun()
    std::atomic<uint64_t> back_{0};    ///< step_back_index(), for this process's threads
    uint64_t  last_ts_   = 0;          ///< the newest record's timestamp (the writer's)
    bool      have_last_ = false;      ///< whether last_ts_ is known
    mutable std::atomic<uint64_t> reads_{0};   ///< reads()
};

} // namespace budyk
