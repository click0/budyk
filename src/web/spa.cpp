// SPDX-License-Identifier: BSD-3-Clause
#include "web/spa.h"

#include <cstring>

namespace budyk {

// One-shot HTML/CSS/JS bundle. Edit in place and rebuild — no asset
// pipeline. Style is deliberately minimal so this stays a single file.
const char* const kSpaIndexHtml = R"BUDYK(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<link rel="icon" href="data:,">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>budyk</title>
<style>
:root {
  --bg:#0d1117; --fg:#c9d1d9; --muted:#6e7681; --accent:#58a6ff;
  --warn:#f0a04b; --crit:#ff5252; --bar:#21262d; --bar-fill:#2ea043;
}
* { box-sizing: border-box; }
body { margin:0; padding:1.2rem 1.5rem; font-family: ui-monospace, SFMono-Regular, "SF Mono", Menlo, Consolas, monospace;
       background: var(--bg); color: var(--fg); }
h1 { margin:0 0 1rem 0; font-size: 1.1rem; font-weight: 600; }
h1 .host { color: var(--muted); margin-left: .6rem; font-weight: 400; }
h1 button { float: right; background: var(--bar); color: var(--fg); border: 1px solid transparent;
            border-radius:.25rem; padding:.2rem .6rem; font: inherit; font-size:.8rem; font-weight: 400; cursor: pointer; }
h1 button:hover { border-color: var(--muted); }
.panel { display:flex; flex-direction:column; gap:.55rem; max-width: 64rem; }
.row   { display:grid; grid-template-columns: 7rem 1fr 14rem; gap:.7rem; align-items:center; }
.label { color: var(--muted); }
.value { font-variant-numeric: tabular-nums; text-align: right; color: var(--fg); }
.bar   { height: .9rem; background: var(--bar); border-radius: .25rem; overflow: hidden; }
.bar > i { display:block; height:100%; background: var(--bar-fill); transition: width .3s ease; }
.bar.warn > i { background: var(--warn); }
.bar.crit > i { background: var(--crit); }
.muted { color: var(--muted); }
.right { text-align: right; }
#login { max-width: 22rem; margin: 4rem auto; display: flex; flex-direction: column; gap:.5rem; }
#login input { background: var(--bar); color: var(--fg); border: 1px solid var(--muted); border-radius:.25rem; padding:.5rem .7rem; font: inherit; }
#login button { background: var(--accent); color: #0d1117; border: 0; border-radius:.25rem; padding:.5rem .7rem; font: inherit; cursor: pointer; }
.err { color: var(--crit); font-size: .85rem; }
.hidden { display: none !important; }
.row.off { opacity: .45; }
.alerts { max-width: 64rem; margin-top: 1.2rem; }
.alerts h2 { font-size: .95rem; font-weight: 600; margin: 0 0 .5rem 0; }
.alerts table { width:100%; border-collapse: collapse; font-size:.85rem; }
.alerts td { padding:.2rem .5rem; border-top: 1px solid var(--bar); vertical-align: top; }
.alerts td.when { color: var(--muted); white-space: nowrap; }
.alerts .critical { color: var(--crit); }
.alerts .warning  { color: var(--warn); }
.alerts .info     { color: var(--muted); }
.status { color: var(--muted); margin-top: 1rem; font-size: .85rem; }
.detail { max-width: 64rem; margin-top: 1.6rem; }
.detail h2 { font-size: .95rem; font-weight: 600; margin: 1rem 0 .5rem 0; }
.cores { display:grid; grid-template-columns: repeat(auto-fill, minmax(10rem, 1fr)); gap:.35rem 1.2rem; }
.cores .core { display:grid; grid-template-columns: 1.6rem 1fr 2.6rem; gap:.3rem; align-items:center; font-size:.8rem; }
.lim { display:grid; grid-template-columns: auto 4rem auto; gap:.3rem; align-items:center; }
.detail table { width:100%; border-collapse: collapse; font-size:.85rem; font-variant-numeric: tabular-nums; }
.detail th { color: var(--muted); font-weight: 400; text-align: right; padding:.2rem .5rem; }
.detail td { text-align: right; padding:.2rem .5rem; border-top: 1px solid var(--bar); }
.detail th:first-child, .detail td:first-child { text-align: left; }
.detail td .bar { width: 8rem; display:inline-block; vertical-align: middle; }
.down { color: var(--crit); }
/* A phone: the readings were squeezed into a column a word or two wide
   and the page was wider than the screen. Label and bar on one line,
   the value under them; the detail tables scroll sideways. */
@media (max-width: 40rem) {
  body { padding: .8rem .8rem; }
  .row { grid-template-columns: 6.5rem 1fr; gap: .3rem .6rem; }
  .row .value { grid-column: 1 / -1; text-align: left; font-size: .85rem; }
  .cores { grid-template-columns: 1fr; }
  .detail, .alerts { overflow-x: auto; }
  h1 { font-size: 1rem; }
}
.hist { max-width: 64rem; margin-top: 1.6rem; }
.hist h2 { font-size: .95rem; font-weight: 600; margin: 0 0 .6rem 0; }
.hist .ctl { display:flex; flex-wrap:wrap; gap:.35rem; align-items:center; margin-bottom:.6rem; }
.hist .ctl .sep { flex: 1; }
.hist button { background: var(--bar); color: var(--fg); border: 1px solid transparent;
               border-radius:.25rem; padding:.3rem .6rem; font: inherit; font-size:.82rem; cursor: pointer; }
.hist button:hover { border-color: var(--muted); }
.hist button.on { background: var(--accent); color: #0d1117; }
.hist .chartwrap { background: var(--bar); border-radius: .35rem; padding:.4rem; }
.hist svg { width:100%; height:auto; display:block; }
.hist .axis { fill: var(--muted); font-size: 13px; }
.hist .line { fill: none; stroke: var(--accent); stroke-width: 2; stroke-linejoin: round; }
.hist .area { fill: var(--accent); opacity: .08; }
.hist select { background: var(--bar); color: var(--fg); border: 1px solid transparent;
  border-radius: .3rem; padding: .25rem .4rem; font: inherit; font-size: .85rem; max-width: 18rem; }
.hist svg.pick { cursor: crosshair; }
.hist .at { margin-top: .8rem; }
.hist .at table { width:100%; border-collapse: collapse; font-size:.85rem; font-variant-numeric: tabular-nums; }
.hist .at th { color: var(--muted); font-weight: 400; text-align: right; padding:.2rem .5rem; }
.hist .at td { text-align: right; padding:.2rem .5rem; border-top: 1px solid var(--bar); }
.hist .at th:first-child, .hist .at td:first-child { text-align: left; }
.sugg { max-width: 64rem; margin-top: 1.6rem; }
.sugg h2 { font-size: .95rem; font-weight: 600; margin: 0 0 .6rem 0; }
.sugg .ctl { display:flex; flex-wrap:wrap; gap:.35rem; align-items:center; margin:.4rem 0; }
.sugg button, .sugg select { background: var(--bar); color: var(--fg); border: 1px solid transparent;
  border-radius:.25rem; padding:.3rem .6rem; font: inherit; font-size:.82rem; cursor: pointer; }
.sugg button:hover { border-color: var(--muted); }
.sugg button:disabled { opacity: .5; cursor: default; }
.sugg button.on { background: var(--accent); color: #0d1117; }
.sugg .card { border-left: 3px solid var(--bar); padding: .3rem .6rem; margin: .6rem 0; }
.sugg .card.accepted { border-left-color: var(--bar-fill); }
.sugg .card.rejected { opacity: .45; }
.sugg .about { color: var(--accent); font-size: .85rem; margin-bottom: .25rem; }
.sugg textarea, .sugg pre { width: 100%; background: var(--bar); color: var(--fg); border: 1px solid transparent;
  border-radius: .25rem; padding: .4rem .5rem; font: inherit; font-size: .8rem; margin: 0; white-space: pre-wrap; }
.sugg pre { color: var(--muted); background: none; padding: 0; }
.sugg textarea:focus { border-color: var(--muted); outline: none; }
</style>
</head>
<body>

<div id="login" class="hidden">
  <h1>budyk &mdash; sign in</h1>
  <input id="pw" type="password" placeholder="password" autofocus>
  <button id="signIn" onclick="doLogin()">Sign in</button>
  <div id="loginErr" class="err"></div>
</div>

<div id="dash" class="hidden">
  <h1>budyk <span class="host" id="host"></span><button id="signOut" class="hidden" onclick="doLogout()">sign out</button></h1>
  <div class="panel">
    <div class="row"><span class="label">Level</span>    <span class="muted" id="level">--</span>       <span class="value">&nbsp;</span></div>
    <div class="row" data-group="cpu"><span class="label">CPU</span>      <div class="bar"><i id="cpuBar"></i></div>     <span class="value" id="cpu">--</span></div>
    <div class="row" data-group="cpu"><span class="label">CPU time</span> <span class="muted" id="cpuParts">--</span>    <span class="value">&nbsp;</span></div>
    <div class="row" data-group="mem"><span class="label">Memory</span>   <div class="bar"><i id="memBar"></i></div>     <span class="value" id="mem">--</span></div>
    <div class="row" data-group="swap"><span class="label">Swap</span>     <div class="bar"><i id="swapBar"></i></div>    <span class="value" id="swap">--</span></div>
    <div class="row hidden" id="cgroupRow"><span class="label">cgroup</span><div class="bar"><i id="cgroupBar"></i></div> <span class="value" id="cgroup">--</span></div>
    <div class="row" data-group="load"><span class="label">Load 1m</span>  <div class="bar"><i id="loadBar"></i></div>    <span class="value" id="load">--</span></div>
    <div class="row" data-group="disk"><span class="label">Disk</span>     <span class="muted" id="disk">--</span>        <span class="value">&nbsp;</span></div>
    <div class="row" data-group="net"><span class="label">Network</span>  <span class="muted" id="net">--</span>         <span class="value">&nbsp;</span></div>
    <div class="row" data-group="proc"><span class="label">Processes</span><span class="muted" id="proc">--</span>        <span class="value">&nbsp;</span></div>
    <div class="row" id="tcpRow" data-group="tcp"><span class="label">TCP</span><span class="muted" id="tcp">--</span> <span class="value">&nbsp;</span></div>
    <div class="row" id="udpRow" data-group="udp"><span class="label">UDP</span><span class="muted" id="udp">--</span> <span class="value">&nbsp;</span></div>
    <div class="row" id="icmpRow" data-group="icmp"><span class="label">ICMP</span><span class="muted" id="icmp">--</span> <span class="value">&nbsp;</span></div>
    <div class="row" id="fsRow" data-group="fs"><span class="label">Filesystems</span><div class="bar"><i id="fsBar"></i></div> <span class="value" id="fs">--</span></div>
    <div class="row" id="clockRow" data-group="clock"><span class="label">Clock</span><span class="muted" id="clock">--</span> <span class="value">&nbsp;</span></div>
    <div class="row hidden" id="zfsRow"><span class="label">ZFS</span><span class="muted" id="zfs">--</span> <span class="value">&nbsp;</span></div>
    <div class="row hidden" id="zpoolRow"><span class="label">ZFS pools</span><span class="muted" id="zpool">--</span> <span class="value">&nbsp;</span></div>
    <div class="row hidden" id="jailsRow"><span class="label">Jails</span><span class="muted" id="jails">--</span> <span class="value">&nbsp;</span></div>
    <div class="row hidden" id="gpuRow"><span class="label">GPU</span><span class="muted" id="gpu">--</span> <span class="value">&nbsp;</span></div>
    <div class="row" id="entropyRow" data-group="entropy"><span class="label">Entropy</span><span class="muted" id="entropy">--</span> <span class="value">&nbsp;</span></div>
    <div class="row" id="thermalRow" data-group="thermal"><span class="label">Thermal</span><span class="muted" id="thermal">--</span> <span class="value">&nbsp;</span></div>
    <div class="row" id="fileWatchRow"><span class="label">Files</span><span class="muted" id="fileWatch">--</span> <span class="value">&nbsp;</span></div>
    <div class="row" data-group="self"><span class="label">budyk RSS</span><span class="muted" id="self">--</span>        <span class="value">&nbsp;</span></div>
    <div class="row" data-group="uptime"><span class="label">Uptime</span>   <span class="muted" id="uptime">--</span>      <span class="value">&nbsp;</span></div>
  </div>
  <div class="status" id="status">connecting&hellip;</div>

  <div class="alerts hidden" id="alertsBox">
    <h2>Alerts</h2>
    <table><tbody id="alerts"></tbody></table>
  </div>

  <div class="detail hidden" id="detail">
    <h2>Cores</h2>
    <div class="cores" id="cores"></div>
    <h2>Disks</h2>
    <table><thead><tr><th>device</th><th>read</th><th>write</th><th>ops/s</th><th>busy</th></tr></thead>
      <tbody id="disks"></tbody></table>
    <h2>Interfaces</h2>
    <table><thead><tr><th>interface</th><th>rx</th><th>tx</th><th>packets/s</th><th>errors/s</th><th>drops/s</th></tr></thead>
      <tbody id="ifaces"></tbody></table>
    <h2>Filesystems</h2>
    <table><thead><tr><th>mount</th><th>type</th><th>used</th><th>size</th><th></th><th>inodes</th></tr></thead>
      <tbody id="mounts"></tbody></table>
    <h2>Processes</h2>
    <table><thead><tr><th>process</th><th>pid</th><th>state</th><th>CPU</th><th>RSS</th><th>threads</th></tr></thead>
      <tbody id="procs"></tbody></table>
    <div class="hidden" id="poolsBox">
      <h2>ZFS pools</h2>
      <table><thead><tr><th>pool</th><th>state</th></tr></thead>
        <tbody id="pools"></tbody></table>
    </div>
    <div class="hidden" id="datasetsBox">
      <h2>ZFS datasets</h2>
      <table><thead><tr><th>dataset</th><th>read</th><th>write</th><th>ops/s</th></tr></thead>
        <tbody id="datasets"></tbody></table>
    </div>
    <div class="hidden" id="zpoolsBox">
      <h2>ZFS pools' space</h2>
      <table><thead><tr><th>pool</th><th>state</th><th>used</th><th>size</th><th></th><th>frag</th><th>read</th><th>write</th><th>errors</th></tr></thead>
        <tbody id="zpools"></tbody></table>
    </div>
    <div class="hidden" id="vdevsBox">
      <h2>ZFS vdevs</h2>
      <table><thead><tr><th>vdev</th><th>state</th><th>size</th><th>read</th><th>write</th><th>ops/s</th><th>errors: read</th><th>write</th><th>checksum</th></tr></thead>
        <tbody id="vdevs"></tbody></table>
    </div>
    <div class="hidden" id="spacesBox">
      <h2>ZFS datasets' space</h2>
      <table><thead><tr><th>dataset</th><th>used</th><th></th><th>available</th><th>referenced</th><th>snapshots</th><th>quota</th></tr></thead>
        <tbody id="spaces"></tbody></table>
    </div>
    <div class="hidden" id="jailsBox">
      <h2>Jails</h2>
      <table><thead><tr><th>jail</th><th>jid</th><th>hostname</th><th>CPU</th><th>RSS</th><th>procs</th><th>net in</th><th>net out</th><th>nearest limit</th><th>path</th></tr></thead>
        <tbody id="jailList"></tbody></table>
    </div>
    <div class="hidden" id="gpusBox">
      <h2>GPUs</h2>
      <table><thead><tr><th>GPU</th><th>name</th><th>busy</th><th>memory</th><th>of</th><th>temp</th><th>power</th><th>limit</th><th>fan</th></tr></thead>
        <tbody id="gpus"></tbody></table>
    </div>
  </div>

  <div class="hist">
    <h2>History</h2>
    <div class="ctl">
      <select id="entSel" aria-label="what the chart shows: the totals or one device"></select>
    </div>
    <div class="ctl" id="metricCtl"></div>
    <div class="ctl">
      <span id="rangeCtl"></span>
      <span class="sep"></span>
      <span class="muted" id="histInfo" style="font-size:.8rem"></span>
    </div>
    <div class="chartwrap">
      <svg id="histSvg" class="pick" viewBox="0 0 1000 220" preserveAspectRatio="none"
           role="img" aria-label="metric history chart; click a point for the top processes then"></svg>
    </div>
    <div class="at hidden" id="atWrap">
      <h2 id="atTitle"></h2>
      <table><thead><tr><th>process</th><th>pid</th><th>state</th><th>CPU</th><th>RSS</th><th>threads</th></tr></thead>
        <tbody id="atProcs"></tbody></table>
    </div>
  </div>

  <div class="sugg">
    <h2>Rule suggestions</h2>
    <div class="ctl">
      <span class="muted">from the history of the last</span>
      <select id="suggWin" aria-label="the history the suggestions are made from">
        <option>1h</option><option>1d</option><option selected>7d</option><option>30d</option><option>90d</option>
      </select>
      <button id="suggBtn">Suggest rules</button>
      <span class="muted" id="suggInfo" style="font-size:.8rem"></span>
    </div>
    <div id="suggList"></div>
    <div class="hidden" id="suggOut">
      <h2>Accepted rules</h2>
      <div class="muted" style="font-size:.8rem">Nothing is written here: add them to the rules file, then reload budyk (SIGHUP).</div>
      <textarea id="suggText" rows="12" readonly spellcheck="false" aria-label="the accepted rules"></textarea>
      <div class="ctl">
        <button id="suggCopy">Copy</button>
        <button id="suggSave">Download suggested-rules.lua</button>
        <span class="muted" id="suggCopied" style="font-size:.8rem"></span>
      </div>
    </div>
  </div>
</div>

<script>
"use strict";

const $ = (id) => document.getElementById(id);

// Unicode sparkline — eight glyph height steps. Values are scaled
// to the per-window max (min 1) so a flat-zero window stays a thin
// baseline and a single spike pegs to the top. Plenty good for the
// 0/1-mostly file_watch signal.
const SPARK_TICKS = "▁▂▃▄▅▆▇█";
function spark(arr) {
  if (!arr.length) return "";
  const m = Math.max(1, ...arr);
  return arr.map(v => SPARK_TICKS[Math.min(7, Math.floor(v / m * 7))]).join("");
}

// Rolling window of recent file-watch event counts. 30 ticks at the
// default L1 cadence (5 min) is ~2.5 h of history — visible at a
// glance and small enough to never feel laggy.
const FW_HIST_MAX = 30;
let fileWatchHist = [];
// Level table from /api/levels: id -> { name, interval_ms }. Samples carry
// only the id; custom levels are defined in the daemon's config.
let levels = {};
// Fetched at start and again on every (re)connect: a daemon restarted
// with other custom levels gives the same ids other names, and the
// table from before the restart named a level by them.
async function fetchLevels() {
  try {
    const lr = await fetch("api/levels", { credentials: "same-origin" });
    if (!lr.ok) return;
    const fresh = {};
    for (const lv of await lr.json()) fresh[lv.id] = lv;
    levels = fresh;
  } catch (_) {}
}

function fmtLevel(id) {
  const lv = levels[id];
  if (!lv) return id == null ? "--" : "level " + id;
  const s = lv.interval_ms / 1000;
  const every = s >= 60 ? (s / 60) + " min" : s + " s";
  return `${lv.name} (every ${every})`;
}

function fmtBytes(b) {
  if (b == null) return "--";
  const u = ["B","KiB","MiB","GiB","TiB"];
  let i = 0;
  while (b >= 1024 && i < u.length - 1) { b /= 1024; ++i; }
  return (i === 0 ? b.toFixed(0) : b.toFixed(1)) + " " + u[i];
}

function fmtUptime(s) {
  s = Math.max(0, Math.floor(s));
  const d = Math.floor(s / 86400); s -= d * 86400;
  const h = Math.floor(s / 3600);  s -= h * 3600;
  const m = Math.floor(s / 60);    s -= m * 60;
  if (d) return `${d}d ${h}h ${m}m`;
  if (h) return `${h}h ${m}m ${s}s`;
  return `${m}m ${s}s`;
}

function setBar(id, pct, warnAt = 70, critAt = 90) {
  const el = $(id);
  if (!el) return;
  pct = Math.max(0, Math.min(100, pct));
  el.style.width = pct.toFixed(1) + "%";
  el.parentElement.classList.toggle("warn", pct >= warnAt && pct < critAt);
  el.parentElement.classList.toggle("crit", pct >= critAt);
}

// The server's clock against the browser's (ms), from the newest sample:
// the history window is the server's last hours, not the browser's.
let serverSkewMs = 0;
let knownCores = 1;

function render(s) {
  if (!s) return;
  const tsMs = Number(s.ts) / 1e6;
  if (Number.isFinite(tsMs) && tsMs > 0) serverSkewMs = tsMs - Date.now();
  $("level").textContent = fmtLevel(s.level);
  $("cpu").textContent = (s.cpu.total_percent ?? 0).toFixed(1) + "% / " + (s.cpu.count ?? 0) + " cores";
  setBar("cpuBar", s.cpu.total_percent ?? 0);

  const memUsedPct = 100 - (s.mem.available_percent ?? 0);
  $("mem").textContent = `${fmtBytes(s.mem.available)} free / ${fmtBytes(s.mem.total)}`;
  setBar("memBar", memUsedPct);

  $("swap").textContent = (s.swap.used_percent ?? 0).toFixed(1) + "%";
  setBar("swapBar", s.swap.used_percent ?? 0, 50, 80);

  // The cores of the last sample that has cpu: one without it (a rate's
  // first read) says 0, and the load bar was drawn against one core.
  if (collected(s, "cpu") && s.cpu.count > 0) knownCores = s.cpu.count;
  const loadPct = ((s.load.avg_1m ?? 0) / (knownCores * 1.5)) * 100;
  $("load").textContent = `${(s.load.avg_1m ?? 0).toFixed(2)} / ${(s.load.avg_5m ?? 0).toFixed(2)} / ${(s.load.avg_15m ?? 0).toFixed(2)}`;
  setBar("loadBar", loadPct);

  $("disk").textContent =
    `r ${fmtBytes(s.disk.read_bytes_per_sec)}/s   w ${fmtBytes(s.disk.write_bytes_per_sec)}/s   (${s.disk.device_count ?? 0} devs)`;
  $("net").textContent =
    `rx ${fmtBytes(s.net.rx_bytes_per_sec)}/s   tx ${fmtBytes(s.net.tx_bytes_per_sec)}/s   (${s.net.interface_count ?? 0} ifaces)`;
  $("proc").textContent =
    `${s.proc?.running ?? 0} running / ${s.proc?.total ?? 0} total` +
    `   ${s.proc?.blocked ?? 0} blocked, ${s.proc?.zombie ?? 0} zombie, ${s.proc?.threads ?? 0} threads`;

  const pc = v => (v ?? 0).toFixed(1) + "%";
  $("cpuParts").textContent =
    `user ${pc(s.cpu.user_percent)}   sys ${pc(s.cpu.system_percent)}   ` +
    `iowait ${pc(s.cpu.iowait_percent)}   irq ${pc(s.cpu.irq_percent)}   ` +
    `steal ${pc(s.cpu.steal_percent)}`;

  // The rows below are hidden when the kernel had nothing to report.
  const show = (id, on) => $(id).classList.toggle("hidden", !on);
  const rate = v => (v ?? 0).toFixed(1) + "/s";
  show("tcpRow", s.tcp?.present);
  if (s.tcp?.present) {
    $("tcp").textContent =
      `${s.tcp.established} established, ${s.tcp.time_wait} time-wait   ` +
      `opens ${rate(s.tcp.active_opens_per_sec)} out / ${rate(s.tcp.passive_opens_per_sec)} in   ` +
      `retransmits ${rate(s.tcp.retransmits_per_sec)}`;
  }
  show("udpRow", s.udp?.present);
  if (s.udp?.present) {
    $("udp").textContent =
      `in ${rate(s.udp.in_datagrams_per_sec)}   out ${rate(s.udp.out_datagrams_per_sec)}   ` +
      `no port ${rate(s.udp.no_port_per_sec)}   errors ${rate(s.udp.in_errors_per_sec)}`;
  }
  show("icmpRow", s.icmp?.present);
  if (s.icmp?.present) {
    $("icmp").textContent =
      `in ${rate(s.icmp.in_msgs_per_sec)}   out ${rate(s.icmp.out_msgs_per_sec)}   ` +
      `errors ${rate(s.icmp.in_errors_per_sec)}   unreachable ${rate(s.icmp.in_dest_unreachs_per_sec)}`;
  }
  show("fsRow", s.fs?.present);
  if (s.fs?.present) {
    // The fullest of the local filesystems, by space and by inodes.
    $("fs").textContent = `${pc(s.fs.max_used_percent)} · inodes ${pc(s.fs.max_inodes_used_percent)}`;
    $("fs").title = `the fullest of ${s.fs.count} local filesystem(s)`;
    setBar("fsBar", s.fs.max_used_percent ?? 0, 80, 90);
  }
  // The cgroup budyk runs in, shown where it has a limit (a container's;
  // without one it reads as the host does), and only when collected: not
  // "not collected" on FreeBSD or a host without limits.
  const cg = s.cgroup;
  const cgOn = collected(s, "cgroup") && cg?.present && (cg.memory_limited || cg.cpu_limited);
  show("cgroupRow", cgOn);
  if (cgOn) {
    const used = 100 - (cg.memory_available_percent ?? 0);
    $("cgroup").textContent = `${fmtBytes(cg.memory_available)} free / ${fmtBytes(cg.memory_limit)}`;
    $("cgroup").title =
      `memory ${pc(used)} used of ${fmtBytes(cg.memory_limit)}   ` +
      `CPU ${pc(cg.cpu_percent)} of ${(cg.cpu_limit ?? 0).toFixed(2)}   ` +
      `throttled ${pc(cg.cpu_throttled_percent)}   OOM kills ${cg.oom_kills ?? 0}`;
    setBar("cgroupBar", used, 80, 90);
  }
  // ZFS, where it is loaded: the ARC, the L2ARC where there is one, and
  // the pools, red while one is not ONLINE.
  const z = s.zfs;
  const zOn = collected(s, "zfs") && z?.present;
  show("zfsRow", zOn);
  if (zOn) {
    const bad = z.pools_unhealthy ?? 0;
    $("zfs").textContent =
      `ARC ${fmtBytes(z.arc_size ?? 0)} of ${fmtBytes(z.arc_target ?? 0)} · hit ${pc(z.arc_hit_percent)} · ` +
      `${z.pools ?? 0} pool(s)` + (bad > 0 ? `, ${bad} not ONLINE` : "");
    $("zfs").classList.toggle("down", bad > 0);
    $("zfs").title =
      `ARC ${fmtBytes(z.arc_min ?? 0)} to ${fmtBytes(z.arc_max ?? 0)}   ` +
      `${(z.arc_hits_per_sec ?? 0).toFixed(0)} hits/s, ${(z.arc_misses_per_sec ?? 0).toFixed(0)} misses/s   ` +
      `without prefetches: hit ${pc(z.arc_demand_hit_percent)}   ` +
      `data ${fmtBytes(z.arc_data_size ?? 0)}, metadata ${fmtBytes(z.arc_metadata_size ?? 0)}, ` +
      `compressed ${(z.arc_compress_ratio ?? 1).toFixed(2)}x` +
      ((z.arc_throttles_per_sec ?? 0) > 0
        ? `   writes held back ${z.arc_throttles_per_sec.toFixed(1)}/s` : "") +
      ((z.l2_size ?? 0) > 0
        ? `   L2ARC ${fmtBytes(z.l2_size)}: ${(z.l2_hits_per_sec ?? 0).toFixed(0)} hits/s, ` +
          `${(z.l2_misses_per_sec ?? 0).toFixed(0)} misses/s, ` +
          `${fmtBytes(z.l2_read_bytes_per_sec ?? 0)}/s read, ${fmtBytes(z.l2_write_bytes_per_sec ?? 0)}/s written` +
          ((z.l2_errors ?? 0) > 0 ? `, ${z.l2_errors} errors` : "")
        : "") +
      ((z.datasets ?? 0) > 0
        ? `   ${z.datasets} dataset(s): read ${fmtBytes(z.read_bytes_per_sec ?? 0)}/s, ` +
          `write ${fmtBytes(z.write_bytes_per_sec ?? 0)}/s`
        : "");
  }
  // The pools' space and disks, where zpool(8) reads them (collection.zpool).
  const zp = s.zpool;
  const zpOn = collected(s, "zpool") && zp?.present;
  show("zpoolRow", zpOn);
  if (zpOn) {
    $("zpool").textContent =
      `${zp.count ?? 0} pool(s) · fullest ${pc(zp.max_used_percent)} · ` +
      `${fmtBytes(zp.free ?? 0)} free of ${fmtBytes(zp.size ?? 0)}` +
      ((zp.disks ?? 0) > 0 ?
        ` · ${zp.disks} disk(s)` + ((zp.disks_unhealthy ?? 0) > 0 ? ` (${zp.disks_unhealthy} not ONLINE)` : "") +
        ` read ${fmtBytes(zp.read_bytes_per_sec ?? 0)}/s, write ${fmtBytes(zp.write_bytes_per_sec ?? 0)}/s · ` +
        `${zp.errors ?? 0} error(s)` : "") +
      (zp.dataset_count != null ?
        ` · ${zp.dataset_count} dataset(s), ${fmtBytes(zp.used_by_snapshots ?? 0)} in snapshots` : "");
  }
  // FreeBSD's jails, where there are any: their count and what the
  // processes in them use (CPU of the host's CPUs).
  const j = s.jails;
  const jOn = collected(s, "jails") && j?.present && (j.count ?? 0) > 0;
  show("jailsRow", jOn);
  if (jOn) {
    $("jails").textContent =
      `${j.count} jail(s)` + ((j.vnet ?? 0) > 0 ? ` (${j.vnet} VNET)` : "") +
      ` · ${j.processes ?? 0} procs · CPU ${pc(j.cpu_percent)} · RSS ${fmtBytes(j.rss_bytes ?? 0)}`;
  }
  // The GPUs, where nvidia-smi reads them (collection.gpu).
  const g = s.gpu;
  const gOn = collected(s, "gpu") && g?.present;
  show("gpuRow", gOn);
  if (gOn) {
    $("gpu").textContent =
      `${g.count ?? 0} GPU(s) · busiest ${pc(g.max_util_percent)} · memory ` +
      `${fmtBytes(g.memory_used ?? 0)} of ${fmtBytes(g.memory_total ?? 0)} · ` +
      `${(g.max_celsius ?? 0).toFixed(0)} °C · ${(g.power_watts ?? 0).toFixed(0)} W`;
  }
  show("clockRow", s.clock?.present);
  if (s.clock?.present) {
    $("clock").textContent = (s.clock.synced ? "synchronised" : "NOT synchronised") +
      `   offset ${(s.clock.offset_ms ?? 0).toFixed(3)} ms   max error ${(s.clock.max_error_ms ?? 0).toFixed(1)} ms`;
  }

  // Entropy is Linux-only; hide the row on platforms (FreeBSD) that
  // report present=false.
  if (s.entropy?.present) {
    $("entropyRow").classList.remove("hidden");
    $("entropy").textContent = `${s.entropy.available_bits} bits in pool`;
  } else {
    $("entropyRow").classList.add("hidden");
  }

  // Thermal — hide the row on hosts without ACPI / sensor passthrough.
  if (s.thermal?.present) {
    $("thermalRow").classList.remove("hidden");
    $("thermal").textContent =
      `${s.thermal.max_celsius.toFixed(1)} °C across ${s.thermal.sensor_count} sensor(s)`;
  } else {
    $("thermalRow").classList.add("hidden");
  }

  // File watcher — hide the row unless security.file_watch is enabled.
  // Shows how many watched paths changed this tick (a spike means
  // tampering just happened) out of the configured total, plus a
  // unicode sparkline of the last FW_HIST_MAX ticks so the operator
  // can see *when* changes happened, not only the current tick.
  if (s.file_watch?.present) {
    $("fileWatchRow").classList.remove("hidden");
    const ev = s.file_watch.events_this_tick ?? 0;
    const wc = s.file_watch.watched_count ?? 0;
    fileWatchHist.push(ev);
    if (fileWatchHist.length > FW_HIST_MAX) fileWatchHist.shift();
    const sp = spark(fileWatchHist);
    $("fileWatch").textContent = ev > 0
      ? `${ev} change(s) this tick across ${wc} watched   ${sp}`
      : `quiet — ${wc} watched   ${sp}`;
  } else {
    $("fileWatchRow").classList.add("hidden");
    fileWatchHist = [];
  }

  // Self-metrics — daemon's own footprint.
  if (s.self) {
    const rss  = s.self.rss_bytes ?? 0;
    const peak = s.self.peak_rss_bytes ?? 0;
    const cuser = s.self.cpu_user_seconds ?? 0;
    const csys  = s.self.cpu_system_seconds ?? 0;
    $("self").textContent =
      `RSS ${fmtBytes(rss)} (peak ${fmtBytes(peak)}) — CPU ${cuser.toFixed(2)}s user / ${csys.toFixed(2)}s sys`;
  }

  $("uptime").textContent = fmtUptime(s.uptime_seconds ?? 0);

  // A group the sample's level does not collect (collection.<level>.metrics,
  // or a rate on its first read) holds zeros, not readings: say so.
  for (const row of document.querySelectorAll(".panel .row[data-group]")) {
    const off = !collected(s, row.dataset.group);
    const why = firstRead(s.baseline, row.dataset.group)
      ? "measuring…" : "not collected at this level";
    row.classList.toggle("off", off);
    row.title = off ? why : "";
    if (!off) continue;
    row.classList.remove("hidden");
    for (const el of row.querySelectorAll("[id]")) {
      if (el.tagName === "I") el.style.width = "0";
      else el.textContent = el.classList.contains("value") ? "—" : why;
    }
  }
}

// Whether `name` is in a "baseline" list: read for the first time in a
// row, so a rate only from the next tick.
function firstRead(list, name) {
  return Array.isArray(list) && list.includes(name);
}

// Whether sample `s` has group `g` ("cpu", "disk", ...). A sample without
// the list (an older daemon) has them all.
function collected(s, g) {
  return !Array.isArray(s.groups) || s.groups.includes(g);
}

// --- History chart (consumes /api/range) -----------------------------------
// Each metric pulls a scalar from a sample and formats its axis labels; a
// sample without the metric's group leaves a gap in the line.
const METRICS = {
  cpu:  { label: "CPU %",   group: "cpu", pick: s => s.cpu?.total_percent ?? 0,
          fmt: v => v.toFixed(0) + "%" },
  mem:  { label: "Mem %",   group: "mem", pick: s => 100 - (s.mem?.available_percent ?? 0),
          fmt: v => v.toFixed(0) + "%" },
  load: { label: "Load 1m", group: "load", pick: s => s.load?.avg_1m ?? 0,
          fmt: v => v.toFixed(2) },
  disk: { label: "Disk B/s", group: "disk", pick: s => (s.disk?.read_bytes_per_sec ?? 0) +
                                         (s.disk?.write_bytes_per_sec ?? 0),
          fmt: v => fmtBytes(v) + "/s" },
  net:  { label: "Net B/s",  group: "net", pick: s => (s.net?.rx_bytes_per_sec ?? 0) +
                                         (s.net?.tx_bytes_per_sec ?? 0),
          fmt: v => fmtBytes(v) + "/s" },
  tcp:  { label: "TCP estab", group: "tcp", pick: s => s.tcp?.established ?? 0,
          fmt: v => v.toFixed(0) },
  fs:   { label: "FS used %", group: "fs", pick: s => s.fs?.max_used_percent ?? 0,
          fmt: v => v.toFixed(0) + "%" },
  cgmem: { label: "cgroup Mem %", group: "cgroup",
           pick: s => s.cgroup?.present ? 100 - (s.cgroup.memory_available_percent ?? 0) : 0,
           fmt: v => v.toFixed(0) + "%" },
  cgcpu: { label: "cgroup CPU %", group: "cgroup", pick: s => s.cgroup?.cpu_percent ?? 0,
           fmt: v => v.toFixed(0) + "%" },
  arc:   { label: "ARC hit %", group: "zfs",
           pick: s => s.zfs?.present ? s.zfs.arc_hit_percent ?? 0 : 0,
           fmt: v => v.toFixed(1) + "%" },
  zfsio: { label: "ZFS B/s", group: "zfs",
           pick: s => (s.zfs?.read_bytes_per_sec ?? 0) + (s.zfs?.write_bytes_per_sec ?? 0),
           fmt: v => fmtBytes(v) + "/s" },
  jails: { label: "Jails CPU %", group: "jails", pick: s => s.jails?.cpu_percent ?? 0,
           fmt: v => v.toFixed(1) + "%" },
  gpu:   { label: "GPU %", group: "gpu", pick: s => s.gpu?.max_util_percent ?? 0,
           fmt: v => v.toFixed(0) + "%" },
  zpool: { label: "Pool used %", group: "zpool", pick: s => s.zpool?.max_used_percent ?? 0,
           fmt: v => v.toFixed(0) + "%" },
};
// Range presets → window in ms. loadHistory reads every level's ring for
// the window (level=all), thinned server-side to fit the chart.
const RANGES = {
  "1h":  { ms: 3600e3 },
  "6h":  { ms: 21600e3 },
  "24h": { ms: 86400e3 },
  "7d":  { ms: 604800e3 },
};
let histMetric = "cpu";
let histRange  = "6h";

// One device's history (/api/detail): a core, a disk, an interface, a
// filesystem, a ZFS pool, a jail, a ZFS dataset (its I/O, its space), a
// GPU or a vdev, each with metrics of its own. The keys are the lists'
// names in the detail JSON; `id` is an entry's name in its list, `live`
// the list's name in "collected".
const pct  = v => v.toFixed(0) + "%";
const rate = v => fmtBytes(v) + "/s";
const ENTITIES = {
  cores:       { label: "core", live: "cpu.cores", id: e => String(e.id),
                 metrics: { cpu:    { label: "CPU %",    pick: e => e.total_percent, fmt: pct },
                            iowait: { label: "iowait %", pick: e => e.iowait_percent, fmt: pct } } },
  disks:       { label: "disk", live: "disk.devices", id: e => e.name,
                 metrics: { io:   { label: "B/s",    pick: e => e.read_bytes_per_sec + e.write_bytes_per_sec, fmt: rate },
                            busy: { label: "busy %", pick: e => e.busy_percent, fmt: pct } } },
  interfaces:  { label: "interface", live: "net.interfaces", id: e => e.name,
                 metrics: { net: { label: "B/s",      pick: e => e.rx_bytes_per_sec + e.tx_bytes_per_sec, fmt: rate },
                            err: { label: "errors/s", pick: e => e.rx_errors_per_sec + e.tx_errors_per_sec,
                                   fmt: v => v.toFixed(2) } } },
  filesystems: { label: "filesystem", live: "fs.mounts", id: e => e.mount,
                 metrics: { used:   { label: "used %",   pick: e => e.used_percent, fmt: pct },
                            inodes: { label: "inodes %", pick: e => e.inodes_used_percent, fmt: pct } } },
  // 1 while the pool was not ONLINE (a fold: at any tick of its window).
  pools:       { label: "pool", live: "zfs.pools", id: e => e.name,
                 metrics: { health: { label: "not ONLINE", pick: e => e.state === "ONLINE" ? 0 : 1,
                                      fmt: v => v >= 0.5 ? "not ONLINE" : "ONLINE" } } },
  jails:       { label: "jail", live: "jails.list", id: e => e.name,
                 metrics: { cpu: { label: "CPU %", pick: e => e.cpu_percent, fmt: v => v.toFixed(1) + "%" },
                            rss: { label: "RSS",   pick: e => e.rss_bytes, fmt: v => fmtBytes(v) },
                            // RACCT's, where it was read (a gap where not).
                            mem: { label: "memoryuse", pick: e => e.racct ? e.racct.memoryuse : null,
                                   fmt: v => fmtBytes(v) },
                            io:  { label: "I/O B/s", pick: e => e.racct ? e.racct.readbps + e.racct.writebps : null,
                                   fmt: rate },
                            net: { label: "net B/s", pick: e => e.net ? e.net.rx_bytes_per_sec + e.net.tx_bytes_per_sec : null,
                                   fmt: rate } } },
  datasets:    { label: "dataset", live: "zfs.datasets", id: e => e.name,
                 metrics: { io:  { label: "B/s",   pick: e => e.read_bytes_per_sec + e.write_bytes_per_sec, fmt: rate },
                            ops: { label: "ops/s", pick: e => e.reads_per_sec + e.writes_per_sec,
                                   fmt: v => v.toFixed(0) } } },
  // null (a gap) for a value the card does not report.
  gpus:        { label: "GPU", live: "gpu.devices", id: e => String(e.index),
                 metrics: { util:  { label: "busy %",   pick: e => e.util_percent, fmt: pct },
                            mem:   { label: "memory %", pick: e => e.memory_percent, fmt: pct },
                            temp:  { label: "°C",       pick: e => e.celsius, fmt: v => v.toFixed(0) + " °C" },
                            power: { label: "W",        pick: e => e.power_watts, fmt: v => v.toFixed(0) + " W" } } },
  zpools:      { label: "zpool", live: "zpool.pools", id: e => e.name,
                 metrics: { used: { label: "used %", pick: e => e.used_percent, fmt: v => v.toFixed(1) + "%" },
                            io:   { label: "B/s", pick: e => e.read_bytes_per_sec == null ? null :
                                    e.read_bytes_per_sec + e.write_bytes_per_sec, fmt: rate },
                            err:  { label: "errors", pick: e => e.errors, fmt: v => v.toFixed(0) } } },
  dataset_space: { label: "dataset space", live: "zpool.datasets", id: e => e.name,
                 metrics: { used:  { label: "used %",      pick: e => e.used_percent, fmt: v => v.toFixed(1) + "%" },
                            bytes: { label: "used",        pick: e => e.used, fmt: v => fmtBytes(v) },
                            snap:  { label: "snapshots",   pick: e => e.used_by_snapshots, fmt: v => fmtBytes(v) } } },
  vdevs:       { label: "vdev", live: "zpool.vdevs", id: e => e.name,
                 metrics: { io:  { label: "B/s",    pick: e => e.read_bytes_per_sec + e.write_bytes_per_sec, fmt: rate },
                            ops: { label: "ops/s",  pick: e => e.reads_per_sec + e.writes_per_sec,
                                   fmt: v => v.toFixed(0) },
                            err: { label: "errors", pick: e => e.read_errors + e.write_errors + e.checksum_errors,
                                   fmt: v => v.toFixed(0) } } },
};
// "" the totals, else "<list>:<name>" (a list's name has no colon).
let histEntity = "";
function entityOf(v) {
  const i = v.indexOf(":");
  return i < 0 ? null : { kind: v.slice(0, i), name: v.slice(i + 1) };
}
// The metric drawn: a total's, or the device's (its points carry `ent`,
// the device's entry then; a tick without it is a gap).
function curMetric() {
  const e = entityOf(histEntity);
  if (!e || !ENTITIES[e.kind]) return METRICS[histMetric] || METRICS.cpu;
  const ms = ENTITIES[e.kind].metrics;
  const m = ms[histMetric] || Object.values(ms)[0];
  return { label: m.label, group: null, fmt: m.fmt, pick: s => s.ent ? m.pick(s.ent) : null };
}

function fmtClock(ms) {
  const d = new Date(ms);
  const p = n => String(n).padStart(2, "0");
  return `${p(d.getHours())}:${p(d.getMinutes())}`;
}
function fmtClockDay(ms) {
  const d = new Date(ms);
  const p = n => String(n).padStart(2, "0");
  return `${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}`;
}

let lastChart = null;       // the drawn window's t0, t1 (ms): a click's time
function drawChart(samples) {
  const svg = $("histSvg");
  const m   = curMetric();
  const W = 1000, H = 220, padL = 6, padR = 6, padT = 14, padB = 22;

  // null: not collected there (a gap). In time order: a clock step back
  // leaves the rings, and the page's samples, out of it, and the chart
  // took its first and last point for the axis (points off the chart,
  // the axis reading backwards).
  const all = (samples || [])
    .map(s => ({ t: Number(s.ts) / 1e6, v: m.group == null || collected(s, m.group) ? m.pick(s) : null }))
    .filter(p => Number.isFinite(p.t) && (p.v === null || Number.isFinite(p.v)))
    .sort((a, b) => a.t - b.t);
  const pts = all.filter(p => p.v !== null);

  lastChart = null;
  if (pts.length < 2) {
    svg.innerHTML =
      '<text x="500" y="110" class="axis" text-anchor="middle">' +
      (pts.length === 0 ? "no data in this range" : "not enough data yet") +
      "</text>";
    return;
  }

  const t0 = pts[0].t, t1 = pts[pts.length - 1].t;
  lastChart = { t0, t1, padL, padR, W };
  let vmin = Infinity, vmax = -Infinity;
  for (const p of pts) { if (p.v < vmin) vmin = p.v; if (p.v > vmax) vmax = p.v; }
  // Pad the value axis a touch and never collapse to a zero-height band.
  if (vmax === vmin) { vmax = vmin + 1; }
  const span = vmax - vmin;
  vmin = Math.max(0, vmin - span * 0.08);
  vmax = vmax + span * 0.08;

  const X = t => padL + (t - t0) / ((t1 - t0) || 1) * (W - padL - padR);
  const Y = v => padT + (1 - (v - vmin) / ((vmax - vmin) || 1)) * (H - padT - padB);

  // One path piece per run of collected points, the area under each.
  let line = "", area = "", run = [];
  const flush = () => {
    if (run.length === 0) return;
    let piece = "";
    run.forEach((p, i) => { piece += (i === 0 ? "M" : "L") + X(p.t).toFixed(1) + " " + Y(p.v).toFixed(1) + " "; });
    line += piece;
    area += piece + "L" + X(run[run.length - 1].t).toFixed(1) + " " + (H - padB) + " "
                  + "L" + X(run[0].t).toFixed(1) + " " + (H - padB) + " Z ";
    run = [];
  };
  for (const p of all) {
    if (p.v === null) flush(); else run.push(p);
  }
  flush();

  const longSpan = (t1 - t0) > 86400e3;        // >1 day → show dates
  const tfmt = longSpan ? fmtClockDay : fmtClock;
  const esc = s => s.replace(/&/g, "&amp;").replace(/</g, "&lt;");

  svg.innerHTML =
    `<path class="area" d="${area.trim()}"/>` +
    `<path class="line" d="${line.trim()}"/>` +
    `<text x="${padL}" y="11" class="axis">${esc(m.fmt(vmax))}</text>` +
    `<text x="${padL}" y="${H - padB + 16}" class="axis">${esc(m.fmt(vmin))}</text>` +
    `<text x="${padL}" y="${H - 4}" class="axis">${tfmt(t0)}</text>` +
    `<text x="${W - padR}" y="${H - 4}" class="axis" text-anchor="end">${tfmt(t1)}</text>`;
}

// Every level's ring merged by time (level=all), thinned server-side to
// 1000 points spread over the whole window: one per unit of the chart's
// width. 5000 full samples were 8 MB a refresh, cut off on a slow link.
async function fetchRange(sinceNs) {
  const url = `api/range?level=all&since=${sinceNs}&limit=1000`;
  const r = await fetch(url, { credentials: "same-origin" });
  if (!r.ok) throw new Error("range " + r.status);
  const doc = await r.json();
  return doc.samples || [];
}

// One device's points over the window: {ts, ent}, ent its entry in each
// tick of the per-entity history (null where the tick had it not).
async function fetchDevice(sinceNs, e) {
  const url = `api/detail?level=all&since=${sinceNs}&limit=1000&kind=${e.kind}` +
              `&name=${encodeURIComponent(e.name)}`;
  const r = await fetch(url, { credentials: "same-origin" });
  if (!r.ok) throw new Error("detail " + r.status);
  const doc = await r.json();
  const id = ENTITIES[e.kind].id;
  return (doc.ticks || []).map(t => ({ ts: t.ts, ent: (t[e.kind] || []).find(x => id(x) === e.name) || null }));
}

let histTimer = null;
let histSamples = [];     // the last window fetched: a metric drawn from it
let histSeq = 0;          // the newest request: an older reply is not drawn
let histSinceNs = 0n;     // the window's start of the last fetch
// The samples the page holds live: the catch-up frame's (the newest 300
// of the hot buffer) and every tick's since, the newest LIVE_MAX. The
// chart draws them after the rings' newest point: the rings lag by a
// level's interval (5 minutes at L1), and in on-demand mode hold
// nothing, where the chart said "no data" with 300 samples on the page.
const LIVE_MAX = 300;
let liveSamples = [];
// The newest sample's detail of each frame that had one, for a device's
// chart: its time and the lists.
let liveDetail = [];
function noteLiveDetail(ts, d) {
  if (!d) return;
  liveDetail.push({ ts, d });
  if (liveDetail.length > LIVE_MAX) liveDetail.shift();
}
function noteLive(arr) {
  if (arr.length > 1) {
    liveSamples = arr.slice(-LIVE_MAX);          // a catch-up: the newest, whole
  } else if (arr.length === 1) {
    liveSamples.push(arr[0]);
    if (liveSamples.length > LIVE_MAX) liveSamples.shift();
  }
}
// The rings' points and the page's live samples, each instant once: the
// live samples came after the rings' newest point alone, so after a
// clock step back (the rings' newest from before the step) the chart
// stopped following the ticks for the step's length.
function withLive(samples, sinceNs) {
  const since = Number(sinceNs);
  const seen = new Set(samples.map(s => String(s.ts)));
  const e = entityOf(histEntity);
  let live = liveSamples;
  if (e && ENTITIES[e.kind]) {
    // A device: the frames whose level collected its list.
    const def = ENTITIES[e.kind];
    live = liveDetail
      .filter(x => !Array.isArray(x.d.collected) || x.d.collected.includes(def.live))
      .map(x => ({ ts: x.ts, ent: (x.d[e.kind] || []).find(y => def.id(y) === e.name) || null }));
  }
  const extra = live.filter(s => Number(s.ts) >= since && !seen.has(String(s.ts)));
  return extra.length ? samples.concat(extra) : samples;
}
// A history load that failed said "error" until the next tick's frame
// drew the live samples over it ("200 pts"): the window's failure is
// shown until a load succeeds.
let histError = false;
function redrawHistory() {
  const merged = withLive(histSamples, histSinceNs);
  drawChart(merged);
  $("histInfo").textContent = histError ? (merged.length ? "history: error, live samples only" : "history: error")
                            : merged.length ? `${merged.length} pts` : "no data";
}
async function loadHistory() {
  const r = RANGES[histRange];
  if (!r) return;
  // Exact nanosecond `since` via BigInt — Date.now() in ms is well within
  // safe-integer range, the *1e6 product is not, so don't use Number.
  const nowMs = Math.round(Date.now() + serverSkewMs);
  const sinceNs = (BigInt(nowMs) - BigInt(r.ms)) * 1000000n;
  $("histInfo").textContent = "loading…";
  // A range click, the minute timer and a tab coming back each fetch;
  // the reply that arrived last was drawn, so 7d clicked and then 1h
  // showed the slower 7d window under the 1h button until the next
  // refresh. Only the newest request's reply is drawn.
  const seq = ++histSeq;
  try {
    const e = entityOf(histEntity);
    const got = e ? await fetchDevice(sinceNs.toString(), e) : await fetchRange(sinceNs.toString());
    if (seq !== histSeq) return;
    histSamples = got;
    histSinceNs = sinceNs;
    histError   = false;
    redrawHistory();
  } catch (e) {
    if (seq !== histSeq) return;
    histSamples = [];
    histSinceNs = sinceNs;
    histError   = true;
    redrawHistory();
  }
}

// The metric buttons: the totals', or the chosen device's.
function buildMetricButtons() {
  const mc = $("metricCtl");
  mc.innerHTML = "";
  const e = entityOf(histEntity);
  const defs = e && ENTITIES[e.kind] ? ENTITIES[e.kind].metrics : METRICS;
  if (!defs[histMetric]) histMetric = Object.keys(defs)[0];
  for (const [key, def] of Object.entries(defs)) {
    const b = document.createElement("button");
    b.textContent = def.label;
    b.className = key === histMetric ? "on" : "";
    b.onclick = () => {
      histMetric = key;
      for (const c of mc.children) c.className = "";
      b.className = "on";
      redrawHistory();                  // the same window: nothing to fetch
    };
    mc.appendChild(b);
  }
}

// The device list, from the newest detail: rebuilt when its entries
// change, not on every tick (an open list closed under the pointer). A
// device chosen and gone since stays in it.
let entitySig = "";
function updateEntities(d) {
  const sel = $("entSel");
  const groups = [];
  for (const [kind, def] of Object.entries(ENTITIES)) {
    const names = (d && Array.isArray(d[kind]) ? d[kind] : []).map(def.id);
    if (names.length) groups.push({ kind, def, names });
  }
  const sig = JSON.stringify(groups.map(g => [g.kind, g.names]));
  if (sig === entitySig) return;
  entitySig = sig;
  sel.replaceChildren();
  const all = document.createElement("option");
  all.value = "";
  all.textContent = "the totals";
  sel.appendChild(all);
  let found = histEntity === "";
  for (const g of groups) {
    const og = document.createElement("optgroup");
    og.label = g.kind;
    for (const n of g.names) {
      const o = document.createElement("option");
      o.value = g.kind + ":" + n;
      o.textContent = g.def.label + " " + n;
      if (o.value === histEntity) found = true;
      og.appendChild(o);
    }
    sel.appendChild(og);
  }
  if (!found) {
    const e = entityOf(histEntity);
    const o = document.createElement("option");
    o.value = histEntity;
    o.textContent = (ENTITIES[e.kind]?.label ?? e.kind) + " " + e.name + " (gone)";
    sel.appendChild(o);
  }
  sel.value = histEntity;
}

// The top processes of the stored tick at or before `ms`: what ran then.
let atSeq = 0;
async function showProcessesAt(ms) {
  const seq = ++atSeq;
  const until = BigInt(Math.round(ms)) * 1000000n;
  $("atWrap").classList.remove("hidden");
  $("atTitle").textContent = "Top processes at " + fmtClockDay(ms) + ": loading…";
  let tick = null;
  try {
    const r = await fetch(`api/detail?level=all&kind=processes&until=${until}&limit=1`,
                          { credentials: "same-origin" });
    if (!r.ok) throw new Error("detail " + r.status);
    const doc = await r.json();
    tick = (doc.ticks || [])[0] || null;
  } catch (_) {
    if (seq !== atSeq) return;
    $("atTitle").textContent = "Top processes at " + fmtClockDay(ms) + ": cannot load them";
    fillRows("atProcs", [], () => {});
    return;
  }
  if (seq !== atSeq) return;
  if (!tick) {
    $("atTitle").textContent = "No process history at or before " + fmtClockDay(ms) +
                               " (kept while a level that reads them runs)";
    fillRows("atProcs", [], () => {});
    return;
  }
  const at = Number(tick.ts) / 1e6;
  $("atTitle").textContent = "Top processes at " + fmtClockDay(at) +
                             (tick.folded ? " (CPU the mean over that interval, RSS its largest)" : "");
  fillRows("atProcs", tick.processes, (tr, p) => {
    cell(tr, p.name ?? "");
    cell(tr, String(p.pid ?? ""));
    cell(tr, p.state ?? "");
    cell(tr, (p.cpu_percent ?? 0).toFixed(1) + "%");
    cell(tr, fmtBytes(p.rss_bytes ?? 0));
    cell(tr, String(p.threads ?? ""));
  });
}

function wireHistoryControls() {
  buildMetricButtons();
  const sel = $("entSel");
  if (!sel.options.length) updateEntities(null);
  sel.onchange = () => {
    histEntity = sel.value;
    buildMetricButtons();
    histSamples = [];
    loadHistory();
  };
  $("histSvg").onclick = (ev) => {
    if (!lastChart) return;
    const box = $("histSvg").getBoundingClientRect();
    const c = lastChart;
    const x = (ev.clientX - box.left) / (box.width || 1) * c.W;
    const f = Math.max(0, Math.min(1, (x - c.padL) / (c.W - c.padL - c.padR)));
    showProcessesAt(c.t0 + f * (c.t1 - c.t0));
  };
  const rc = $("rangeCtl");
  rc.innerHTML = "";
  for (const key of Object.keys(RANGES)) {
    const b = document.createElement("button");
    b.textContent = key;
    b.className = key === histRange ? "on" : "";
    b.onclick = () => {
      histRange = key;
      for (const c of rc.children) c.className = "";
      b.className = "on";
      loadHistory();
    };
    rc.appendChild(b);
  }
  // Refresh the visible window every 60s so it tracks "now" without the
  // operator clicking, but not in a tab nobody looks at (it fetched the
  // window every minute for days); one coming back is brought up to date.
  // The live panel still updates per-tick over WS.
  if (histTimer) clearInterval(histTimer);
  histTimer = setInterval(() => { if (!document.hidden) loadHistory(); }, 60000);
}
document.addEventListener("visibilitychange", () => { if (!document.hidden && histTimer) loadHistory(); });

function showDash()   { $("login").classList.add("hidden");  $("dash").classList.remove("hidden"); }
function showLogin()  { $("dash").classList.add("hidden");   $("login").classList.remove("hidden"); $("pw").focus(); }
function setStatus(t) { $("status").textContent = t; }

// One login at a time: Enter and a click while the slow Argon2 check ran
// started the dashboard twice, with two WebSockets for good.
let loggingIn = false;
async function doLogin() {
  if (loggingIn) return;
  loggingIn = true;
  $("signIn").disabled = true;
  $("loginErr").textContent = "";
  try {
    const r = await fetch("api/auth/login", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ password: $("pw").value }),
    });
    if (r.ok) {
      $("pw").value = "";               // not left in the page for the session
      return await start();
    }
    if (r.status === 401) $("loginErr").textContent = "Invalid password";
    else if (r.status === 429) {
      const wait = r.headers.get("Retry-After");
      $("loginErr").textContent = "Too many attempts" + (wait ? ", try again in " + wait + " s" : "");
    }
    else                  $("loginErr").textContent = "Server returned " + r.status + (await replySays(r));
  } catch (e) {
    $("loginErr").textContent = "Network error";
  } finally {
    loggingIn = false;
    $("signIn").disabled = false;
  }
}

