// SPDX-License-Identifier: BSD-3-Clause
// The YAML config as config_load_string() reads it: anything a config
// file can hold either loads (each value range-checked, a bad one
// reported and its default kept) or is an error, never a crash.

#include "config/config.h"

#include <cstdint>
#include <string>

using namespace budyk;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string yaml(reinterpret_cast<const char*>(data), size);   // c_str() ends it
    Config cfg;
    std::string error;
    (void)config_load_string(yaml.c_str(), &cfg, &error);
    return 0;
}
