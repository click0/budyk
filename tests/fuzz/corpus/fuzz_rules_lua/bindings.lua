watch("cores", { when = function()
  local n = 0
  for _, c in ipairs(cpu.cores) do if c.total_percent > 30 then n = n + 1 end end
  return n > 0
end, action = { alert, escalate }, message = "a core busy" })
watch("disk", { when = function()
  for _, d in ipairs(disk.devices) do if d.busy_percent > 50 then return true end end
  return false
end, severity = "critical" })
watch("fs", { when = function() return fs.mounts[1] and fs.mounts[1].used_percent > 90 end,
  action = function() alert("fs_full", "warning", "root at " .. fs.mounts[1].used_percent) end })
watch("top", { when = function() local p = proc.top[1]; return p ~= nil and p.name == "busy" end,
  action = "log" })
watch("files", { when = function() return files["/etc/passwd"].tampered end,
  action = { alert, function() pcall(freeze, "busy") end } })
watch("iface", { when = function() return net.interfaces[1].up end, for_ticks = 2, cooldown = 3 })
watch("pool", { when = function() return zfs.pools.tank ~= nil and not zfs.pools.tank.online end,
  action = "log" })
watch("dataset", { when = function()
  local h = zfs.datasets["tank/home dir"]
  return h ~= nil and h.write_bytes_per_sec > 1048575 and zfs.write_bytes_per_sec >= 0
end, action = "log" })
watch("jail_limit", { when = function()
  for name, j in pairs(jails.list) do
    if j.racct and j.memoryuse > 0.8 * j.memoryuse_limit and j.nthr_limit == math.huge then
      return true
    end
  end
  return jails.list.plain.memoryuse == nil
end, action = "log" })
watch("jail_net", { when = function()
  for name, j in pairs(jails.list) do
    if j.net and j.rx_bytes_per_sec + j.tx_bytes_per_sec > 4095 and j.rx_packets_per_sec < 1 then
      return true
    end
  end
  return jails.list.plain.rx_bytes_per_sec == nil
end, action = "log" })
watch("gpu", { when = function()
  for i, g in pairs(gpu.devices) do
    if (g.celsius or 0) > 80 and g.util_percent ~= nil then return true end
  end
  return gpu.devices[1].memory_percent == nil and gpu.max_celsius >= 0
end, action = "log" })
watch("zpool", { when = function()
  for name, p in pairs(zpool.pools) do
    if (p.used_percent or 0) > 90 and p.errors > 0 and not p.online then return true end
  end
  local v = zpool.vdevs["tank/sda"]
  return zpool.pools.gone.size == nil and v.leaf and v.allocated == nil and v.checksum_errors > 2
     and zpool.datasets["tank/home"].used_percent == 95 and zpool.dataset_count == nil
end, action = "log" })