// What a refused reply said, for the message: the daemon's 403 names
// its reason (a Host that is not budyk's, a cross-origin login), and
// "Server returned 403" alone said nothing of it. ": <text>" or "".
async function replySays(r) {
  try {
    const text = (await r.text()).trim();
    if (!text) return "";
    try { const j = JSON.parse(text); if (j && j.error) return ": " + j.error; } catch (_) {}
    return ": " + text.replace(/^budyk: /, "").slice(0, 200);
  } catch (_) { return ""; }
}

// Ends the session: the daemon closes its WebSocket (1008) and the page
// goes back to the sign-in form.
async function doLogout() {
  try { await fetch("api/auth/logout", { method: "POST", credentials: "same-origin" }); } catch (_) {}
  closeWs();
  setStatus("signed out");
  showLogin();
}

// Per-entity detail of the newest sample (doc.detail in a WebSocket
// frame or /api/samples). Names come from the host (a mount point can
// hold anything), so they go in as text, never as markup.
function cell(tr, text, cls) {
  const td = document.createElement("td");
  if (text instanceof Node) td.appendChild(text); else td.textContent = text;
  if (cls) td.className = cls;
  tr.appendChild(td);
}
function miniBar(pct, warnAt, critAt) {
  const bar = document.createElement("div");
  bar.className = "bar";
  const i = document.createElement("i");
  bar.appendChild(i);
  pct = Math.max(0, Math.min(100, pct ?? 0));
  i.style.width = pct.toFixed(1) + "%";
  bar.classList.toggle("warn", pct >= warnAt && pct < critAt);
  bar.classList.toggle("crit", pct >= critAt);
  return bar;
}
function fillRows(tbodyId, items, row, off) {
  const tb = $(tbodyId);
  tb.replaceChildren();
  if (off) {
    const tr = document.createElement("tr");
    const td = document.createElement("td");
    td.colSpan = 6;
    td.className = "muted";
    td.textContent = off;
    tr.appendChild(td);
    tb.appendChild(tr);
  }
  for (const it of items || []) {
    const tr = document.createElement("tr");
    row(tr, it);
    tb.appendChild(tr);
  }
}
// A list the level does not collect gets one line saying so (or that
// its rates come with the next tick).
function notCollected(d, name) {
  if (!Array.isArray(d.collected) || d.collected.includes(name)) return "";
  return firstRead(d.baseline, name) ? "measuring…" : "not collected at this level";
}
function renderDetail(d) {
  if (!d) return;
  updateEntities(d);
  $("detail").classList.remove("hidden");
  const cores = $("cores");
  cores.replaceChildren();
  if (notCollected(d, "cpu.cores")) {
    const n = document.createElement("span");
    n.className = "muted";
    n.textContent = notCollected(d, "cpu.cores");
    cores.appendChild(n);
  }
  (d.cores || []).forEach((c, i) => {
    const div = document.createElement("div");
    div.className = "core";
    const n = document.createElement("span");
    n.className = "muted";
    n.textContent = String(c.id ?? i);   // the CPU's number: past an offline one, not i
    const v = document.createElement("span");
    v.className = "right";
    v.textContent = (c.total_percent ?? 0).toFixed(0) + "%";
    div.append(n, miniBar(c.total_percent, 70, 90), v);
    div.title = `user ${(c.user_percent ?? 0).toFixed(1)}%  sys ${(c.system_percent ?? 0).toFixed(1)}%  ` +
                `iowait ${(c.iowait_percent ?? 0).toFixed(1)}%  irq ${(c.irq_percent ?? 0).toFixed(1)}%`;
    cores.appendChild(div);
  });
  const rate = v => fmtBytes(v ?? 0) + "/s";
  fillRows("disks", d.disks, (tr, x) => {
    cell(tr, x.name);
    cell(tr, rate(x.read_bytes_per_sec));
    cell(tr, rate(x.write_bytes_per_sec));
    cell(tr, ((x.reads_per_sec ?? 0) + (x.writes_per_sec ?? 0)).toFixed(1));
    cell(tr, (x.busy_percent ?? 0).toFixed(0) + "%");
  }, notCollected(d, "disk.devices"));
  fillRows("ifaces", d.interfaces, (tr, x) => {
    cell(tr, x.name + (x.up ? "" : " (down)"), x.up ? "" : "down");
    cell(tr, rate(x.rx_bytes_per_sec));
    cell(tr, rate(x.tx_bytes_per_sec));
    cell(tr, ((x.rx_packets_per_sec ?? 0) + (x.tx_packets_per_sec ?? 0)).toFixed(1));
    cell(tr, ((x.rx_errors_per_sec ?? 0) + (x.tx_errors_per_sec ?? 0)).toFixed(1));
    cell(tr, (x.rx_drops_per_sec ?? 0).toFixed(1));
  }, notCollected(d, "net.interfaces"));
  fillRows("mounts", d.filesystems, (tr, x) => {
    cell(tr, x.mount);
    cell(tr, x.type, "muted");
    cell(tr, (x.used_percent ?? 0).toFixed(1) + "%");
    cell(tr, fmtBytes(x.total_bytes ?? 0));
    cell(tr, miniBar(x.used_percent, 80, 90));
    cell(tr, (x.inodes_used_percent ?? 0).toFixed(1) + "%");
  }, notCollected(d, "fs.mounts"));
  // The top processes by CPU and by memory; names are the processes' own.
  fillRows("procs", d.processes, (tr, x) => {
    cell(tr, x.name);
    cell(tr, String(x.pid), "muted");
    cell(tr, x.state || "", "muted");
    cell(tr, (x.cpu_percent ?? 0).toFixed(1) + "%");
    cell(tr, fmtBytes(x.rss_bytes ?? 0));
    cell(tr, String(x.threads ?? 0));
  }, notCollected(d, "proc.top"));
  // The ZFS pools, where there are any; the names are the pools' own.
  const pools = Array.isArray(d.pools) ? d.pools : [];
  $("poolsBox").classList.toggle("hidden", pools.length === 0);
  fillRows("pools", pools, (tr, x) => {
    cell(tr, x.name);
    cell(tr, x.state, x.state === "ONLINE" ? "" : "down");
  });
  // The ZFS datasets with I/O counters, where there are any; the names
  // are the datasets' own.
  const datasets = Array.isArray(d.datasets) ? d.datasets : [];
  $("datasetsBox").classList.toggle("hidden", datasets.length === 0);
  fillRows("datasets", datasets, (tr, x) => {
    cell(tr, x.name);
    cell(tr, fmtBytes(x.read_bytes_per_sec ?? 0) + "/s");
    cell(tr, fmtBytes(x.write_bytes_per_sec ?? 0) + "/s");
    cell(tr, ((x.reads_per_sec ?? 0) + (x.writes_per_sec ?? 0)).toFixed(0));
  });
  // The pools and their vdevs as zpool(8) reads them, a vdev under the one
  // it is in; "--" for what zpool does not tell.
  const zpools = Array.isArray(d.zpools) ? d.zpools : [];
  $("zpoolsBox").classList.toggle("hidden", zpools.length === 0);
  fillRows("zpools", zpools, (tr, x) => {
    const opt = (v, f) => cell(tr, v == null ? "--" : f(v), v == null ? "muted" : "");
    cell(tr, x.name);
    cell(tr, x.state, x.state === "ONLINE" ? "" : "down");
    opt(x.used_percent, v => v.toFixed(1) + "%");
    opt(x.size, v => fmtBytes(v));
    cell(tr, miniBar(x.used_percent ?? 0, 80, 90));
    opt(x.fragmentation_percent, v => v.toFixed(0) + "%");
    opt(x.read_bytes_per_sec, v => fmtBytes(v) + "/s");
    opt(x.write_bytes_per_sec, v => fmtBytes(v) + "/s");
    cell(tr, x.errors == null ? "--" : String(x.errors), (x.errors ?? 0) > 0 ? "down" : "muted");
  });
  const spaces = Array.isArray(d.dataset_space) ? d.dataset_space : [];
  $("spacesBox").classList.toggle("hidden", spaces.length === 0);
  fillRows("spaces", spaces, (tr, x) => {
    cell(tr, x.name + (x.volume ? " (volume)" : ""));
    cell(tr, fmtBytes(x.used ?? 0));
    cell(tr, miniBar(x.used_percent ?? 0, 80, 90));
    cell(tr, fmtBytes(x.available ?? 0));
    cell(tr, fmtBytes(x.referenced ?? 0));
    cell(tr, fmtBytes(x.used_by_snapshots ?? 0));
    cell(tr, x.quota == null ? "--" : fmtBytes(x.quota), x.quota == null ? "muted" : "");
  });
  const vdevs = Array.isArray(d.vdevs) ? d.vdevs : [];
  $("vdevsBox").classList.toggle("hidden", vdevs.length === 0);
  fillRows("vdevs", vdevs, (tr, x) => {
    cell(tr, "\u00a0\u00a0".repeat(Math.min(x.depth ?? 0, 4)) + x.name);
    cell(tr, x.state, x.state === "ONLINE" ? "" : "down");
    cell(tr, fmtBytes(x.size ?? 0));
    cell(tr, fmtBytes(x.read_bytes_per_sec ?? 0) + "/s");
    cell(tr, fmtBytes(x.write_bytes_per_sec ?? 0) + "/s");
    cell(tr, ((x.reads_per_sec ?? 0) + (x.writes_per_sec ?? 0)).toFixed(0));
    for (const e of [x.read_errors, x.write_errors, x.checksum_errors]) {
      cell(tr, String(e ?? 0), (e ?? 0) > 0 ? "down" : "muted");
    }
  });
  // The GPUs, where there are any; "--" for what a card does not report.
  const gpus = Array.isArray(d.gpus) ? d.gpus : [];
  $("gpusBox").classList.toggle("hidden", gpus.length === 0);
  fillRows("gpus", gpus, (tr, x) => {
    const opt = (v, f) => cell(tr, v == null ? "--" : f(v), v == null ? "muted" : "");
    cell(tr, String(x.index));
    cell(tr, x.name || "", "muted");
    opt(x.util_percent, v => v.toFixed(0) + "%");
    opt(x.memory_used, v => fmtBytes(v) + ` (${(x.memory_percent ?? 0).toFixed(0)}%)`);
    opt(x.memory_total, v => fmtBytes(v));
    opt(x.celsius, v => v.toFixed(0) + " °C");
    opt(x.power_watts, v => v.toFixed(0) + " W");
    opt(x.power_limit_watts, v => v.toFixed(0) + " W");
    opt(x.fan_percent, v => v.toFixed(0) + "%");
  });
  // The jails, where there are any; names, hostnames and paths are the
  // jails' own.
  const jails = Array.isArray(d.jails) ? d.jails : [];
  $("jailsBox").classList.toggle("hidden", jails.length === 0);
  fillRows("jailList", jails, (tr, x) => {
    cell(tr, x.name + (x.vnet ? " (VNET)" : ""));
    cell(tr, String(x.jid), "muted");
    cell(tr, x.hostname || "", "muted");
    cell(tr, (x.cpu_percent ?? 0).toFixed(1) + "%");
    cell(tr, fmtBytes(x.rss_bytes ?? 0));
    cell(tr, String(x.processes ?? 0));
    // A VNET jail's, where it was read (budyk root).
    cell(tr, x.net ? rate(x.net.rx_bytes_per_sec) : "--", x.net ? "" : "muted");
    cell(tr, x.net ? rate(x.net.tx_bytes_per_sec) : "--", x.net ? "" : "muted");
    const lim = nearestLimit(x.racct);
    if (lim) {
      const div = document.createElement("div");
      div.className = "lim";
      const n = document.createElement("span");
      n.textContent = lim.resource;
      const v = document.createElement("span");
      v.textContent = `${racctAmount(lim.resource, lim.used)} of ${racctAmount(lim.resource, lim.limit)}`;
      div.append(n, miniBar(lim.used / lim.limit * 100, 80, 95), v);
      cell(tr, div);
    } else {
      // No RACCT (off, or budyk not root), or no limit on the jail.
      cell(tr, x.racct ? "no limit" : "--", "muted");
    }
    cell(tr, x.path || "", "muted");
  });
}

