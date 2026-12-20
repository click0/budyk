// SPDX-License-Identifier: BSD-3-Clause
// The fuzz targets' main where libFuzzer is not linked in (any build
// without ENABLE_FUZZING, GCC's too): LLVMFuzzerTestOneInput() runs once
// on each file named, and on each file in each directory named, so the
// corpus in tests/fuzz/corpus/ is a regression test in every ctest run.
// Arguments that start with '-' (libFuzzer's options) are skipped.

#include <dirent.h>
#include <sys/stat.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

namespace {

int run_file(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rbe");
    if (f == nullptr) {
        std::fprintf(stderr, "fuzz driver: %s: %s\n", path.c_str(), std::strerror(errno));
        return 1;
    }
    std::vector<uint8_t> data;
    uint8_t chunk[65536];
    for (size_t n; (n = std::fread(chunk, 1, sizeof(chunk), f)) > 0; ) {
        data.insert(data.end(), chunk, chunk + n);
    }
    std::fclose(f);
    // An empty input has no data(): give it a pointer all the same.
    static const uint8_t kNone = 0;
    LLVMFuzzerTestOneInput(data.empty() ? &kNone : data.data(), data.size());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    int runs = 0, failed = 0;
    for (int i = 1; i < argc; ++i) {
        if (argv[i][0] == '-') continue;
        struct stat st;
        if (::stat(argv[i], &st) != 0) {
            std::fprintf(stderr, "fuzz driver: %s: %s\n", argv[i], std::strerror(errno));
            ++failed;
            continue;
        }
        if (!S_ISDIR(st.st_mode)) {
            failed += run_file(argv[i]);
            ++runs;
            continue;
        }
        DIR* d = ::opendir(argv[i]);
        if (d == nullptr) { ++failed; continue; }
        std::vector<std::string> names;
        while (const dirent* e = ::readdir(d)) {
            if (e->d_name[0] != '.') names.emplace_back(e->d_name);
        }
        ::closedir(d);
        for (const auto& name : names) {
            failed += run_file(std::string(argv[i]) + "/" + name);
            ++runs;
        }
    }
    std::printf("fuzz driver: %d input(s) run\n", runs);
    return failed == 0 && runs > 0 ? 0 : 1;
}
