-- rules
watch("mem", { when = function() return mem.available_percent < 10 end, action = { alert, escalate } })
local n = 0
for i = 1, 10 do n = n + i end
watch("x" .. n, { when = function() return disk.devices["sda"] and disk.devices["sda"].busy_percent > 90 end })