// A jail's RACCT resource nearest its limit: the largest share of one.
function nearestLimit(r) {
  if (!r || !r.limits) return null;
  let best = null;
  for (const [res, limit] of Object.entries(r.limits)) {
    if (!(limit > 0) || typeof r[res] !== "number") continue;
    if (!best || r[res] / limit > best.used / best.limit) best = { resource: res, used: r[res], limit };
  }
  return best;
}
// An amount of RACCT resource `res`, in its unit.
function racctAmount(res, v) {
  if (["memoryuse", "vmemoryuse", "swapuse"].includes(res)) return fmtBytes(v);
  if (res === "readbps" || res === "writebps") return fmtBytes(v) + "/s";
  if (res === "pcpu") return v.toFixed(0) + "%";
  return String(v);
}

// Alerts the rules raised: the latest from /api/alerts when the page
// opens, then each as the WebSocket brings it. Newest first; the rule
// names and messages are the rules', so they go in as text.
// Each alert once (by time and rule): the list is fetched again after
// every reconnect, for the alerts raised while the WebSocket was down,
// and after a new sign-in, which listed every alert twice.
const ALERTS_MAX = 20;
let alertList = [];
function addAlerts(arr) {
  if (!Array.isArray(arr) || arr.length === 0) return;
  const key = a => `${a.ts}|${a.rule}`;
  const seen = new Set(alertList.map(key));
  const fresh = arr.filter(a => !seen.has(key(a)));
  if (fresh.length === 0 && alertList.length > 0) return;
  alertList = alertList.concat(fresh)
    .sort((x, y) => Number(x.ts) - Number(y.ts)).slice(-ALERTS_MAX);
  $("alertsBox").classList.remove("hidden");
  const tb = $("alerts");
  tb.replaceChildren();
  const today = new Date().toDateString();
  for (const a of alertList.slice().reverse()) {
    const tr = document.createElement("tr");
    const ms = Number(a.ts) / 1e6;       // the date too, if not today's
    cell(tr, new Date(ms).toDateString() === today ? fmtClock(ms) : fmtClockDay(ms), "when");
    cell(tr, a.severity || "", a.severity || "");
    cell(tr, a.rule || "");
    cell(tr, a.message || "", "muted");
    tb.appendChild(tr);
  }
}

