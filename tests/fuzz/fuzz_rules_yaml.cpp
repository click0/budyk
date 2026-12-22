// SPDX-License-Identifier: BSD-3-Clause
// A rules file in YAML (rules.yaml) as budyk serve and its reload read
// it: yaml_rules_to_lua() turns it into the watch() calls of a Lua
// chunk, which the engine then loads. Anything the transpiler takes
// loads: a rule it lets through and watch() refuses (a name twice, a
// count past watch()'s range, a `when` that parses only out of a
// function) failed the load with a line of the generated chunk, not
// the rule and the line of the YAML file the transpiler names. And the
// `when` it splices in never reaches past its own function: the chunk
// registers one rule per item and runs nothing else.

#include "rules/lua_engine.h"
#include "rules/yaml_compat.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>

using namespace budyk;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::string yaml(reinterpret_cast<const char*>(data), size);
    std::string lua, error;
    if (yaml_rules_to_lua(yaml, &lua, &error) != 0) {
        assert(!error.empty());
        return 0;
    }
    // One watch() call per item, each starting a line of its own: a
    // `when` is one line, and a name or a message is quoted.
    int items = 0;
    for (size_t at = 0; (at = lua.find("\nwatch(\"", at)) != std::string::npos; ++at) ++items;
    if (lua.compare(0, 7, "watch(\"") == 0) ++items;

    LuaEngine e;
    assert(e.init(false) == 0);
    if (e.load_buffer(lua, "=rules.yaml") != 0) {
        std::fprintf(stderr, "transpiled, then did not load: %s\n--- YAML\n%s\n--- Lua\n%s\n",
                     e.last_error().c_str(), yaml.c_str(), lua.c_str());
        assert(false);
    }
    assert(e.rule_count() == items);
    e.shutdown();
    return 0;
}
