local ok, err = pcall(function() cpu.total_percent = 1 end)
local t = setmetatable({}, { __index = function(_, k) return k end })
print(string.format("%q %s", err or "", t.x))
watch("pa$gotolllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllllÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿÿlllllllllllllllt", { when = function()
  local s = string.rep("ab", 200)
  local a, b = s:find("(a)(b)", 1)
  local g = s:gsub("%w+", string.upper)
  local parts = {}
  for w in ("x y z"):gmatch("%a") do table.insert(parts, w) end
  table.sort(parts, function(x, y) return x > y end)
  return #table.concat(parts, ",") > 3 and a == 1 and #g > 0
end })
watch("xp", { when = function()
  return select(2, xpcall(function() error("boom") end, function(m) return tostring(m) end)) ~= nil
end, action = function() collectgarbage("count"); uptime_seconds = 0 end })
watch("move", { when = function()
  local a = table.move({1, 2, 3}, 1, 3, 2, {})
  return #a == 4 and math.max(table.unpack(a)) == 3 and mem.available_percent < 5
end, for_ticks = 1 })