async function fetchAlerts() {
  try {
    const ar = await fetch("api/alerts", { credentials: "same-origin" });
    if (ar.ok) addAlerts((await ar.json()).alerts);
  } catch (_) {}
}

// The URLs are relative to the page: behind a reverse proxy under a path
// (/budyk/ -> budyk's /) "/api/..." went to the proxy's own /api.
let ws = null;
function closeWs() {
  if (!ws) return;
  const old = ws;
  ws = null;
  old.onclose = null;
  try { old.close(); } catch (_) {}
}
function openWs() {
  closeWs();                             // one stream per page, whatever called
  const u = new URL("api/ws", location.href);
  u.protocol = u.protocol === "https:" ? "wss:" : "ws:";
  setStatus("connecting WebSocket…");
  const sock = new WebSocket(u.href);
  ws = sock;
  sock.onopen    = () => { setStatus("live (WebSocket)"); fetchLevels(); fetchAlerts(); };
  sock.onmessage = (e) => {
    try {
      const doc = JSON.parse(e.data);
      if (doc.alerts) { addAlerts(doc.alerts); return; }
      const arr = doc.samples || [];
      // More than one sample: the catch-up on (re)connect, the newest
      // 300 of the hot buffer. The file-watch sparkline is drawn from
      // them (it started from one tick on every reload, and the
      // backfill from api/samples?last=1 held one sample).
      if (arr.length > 1) backfillFileWatch(arr.slice(0, -1));
      if (arr.length) {
        render(arr[arr.length - 1]);
        noteLive(arr);
        noteLiveDetail(arr[arr.length - 1].ts, doc.detail);
        redrawHistory();                 // the chart's newest points are these
      }
      renderDetail(doc.detail);
    } catch (_) { /* ignore parse errors */ }
  };
  // 1008: the session ended (logout, expiry) and the daemon dropped the
  // stream. A refused upgrade (401) closes with no code a page can see,
  // so a close asks /api/levels (small, and behind the login too) before
  // retrying: on 401 the page goes back to the login form instead of
  // "retrying" forever.
  sock.onclose   = async (e) => {
    if (sock !== ws) return;             // replaced: its successor carries on
    if (e.code !== 1008) {
      setStatus("disconnected, retrying in 2s…");
      const again = () => { if (sock === ws) openWs(); };
      try {
        const r = await fetch("api/levels", { credentials: "same-origin" });
        if (r.status !== 401) { setTimeout(again, 2000); return; }
      } catch (_) { setTimeout(again, 2000); return; }
    }
    ws = null;
    setStatus("session ended");
    showLogin();
  };
  sock.onerror   = () => { try { sock.close(); } catch (_) {} };
}

