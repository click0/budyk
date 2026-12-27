// SPDX-License-Identifier: BSD-3-Clause
#include "rules/lua_bindings.h"

#include "core/metric_set.h"
#include "core/sample.h"
#include "rules/lua_engine.h"
#include "security/file_watcher.h"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

#include <cmath>
#include <cstring>
#include <string>

namespace {

inline void set_number(lua_State* L, const char* key, double v) {
    lua_pushnumber(L, v);
    lua_setfield(L, -2, key);
}
inline void set_integer(lua_State* L, const char* key, lua_Integer v) {
    lua_pushinteger(L, v);
    lua_setfield(L, -2, key);
}
inline void set_boolean(lua_State* L, const char* key, bool v) {
    lua_pushboolean(L, v ? 1 : 0);
    lua_setfield(L, -2, key);
}

// _G[name] = the value on top of the stack, popped. Raw: a rules file
// may give _G a __newindex (a "strict globals" guard), and the bind
// must not run it.
void set_global(lua_State* L, const char* name) {
    lua_pushglobaltable(L);                               // value, G
    lua_insert(L, -2);                                    // G, value
    lua_pushstring(L, name);
    lua_insert(L, -2);                                    // G, name, value
    lua_rawset(L, -3);                                    // G
    lua_pop(L, 1);
}

// Leave files[path] of the table at `files` on the stack, created with
// zero counts on the path's first use.
void push_file_entry(lua_State* L, int files, const std::string& path) {
    lua_pushlstring(L, path.data(), path.size());
    if (lua_rawget(L, files) == LUA_TTABLE) return;
    lua_pop(L, 1);
    lua_createtable(L, 0, 3);
    set_integer(L, "modifies", 0);
    set_integer(L, "deletes",  0);
    set_boolean(L, "tampered", false);
    lua_pushlstring(L, path.data(), path.size());
    lua_pushvalue(L, -2);
    lua_rawset(L, files);
}

// registry["budyk.sample"][group] = { [1] = proxy, [2] = data }
constexpr const char* kSampleRegKey = "budyk.sample";

// __newindex of a sample proxy. Sample values are read-only (spec
// §3.6): one rule must not change what the next rule sees. Raises with
// the position of the assignment in the rule.
int sample_ro_newindex(lua_State* L) {
    const char* group = lua_tostring(L, lua_upvalueindex(1));
    const char* key   = lua_type(L, 2) == LUA_TSTRING ? lua_tostring(L, 2) : "?";
    luaL_where(L, 1);     // level 1: the Lua function that did the assignment
    lua_pushfstring(L, "%s.%s is read-only (sample values cannot be changed by rules)",
                    group, key);
    lua_concat(L, 2);
    return lua_error(L);
}

// Iterator for __pairs: walks the data table, its upvalue 1. The state
// pairs() hands the rule is the proxy, never the data table: a rule that
// held that table could change what the next rule reads, or give it a
// metatable the next bind would run.
int sample_ro_next(lua_State* L) {
    lua_settop(L, 2);
    if (lua_next(L, lua_upvalueindex(1)) != 0) return 2;
    lua_pushnil(L);
    return 1;
}

// __pairs of a sample proxy: pairs(cpu) iterates the real fields.
// Upvalue 1: the iterator over the proxy's data.
int sample_ro_pairs(lua_State* L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

// __len of a proxy: #cpu.cores is the length of the data behind it.
int sample_ro_len(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(lua_rawlen(L, lua_upvalueindex(1))));
    return 1;
}

// `files`'s __index, __pairs and __len: the proxy's, and the engine told
// that the rule read the files (LuaEngine::eval_files() runs only such
// rules). Upvalue 1: the data table.
int files_index(lua_State* L) {
    budyk::LuaEngine::note_files_read(L);
    lua_settop(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    return 1;
}
int files_pairs(lua_State* L) {
    budyk::LuaEngine::note_files_read(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushcclosure(L, sample_ro_next, 1);
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}
int files_len(lua_State* L) {
    budyk::LuaEngine::note_files_read(L);
    lua_pushinteger(L, static_cast<lua_Integer>(lua_rawlen(L, lua_upvalueindex(1))));
    return 1;
}

// Push a read-only proxy over the table at `data_idx`; `name` goes into
// the error an assignment raises ("<name>.<key> is read-only").
void push_ro_proxy(lua_State* L, int data_idx, const char* name) {
    data_idx = lua_absindex(L, data_idx);
    lua_newtable(L);                                      // proxy
    lua_createtable(L, 0, 5);                             // proxy, mt
    lua_pushvalue(L, data_idx);
    lua_setfield(L, -2, "__index");
    lua_pushstring(L, name);
    lua_pushcclosure(L, sample_ro_newindex, 1);
    lua_setfield(L, -2, "__newindex");
    lua_pushvalue(L, data_idx);
    lua_pushcclosure(L, sample_ro_next, 1);
    lua_pushcclosure(L, sample_ro_pairs, 1);
    lua_setfield(L, -2, "__pairs");
    lua_pushvalue(L, data_idx);
    lua_pushcclosure(L, sample_ro_len, 1);
    lua_setfield(L, -2, "__len");
    lua_pushliteral(L, "read-only");
    lua_setfield(L, -2, "__metatable");                   // getmetatable() sees this
    lua_setmetatable(L, -2);                              // proxy
}

// The registry keys of the error that a read of something not collected
// (uncollected()) or not yet rated (baseline()) raised last; see
// budyk_lua_uncollected(). Light userdata, their addresses: the engine
// looks them up after a failed call, outside any protected call, and a
// string key could need allocating there.
const char kUncollectedTag = 'u';
const char kBaselineTag    = 'b';
const void* const kUncollectedKey = &kUncollectedTag;
const void* const kBaselineKey    = &kBaselineTag;

// Raise "<position>: <upvalue 1><what>" from a proxy handler and keep the
// error under `key`, so the engine can tell it apart. The position is
// the rule's line: the nearest Lua frame (pairs() or # put a C function
// in between).
int raise_unread(lua_State* L, const char* what, const void* key) {
    lua_Debug ar;
    int level = 1;
    while (lua_getstack(L, level, &ar) != 0 && lua_getinfo(L, "Sl", &ar) != 0 &&
           ar.currentline <= 0) {
        ++level;
    }
    luaL_where(L, level);
    lua_pushfstring(L, "%s%s", lua_tostring(L, lua_upvalueindex(1)), what);
    lua_concat(L, 2);
    lua_pushvalue(L, -1);
    lua_rawsetp(L, LUA_REGISTRYINDEX, key);
    return lua_error(L);
}

// __index, __pairs and __len of a proxy over a group or list the sample
// does not have (upvalue 1: its name). Whatever the rule reads of it, the
// answer would be a zero, not a reading: raise instead.
int uncollected(lua_State* L) {   // the level does not read it
    return raise_unread(L, " is not collected at this level", kUncollectedKey);
}
int baseline(lua_State* L) {      // read for the first time in a row
    return raise_unread(L, " has no rate yet: its first read at this level", kBaselineKey);
}

constexpr const char* kHandlerKeys[] = { "__index", "__pairs", "__len" };

// What a proxy reads: its data, or one of the two errors above.
enum ProxyState : lua_Integer { kReadable = 0, kUncollected = 1, kBaseline = 2 };

// For the registry entry at `entry_idx`, whose [1] is a fresh proxy: keep
// the proxy's metatable in [4] and its handlers for each ProxyState in
// [5 + state]; [8] = the current state (kReadable).
void add_handlers(lua_State* L, int entry_idx, const char* name) {
    entry_idx = lua_absindex(L, entry_idx);
    lua_rawgeti(L, entry_idx, 1);                         // proxy
    lua_getmetatable(L, -1);                              // proxy, mt
    lua_createtable(L, 0, 3);                             // proxy, mt, readable
    for (const char* k : kHandlerKeys) {
        lua_getfield(L, -2, k);
        lua_setfield(L, -2, k);
    }
    lua_rawseti(L, entry_idx, 5 + kReadable);             // proxy, mt
    // A plain array, not a braced list of std::pair: GCC 15's
    // -Wdangling-reference reads the loop variable as a reference into the
    // list's temporaries, and -Werror stops the build on it.
    struct Handler { ProxyState state; lua_CFunction fn; };
    constexpr Handler kHandlers[] = { { kUncollected, &uncollected },
                                      { kBaseline,    &baseline } };
    for (const Handler& h : kHandlers) {
        lua_createtable(L, 0, 3);                         // proxy, mt, handlers
        lua_pushstring(L, name);
        lua_pushcclosure(L, h.fn, 1);
        for (const char* k : kHandlerKeys) {
            lua_pushvalue(L, -1);
            lua_setfield(L, -3, k);
        }
        lua_pop(L, 1);
        lua_rawseti(L, entry_idx, 5 + static_cast<int>(h.state));
    }
    lua_rawseti(L, entry_idx, 4);                         // proxy
    lua_pop(L, 1);
    lua_pushinteger(L, kReadable);
    lua_rawseti(L, entry_idx, 8);
}

// Point the proxy of the entry at `entry_idx` at its data or at the
// handlers of `state`. Only a change touches the metatable.
void set_state(lua_State* L, int entry_idx, ProxyState state) {
    entry_idx = lua_absindex(L, entry_idx);
    lua_rawgeti(L, entry_idx, 8);
    const lua_Integer now = lua_tointeger(L, -1);
    lua_pop(L, 1);
    if (now == state) return;
    lua_rawgeti(L, entry_idx, 4);                         // mt
    lua_rawgeti(L, entry_idx, 5 + static_cast<int>(state));   // mt, handlers
    for (const char* k : kHandlerKeys) {
        lua_getfield(L, -1, k);
        lua_setfield(L, -3, k);
    }
    lua_pop(L, 2);
    lua_pushinteger(L, state);
    lua_rawseti(L, entry_idx, 8);
}

// The state of group / list `bit` given what the tick has and what it
// read for the first time.
ProxyState state_of(uint32_t have, uint32_t first_read, uint32_t bit) {
    if ((have & bit) != 0)       return kReadable;
    if ((first_read & bit) != 0) return kBaseline;
    return kUncollected;
}

// Remove every raw key from the table at `idx`. A proxy is empty by
// construction; a rule can still rawset() a field onto it, which would
// shadow the data from then on. Clearing on every bind bounds such a
// bypass to the rest of the tick, as when the tables were rebuilt.
void clear_raw_keys(lua_State* L, int idx) {
    idx = lua_absindex(L, idx);
    lua_pushnil(L);
    while (lua_next(L, idx) != 0) {
        lua_pop(L, 1);            // value
        lua_pushvalue(L, -1);     // key
        lua_pushnil(L);
        lua_rawset(L, idx);       // clearing an existing field is allowed mid-traversal
    }
}

// Leave the data table of sample group `group` on the stack, creating it
// and its read-only proxy on first use, and (re)point the global `group`
// at the proxy (a rule may have reassigned the global). The data table
// is updated in place on every tick: no table is allocated after the
// first bind (review M6). Unless kReadable, the proxy raises on reads.
void push_group_data(lua_State* L, const char* group, ProxyState state) {
    if (lua_getfield(L, LUA_REGISTRYINDEX, kSampleRegKey) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, kSampleRegKey);
    }                                                     // reg
    if (lua_getfield(L, -1, group) != LUA_TTABLE) {       // reg, nil
        lua_pop(L, 1);
        lua_createtable(L, 8, 0);                         // reg, entry
        lua_createtable(L, 0, 4);                         // reg, entry, data
        push_ro_proxy(L, -1, group);                      // reg, entry, data, proxy
        lua_rawseti(L, -3, 1);                            // reg, entry, data
        lua_rawseti(L, -2, 2);                            // reg, entry
        add_handlers(L, -1, group);
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, group);                       // reg, entry
    }
    set_state(L, -1, state);
    lua_rawgeti(L, -1, 1);                                // reg, entry, proxy
    clear_raw_keys(L, -1);
    set_global(L, group);                                 // reg, entry
    lua_rawgeti(L, -1, 2);                                // reg, entry, data
    lua_replace(L, -3);                                   // data, entry
    lua_pop(L, 1);                                        // data
}

// registry["budyk.detail"][path] = { [1] = proxy, [2] = data, [3] = items }
// for the collections (cpu.cores, disk.devices, ...); items[key] =
// { [1] = proxy, [2] = data } for every item seen and still present.
constexpr const char* kDetailRegKey = "budyk.detail";

// Leave on the stack `items, data` of collection `path`, the data emptied
// for this tick, creating them and the collection's read-only proxy on
// first use; the group data table at `group_idx` gets [key] = proxy.
// Unless kReadable, the proxy raises on reads.
void push_collection(lua_State* L, int group_idx, const char* path, const char* key,
                     ProxyState state) {
    group_idx = lua_absindex(L, group_idx);
    if (lua_getfield(L, LUA_REGISTRYINDEX, kDetailRegKey) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, kDetailRegKey);
    }                                                     // reg
    if (lua_getfield(L, -1, path) != LUA_TTABLE) {        // reg, nil
        lua_pop(L, 1);
        lua_createtable(L, 8, 0);                         // reg, entry
        lua_newtable(L);                                  // reg, entry, data
        push_ro_proxy(L, -1, path);                       // reg, entry, data, proxy
        lua_rawseti(L, -3, 1);                            // reg, entry, data
        lua_rawseti(L, -2, 2);                            // reg, entry
        lua_newtable(L);
        lua_rawseti(L, -2, 3);                            // entry[3] = items
        add_handlers(L, -1, path);
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, path);                        // reg, entry
    }
    set_state(L, -1, state);
    lua_rawgeti(L, -1, 1);                                // reg, entry, proxy
    clear_raw_keys(L, -1);
    lua_setfield(L, group_idx, key);                      // reg, entry
    lua_rawgeti(L, -1, 3);                                // reg, entry, items
    lua_rawgeti(L, -2, 2);                                // reg, entry, items, data
    clear_raw_keys(L, -1);
    lua_replace(L, -3);                                   // reg, data, items
    lua_replace(L, -3);                                   // items, data
}

