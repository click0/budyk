// SPDX-License-Identifier: BSD-3-Clause
#include "daemon/gpu_reader.h"

#include <utility>
#include <vector>

namespace budyk {

uint32_t gpu_parse(const std::string& text, budyk_gpu_c* gpus, uint32_t cap, std::string* other) {
    uint32_t n = 0;
    if (other != nullptr) other->clear();
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        budyk_gpu_c g;
        if (budyk_gpu_line(line.c_str(), &g) != 0) {
            if (n < cap) gpus[n++] = g;
            continue;
        }
        if (other != nullptr && other->empty()) *other = program_words(line);
    }
    return n;
}

class GpuReader::Job : public ProgramReader::Job {
public:
    Job(std::string program, int timeout_s) : program_(std::move(program)), timeout_s_(timeout_s) {}

    ProgramReader::Outcome run(const std::atomic<bool>& cancel, bool resumed) override;
    void publish() override { gpus = std::move(read_); }

    std::vector<budyk_gpu_c> gpus;       // the reading, under the reader's lock

private:
    const std::string        program_;
    const int                timeout_s_;
    std::vector<budyk_gpu_c> read_;      // the run's
};

ProgramReader::Outcome GpuReader::Job::run(const std::atomic<bool>& cancel, bool /*resumed*/) {
    static const char* const kQuery = "--query-gpu=" BUDYK_GPU_QUERY;
    const char* const argv[] = {program_.c_str(), kQuery, "--format=csv,noheader,nounits", nullptr};
    ProgramReader::Outcome r;
    ProgramOutput o;
    r.why       = run_program(argv, timeout_s_, cancel, 64 * 1024, &o);   // some 400 GPUs
    r.cancelled = o.res.cancelled;
    if (!r.why.empty() || r.cancelled) return r;

    std::string said;
    read_.resize(BUDYK_MAX_GPUS);
    read_.resize(gpu_parse(o.out, read_.data(), BUDYK_MAX_GPUS, &said));
    if (said.empty()) said = first_program_words(o.err);
    const std::string status = " (exit status " + std::to_string(o.res.exit_status) + ")";
    if (o.res.exit_status == 127 && read_.empty() && said.empty()) {
        r.why = "it cannot be run (not installed, or not in PATH: collection.gpu.nvidia_smi "
                "takes its full path)";
    } else if (read_.empty()) {
        r.why = !said.empty() ? said : "it listed no GPU";
        if (o.res.exit_status != 0) r.why += status;
    } else if (o.res.exit_status != 0) {
        // It read a GPU and complained of another, or of its infoROM.
        r.warning = (said.empty() ? std::string("no reason given") : said) + status;
    }
    r.read = std::to_string(read_.size()) + " GPU(s)";
    return r;
}

GpuReader::GpuReader(const std::string& program, int interval_s, int timeout_s, int retry_s)
    : job_(new Job(program, timeout_s > 0 ? timeout_s : 1)),
      reader_(job_, {program, "the GPUs", "the driver hangs; no GPUs until it does"}, interval_s,
              timeout_s, retry_s) {}

GpuReader::~GpuReader() = default;

GpuReader::Result GpuReader::take(uint64_t now_ns, budyk_gpus_c* t, budyk_detail_c* d) {
    *t = budyk_gpus_c{};
    if (d != nullptr) d->ngpus = 0;
    return reader_.take(now_ns, [&] {
        for (const budyk_gpu_c& x : job_->gpus) {
            budyk_gpus_add(t, &x);
            if (d != nullptr && d->ngpus < BUDYK_MAX_GPUS) d->gpus[d->ngpus++] = x;
        }
        t->present = 1;
    });
}

} // namespace budyk