// --- Rule suggestions (spec §3.7.2) ------------------------------------
// The daemon runs `budyk suggest-rules --json` over the window asked
// (POST api/suggest) and the page asks how it went until it is done.
// Each rule can be edited, accepted or rejected; the accepted ones make
// a rules file to copy or download. Nothing is written to the daemon's
// rules: the operator adds them and reloads.
let suggItems = [], suggHeader = "", suggTimer = null, suggT0 = 0;

function wireSuggestions() {
  $("suggBtn").onclick = suggStart;
  $("suggCopy").onclick = suggCopy;
  $("suggSave").onclick = suggSave;
}

async function suggStart() {
  const win = $("suggWin").value;
  $("suggBtn").disabled = true;
  $("suggInfo").textContent = "reading the history…";
  suggT0 = Date.now();
  try {
    const r = await fetch(`api/suggest?window=${encodeURIComponent(win)}`,
                          { method: "POST", credentials: "same-origin" });
    if (r.status === 401) { $("suggBtn").disabled = false; return showLogin(); }
    // 409: a run is under way already (another page started it): its
    // result is the one shown.
    if (r.status !== 202 && r.status !== 409) {
      $("suggInfo").textContent = "cannot start: " + r.status + (await replySays(r));
      $("suggBtn").disabled = false;
      return;
    }
  } catch (e) {
    $("suggInfo").textContent = "cannot start: " + e;
    $("suggBtn").disabled = false;
    return;
  }
  suggPoll();
}