// With the item's key on top of the stack: pop it, set data[key] to the
// item's read-only proxy and leave the item's data table on the stack,
// both created on the item's first appearance.
void push_item(lua_State* L, int items_idx, int data_idx, const char* path) {
    lua_pushvalue(L, -1);                                 // key, key
    if (lua_rawget(L, items_idx) != LUA_TTABLE) {         // key, nil
        lua_pop(L, 1);                                    // key
        lua_createtable(L, 2, 0);                         // key, entry
        lua_newtable(L);                                  // key, entry, idata
        if (lua_type(L, -3) == LUA_TNUMBER) {
            lua_pushfstring(L, "%s[%d]", path, static_cast<int>(lua_tointeger(L, -3)));
        } else {
            lua_pushfstring(L, "%s[\"%s\"]", path, lua_tostring(L, -3));
        }                                                 // key, entry, idata, name
        push_ro_proxy(L, -2, lua_tostring(L, -1));        // key, entry, idata, name, iproxy
        lua_remove(L, -2);                                // key, entry, idata, iproxy
        lua_rawseti(L, -3, 1);                            // key, entry, idata
        lua_rawseti(L, -2, 2);                            // key, entry
        lua_pushvalue(L, -2);
        lua_pushvalue(L, -2);
        lua_rawset(L, items_idx);                         // items[key] = entry
    }                                                     // key, entry
    lua_rawgeti(L, -1, 1);                                // key, entry, iproxy
    clear_raw_keys(L, -1);
    lua_pushvalue(L, -3);                                 // key, entry, iproxy, key
    lua_insert(L, -2);                                    // key, entry, key, iproxy
    lua_rawset(L, data_idx);                              // key, entry
    lua_rawgeti(L, -1, 2);                                // key, entry, idata
    lua_replace(L, -3);                                   // idata, entry
    lua_pop(L, 1);                                        // idata
}