async function suggPoll() {
  clearTimeout(suggTimer);
  let s;
  try {
    const r = await fetch("api/suggest", { credentials: "same-origin" });
    if (r.status === 401) { $("suggBtn").disabled = false; return showLogin(); }
    s = await r.json();
  } catch (_) {
    suggTimer = setTimeout(suggPoll, 2000);
    return;
  }
  if (s.state === "running") {
    const secs = Math.round((Date.now() - suggT0) / 1000);
    $("suggInfo").textContent = `reading the history of the last ${s.window}… ${secs} s`;
    suggTimer = setTimeout(suggPoll, 700);
    return;
  }
  $("suggBtn").disabled = false;
  if (s.state === "failed") {
    $("suggInfo").textContent = "no suggestions: " + s.error;
  } else if (s.state === "done") {
    suggShow(s.result);
  }
}

function suggButton(label) {
  const b = document.createElement("button");
  b.textContent = label;
  return b;
}

function suggShow(res) {
  suggHeader = res.header || "";
  suggItems = (res.items || []).map((it) => ({ about: it.about, rule: it.rule === true,
                                               text: it.text, state: "" }));
  const n = suggItems.filter((it) => it.rule).length;
  $("suggInfo").textContent =
    `${n} rule${n === 1 ? "" : "s"} from ${res.samples} samples of the last ${res.window}`;
  const list = $("suggList");
  list.replaceChildren();
  for (const it of suggItems) {
    const card = document.createElement("div");
    card.className = "card";
    if (it.about) {
      const h = document.createElement("div");
      h.className = "about";
      h.textContent = it.about;
      card.append(h);
    }
    const body = it.text.replace(/\n+$/, "");
    if (!it.rule) {                       // comments alone: why there is no rule
      const pre = document.createElement("pre");
      pre.textContent = body;
      card.append(pre);
      list.append(card);
      continue;
    }
    const ta = document.createElement("textarea");
    ta.spellcheck = false;
    ta.value = body;
    ta.rows = Math.min(14, body.split("\n").length);
    ta.setAttribute("aria-label", "suggested rule for " + it.about);
    ta.oninput = () => { it.text = ta.value + "\n\n"; suggRebuild(); };
    const ctl = document.createElement("div");
    ctl.className = "ctl";
    const acc = suggButton("Accept"), rej = suggButton("Reject");
    const mark = () => {
      card.classList.toggle("accepted", it.state === "accepted");
      card.classList.toggle("rejected", it.state === "rejected");
      acc.classList.toggle("on", it.state === "accepted");
      rej.classList.toggle("on", it.state === "rejected");
      suggRebuild();
    };
    acc.onclick = () => { it.state = it.state === "accepted" ? "" : "accepted"; mark(); };
    rej.onclick = () => { it.state = it.state === "rejected" ? "" : "rejected"; mark(); };
    ctl.append(acc, rej);
    card.append(ta, ctl);
    list.append(card);
  }
  suggRebuild();
}