// Forget the items that are no longer in the collection (a disk that
// went away, a veth that came and went), so the cache does not grow.
void drop_stale_items(lua_State* L, int items_idx, int data_idx) {
    lua_pushnil(L);
    while (lua_next(L, items_idx) != 0) {                 // key, entry
        lua_pop(L, 1);                                    // key
        lua_pushvalue(L, -1);
        if (lua_rawget(L, data_idx) == LUA_TNIL) {        // key, nil
            lua_pop(L, 1);
            lua_pushvalue(L, -1);
            lua_pushnil(L);
            lua_rawset(L, items_idx);                     // clearing during traversal is allowed
        } else {
            lua_pop(L, 1);
        }
    }
}

// The state of list `bit` in `d` (none: not collected).
ProxyState has(const budyk_detail_c* d, uint32_t bit) {
    return d != nullptr ? state_of(d->collected, d->baseline, bit) : kUncollected;
}

void bind_cores(lua_State* L, int cpu_idx, const budyk_detail_c* d) {
    push_collection(L, cpu_idx, "cpu.cores", "cores", has(d, budyk::kDetailCores));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->ncores; ++i) {
        const budyk_core_c& c = d->cores[i];
        lua_pushinteger(L, static_cast<lua_Integer>(i) + 1);
        push_item(L, items, data, "cpu.cores");
        set_integer(L, "id",            static_cast<lua_Integer>(c.id));
        set_number(L, "total_percent",  c.total_percent);
        set_number(L, "user_percent",   c.user_percent);
        set_number(L, "system_percent", c.system_percent);
        set_number(L, "iowait_percent", c.iowait_percent);
        set_number(L, "irq_percent",    c.irq_percent);
        set_number(L, "steal_percent",  c.steal_percent);
        set_number(L, "idle_percent",   c.idle_percent);
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_disks(lua_State* L, int disk_idx, const budyk_detail_c* d) {
    push_collection(L, disk_idx, "disk.devices", "devices", has(d, budyk::kDetailDisks));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->ndisks; ++i) {
        const budyk_disk_dev_c& x = d->disks[i];
        lua_pushstring(L, x.name);
        push_item(L, items, data, "disk.devices");
        set_integer(L, "read_bytes_per_sec",  static_cast<lua_Integer>(x.read_bytes_per_sec));
        set_integer(L, "write_bytes_per_sec", static_cast<lua_Integer>(x.write_bytes_per_sec));
        set_number (L, "reads_per_sec",       x.reads_per_sec);
        set_number (L, "writes_per_sec",      x.writes_per_sec);
        set_number (L, "busy_percent",        x.busy_percent);
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_interfaces(lua_State* L, int net_idx, const budyk_detail_c* d) {
    push_collection(L, net_idx, "net.interfaces", "interfaces", has(d, budyk::kDetailInterfaces));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->nifaces; ++i) {
        const budyk_iface_c& x = d->ifaces[i];
        lua_pushstring(L, x.name);
        push_item(L, items, data, "net.interfaces");
        set_integer(L, "rx_bytes_per_sec",   static_cast<lua_Integer>(x.rx_bytes_per_sec));
        set_integer(L, "tx_bytes_per_sec",   static_cast<lua_Integer>(x.tx_bytes_per_sec));
        set_number (L, "rx_packets_per_sec", x.rx_packets_per_sec);
        set_number (L, "tx_packets_per_sec", x.tx_packets_per_sec);
        set_number (L, "rx_errors_per_sec",  x.rx_errors_per_sec);
        set_number (L, "tx_errors_per_sec",  x.tx_errors_per_sec);
        set_number (L, "rx_drops_per_sec",   x.rx_drops_per_sec);
        set_boolean(L, "up",                 x.up != 0);
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_mounts(lua_State* L, int fs_idx, const budyk_detail_c* d) {
    push_collection(L, fs_idx, "fs.mounts", "mounts", has(d, budyk::kDetailMounts));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->nmounts; ++i) {
        const budyk_mount_c& x = d->mounts[i];
        lua_pushstring(L, x.mount);
        push_item(L, items, data, "fs.mounts");
        lua_pushstring(L, x.type);
        lua_setfield(L, -2, "type");
        lua_pushstring(L, x.device);
        lua_setfield(L, -2, "device");
        set_integer(L, "total_bytes",         static_cast<lua_Integer>(x.total_bytes));
        set_integer(L, "used_bytes",          static_cast<lua_Integer>(x.used_bytes));
        set_integer(L, "avail_bytes",         static_cast<lua_Integer>(x.avail_bytes));
        set_number (L, "used_percent",        x.used_percent);
        set_integer(L, "inodes_total",        static_cast<lua_Integer>(x.inodes_total));
        set_integer(L, "inodes_used",         static_cast<lua_Integer>(x.inodes_used));
        set_number (L, "inodes_used_percent", x.inodes_used_percent);
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_pools(lua_State* L, int zfs_idx, const budyk_detail_c* d) {
    push_collection(L, zfs_idx, "zfs.pools", "pools", has(d, budyk::kDetailPools));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->npools; ++i) {
        const budyk_pool_c& x = d->pools[i];
        lua_pushstring(L, x.name);
        push_item(L, items, data, "zfs.pools");
        lua_pushstring(L, x.state);
        lua_setfield(L, -2, "state");
        set_boolean(L, "online", std::strcmp(x.state, "ONLINE") == 0);
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_datasets(lua_State* L, int zfs_idx, const budyk_detail_c* d) {
    push_collection(L, zfs_idx, "zfs.datasets", "datasets", has(d, budyk::kDetailDatasets));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->ndatasets; ++i) {
        const budyk_dataset_c& x = d->datasets[i];
        lua_pushstring(L, x.name);
        push_item(L, items, data, "zfs.datasets");
        set_integer(L, "read_bytes_per_sec",  static_cast<lua_Integer>(x.read_bytes_per_sec));
        set_integer(L, "write_bytes_per_sec", static_cast<lua_Integer>(x.write_bytes_per_sec));
        set_number (L, "reads_per_sec",       x.reads_per_sec);
        set_number (L, "writes_per_sec",      x.writes_per_sec);
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

// A number or, for one the item does not have, nil. Set every tick: the
// item's table outlives it.
void set_integer_if(lua_State* L, const char* name, bool has_it, uint64_t v) {
    if (has_it) lua_pushinteger(L, static_cast<lua_Integer>(v)); else lua_pushnil(L);
    lua_setfield(L, -2, name);
}
void set_number_if(lua_State* L, const char* name, bool has_it, double v) {
    if (has_it) lua_pushnumber(L, v); else lua_pushnil(L);
    lua_setfield(L, -2, name);
}

void bind_zpools(lua_State* L, int zpool_idx, const budyk_detail_c* d) {
    push_collection(L, zpool_idx, "zpool.pools", "pools", has(d, budyk::kDetailZpools));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->nzpools; ++i) {
        const budyk_zpool_c& x = d->zpools[i];
        const bool space = (x.found & BUDYK_ZPOOL_SPACE) != 0, vdevs = (x.found & BUDYK_ZPOOL_VDEVS) != 0;
        lua_pushstring(L, x.name);
        push_item(L, items, data, "zpool.pools");
        lua_pushstring(L, x.state);
        lua_setfield(L, -2, "state");
        set_boolean(L, "online", std::strcmp(x.state, "ONLINE") == 0);
        set_integer_if(L, "size",                  space, x.size);
        set_integer_if(L, "allocated",             space, x.allocated);
        set_integer_if(L, "free",                  space, x.free);
        set_number_if (L, "used_percent",          space, budyk_zpool_used_percent(&x));
        set_number_if (L, "fragmentation_percent", (x.found & BUDYK_ZPOOL_FRAG) != 0, x.fragmentation_percent);
        set_integer_if(L, "disks",                 vdevs, x.disks);
        set_integer_if(L, "disks_unhealthy",       vdevs, x.disks_unhealthy);
        set_integer_if(L, "read_bytes_per_sec",    vdevs, x.read_bytes_per_sec);
        set_integer_if(L, "write_bytes_per_sec",   vdevs, x.write_bytes_per_sec);
        set_number_if (L, "reads_per_sec",         vdevs, x.reads_per_sec);
        set_number_if (L, "writes_per_sec",        vdevs, x.writes_per_sec);
        set_integer_if(L, "errors",                vdevs, x.errors);
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_vdevs(lua_State* L, int zpool_idx, const budyk_detail_c* d) {
    push_collection(L, zpool_idx, "zpool.vdevs", "vdevs", has(d, budyk::kDetailVdevs));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->nvdevs; ++i) {
        const budyk_vdev_c& x = d->vdevs[i];
        lua_pushstring(L, x.name);
        push_item(L, items, data, "zpool.vdevs");
        lua_pushstring(L, x.state);
        lua_setfield(L, -2, "state");
        set_boolean(L, "online", std::strcmp(x.state, "ONLINE") == 0);
        set_boolean(L, "leaf",   x.leaf != 0);
        set_integer(L, "depth",  static_cast<lua_Integer>(x.depth));
        set_integer(L, "size",   static_cast<lua_Integer>(x.size));
        set_integer_if(L, "allocated", x.depth == 0, x.allocated);
        set_integer(L, "read_bytes_per_sec",  static_cast<lua_Integer>(x.read_bytes_per_sec));
        set_integer(L, "write_bytes_per_sec", static_cast<lua_Integer>(x.write_bytes_per_sec));
        set_number (L, "reads_per_sec",       x.reads_per_sec);
        set_number (L, "writes_per_sec",      x.writes_per_sec);
        set_integer(L, "read_errors",         static_cast<lua_Integer>(x.read_errors));
        set_integer(L, "write_errors",        static_cast<lua_Integer>(x.write_errors));
        set_integer(L, "checksum_errors",     static_cast<lua_Integer>(x.checksum_errors));
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_spaces(lua_State* L, int zpool_idx, const budyk_detail_c* d) {
    push_collection(L, zpool_idx, "zpool.datasets", "datasets", has(d, budyk::kDetailSpaces));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->nspaces; ++i) {
        const budyk_dataset_space_c& x = d->spaces[i];
        lua_pushstring(L, x.name);
        push_item(L, items, data, "zpool.datasets");
        set_boolean(L, "volume", x.volume != 0);
        set_integer(L, "used",              static_cast<lua_Integer>(x.used));
        set_integer(L, "available",         static_cast<lua_Integer>(x.available));
        set_number (L, "used_percent",      budyk_dataset_used_percent(&x));
        set_integer(L, "referenced",        static_cast<lua_Integer>(x.referenced));
        set_integer(L, "used_by_snapshots", static_cast<lua_Integer>(x.used_by_snapshots));
        set_integer_if(L, "quota", x.quota != 0, x.quota);
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_gpus(lua_State* L, int gpu_idx, const budyk_detail_c* d) {
    push_collection(L, gpu_idx, "gpu.devices", "devices", has(d, budyk::kDetailGpus));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->ngpus; ++i) {
        const budyk_gpu_c& x = d->gpus[i];
        lua_pushinteger(L, static_cast<lua_Integer>(x.index));
        push_item(L, items, data, "gpu.devices");
        set_integer(L, "index", static_cast<lua_Integer>(x.index));
        lua_pushstring(L, x.name);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, x.uuid);
        lua_setfield(L, -2, "uuid");
        // A value the GPU does not report is nil. Set every tick: the
        // item's table outlives it.
        const struct { const char* name; uint32_t bit; double v; } values[] = {
            {"util_percent",      BUDYK_GPU_UTIL,        x.util_percent},
            {"memory_percent",    BUDYK_GPU_MEMORY,      budyk_gpu_memory_percent(&x)},
            {"celsius",           BUDYK_GPU_CELSIUS,     x.celsius},
            {"power_watts",       BUDYK_GPU_POWER,       x.power_watts},
            {"power_limit_watts", BUDYK_GPU_POWER_LIMIT, x.power_limit_watts},
            {"fan_percent",       BUDYK_GPU_FAN,         x.fan_percent},
        };
        for (const auto& v : values) {
            if ((x.found & v.bit) != 0) lua_pushnumber(L, v.v); else lua_pushnil(L);
            lua_setfield(L, -2, v.name);
        }
        const struct { const char* name; uint64_t v; } bytes[] = {
            {"memory_total", x.memory_total}, {"memory_used", x.memory_used},
        };
        for (const auto& v : bytes) {
            if ((x.found & BUDYK_GPU_MEMORY) != 0) lua_pushinteger(L, static_cast<lua_Integer>(v.v));
            else lua_pushnil(L);
            lua_setfield(L, -2, v.name);
        }
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_jails(lua_State* L, int jails_idx, const budyk_detail_c* d) {
    push_collection(L, jails_idx, "jails.list", "list", has(d, budyk::kDetailJails));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->njails; ++i) {
        const budyk_jail_c& x = d->jails[i];
        lua_pushstring(L, x.name);
        push_item(L, items, data, "jails.list");
        set_integer(L, "jid",         static_cast<lua_Integer>(x.jid));
        lua_pushstring(L, x.hostname);
        lua_setfield(L, -2, "hostname");
        lua_pushstring(L, x.path);
        lua_setfield(L, -2, "path");
        set_boolean(L, "vnet",        x.vnet != 0);
        set_integer(L, "processes",   static_cast<lua_Integer>(x.processes));
        set_number (L, "cpu_percent", x.cpu_percent);
        set_integer(L, "rss_bytes",   static_cast<lua_Integer>(x.rss_bytes));
        // Its RACCT, flat: `memoryuse` and `memoryuse_limit` (math.huge
        // with no limit, so `use > 0.9 * limit` reads false), each nil
        // without RACCT (racct false). Set every tick: the item's table
        // outlives it.
        set_boolean(L, "racct",       x.has_racct != 0);
        for (int r = 0; r < BUDYK_RACCT_COUNT; ++r) {
            if (x.has_racct == 0) {
                lua_pushnil(L);
            } else {
                lua_pushinteger(L, static_cast<lua_Integer>(x.racct[r]));
            }
            lua_setfield(L, -2, budyk_racct_name(r));
            if (x.has_racct == 0) {
                lua_pushnil(L);
            } else if (x.racct_limit[r] == BUDYK_RACCT_NO_LIMIT) {
                lua_pushnumber(L, HUGE_VAL);
            } else {
                lua_pushinteger(L, static_cast<lua_Integer>(x.racct_limit[r]));
            }
            lua_setfield(L, -2, budyk_racct_limit_name(r));
        }
        // A VNET jail's traffic, as an interface's rates; nil without
        // (net false).
        const bool net = x.has_net != 0;
        set_boolean(L, "net", net);
        const struct { const char* name; uint64_t v; } bytes[] = {
            {"rx_bytes_per_sec", x.rx_bytes_per_sec}, {"tx_bytes_per_sec", x.tx_bytes_per_sec},
        };
        for (const auto& r : bytes) {
            if (net) lua_pushinteger(L, static_cast<lua_Integer>(r.v)); else lua_pushnil(L);
            lua_setfield(L, -2, r.name);
        }
        const struct { const char* name; double v; } packets[] = {
            {"rx_packets_per_sec", x.rx_packets_per_sec}, {"tx_packets_per_sec", x.tx_packets_per_sec},
        };
        for (const auto& r : packets) {
            if (net) lua_pushnumber(L, r.v); else lua_pushnil(L);
            lua_setfield(L, -2, r.name);
        }
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

void bind_processes(lua_State* L, int proc_idx, const budyk_detail_c* d) {
    push_collection(L, proc_idx, "proc.top", "top", has(d, budyk::kDetailProcesses));
    const int items = lua_absindex(L, -2), data = lua_absindex(L, -1);
    for (uint32_t i = 0; d != nullptr && i < d->nprocs; ++i) {
        const budyk_process_c& p = d->procs[i];
        lua_pushinteger(L, static_cast<lua_Integer>(i) + 1);
        push_item(L, items, data, "proc.top");
        set_integer(L, "pid", p.pid);
        lua_pushstring(L, p.name);
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, &p.state, p.state != '\0' ? 1 : 0);
        lua_setfield(L, -2, "state");
        set_integer(L, "threads",   static_cast<lua_Integer>(p.threads));
        set_number (L, "cpu_percent", p.cpu_percent);
        set_integer(L, "rss_bytes", static_cast<lua_Integer>(p.rss_bytes));
        lua_pop(L, 1);
    }
    drop_stale_items(L, items, data);
    lua_pop(L, 2);
}

} // namespace

void budyk_lua_bind_sample(lua_State* L, const budyk::Sample& s, const budyk_detail_c* d) {
    // For collected().
    lua_pushinteger(L, static_cast<lua_Integer>(s.groups));
    lua_setfield(L, LUA_REGISTRYINDEX, "budyk.groups");
    lua_pushinteger(L, static_cast<lua_Integer>(d != nullptr ? d->collected : 0));
    lua_setfield(L, LUA_REGISTRYINDEX, "budyk.lists");

    // cpu
    push_group_data(L, "cpu", state_of(s.groups, s.baseline, budyk::kGroupCpu));
    set_number (L, "total_percent",  s.cpu.total_percent);
    set_integer(L, "count",          static_cast<lua_Integer>(s.cpu.count));
    set_number (L, "user_percent",   s.cpu.user_percent);
    set_number (L, "system_percent", s.cpu.system_percent);
    set_number (L, "iowait_percent", s.cpu.iowait_percent);
    set_number (L, "irq_percent",    s.cpu.irq_percent);
    set_number (L, "steal_percent",  s.cpu.steal_percent);
    set_number (L, "idle_percent",   s.cpu.idle_percent);
    bind_cores(L, -1, d);
    lua_pop(L, 1);

    // mem
    push_group_data(L, "mem", state_of(s.groups, s.baseline, budyk::kGroupMem));
    set_integer(L, "total",             static_cast<lua_Integer>(s.mem.total));
    set_integer(L, "available",         static_cast<lua_Integer>(s.mem.available));
    set_number (L, "available_percent", s.mem.available_percent);
    lua_pop(L, 1);

    // swap
    push_group_data(L, "swap", state_of(s.groups, s.baseline, budyk::kGroupSwap));
    set_integer(L, "total",        static_cast<lua_Integer>(s.swap.total));
    set_integer(L, "used",         static_cast<lua_Integer>(s.swap.used));
    set_number (L, "used_percent", s.swap.used_percent);
    lua_pop(L, 1);

    // load  (shadows the builtin base-library `load` function, which was
    // already nil'd out by the sandbox setup anyway).
    push_group_data(L, "load", state_of(s.groups, s.baseline, budyk::kGroupLoad));
    set_number(L, "avg_1m",  s.load.avg_1m);
    set_number(L, "avg_5m",  s.load.avg_5m);
    set_number(L, "avg_15m", s.load.avg_15m);
    lua_pop(L, 1);

    // disk — aggregate throughput across whole block devices.
    push_group_data(L, "disk", state_of(s.groups, s.baseline, budyk::kGroupDisk));
    set_integer(L, "read_bytes_per_sec",  static_cast<lua_Integer>(s.disk.read_bytes_per_sec));
    set_integer(L, "write_bytes_per_sec", static_cast<lua_Integer>(s.disk.write_bytes_per_sec));
    set_integer(L, "device_count",        static_cast<lua_Integer>(s.disk.device_count));
    bind_disks(L, -1, d);
    lua_pop(L, 1);

    // net — aggregate throughput across non-loopback interfaces.
    push_group_data(L, "net", state_of(s.groups, s.baseline, budyk::kGroupNet));
    set_integer(L, "rx_bytes_per_sec",   static_cast<lua_Integer>(s.net.rx_bytes_per_sec));
    set_integer(L, "tx_bytes_per_sec",   static_cast<lua_Integer>(s.net.tx_bytes_per_sec));
    set_integer(L, "interface_count",    static_cast<lua_Integer>(s.net.interface_count));
    bind_interfaces(L, -1, d);
    lua_pop(L, 1);

    // proc — processes by state, and threads.
    push_group_data(L, "proc", state_of(s.groups, s.baseline, budyk::kGroupProc));
    set_integer(L, "total",    static_cast<lua_Integer>(s.proc.total));
    set_integer(L, "running",  static_cast<lua_Integer>(s.proc.running));
    set_integer(L, "sleeping", static_cast<lua_Integer>(s.proc.sleeping));
    set_integer(L, "blocked",  static_cast<lua_Integer>(s.proc.blocked));
    set_integer(L, "stopped",  static_cast<lua_Integer>(s.proc.stopped));
    set_integer(L, "zombie",   static_cast<lua_Integer>(s.proc.zombie));
    set_integer(L, "threads",  static_cast<lua_Integer>(s.proc.threads));
    bind_processes(L, -1, d);
    lua_pop(L, 1);

    // entropy — kernel CSPRNG pool depth in bits (Linux only).
    push_group_data(L, "entropy", state_of(s.groups, s.baseline, budyk::kGroupEntropy));
    set_integer(L, "available_bits", static_cast<lua_Integer>(s.entropy.available_bits));
    set_boolean(L, "present",        s.entropy.present);
    lua_pop(L, 1);

    // self — daemon's own RSS / peak / CPU consumption.
    push_group_data(L, "self_", state_of(s.groups, s.baseline, budyk::kGroupSelf));
    set_integer(L, "rss_bytes",          static_cast<lua_Integer>(s.self_.rss_bytes));
    set_integer(L, "peak_rss_bytes",     static_cast<lua_Integer>(s.self_.peak_rss_bytes));
    set_number (L, "cpu_user_seconds",   s.self_.cpu_user_seconds);
    set_number (L, "cpu_system_seconds", s.self_.cpu_system_seconds);
    lua_pop(L, 1);

    // thermal — hottest sensor reading across thermal_zone* / cpu.<N>.
    push_group_data(L, "thermal", state_of(s.groups, s.baseline, budyk::kGroupThermal));
    set_number (L, "max_celsius",  s.thermal.max_celsius);
    set_integer(L, "sensor_count", static_cast<lua_Integer>(s.thermal.sensor_count));
    set_boolean(L, "present",      s.thermal.present);
    lua_pop(L, 1);

    // tcp / udp — sockets by state and per-second rates.
    push_group_data(L, "tcp", state_of(s.groups, s.baseline, budyk::kGroupTcp));
    set_integer(L, "established",           static_cast<lua_Integer>(s.tcp.established));
    set_integer(L, "time_wait",             static_cast<lua_Integer>(s.tcp.time_wait));
    set_number (L, "active_opens_per_sec",  s.tcp.active_opens_per_sec);
    set_number (L, "passive_opens_per_sec", s.tcp.passive_opens_per_sec);
    set_number (L, "retransmits_per_sec",   s.tcp.retransmits_per_sec);
    set_number (L, "in_segments_per_sec",   s.tcp.in_segments_per_sec);
    set_number (L, "out_segments_per_sec",  s.tcp.out_segments_per_sec);
    set_number (L, "in_errors_per_sec",     s.tcp.in_errors_per_sec);
    set_boolean(L, "present",               s.tcp.present);
    lua_pop(L, 1);

    push_group_data(L, "udp", state_of(s.groups, s.baseline, budyk::kGroupUdp));
    set_number (L, "in_datagrams_per_sec",  s.udp.in_datagrams_per_sec);
    set_number (L, "out_datagrams_per_sec", s.udp.out_datagrams_per_sec);
    set_number (L, "no_port_per_sec",       s.udp.no_port_per_sec);
    set_number (L, "in_errors_per_sec",     s.udp.in_errors_per_sec);
    set_boolean(L, "present",               s.udp.present);
    lua_pop(L, 1);

    push_group_data(L, "icmp", state_of(s.groups, s.baseline, budyk::kGroupIcmp));
    set_number (L, "in_msgs_per_sec",          s.icmp.in_msgs_per_sec);
    set_number (L, "out_msgs_per_sec",         s.icmp.out_msgs_per_sec);
    set_number (L, "in_errors_per_sec",        s.icmp.in_errors_per_sec);
    set_number (L, "in_dest_unreachs_per_sec", s.icmp.in_dest_unreachs_per_sec);
    set_boolean(L, "present",                  s.icmp.present);
    lua_pop(L, 1);

    // fs — local filesystems: how many, the fullest by space and inodes.
    push_group_data(L, "fs", state_of(s.groups, s.baseline, budyk::kGroupFs));
    set_integer(L, "count",                   static_cast<lua_Integer>(s.fs.count));
    set_number (L, "max_used_percent",        s.fs.max_used_percent);
    set_number (L, "max_inodes_used_percent", s.fs.max_inodes_used_percent);
    set_boolean(L, "present",                 s.fs.present);
    bind_mounts(L, -1, d);
    lua_pop(L, 1);

    // clock — the kernel's NTP discipline.
    push_group_data(L, "clock", state_of(s.groups, s.baseline, budyk::kGroupClock));
    set_number (L, "offset_ms",    s.clock.offset_ms);
    set_number (L, "max_error_ms", s.clock.max_error_ms);
    set_boolean(L, "synced",       s.clock.synced);
    set_boolean(L, "present",      s.clock.present);
    lua_pop(L, 1);

    // cgroup — the limits of the cgroup budyk runs in, and its use of them.
    push_group_data(L, "cgroup", state_of(s.groups, s.baseline, budyk::kGroupCgroup));
    set_integer(L, "memory_limit",             static_cast<lua_Integer>(s.cgroup.memory_limit));
    set_integer(L, "memory_used",              static_cast<lua_Integer>(s.cgroup.memory_used));
    set_integer(L, "memory_available",         static_cast<lua_Integer>(s.cgroup.memory_available));
    set_number (L, "memory_available_percent", s.cgroup.memory_available_percent);
    set_number (L, "cpu_limit",                s.cgroup.cpu_limit);
    set_number (L, "cpu_percent",              s.cgroup.cpu_percent);
    set_number (L, "cpu_throttled_percent",    s.cgroup.cpu_throttled_percent);
    set_integer(L, "oom_kills",                static_cast<lua_Integer>(s.cgroup.oom_kills));
    set_boolean(L, "memory_limited",           s.cgroup.memory_limited);
    set_boolean(L, "cpu_limited",              s.cgroup.cpu_limited);
    set_boolean(L, "present",                  s.cgroup.present);
    lua_pop(L, 1);

    // zfs — the ARC, the L2ARC and the pools' health.
    push_group_data(L, "zfs", state_of(s.groups, s.baseline, budyk::kGroupZfs));
    set_integer(L, "arc_size",           static_cast<lua_Integer>(s.zfs.arc_size));
    set_integer(L, "arc_target",         static_cast<lua_Integer>(s.zfs.arc_target));
    set_integer(L, "arc_min",            static_cast<lua_Integer>(s.zfs.arc_min));
    set_integer(L, "arc_max",            static_cast<lua_Integer>(s.zfs.arc_max));
    set_number (L, "arc_hits_per_sec",   s.zfs.arc_hits_per_sec);
    set_number (L, "arc_misses_per_sec", s.zfs.arc_misses_per_sec);
    set_number (L, "arc_hit_percent",    s.zfs.arc_hit_percent);
    set_integer(L, "l2_size",            static_cast<lua_Integer>(s.zfs.l2_size));
    set_number (L, "l2_hits_per_sec",    s.zfs.l2_hits_per_sec);
    set_number (L, "l2_misses_per_sec",  s.zfs.l2_misses_per_sec);
    set_integer(L, "pools",              static_cast<lua_Integer>(s.zfs.pools));
    set_integer(L, "pools_unhealthy",    static_cast<lua_Integer>(s.zfs.pools_unhealthy));
    set_integer(L, "datasets",           static_cast<lua_Integer>(s.zfs.datasets));
    set_integer(L, "read_bytes_per_sec", static_cast<lua_Integer>(s.zfs.read_bytes_per_sec));
    set_integer(L, "write_bytes_per_sec", static_cast<lua_Integer>(s.zfs.write_bytes_per_sec));
    set_number (L, "reads_per_sec",      s.zfs.reads_per_sec);
    set_number (L, "writes_per_sec",     s.zfs.writes_per_sec);
    set_integer(L, "arc_data_size", static_cast<lua_Integer>(s.zfs.arc_data_size));
    set_integer(L, "arc_metadata_size", static_cast<lua_Integer>(s.zfs.arc_metadata_size));
    set_number (L, "arc_compress_ratio", s.zfs.arc_compress_ratio);
    set_number (L, "arc_demand_hits_per_sec", s.zfs.arc_demand_hits_per_sec);
    set_number (L, "arc_demand_misses_per_sec", s.zfs.arc_demand_misses_per_sec);
    set_number (L, "arc_demand_hit_percent", s.zfs.arc_demand_hit_percent);
    set_number (L, "arc_throttles_per_sec", s.zfs.arc_throttles_per_sec);
    set_integer(L, "l2_device_size", static_cast<lua_Integer>(s.zfs.l2_device_size));
    set_integer(L, "l2_read_bytes_per_sec", static_cast<lua_Integer>(s.zfs.l2_read_bytes_per_sec));
    set_integer(L, "l2_write_bytes_per_sec", static_cast<lua_Integer>(s.zfs.l2_write_bytes_per_sec));
    set_integer(L, "l2_errors", static_cast<lua_Integer>(s.zfs.l2_errors));
    set_boolean(L, "present",            s.zfs.present);
    bind_pools(L, -1, d);
    bind_datasets(L, -1, d);
    lua_pop(L, 1);

    // jails — FreeBSD's jails and what their processes use.
    push_group_data(L, "jails", state_of(s.groups, s.baseline, budyk::kGroupJails));
    set_integer(L, "count",       static_cast<lua_Integer>(s.jails.count));
    set_integer(L, "vnet",        static_cast<lua_Integer>(s.jails.vnet));
    set_integer(L, "processes",   static_cast<lua_Integer>(s.jails.processes));
    set_number (L, "cpu_percent", s.jails.cpu_percent);
    set_integer(L, "rss_bytes",   static_cast<lua_Integer>(s.jails.rss_bytes));
    set_boolean(L, "present",     s.jails.present);
    bind_jails(L, -1, d);
    lua_pop(L, 1);

    // gpu — the NVIDIA GPUs, as nvidia-smi reads them (collection.gpu).
    push_group_data(L, "gpu", state_of(s.groups, s.baseline, budyk::kGroupGpu));
    set_integer(L, "count",              static_cast<lua_Integer>(s.gpu.count));
    set_number (L, "max_util_percent",   s.gpu.max_util_percent);
    set_number (L, "max_memory_percent", s.gpu.max_memory_percent);
    set_number (L, "max_celsius",        s.gpu.max_celsius);
    set_number (L, "power_watts",        s.gpu.power_watts);
    set_integer(L, "memory_total",       static_cast<lua_Integer>(s.gpu.memory_total));
    set_integer(L, "memory_used",        static_cast<lua_Integer>(s.gpu.memory_used));
    set_boolean(L, "present",            s.gpu.present);
    bind_gpus(L, -1, d);
    lua_pop(L, 1);

    // zpool — the ZFS pools' space and disks, as zpool(8) reads them
    // (collection.zpool).
    push_group_data(L, "zpool", state_of(s.groups, s.baseline, budyk::kGroupZpool));
    set_integer(L, "count",                     static_cast<lua_Integer>(s.zpool.count));
    set_integer(L, "disks",                     static_cast<lua_Integer>(s.zpool.disks));
    set_integer(L, "disks_unhealthy",           static_cast<lua_Integer>(s.zpool.disks_unhealthy));
    set_number (L, "max_used_percent",          s.zpool.max_used_percent);
    set_number (L, "max_fragmentation_percent", s.zpool.max_fragmentation_percent);
    set_integer(L, "size",                      static_cast<lua_Integer>(s.zpool.size));
    set_integer(L, "allocated",                 static_cast<lua_Integer>(s.zpool.allocated));
    set_integer(L, "free",                      static_cast<lua_Integer>(s.zpool.free));
    set_integer(L, "read_bytes_per_sec",        static_cast<lua_Integer>(s.zpool.read_bytes_per_sec));
    set_integer(L, "write_bytes_per_sec",       static_cast<lua_Integer>(s.zpool.write_bytes_per_sec));
    set_number (L, "reads_per_sec",             s.zpool.reads_per_sec);
    set_number (L, "writes_per_sec",            s.zpool.writes_per_sec);
    set_integer(L, "errors",                    static_cast<lua_Integer>(s.zpool.errors));
    set_integer_if(L, "dataset_count",            s.zpool.datasets_read, s.zpool.dataset_count);
    set_number_if (L, "max_dataset_used_percent", s.zpool.datasets_read, s.zpool.max_dataset_used_percent);
    set_integer_if(L, "used_by_snapshots",        s.zpool.datasets_read, s.zpool.used_by_snapshots);
    set_boolean(L, "present",                   s.zpool.present);
    bind_zpools(L, -1, d);
    bind_vdevs(L, -1, d);
    bind_spaces(L, -1, d);
    lua_pop(L, 1);

    lua_pushnumber(L, s.uptime_seconds);
    set_global(L, "uptime_seconds");
}

int budyk_lua_uncollected(lua_State* L, int idx) {
    idx = lua_absindex(L, idx);
    // A plain array for GCC 15's -Wdangling-reference, as in add_handlers().
    struct Marker { const void* key; int which; };
    const Marker markers[] = { { kUncollectedKey, 1 }, { kBaselineKey, 2 } };
    int which = 0;
    for (const Marker& m : markers) {
        lua_rawgetp(L, LUA_REGISTRYINDEX, m.key);
        if (lua_type(L, -1) == LUA_TSTRING && lua_rawequal(L, -1, idx) != 0) which = m.which;
        lua_pop(L, 1);
    }
    return which;
}

namespace {

// collected(name): whether the sample being evaluated has group `name`
// ("disk", "self" or "self_", ...) or list `name` ("disk.devices", ...).
// An unknown name raises, so a typo does not read as "not collected".
int l_collected(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    if (std::strcmp(name, "self_") == 0) name = "self";
    const uint32_t group = budyk::metric_group_bit(name);
    const uint32_t list  = budyk::metric_detail_bit(name);
    if (group == 0 && list == 0) {
        return luaL_error(L, "collected: unknown metric '%s'", name);
    }
    lua_getfield(L, LUA_REGISTRYINDEX, group != 0 ? "budyk.groups" : "budyk.lists");
    const lua_Integer have = lua_tointeger(L, -1);
    lua_pushboolean(L, (static_cast<uint64_t>(have) & (group != 0 ? group : list)) != 0);
    return 1;
}

struct BindArgs {
    const budyk::Sample*         s;
    const budyk_detail_c*        d;
    const budyk::FileWatchState* files;
};

// The protected half of budyk_lua_bind(): upvalue-free, its one argument
// the BindArgs.
int bind_all(lua_State* L) {
    const auto* a = static_cast<const BindArgs*>(lua_touserdata(L, 1));
    lua_settop(L, 0);
    budyk_lua_bind_sample(L, *a->s, a->d);
    // `files` is there whether the watcher runs or not: with
    // security.file_watch off it was nil, and a rules file shared with
    // hosts that watch files errored on every tick here.
    static const budyk::FileWatchState kNoFiles;
    budyk_lua_bind_files(L, a->files != nullptr ? *a->files : kNoFiles);
    budyk_lua_snapshot_bound(L);
    return 0;
}

} // namespace

int budyk_lua_bind(lua_State* L, const budyk::Sample& s, const budyk_detail_c* d,
                   const budyk::FileWatchState* files) {
    BindArgs a{&s, d, files};
    lua_pushcfunction(L, bind_all);
    lua_pushlightuserdata(L, &a);
    return lua_pcall(L, 1, 0, 0);
}

namespace {
// The globals the bind sets, and registry[kBoundRegKey], their values
// as set: a rule's assignment is found and undone against it.
const char* const kBound[] = {
    "cpu", "mem", "swap", "load", "disk", "net", "proc", "entropy", "self_",
    "thermal", "tcp", "udp", "icmp", "fs", "clock", "cgroup", "zfs", "jails", "gpu",
    "zpool", "files", "uptime_seconds",
};
constexpr const char* kBoundRegKey = "budyk.bound";
} // namespace

void budyk_lua_snapshot_bound(lua_State* L) {
    lua_createtable(L, 0, static_cast<int>(sizeof(kBound) / sizeof(kBound[0])));   // t
    lua_pushglobaltable(L);                                   // t G
    for (const char* name : kBound) {
        lua_pushstring(L, name);                              // t G name
        lua_rawget(L, -2);                                    // t G value
        lua_setfield(L, -3, name);                            // t G
    }
    lua_pop(L, 1);                                            // t
    lua_setfield(L, LUA_REGISTRYINDEX, kBoundRegKey);
}

int budyk_lua_restore_bound(lua_State* L) {
    lua_settop(L, 0);
    if (lua_getfield(L, LUA_REGISTRYINDEX, kBoundRegKey) != LUA_TTABLE) {   // 1: t
        lua_pushnil(L);
        return 1;
    }
    lua_pushglobaltable(L);                                   // 2: G
    const char* first = nullptr;
    for (const char* name : kBound) {
        lua_getfield(L, 1, name);                             // 3: as bound
        lua_pushstring(L, name);
        lua_rawget(L, 2);                                     // 4: as it is now
        if (!lua_rawequal(L, 3, 4)) {
            if (first == nullptr) first = name;
            lua_pushstring(L, name);
            lua_pushvalue(L, 3);
            lua_rawset(L, 2);                                 // G[name] = as bound
        }
        lua_settop(L, 2);
    }
    if (first != nullptr) lua_pushstring(L, first); else lua_pushnil(L);
    return 1;
}

void budyk_lua_register_collected(lua_State* L) {
    lua_register(L, "collected", l_collected);
}

void budyk_lua_bind_files(lua_State* L, const budyk::FileWatchState& s) {
    // `files` is a path-keyed table; each entry holds:
    //   modifies  — cumulative count of Modified / Created events
    //   deletes   — cumulative count of Deleted events
    //   tampered  — true iff the path fired any event in the most
    //               recent poll cycle (tick-scoped)
    //
    // Path coverage is every configured path (`watched`: zero counts
    // until its first event) and every path the watcher has seen an event
    // for. A path not watched is absent: rules that share a file across
    // hosts guard with `if files[p]`.
    //
    // No C++ object is made in here: the engine runs the bind in a
    // protected call, and an allocation that fails raises past this frame.
    lua_newtable(L);
    const int files = lua_gettop(L);
    for (const auto& p : s.watched) {
        push_file_entry(L, files, p);
        lua_pop(L, 1);
    }
    for (const auto& kv : s.modifies) {
        push_file_entry(L, files, kv.first);
        set_integer(L, "modifies", static_cast<lua_Integer>(kv.second));
        lua_pop(L, 1);
    }
    for (const auto& kv : s.deletes) {
        push_file_entry(L, files, kv.first);
        set_integer(L, "deletes", static_cast<lua_Integer>(kv.second));
        lua_pop(L, 1);
    }
    for (const auto& p : s.tampered_this_tick) {
        push_file_entry(L, files, p);
        set_boolean(L, "tampered", true);
        lua_pop(L, 1);
    }
    // Read-only, as the sample tables are: every entry, then `files`
    // itself. A rule could set files[p].tampered = false and hide the
    // event from the rule after it.
    lua_pushnil(L);
    while (lua_next(L, files) != 0) {                     // files, key, entry
        push_ro_proxy(L, -1, "files[...]");               // files, key, entry, proxy
        lua_pushvalue(L, -3);                             // files, key, entry, proxy, key
        lua_insert(L, -2);                                // files, key, entry, key, proxy
        lua_rawset(L, files);                             // files, key, entry
        lua_pop(L, 1);                                    // files, key
    }
    push_ro_proxy(L, files, "files");                     // files, proxy
    lua_getmetatable(L, -1);                              // files, proxy, mt
    const struct { const char* name; lua_CFunction fn; } noted[] = {
        { "__index", files_index }, { "__pairs", files_pairs }, { "__len", files_len },
    };
    for (const auto& h : noted) {
        lua_pushvalue(L, files);
        lua_pushcclosure(L, h.fn, 1);
        lua_setfield(L, -2, h.name);
    }
    lua_pop(L, 1);                                        // files, proxy
    lua_remove(L, files);                                 // proxy
    set_global(L, "files");
}