function suggRebuild() {
  const acc = suggItems.filter((it) => it.rule && it.state === "accepted");
  $("suggOut").classList.toggle("hidden", acc.length === 0);
  $("suggText").value = acc.length ? suggHeader + acc.map((it) => it.text).join("") : "";
  $("suggCopied").textContent = "";
}

async function suggCopy() {
  const t = $("suggText");
  try {
    // The clipboard API is a secure context's (https, localhost); a
    // dashboard on a LAN address over http has the older way.
    if (navigator.clipboard && window.isSecureContext) {
      await navigator.clipboard.writeText(t.value);
    } else {
      t.select();
      if (!document.execCommand("copy")) throw new Error("refused");
    }
    $("suggCopied").textContent = "copied";
  } catch (_) {
    t.select();
    $("suggCopied").textContent = "selected: copy it with Ctrl-C";
  }
}

function suggSave() {
  const url = URL.createObjectURL(new Blob([$("suggText").value], { type: "text/plain" }));
  const a = document.createElement("a");
  a.href = url;
  a.download = "suggested-rules.lua";
  document.body.append(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

async function start() {
  $("host").textContent = location.host;
  // The host's own name, from /api/health (no login needed).
  try {
    const hr = await fetch("api/health");
    const h = hr.ok ? await hr.json() : {};
    if (h.hostname) {
      $("host").textContent = `${h.hostname} · ${location.host}`;
      document.title = `${h.hostname} — budyk`;
    }
    $("signOut").classList.toggle("hidden", h.auth !== true);
  } catch (_) {}
  // Probe auth via /api/samples so the path also covers token expiry.
  const r = await fetch("api/samples?last=1", { credentials: "same-origin" });
  if (r.status === 401) return showLogin();
  if (!r.ok) {
    $("loginErr").textContent = "Server returned " + r.status + (await replySays(r));
    return showLogin();
  }
  showDash();
  await fetchLevels();
  await fetchAlerts();
  // Wire the history chart (independent of the live WS feed); it loads
  // once the catch-up sample has given the server's clock.
  wireHistoryControls();
  wireSuggestions();
  // Render the newest sample first, then go live: the WebSocket's
  // catch-up frame backfills the file-watch sparkline (onmessage).
  try {
    const doc = await r.json();
    const arr = doc.samples || [];
    if (arr.length) render(arr[arr.length - 1]);
    renderDetail(doc.detail);
  } catch (_) {}
  loadHistory();
  openWs();
}

// The file-watch sparkline from the samples before the one render()
// draws next (which pushes its own value): the newest FW_HIST_MAX of
// them, in order.
function backfillFileWatch(arr) {
  fileWatchHist = [];
  for (const s of arr.slice(-FW_HIST_MAX)) {
    if (s.file_watch?.present) {
      fileWatchHist.push(s.file_watch.events_this_tick ?? 0);
    }
  }
}

document.addEventListener("DOMContentLoaded", start);
$("pw")?.addEventListener("keydown", (e) => { if (e.key === "Enter") doLogin(); });
</script>
</body>
</html>
)BUDYK";

const size_t kSpaIndexHtmlLen = std::strlen(kSpaIndexHtml);

} // namespace budyk
