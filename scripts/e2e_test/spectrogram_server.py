"""VoiceStick 调试音频频谱分析页：本地小服务 + 浏览器交互式频谱/波形调试。

用法：
    python scripts/e2e_test/spectrogram_server.py [--port 8765] [--dir PATH] [--no-browser]

- 自动读取 config.toml 的 debug_audio_dir（Windows %APPDATA%\\VoiceStick，macOS ~/Library/Application Support/VoiceStick；--dir 可覆盖）
- 浏览器打开 http://127.0.0.1:8765 ，左侧选会话，右侧频谱图 + 波形图联动
- 交互：滚轮缩放时间轴、拖动平移、悬停读数（时间/频率/dB）、点击或空格播放
- 「对比模式」：把设备录音（A）与电脑麦克风（B）上下双轨同框对比，共享时间轴/缩放/播放游标；
  「录制电脑麦克风」现场抓主机麦（服务端 ffmpeg avfoundation / dshow）落盘为对比 B 路；
  页面并排给出客观指标（RMS/语音 RMS/峰值/起始静音；.ogg 另给 Opus 帧比例），
  以及跨轨的「时基比 A/B」——对齐后取两轨同时有声窗的中位 F0 比值：≈1.000=无速度差，
  k≠1 ⇒ A 相对 B 快 k 倍、滞后以 (k−1)×1000 ms/s 累积——把「速度/时基差」与「拾音前端/编码」分开；
  与 scripts/e2e_test/compare_mic_ab.py 同一方法论。
  对齐：勾「自动对齐」按两轨内容的对数能量包络互相关估计时延并填入「B 延迟」（正=B 向右/延后，
  负=向左/提前），显示轴恒等于 A 的文件时间，可手动微调。用互相关而非「首个越阈帧」——虚拟声卡
  （NDI Audio 等）本底噪声高，绝对门限会被噪声地板提前触发得出虚假的语音起点，导致对齐差 600ms+。

纯标准库实现，无第三方依赖（现场录主机麦需系统已装 ffmpeg，缺失时该按钮报错、其余功能不受影响）。
页面（HTML/JS）内嵌在本文件中，单文件可分 发。音频解码与 STFT 全部在浏览器内完成（Web Audio + JS FFT）。
"""

from __future__ import annotations

import argparse
import datetime
import http.server
import json
import os
import re
import subprocess
import sys
import threading
import wave
import webbrowser
from pathlib import Path
from shutil import which

PAGE = r"""<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<title>VoiceStick 频谱调试</title>
<style>
  :root { --bg:#14161a; --panel:#1d2026; --fg:#cfd3da; --dim:#7d838d; --accent:#4da3ff; }
  * { box-sizing: border-box; }
  [hidden] { display:none !important; }
  body { margin:0; background:var(--bg); color:var(--fg); font:13px/1.4 "Segoe UI",sans-serif; height:100vh; display:flex; flex-direction:column; }
  #app { display:flex; flex:1; min-height:0; }
  aside { width:280px; min-width:280px; background:var(--panel); border-right:1px solid #2b2f36; display:flex; flex-direction:column; }
  aside header { padding:10px 12px; display:flex; justify-content:space-between; align-items:center; border-bottom:1px solid #2b2f36; }
  aside header b { font-size:14px; }
  #refresh { background:#2b3038; color:var(--fg); border:1px solid #3a404a; border-radius:4px; padding:3px 10px; cursor:pointer; }
  #refresh:hover { border-color:var(--accent); }
  #sessions { list-style:none; margin:0; padding:0; overflow-y:auto; flex:1; }
  #sessions li { padding:7px 12px; cursor:pointer; border-bottom:1px solid #23272e; }
  #sessions li:hover { background:#262b33; }
  #sessions li.active { background:#24405e; }
  #sessions .name { display:block; white-space:nowrap; overflow:hidden; text-overflow:ellipsis; }
  #sessions .meta { color:var(--dim); font-size:11px; }
  #sessions .badge { margin-left:6px; color:var(--accent); font-weight:700; }
  main { flex:1; display:flex; flex-direction:column; min-width:0; }
  #toolbar { padding:8px 12px; background:var(--panel); border-bottom:1px solid #2b2f36; display:flex; gap:12px; align-items:center; flex-wrap:wrap; }
  #toolbar .fname { font-weight:600; }
  #toolbar label { color:var(--dim); }
  #toolbar select, #toolbar button, #toolbar input[type=number] { background:#2b3038; color:var(--fg); border:1px solid #3a404a; border-radius:4px; padding:3px 8px; cursor:pointer; }
  #toolbar input[type=number] { cursor:text; }
  #play { min-width:56px; }
  .grp { display:inline-flex; gap:6px; align-items:center; }
  .chk { display:inline-flex; gap:5px; align-items:center; color:var(--fg); }
  #metrics { padding:6px 12px; background:var(--panel); border-bottom:1px solid #2b2f36; overflow-x:auto; }
  #metrics table { border-collapse:collapse; font:12px/1.3 "Segoe UI",sans-serif; font-variant-numeric:tabular-nums; }
  #metrics th, #metrics td { padding:2px 16px 2px 0; text-align:right; white-space:nowrap; }
  #metrics th:first-child, #metrics td:first-child { text-align:left; color:var(--dim); }
  #metrics .hdr { color:var(--fg); font-weight:600; text-align:right; }
  #metrics .warn { color:#ffb454; }
  #canvases { flex:1; display:flex; flex-direction:column; min-height:0; position:relative; }
  .track { flex:1; display:flex; flex-direction:column; min-height:0; }
  .track + .track { border-top:2px solid #3a404a; }
  .track .thead { display:none; padding:1px 8px; font-size:11px; color:var(--dim); background:#191c21; }
  #canvases.compare .thead { display:block; }
  .track .spec { flex:3; width:100%; min-height:0; cursor:crosshair; }
  .track .wave { flex:1; width:100%; min-height:0; cursor:crosshair; border-top:1px solid #2b2f36; }
  #status { padding:5px 12px; background:var(--panel); border-top:1px solid #2b2f36; color:var(--dim); font-variant-numeric:tabular-nums; }
  #err { color:#ff7b72; padding:4px 12px; display:none; }
  canvas { display:block; }
</style>
</head>
<body>
<div id="app">
  <aside>
    <header><b>调试会话</b><button id="refresh">刷新</button></header>
    <ul id="sessions"></ul>
  </aside>
  <main>
    <div id="toolbar">
      <label class="chk"><input type="checkbox" id="compare">对比模式</label>
      <span class="grp" id="laneTarget" hidden>
        载入到
        <label class="chk"><input type="radio" name="lane" value="A" checked>A</label>
        <label class="chk"><input type="radio" name="lane" value="B">B</label>
      </span>
      <span class="grp" id="capBox" hidden>
        <select id="capDevice" title="主机麦克风设备"></select>
        <input type="number" id="capSecs" value="5" min="1" max="60" style="width:54px" title="录音秒数">s
        <button id="capBtn">录制电脑麦</button>
      </span>
      <span class="grp" id="alignBox" hidden>
        <label class="chk" title="按两轨内容（对数能量包络互相关）自动估计并填入 B 延迟"><input type="checkbox" id="align">自动对齐</label>
        <label title="B 相对显示时间轴（=A 的文件时间）平移的毫秒数；正=向右/延后，负=向左/提前">B 延迟 <input type="number" id="offsetB" value="0" step="10" style="width:70px">ms</label>
      </span>
      <span class="fname" id="fname">（选择左侧会话）</span>
      <span id="dur"></span>
      <button id="play">播放</button>
      <button id="zoomreset">重置缩放</button>
      <label>频宽 <select id="frange">
        <option value="2500">0–2.5k</option>
        <option value="8000" selected>0–8k</option>
        <option value="0">全频</option>
      </select></label>
      <label>对比度 <input type="range" id="contrast" min="40" max="120" value="90" style="vertical-align:middle"></label>
    </div>
    <div id="err"></div>
    <div id="metrics" hidden></div>
    <div id="canvases">
      <div class="track" id="trackA">
        <div class="thead">A<span class="tname"></span></div>
        <canvas class="spec" data-lane="A"></canvas>
        <canvas class="wave" data-lane="A"></canvas>
      </div>
      <div class="track" id="trackB" hidden>
        <div class="thead">B<span class="tname"></span></div>
        <canvas class="spec" data-lane="B"></canvas>
        <canvas class="wave" data-lane="B"></canvas>
      </div>
    </div>
    <div id="status">—</div>
  </main>
</div>
<audio id="playerA" preload="auto"></audio>
<audio id="playerB" preload="auto"></audio>
<script>
"use strict";
// ================= 常量 / 状态 =================
const WIN = 2048, HOP = 512;              // STFT 窗长 / 步长（帧）
const WIN_CENTER_FRAMES = (WIN / 2) / HOP; // 窗中心相对帧起点的偏移（=2 帧 64ms），绘制频谱时用于对齐波形
const FRAME_SECONDS = 0.04;               // 固件 Opus 帧长（audio_pipeline AUDIO_FRAME_MS=40）
const $ = id => document.getElementById(id);

function newLane(key) {
  return {
    key,
    name: null, pcm: null, sampleRate: 16000, duration: 0,
    spec: null, frames: 0, bins: 0,
    player: $(key === "A" ? "playerA" : "playerB"),
    specCv: document.querySelector(`#track${key} .spec`),
    waveCv: document.querySelector(`#track${key} .wave`),
    blobUrl: null,
    offset: 0,          // 显示时间 = 文件时间 + offset（秒）；B 的对齐平移量（正=向右/延后）
    metrics: null, framesCount: null, frameRatio: null,
  };
}
const S = {
  lanes: { A: newLane("A"), B: newLane("B") },
  compare: false, target: "A",
  viewStart: 0, viewLen: 0,   // 视口（标签栏共用；单位=帧，两轨共用同一帧率）
  fmax: 8000, dynRange: 90,
  sampleRate: 16000,
  playing: false, hover: null,
};
const specCv = S.lanes.A.specCv;  // 兼容旧引用（悬停/绘制走 lane 参数）

let audioCtx = null;
function getCtx() {
  if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
  return audioCtx;
}
// 统一重采样到 16k：Opus 每路解码为 48k、主机麦 wav 为 16k，两轨必须同率才能共享时间轴。
async function decodePcm(buf) {
  const decoded = await getCtx().decodeAudioData(buf.slice(0));
  if (Math.abs((decoded.sampleRate || S.sampleRate) - S.sampleRate) < 1) {
    return { pcm: decoded.getChannelData(0), duration: decoded.duration, sampleRate: S.sampleRate };
  }
  const target = Math.max(1, Math.ceil(decoded.duration * S.sampleRate));
  const off = new OfflineAudioContext(1, target, S.sampleRate);
  const src = off.createBufferSource();
  src.buffer = decoded; src.connect(off.destination); src.start();
  const rendered = await off.startRendering();
  return { pcm: rendered.getChannelData(0), duration: rendered.duration, sampleRate: S.sampleRate };
}
function showErr(msg) {
  const el = $("err");
  el.style.display = msg ? "block" : "none";
  el.textContent = msg || "";
}
function escapeHtml(s) {
  return String(s).replace(/[&<>"']/g, c => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
}
function loadedLanes() { return ["A", "B"].map(k => S.lanes[k]).filter(l => l.pcm); }
function primaryLane() { return S.lanes.A.pcm ? S.lanes.A : (S.lanes.B.pcm ? S.lanes.B : null); }
function maxFrames() {
  let m = 0;
  for (const k of ["A", "B"]) if (S.lanes[k].spec) m = Math.max(m, S.lanes[k].frames);
  return m;
}
// B 相对显示轴的平移量（帧）。语义：显示时间 = 文件时间 + offset ⇒ 文件帧 = 显示帧 − offsetFrames。
function offsetFrames(lane) { return lane.offset * S.sampleRate / HOP; }
function xToTime(x, w) { return (S.viewStart + (x / w) * S.viewLen) * HOP / S.sampleRate; }
function timeToX(t, w) { return ((t * S.sampleRate / HOP) - S.viewStart) / S.viewLen * w; }

// ================= FFT（radix-2 迭代） =================
function makeFFT(n) {
  const rev = new Uint32Array(n);
  for (let i = 0; i < n; i++) {
    rev[i] = (rev[i >> 1] >> 1) | ((i & 1) ? n >> 1 : 0);
  }
  const cosT = new Float32Array(n / 2), sinT = new Float32Array(n / 2);
  for (let i = 0; i < n / 2; i++) {
    cosT[i] = Math.cos(-2 * Math.PI * i / n);
    sinT[i] = Math.sin(-2 * Math.PI * i / n);
  }
  return { n, rev, cosT, sinT };
}
function fftRadix2(tbl, re, im) {
  const n = tbl.n, rev = tbl.rev, cosT = tbl.cosT, sinT = tbl.sinT;
  for (let i = 0; i < n; i++) {
    if (i < rev[i]) {
      const tr = re[i], ti = im[i];
      re[i] = re[rev[i]]; im[i] = im[rev[i]];
      re[rev[i]] = tr; im[rev[i]] = ti;
    }
  }
  for (let size = 2; size <= n; size <<= 1) {
    const half = size >> 1, step = n / size;
    for (let i = 0; i < n; i += size) {
      for (let j = i, k = 0; j < i + half; j++, k += step) {
        const l = j + half;
        const xr = re[l] * cosT[k] - im[l] * sinT[k];
        const xi = re[l] * sinT[k] + im[l] * cosT[k];
        re[l] = re[j] - xr; im[l] = im[j] - xi;
        re[j] += xr; im[j] += xi;
      }
    }
  }
}

// ================= magma 色图（控制点插值 256 级） =================
const MAGMA_STOPS = [
  [0.00, [0, 0, 4]], [0.15, [28, 16, 68]], [0.35, [79, 18, 123]],
  [0.55, [182, 54, 121]], [0.75, [251, 137, 97]], [0.90, [254, 194, 135]],
  [1.00, [252, 253, 245]],
];
const LUT = new Uint8Array(256 * 3);
for (let i = 0; i < 256; i++) {
  const t = i / 255;
  let a = MAGMA_STOPS[0], b = MAGMA_STOPS[MAGMA_STOPS.length - 1];
  for (let s = 0; s < MAGMA_STOPS.length - 1; s++) {
    if (t >= MAGMA_STOPS[s][0] && t <= MAGMA_STOPS[s + 1][0]) { a = MAGMA_STOPS[s]; b = MAGMA_STOPS[s + 1]; break; }
  }
  const f = (t - a[0]) / Math.max(1e-9, b[0] - a[0]);
  for (let c = 0; c < 3; c++) LUT[i * 3 + c] = Math.round(a[1][c] + (b[1][c] - a[1][c]) * f);
}

// ================= 会话列表 =================
async function loadSessions() {
  const res = await fetch("/api/sessions", { cache: "no-store" });
  const list = await res.json();
  renderList(list);
}
function renderList(list) {
  const ul = $("sessions");
  ul.innerHTML = "";
  for (const it of list) {
    const li = document.createElement("li");
    li.dataset.name = it.name;
    const kb = (it.size / 1024).toFixed(1);
    li.innerHTML = `<span class="name">${escapeHtml(it.name)}<span class="badge"></span></span>`
      + `<span class="meta">${escapeHtml(it.mtime)} · ${kb} KB</span>`;
    li.onclick = () => loadLane(S.compare ? S.target : "A", it.name);
    ul.appendChild(li);
  }
  markListBadges();
}
function markListBadges() {
  document.querySelectorAll("#sessions li").forEach(li => {
    const name = li.dataset.name;
    const badges = [];
    if (S.lanes.A.name === name) badges.push("A");
    if (S.lanes.B.name === name) badges.push("B");
    const b = li.querySelector(".badge");
    if (b) { b.textContent = badges.join(""); b.style.display = badges.length ? "" : "none"; }
    li.classList.toggle("active", badges.length > 0);
  });
}
$("refresh").onclick = () => loadSessions();

// ================= 加载与 STFT =================
async function loadLane(key, name) {
  const lane = S.lanes[key];
  showErr(null);
  try {
    const buf = await (await fetch("/api/audio?name=" + encodeURIComponent(name))).arrayBuffer();
    if (lane.blobUrl) URL.revokeObjectURL(lane.blobUrl);
    lane.blobUrl = URL.createObjectURL(new Blob([buf], { type: name.toLowerCase().endsWith(".wav") ? "audio/wav" : "audio/ogg" }));
    lane.player.src = lane.blobUrl;
    const dec = await decodePcm(buf);
    lane.name = name;
    lane.pcm = dec.pcm;
    lane.sampleRate = dec.sampleRate;
    lane.duration = dec.duration;
    await computeSpectrogram(lane);
    lane.metrics = computeMetrics(lane);
    lane.framesCount = null; lane.frameRatio = null;
    if (name.toLowerCase().endsWith(".ogg")) {
      try {
        const j = await (await fetch("/api/frames?name=" + encodeURIComponent(name))).json();
        if (j && j.frames != null) {
          lane.framesCount = j.frames;
          lane.frameRatio = lane.duration > 0 ? (j.frames * FRAME_SECONDS) / lane.duration : null;
        }
      } catch (_) { /* 帧统计失败不阻断 */ }
    }
    if (!S.viewLen) resetView(); else clampView();
    if ($("align").checked) applyAlign();
    updateUI();
    drawAll();
  } catch (e) {
    showErr((key === "B" ? "B " : "") + "加载失败: " + e.message);
  }
}

async function computeSpectrogram(lane) {
  const pcm = lane.pcm;
  const frames = Math.max(1, Math.floor((pcm.length - WIN) / HOP) + 1);
  const bins = WIN / 2;
  const tbl = makeFFT(WIN);
  const hann = new Float32Array(WIN);
  for (let i = 0; i < WIN; i++) hann[i] = 0.5 * (1 - Math.cos(2 * Math.PI * i / WIN));
  const re = new Float32Array(WIN), im = new Float32Array(WIN);
  const spec = new Float32Array(frames * bins);
  let maxDb = -Infinity;
  for (let f = 0; f < frames; f++) {
    const off = f * HOP;
    for (let i = 0; i < WIN; i++) { re[i] = (off + i < pcm.length ? pcm[off + i] : 0) * hann[i]; im[i] = 0; }
    fftRadix2(tbl, re, im);
    for (let b = 0; b < bins; b++) {
      const mag = Math.sqrt(re[b] * re[b] + im[b] * im[b]) / WIN;
      const db = 20 * Math.log10(mag + 1e-9);
      spec[f * bins + b] = db;
      if (db > maxDb) maxDb = db;
    }
    if (f % 60 === 59) { $("status").textContent = `计算频谱… ${f + 1}/${frames}`; await new Promise(r => setTimeout(r)); }
  }
  // 归一化：最大值 = 0dB
  for (let i = 0; i < spec.length; i++) spec[i] -= maxDb;
  lane.spec = spec; lane.frames = frames; lane.bins = bins;
  $("status").textContent = "—";
}

// ================= 客观指标（口径同 compare_mic_ab.py） =================
function computeMetrics(lane) {
  const pcm = lane.pcm, sr = lane.sampleRate, n = pcm.length;
  if (!n) return null;
  let sumSq = 0, peak = 0;
  for (let i = 0; i < n; i++) { const v = pcm[i]; sumSq += v * v; const a = v < 0 ? -v : v; if (a > peak) peak = a; }
  const rms = Math.sqrt(sumSq / n);
  const win = Math.max(1, Math.round(sr * 0.02));       // 20ms 窗
  const TH = Math.pow(10, -45 / 20);                    // -45 dBFS（线性 RMS 门限）
  let actSum = 0, actN = 0, lead = null;
  for (let s = 0; s + win <= n; s += win) {
    let ss = 0;
    for (let i = s; i < s + win; i++) ss += pcm[i] * pcm[i];
    const r = Math.sqrt(ss / win);
    if (r > TH) { actSum += r * r; actN++; if (lead === null) lead = s / sr * 1000; }
  }
  return {
    duration: lane.duration,
    rmsDb: 20 * Math.log10(rms + 1e-9),
    activeDb: actN ? 10 * Math.log10(actSum / actN) : null,
    peakDb: 20 * Math.log10(peak + 1e-9),
    leadMs: lead,
  };
}
function fmtNum(v, digits, suffix) {
  return (v == null || !isFinite(v)) ? "—" : v.toFixed(digits) + (suffix || "");
}
function ratioCell(lane) {
  if (lane.frameRatio == null) return "—";
  const txt = lane.frameRatio.toFixed(3);
  return lane.frameRatio < 0.97 ? `<span class="warn" title="明显 <1：疑似丢帧/截尾">${txt}</span>` : txt;
}

// ================= 时基比（速度差）估计 =================
// 对齐后取两轨「同时有声」的窗，各用「归一化自相关(NCC)+抛物线插值(亚样本)」估 F0，
// 取 F0_A/F0_B 的中位数：比值≈1.000 ⇒ 两路时基一致（无速度差）；比值 k≠1 ⇒ A 相对 B
// 快 k 倍，滞后以 (k−1)×1000 ms/s 累积。
// 关键实现口径（数值验证过，勿退化为朴素 s/ss 自相关——那样比值抖动 ±7%，结论忽正忽负）：
//   ① NCC 归一化 s/√(ss·q)：消除窗内能量差异带来的幅值偏差；
//   ② 抛物线插值最佳峰：lag 是整数样本，不插值 F0 量化误差达 ±1/(2·lag)；
//   ③ 取「首个 ≥0.9×bestR 的局部峰」而非全局最大：抑制倍频/半频错误峰。
// 为何不用「能量包络互相关的分段 lag 斜率」：双麦频响/本底噪声差异下会产生虚假漂移
//（曾据此误判 A 快 10%）；该法在窄搜索窗下也测不出大漂移。F0 比值法自比对=1.0000 无偏。
function f0At(pcm, sr, idx, winN, minLag, maxLag) {
  if (idx < 0 || idx + winN > pcm.length) return null;
  let mean = 0;
  for (let i = 0; i < winN; i++) mean += pcm[idx + i];
  mean /= winN;
  const x = new Float64Array(winN);
  let ss = 0;
  for (let i = 0; i < winN; i++) { const v = pcm[idx + i] - mean; x[i] = v; ss += v * v; }
  if (ss <= 1e-9) return null;
  const r = new Float64Array(maxLag + 2);
  for (let lag = minLag; lag <= maxLag; lag++) {
    let s = 0, q = 0;
    const m = winN - lag;
    for (let i = 0; i < m; i++) { s += x[i] * x[i + lag]; q += x[i + lag] * x[i + lag]; }
    r[lag] = s / Math.sqrt(ss * q + 1e-12);
  }
  let best = minLag, bestR = -2;
  for (let lag = minLag; lag <= maxLag; lag++) if (r[lag] > bestR) { bestR = r[lag]; best = lag; }
  if (bestR < 0.5) return null;                                     // 无周期 / 置信不足
  for (let lag = minLag + 1; lag < best; lag++) {
    if (r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1] && r[lag] >= 0.9 * bestR) { best = lag; break; }
  }
  const y0 = r[best - 1] || 0, y1 = r[best], y2 = r[best + 1] || 0;
  const d = y0 - 2 * y1 + y2;
  const o = Math.abs(d) > 1e-12 ? 0.5 * (y0 - y2) / d : 0;         // 抛物线顶点偏移
  const lagF = best + Math.max(-0.5, Math.min(0.5, o));
  return { f0: sr / lagF, rms: Math.sqrt(ss / winN) };
}
function timebaseRatio(A, B) {
  const sr = A.sampleRate;
  if (!A.pcm || !B.pcm || sr !== B.sampleRate) return null;
  const winN = Math.round(sr * 0.064), hopN = Math.round(sr * 0.032); // 64ms 窗、50% 重叠
  const minLag = Math.floor(sr / 400), maxLag = Math.ceil(sr / 70); // 70–400 Hz 基频范围
  const offS = Math.round(B.offset * sr);   // 显示时间=文件时间+offset ⇒ B 样本 = A 样本 − offS
  const aN = A.pcm.length, bN = B.pcm.length;
  const ratios = [];
  let sumA = 0, sumB = 0, n = 0;
  for (let i = 0; i + winN <= aN; i += hopN) {
    const j = i - offS;
    if (j < 0 || j + winN > bN) continue;   // 两轨未重叠区不计
    const fa = f0At(A.pcm, sr, i, winN, minLag, maxLag);
    if (!fa || fa.rms < 1e-3) continue;
    const fb = f0At(B.pcm, sr, j, winN, minLag, maxLag);
    if (!fb || fb.rms < 1e-3) continue;      // 仅取两轨「同时有声」窗
    ratios.push(fa.f0 / fb.f0);
    sumA += fa.f0; sumB += fb.f0; n++;
  }
  if (n < 8) return { n, ratio: null };      // 匹配窗太少，不可信
  ratios.sort((p, q) => p - q);
  return { n, ratio: ratios[n >> 1], f0A: sumA / n, f0B: sumB / n };
}
function timebaseCell(a, b) {
  if (!a.pcm || !b.pcm) return "—";
  const tb = timebaseRatio(a, b);
  if (!tb) return "—";
  if (tb.ratio == null) return `<span title="对齐后同时有声的匹配窗不足（n=${tb.n}）：请先勾「自动对齐」">—</span>`;
  const drift = (tb.ratio - 1) * 1000;
  const bad = Math.abs(tb.ratio - 1) > 0.01;
  const title = `对齐后同时有声窗 n=${tb.n}；中位 F0 A=${tb.f0A.toFixed(1)} Hz、B=${tb.f0B.toFixed(1)} Hz。`
    + ` 1.000=两路时基一致（无速度差）；k≠1 ⇒ A 相对 B 快 k 倍、滞后以 (k−1)×1000 ms/s 累积。`;
  return `<span class="${bad ? "warn" : ""}" title="${escapeHtml(title)}">${tb.ratio.toFixed(3)}</span>`
    + ` <span style="color:var(--dim)" title="${escapeHtml(title)}">漂移 ${drift >= 0 ? "+" : ""}${drift.toFixed(1)} ms/s · n=${tb.n}</span>`;
}
function renderMetrics() {
  const box = $("metrics");
  if (!S.compare) { box.hidden = true; box.innerHTML = ""; return; }
  box.hidden = false;
  const a = S.lanes.A, b = S.lanes.B;
  const c = (lane, fn) => lane.metrics ? fn(lane.metrics) : "—";
  const rows = [
    ["文件", a.name ? escapeHtml(a.name) : "—", b.name ? escapeHtml(b.name) : "—"],
    ["时长", a.pcm ? fmtNum(a.duration, 2, " s") : "—", b.pcm ? fmtNum(b.duration, 2, " s") : "—"],
    ["RMS", c(a, m => fmtNum(m.rmsDb, 1, " dBFS")), c(b, m => fmtNum(m.rmsDb, 1, " dBFS"))],
    ["语音 RMS", c(a, m => fmtNum(m.activeDb, 1, " dBFS")), c(b, m => fmtNum(m.activeDb, 1, " dBFS"))],
    ["峰值", c(a, m => fmtNum(m.peakDb, 1, " dBFS")), c(b, m => fmtNum(m.peakDb, 1, " dBFS"))],
    ["起始静音", c(a, m => fmtNum(m.leadMs, 0, " ms")), c(b, m => fmtNum(m.leadMs, 0, " ms"))],
    ["Opus 帧比例", ratioCell(a), ratioCell(b)],
    ["时基比 A/B", timebaseCell(a, b), null],
  ];
  let html = '<table><tr><th></th><th class="hdr">A · 设备</th><th class="hdr">B · 电脑</th></tr>';
  for (const [k, va, vb] of rows) {
    html += vb === null
      ? `<tr><td>${k}</td><td colspan="2">${va}</td></tr>`
      : `<tr><td>${k}</td><td>${va}</td><td>${vb}</td></tr>`;
  }
  html += "</table>";
  box.innerHTML = html;
}

// ================= 渲染 =================
function fitCanvas(cv) {
  const r = cv.getBoundingClientRect();
  const dpr = window.devicePixelRatio || 1;
  const w = Math.max(1, Math.round(r.width * dpr)), h = Math.max(1, Math.round(r.height * dpr));
  if (cv.width !== w || cv.height !== h) { cv.width = w; cv.height = h; }
  return { w, h, dpr };
}
function fmaxHz() { return S.fmax > 0 ? Math.min(S.fmax, S.sampleRate / 2) : S.sampleRate / 2; }

function drawSpec(lane) {
  const cv = lane.specCv;
  if (!cv) return;
  const { w, h } = fitCanvas(cv);
  const ctx = cv.getContext("2d");
  if (!lane.spec) { ctx.clearRect(0, 0, w, h); return; }
  const bins = lane.bins;
  const hzPerBin = lane.sampleRate / 2 / bins;
  const binTop = Math.min(bins, Math.ceil(fmaxHz() / hzPerBin));
  const v0 = Math.floor(S.viewStart), vlen = Math.max(1, Math.ceil(S.viewLen));
  const offF = offsetFrames(lane);
  const off = document.createElement("canvas");
  off.width = vlen; off.height = binTop;
  const octx = off.getContext("2d");
  const img = octx.createImageData(vlen, binTop);
  const dr = S.dynRange;
  for (let x = 0; x < vlen; x++) {
    // 显示列 → 文件帧：显示时间 = 文件时间 + offset，且 STFT 帧画在窗中心（−WIN_CENTER_FRAMES），
    // 否则热力图相对波形提前约 64ms。越界列 inRange=false → 置黑（不重标定）。
    const f = Math.round(v0 + x - offF - WIN_CENTER_FRAMES);
    const inRange = f >= 0 && f < lane.frames;
    for (let y = 0; y < binTop; y++) {
      const b = binTop - 1 - y;  // 低频在下
      let t = 0;
      if (inRange) {
        const db = lane.spec[f * bins + b];
        t = (db + dr) / dr;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
      }
      const li = (t * 255) | 0, p = (y * vlen + x) * 4;
      img.data[p] = LUT[li * 3]; img.data[p + 1] = LUT[li * 3 + 1]; img.data[p + 2] = LUT[li * 3 + 2]; img.data[p + 3] = 255;
    }
  }
  octx.putImageData(img, 0, 0);
  ctx.imageSmoothingEnabled = true;
  ctx.clearRect(0, 0, w, h);
  ctx.drawImage(off, 0, 0, w, h);
  drawScale(ctx, w, h, hzPerBin, binTop);
  drawPlayCursor(ctx, cv, w, h);
  drawHover(ctx, cv, w, h, hzPerBin, binTop, lane);
}

function drawScale(ctx, w, h, hzPerBin, binTop) {
  const dpr = window.devicePixelRatio || 1;
  ctx.save();
  ctx.font = `${10 * dpr}px monospace`;
  ctx.fillStyle = "rgba(255,255,255,0.65)";
  ctx.strokeStyle = "rgba(255,255,255,0.18)";
  ctx.lineWidth = dpr;
  // 频率刻度（每 1kHz）
  const fTop = binTop * hzPerBin;
  for (let f = 1000; f < fTop; f += 1000) {
    const y = h - (f / fTop) * h;
    ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
    ctx.fillText((f / 1000) + "k", 4 * dpr, y - 2 * dpr);
  }
  // 时间刻度（显示时间；已被对齐偏移折进去）
  const secPerFrame = HOP / S.sampleRate;
  const span = S.viewLen * secPerFrame;
  const step = pickStep(span / 6);
  const t0 = S.viewStart * secPerFrame;
  for (let t = Math.ceil(t0 / step) * step; t < t0 + span; t += step) {
    const x = ((t - t0) / span) * w;
    ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke();
    ctx.fillText(t.toFixed(step < 1 ? 2 : 1) + "s", x + 3 * dpr, h - 4 * dpr);
  }
  ctx.restore();
}
function pickStep(target) {
  const steps = [0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 30, 60];
  for (const s of steps) if (s >= target) return s;
  return 60;
}

function drawWave(lane) {
  const cv = lane.waveCv;
  if (!cv) return;
  const { w, h } = fitCanvas(cv);
  const ctx = cv.getContext("2d");
  ctx.clearRect(0, 0, w, h);
  if (!lane.pcm) return;
  const secPerFrame = HOP / S.sampleRate;
  const span = S.viewLen * secPerFrame;
  const t0 = S.viewStart * secPerFrame - lane.offset;   // 该轨文件时间起点（显示时间 = 文件时间 + offset）
  const sr = lane.sampleRate, total = lane.pcm.length;
  const mid = h / 2;
  ctx.strokeStyle = "#4da3ff";
  ctx.lineWidth = Math.max(1, (window.devicePixelRatio || 1));
  ctx.beginPath();
  // 逐显示列直接映射到文件样本（同 drawSpec：越界列跳过，绝不按截断后的范围重算每像素样本数，
  // 否则视口一超出文件（B 有偏移 / 两轨不等长）波形就被横向重标定、与频谱坐标不一致）。
  for (let x = 0; x < w; x++) {
    let a = Math.floor((t0 + (x / w) * span) * sr);
    let b = Math.ceil((t0 + ((x + 1) / w) * span) * sr);
    if (b <= a) b = a + 1;
    if (b <= 0 || a >= total) continue;   // 该列完全落在文件之外
    if (a < 0) a = 0;
    if (b > total) b = total;
    let mn = 1, mx = -1;
    for (let i = a; i < b; i++) { const v = lane.pcm[i]; if (v < mn) mn = v; if (v > mx) mx = v; }
    ctx.moveTo(x + 0.5, mid - mx * mid * 0.92);
    ctx.lineTo(x + 0.5, mid - mn * mid * 0.92 + 1);
  }
  ctx.stroke();
  // 0 线
  ctx.strokeStyle = "rgba(255,255,255,0.18)";
  ctx.beginPath(); ctx.moveTo(0, mid); ctx.lineTo(w, mid); ctx.stroke();
  drawPlayCursor(ctx, cv, w, h);
}

function drawPlayCursor(ctx, cv, w, h) {
  if (!S.playing) return;
  const x = timeToX(displayTime(), w);
  if (x < 0 || x > w) return;
  ctx.save();
  ctx.strokeStyle = "rgba(255,80,80,0.9)";
  ctx.lineWidth = Math.max(1, window.devicePixelRatio || 1);
  ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke();
  ctx.restore();
}

function drawHover(ctx, cv, w, h, hzPerBin, binTop, lane) {
  if (!S.hover || S.hover.canvas !== cv || !lane.spec) return;
  const { x, y } = S.hover;
  ctx.save();
  ctx.strokeStyle = "rgba(255,255,255,0.35)";
  ctx.lineWidth = 1;
  ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
  ctx.restore();
  const t = xToTime(x, w);
  const fTop = binTop * hzPerBin;
  const freq = (1 - y / h) * fTop;
  const f = Math.round(S.viewStart + (x / w) * S.viewLen - offsetFrames(lane) - WIN_CENTER_FRAMES);
  const bin = Math.min(lane.bins - 1, Math.max(0, Math.floor((1 - y / h) * binTop)));
  const db = (f >= 0 && f < lane.frames) ? lane.spec[f * lane.bins + bin] : null;
  $("status").textContent = `${lane.key}  t = ${t.toFixed(3)} s   f = ${freq.toFixed(0)} Hz   `
    + (db == null ? "（区外）" : `电平 = ${db.toFixed(1)} dB(相对)`);
}

function drawAll() {
  drawSpec(S.lanes.A); drawWave(S.lanes.A);
  if (S.compare) { drawSpec(S.lanes.B); drawWave(S.lanes.B); }
}

// ================= 交互：缩放/平移/悬停 =================
function clampView() {
  const mf = Math.max(8, maxFrames());
  S.viewLen = Math.min(mf, Math.max(8, S.viewLen));
  S.viewStart = Math.min(mf - S.viewLen, Math.max(0, S.viewStart));
  if (S.viewStart < 0) S.viewStart = 0;
}
function resetView() { S.viewStart = 0; S.viewLen = Math.max(1, maxFrames()); clampView(); }

const canvasList = [
  { cv: S.lanes.A.specCv, lane: S.lanes.A }, { cv: S.lanes.A.waveCv, lane: S.lanes.A },
  { cv: S.lanes.B.specCv, lane: S.lanes.B }, { cv: S.lanes.B.waveCv, lane: S.lanes.B },
];
let drag = null;
canvasList.forEach(({ cv }) => {
  if (!cv) return;
  cv.addEventListener("wheel", e => {
    if (!maxFrames()) return;
    e.preventDefault();
    const r = cv.getBoundingClientRect();
    const dpr = window.devicePixelRatio || 1;
    const mx = (e.clientX - r.left) * dpr, w = cv.width;
    const anchor = S.viewStart + (mx / w) * S.viewLen;
    S.viewLen *= (e.deltaY > 0 ? 1.25 : 0.8);
    S.viewStart = anchor - (mx / w) * S.viewLen;
    clampView(); drawAll();
  }, { passive: false });
  cv.addEventListener("mousedown", e => { drag = { cv, x0: e.clientX, vs0: S.viewStart, moved: false }; });
  cv.addEventListener("mouseleave", () => { S.hover = null; $("status").textContent = "—"; drawAll(); });
});
window.addEventListener("mousemove", e => {
  if (drag) {
    const dx = e.clientX - drag.x0;
    if (Math.abs(dx) > 3) drag.moved = true;
    const dpr = window.devicePixelRatio || 1;
    S.viewStart = drag.vs0 - dx * dpr / drag.cv.width * S.viewLen;
    clampView(); drawAll();
  }
  let found = null;
  const dpr = window.devicePixelRatio || 1;
  for (const { cv, lane } of canvasList) {
    if (!cv || cv.offsetParent === null) continue;
    const r = cv.getBoundingClientRect();
    if (e.clientX >= r.left && e.clientX <= r.right && e.clientY >= r.top && e.clientY <= r.bottom) {
      found = { canvas: cv, lane, x: (e.clientX - r.left) * dpr, y: (e.clientY - r.top) * dpr };
      break;
    }
  }
  S.hover = found;
  drawAll();
});
window.addEventListener("mouseup", e => {
  if (drag && !drag.moved && maxFrames()) {
    const r = drag.cv.getBoundingClientRect();
    const t = xToTime((e.clientX - r.left) * (window.devicePixelRatio || 1), drag.cv.width);
    seekDisplay(Math.max(0, t));
    drawAll();
  }
  drag = null;
});

$("frange").onchange = e => { S.fmax = parseInt(e.target.value, 10); drawSpec(S.lanes.A); if (S.compare) drawSpec(S.lanes.B); };
$("contrast").oninput = e => { S.dynRange = parseInt(e.target.value, 10); drawSpec(S.lanes.A); if (S.compare) drawSpec(S.lanes.B); };
$("zoomreset").onclick = () => { resetView(); drawAll(); };

// ================= 对比模式 =================
$("compare").onchange = e => {
  S.compare = e.target.checked;
  $("trackB").hidden = !S.compare;
  $("canvases").classList.toggle("compare", S.compare);
  $("laneTarget").hidden = !S.compare;
  $("capBox").hidden = !S.compare;
  $("alignBox").hidden = !S.compare;
  if (!S.compare) S.target = "A";
  updateUI();
  drawAll();
};
document.querySelectorAll('input[name="lane"]').forEach(r => r.addEventListener("change", e => {
  if (e.target.checked) { S.target = e.target.value; markListBadges(); }
}));
$("align").onchange = () => { applyAlign(); drawAll(); renderMetrics(); };
$("offsetB").oninput = () => { S.lanes.B.offset = (parseFloat($("offsetB").value) || 0) / 1000; drawAll(); renderMetrics(); };
// 用两轨对数能量包络的归一化互相关估计 B 相对 A 的内容时延（ms）：正 = B 内容比 A 靠后。
// 比「首个越阈帧」稳健得多——虚拟声卡（NDI Audio 等）本底噪声高（~-50dBFS），
// 固定的 -45dBFS 绝对门限会被噪声地板提前触发，得到假的「起始静音」（曾致自动对齐差 600ms+）。
function estimateLagMs(x, y, sr, hopMs, maxMs) {
  hopMs = hopMs || 10; maxMs = maxMs || 2000;
  const hop = Math.max(1, Math.round(sr * hopMs / 1000));
  const env = z => {
    const n = Math.floor(z.length / hop);
    const e = new Float32Array(n);
    for (let i = 0; i < n; i++) {
      let s = 0;
      for (let j = i * hop; j < i * hop + hop; j++) s += z[j] * z[j];
      e[i] = Math.log10(s / hop + 1e-12);
    }
    return e;
  };
  const mean = e => { let s = 0; for (let i = 0; i < e.length; i++) s += e[i]; return s / e.length; };
  const ea = env(x), eb = env(y);
  const ma = mean(ea), mb = mean(eb);
  const maxL = Math.round(maxMs / hopMs);
  let bestL = 0, bestC = -Infinity;
  for (let L = -maxL; L <= maxL; L++) {
    const i0 = Math.max(0, -L), i1 = Math.min(ea.length, eb.length - L);
    if (i1 - i0 < 20) continue;
    let s = 0, na = 0, nb = 0;
    for (let i = i0; i < i1; i++) {
      const p = ea[i] - ma, q = eb[i + L] - mb;
      s += p * q; na += p * p; nb += q * q;
    }
    const c = s / (Math.sqrt(na * nb) + 1e-9);
    if (c > bestC) { bestC = c; bestL = L; }
  }
  return { lagMs: bestL * hopMs, corr: bestC };
}
function applyAlign() {
  if (!$("align").checked) return;
  const A = S.lanes.A, B = S.lanes.B;
  if (!A.pcm || !B.pcm || A.sampleRate !== B.sampleRate) return;
  const r = estimateLagMs(A.pcm, B.pcm, A.sampleRate);
  S.lanes.B.offset = -r.lagMs / 1000;   // B 内容比 A 靠后 r.lagMs ⇒ 把 B 向左平移该量对齐（显示时间=文件时间+offset）
  $("offsetB").value = Math.round(S.lanes.B.offset * 1000);
}

// ================= 录制电脑麦克风 =================
async function loadHostDevices() {
  const sel = $("capDevice");
  try {
    const j = await (await fetch("/api/host-devices")).json();
    sel.innerHTML = "";
    const devs = (j && j.devices) || [];
    if (!devs.length) {
      const o = document.createElement("option");
      o.value = ""; o.textContent = "（默认设备）";
      sel.appendChild(o);
    }
    for (const d of devs) {
      const o = document.createElement("option");
      o.value = d.value; o.textContent = `${d.value} · ${d.label}`;
      sel.appendChild(o);
    }
  } catch (_) { /* 枚举失败保留默认 */ }
}
$("capBtn").onclick = async () => {
  const secs = Math.min(60, Math.max(1, parseInt($("capSecs").value, 10) || 5));
  const dev = $("capDevice").value;
  const btn = $("capBtn");
  const label0 = btn.textContent;
  btn.disabled = true; btn.textContent = "录制中…";
  $("status").textContent = `录制电脑麦克风 ${secs}s…`;
  showErr(null);
  try {
    const r = await fetch(`/api/capture-host?seconds=${secs}&device=${encodeURIComponent(dev)}`);
    const j = await r.json().catch(() => ({}));
    if (!r.ok || j.error) throw new Error(j.error || ("HTTP " + r.status));
    await loadSessions();
    S.target = "B";
    const rb = document.querySelector('input[name="lane"][value="B"]');
    if (rb) rb.checked = true;
    await loadLane("B", j.name);
  } catch (e) {
    showErr("录制失败: " + e.message);
  } finally {
    btn.disabled = false; btn.textContent = label0;
    $("status").textContent = "—";
  }
};

// ================= 播放（A/B 同步） =================
function anyPlaying() { return loadedLanes().some(l => !l.player.paused); }
function displayTime() {
  const p = primaryLane();
  if (!p) return 0;
  return Math.max(0, p.player.currentTime + p.offset);
}
function totalDur() { return loadedLanes().reduce((m, l) => Math.max(m, l.duration), 0); }
function seekDisplay(t) {
  for (const l of loadedLanes()) {
    try { l.player.currentTime = Math.max(0, Math.min(l.duration, t - l.offset)); } catch (_) { /* metadata 未就绪 */ }
  }
}
function stopPlayback() { loadedLanes().forEach(l => l.player.pause()); S.playing = false; $("play").textContent = "播放"; }
$("play").onclick = () => {
  const lanes = loadedLanes();
  if (!lanes.length) return;
  if (anyPlaying()) { lanes.forEach(l => l.player.pause()); return; }
  const t = displayTime();
  seekDisplay(t);
  lanes.forEach(l => l.player.play());
};
["A", "B"].forEach(k => {
  const l = S.lanes[k];
  l.player.addEventListener("play", updatePlaying);
  l.player.addEventListener("pause", updatePlaying);
  l.player.addEventListener("ended", () => { updatePlaying(); drawAll(); });
});
function updatePlaying() {
  S.playing = anyPlaying();
  $("play").textContent = S.playing ? "暂停" : "播放";
}
(function raf() {
  if (S.playing) {
    const t = displayTime();
    if (maxFrames()) {
      const f = t * S.sampleRate / HOP;
      if (f < S.viewStart || f > S.viewStart + S.viewLen) {
        S.viewStart = Math.max(0, f - S.viewLen * 0.1);
        clampView();
      }
    }
    drawAll();
  }
  requestAnimationFrame(raf);
})();
window.addEventListener("keydown", e => {
  if (e.code === "Space" && loadedLanes().length && document.activeElement.tagName !== "INPUT") {
    e.preventDefault();
    $("play").click();
  }
});
window.addEventListener("resize", drawAll);

// ================= UI 汇总 =================
function updateUI() {
  document.querySelector("#trackA .tname").textContent = S.lanes.A.name ? " · " + S.lanes.A.name : "（空）";
  document.querySelector("#trackB .tname").textContent = S.lanes.B.name ? " · " + S.lanes.B.name : "（空）";
  const p = primaryLane();
  $("fname").textContent = p ? p.name : "（选择左侧会话）";
  $("dur").textContent = p ? `${p.duration.toFixed(2)} s · ${(p.sampleRate / 1000)} kHz` : "";
  $("offsetB").value = Math.round(S.lanes.B.offset * 1000);
  renderMetrics();
  markListBadges();
  updatePlaying();
}

loadSessions();
loadHostDevices();
</script>
</body>
</html>
"""


def find_debug_dir(cli_dir: str | None) -> Path:
    """确定调试音频目录：--dir 优先，其次 config.toml 的 debug_audio_dir，兜底平台默认位置。

    config.toml 位置：Windows %APPDATA%\\VoiceStick，macOS ~/Library/Application Support/VoiceStick。
    路径下没有 DebugAudio 子目录时退回该根目录本身（main() 会报目录不存在）。
    """
    if cli_dir:
        return Path(cli_dir)
    appdata = os.environ.get("APPDATA", "")
    if appdata:  # Windows
        roots = [Path(appdata) / "VoiceStick"]
    else:        # macOS / Linux
        roots = [Path.home() / "Library" / "Application Support" / "VoiceStick"]
    for root in roots:
        cfg = root / "config.toml"
        if cfg.is_file():
            m = re.search(r'debug_audio_dir\s*=\s*"([^"]+)"', cfg.read_text(encoding="utf-8"))
            if m:
                return Path(m.group(1).replace("\\\\", "\\"))
        if (root / "DebugAudio").is_dir():
            return root / "DebugAudio"
    return roots[0]


# ---------------------------------------------------------------- 客观指标 / 主机麦

def ogg_opus_packet_count(path: Path) -> int | None:
    """按 Ogg 段表（lacing）数 Opus 包个数，跳过 OpusHead/OpusTags。

    与 asr_bench.wsproto.demux_ogg_packets 同口径（此处为保持本文件零依赖而内联）。
    设备 DebugAudio 是「一页一帧」的 40ms 帧，帧数×0.04s / 时长即丢帧判据；
    ffmpeg 产出的 20ms 帧 ogg 该比例约 2，不适用于丢帧判读。
    """
    try:
        data = path.read_bytes()
    except OSError:
        return None
    count = 0
    pos = 0
    current = bytearray()
    while pos + 27 <= len(data):
        if data[pos:pos + 4] != b"OggS":
            break
        nseg = data[pos + 26]
        header_size = 27 + nseg
        if pos + header_size > len(data):
            break
        lacing = data[pos + 27:pos + header_size]
        seg_pos = pos + header_size
        for lace in lacing:
            current += data[seg_pos:seg_pos + lace]
            seg_pos += lace
            if lace < 255:  # 包结束
                if current and not bytes(current).startswith(b"Opus"):
                    count += 1
                current = bytearray()
        pos = seg_pos
    if current and not bytes(current).startswith(b"Opus"):
        count += 1
    return count


def list_host_devices() -> tuple[list[dict], str | None]:
    """枚举主机音频输入设备（macOS avfoundation / Windows dshow）。

    返回 (devices, error)；devices 元素 {value,label}：macOS value 为数字索引，
    Windows value 为设备名（dshow 需按名打开）。枚举失败时 error 非空、devices 为空。
    """
    ffmpeg = which("ffmpeg")
    if not ffmpeg:
        return [], "未找到 ffmpeg（brew install ffmpeg）"
    if sys.platform == "darwin":
        fmt, inp, marker, pat = "avfoundation", "", "audio devices:", r"\]\s*\[(\d+)\]\s+(.+?)\s*$"
    elif os.name == "nt":
        fmt, inp, marker, pat = "dshow", "dummy", None, r'\]\s+"([^"]+)"\s+\(audio\)'
    else:
        return [], "录制主机麦仅支持 macOS（avfoundation）/ Windows（dshow）"
    try:
        proc = subprocess.run([ffmpeg, "-f", fmt, "-list_devices", "true", "-i", inp],
                              capture_output=True, text=True, timeout=15)
    except (OSError, subprocess.SubprocessError) as e:
        return [], f"枚举设备失败: {e}"
    out = proc.stderr or ""
    devices: list[dict] = []
    if marker:  # macOS：先定位「audio devices:」小节，再逐行取 [索引] 名称
        in_audio = False
        for line in out.splitlines():
            if marker in line:
                in_audio = True
                continue
            if "video devices:" in line:
                in_audio = False
                continue
            if in_audio:
                m = re.search(pat, line)
                if m:
                    devices.append({"value": m.group(1), "label": m.group(2).strip()})
    else:       # Windows：dshow 直接用设备名
        for line in out.splitlines():
            m = re.search(pat, line)
            if m:
                devices.append({"value": m.group(1), "label": m.group(1)})
    if not devices:
        return [], "未枚举到音频输入设备"
    return devices, None


def capture_host_audio(audio_dir: Path, seconds: float, device: str) -> tuple[Path | None, str | None]:
    """现场抓主机麦 N 秒，落盘为 16kHz 单声道 wav。返回 (path, error)。"""
    ffmpeg = which("ffmpeg")
    if not ffmpeg:
        return None, "未找到 ffmpeg（brew install ffmpeg）"
    seconds = max(1.0, min(60.0, seconds))
    if sys.platform == "darwin":
        cmd = [ffmpeg, "-v", "error", "-y", "-f", "avfoundation", "-i", f":{device or 0}",
               "-ac", "1", "-ar", "16000", "-t", str(seconds)]
    elif os.name == "nt":
        dev = device
        if not dev:
            devs, err = list_host_devices()
            if err or not devs:
                return None, err or "未找到音频输入设备"
            dev = devs[0]["value"]
        cmd = [ffmpeg, "-v", "error", "-y", "-f", "dshow", "-i", f"audio={dev}",
               "-ac", "1", "-ar", "16000", "-t", str(seconds)]
    else:
        return None, "录制主机麦仅支持 macOS（avfoundation）/ Windows（dshow）"
    out = audio_dir / f"host_{datetime.datetime.now().strftime('%Y%m%d-%H%M%S')}.wav"
    cmd.append(str(out))
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=seconds + 20)
    except subprocess.TimeoutExpired:
        return None, f"录音超时（{seconds:g}s）"
    except OSError as e:
        return None, f"启动 ffmpeg 失败: {e}"
    if proc.returncode != 0 or not out.is_file() or out.stat().st_size <= 44:
        tail = (proc.stderr or "").strip().splitlines()
        return None, "录音失败: " + (tail[-1] if tail else f"ffmpeg 退出码 {proc.returncode}")
    return out, None


def wav_duration(path: Path) -> float | None:
    try:
        with wave.open(str(path), "rb") as w:
            return w.getnframes() / float(w.getframerate())
    except (OSError, wave.Error, ZeroDivisionError):
        return None


def make_handler(audio_dir: Path):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):  # 静音常规访问日志
            pass

        def _send_json(self, obj, status=200):
            body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            from urllib.parse import urlparse, parse_qs
            u = urlparse(self.path)
            q = parse_qs(u.query)
            if u.path == "/" or u.path == "/index.html":
                body = PAGE.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            elif u.path == "/api/sessions":
                self._handle_sessions()
            elif u.path == "/api/audio":
                self._handle_audio(q.get("name", [""])[0])
            elif u.path == "/api/frames":
                self._handle_frames(q.get("name", [""])[0])
            elif u.path == "/api/host-devices":
                devices, err = list_host_devices()
                self._send_json({"platform": sys.platform, "devices": devices, "error": err})
            elif u.path == "/api/capture-host":
                try:
                    seconds = float(q.get("seconds", ["5"])[0])
                except ValueError:
                    seconds = 5.0
                self._handle_capture(seconds, q.get("device", [""])[0])
            else:
                self.send_error(404)

        def _handle_sessions(self):
            items = []
            try:
                # .ogg 为桌面端调试音频缓存；.wav 为 atvv_capture 的小米遥控器
                # 采集产物与本服务「录制电脑麦克风」产出的宿主录音（host_*.wav）。
                files = sorted(audio_dir.glob("*.ogg")) + sorted(audio_dir.glob("*.wav"))
                for p in files:
                    st = p.stat()
                    m = re.search(r"session[-_](\d+)", p.name)
                    items.append({
                        "name": p.name,
                        "size": st.st_size,
                        "mtime": datetime.datetime.fromtimestamp(
                            st.st_mtime).strftime("%m-%d %H:%M:%S"),
                        "session": int(m.group(1)) if m else 0,
                    })
            except OSError as e:
                self._send_json({"error": str(e)}, 500)
                return
            items.sort(key=lambda x: x["name"], reverse=True)
            self._send_json(items)

        def _handle_frames(self, name: str):
            """只对目录内 .ogg 返回 Opus 包数（丢帧判据的分子）；其余一律空对象。"""
            if (not name or "/" in name or "\\" in name or ".." in name
                    or not name.endswith(".ogg")):
                self._send_json({})
                return
            path = audio_dir / name
            if not path.is_file():
                self._send_json({})
                return
            self._send_json({"frames": ogg_opus_packet_count(path)})

        def _handle_capture(self, seconds: float, device: str):
            out, err = capture_host_audio(audio_dir, seconds, device)
            if err:
                self._send_json({"error": err}, 500)
                return
            self._send_json({"name": out.name, "duration": wav_duration(out)})

        def _handle_audio(self, name: str):
            # 防路径穿越：只允许目录内的 .ogg/.wav 文件
            if (not name or "/" in name or "\\" in name or ".." in name
                    or not name.endswith((".ogg", ".wav"))):
                self.send_error(400)
                return
            path = audio_dir / name
            if not path.is_file():
                self.send_error(404)
                return
            data = path.read_bytes()
            ctype = "audio/ogg" if name.endswith(".ogg") else "audio/wav"
            # 支持单段 Range（<audio> 拖动定位会发 Range 请求）
            range_header = self.headers.get("Range")
            if range_header:
                m = re.match(r"bytes=(\d+)-(\d*)", range_header)
                if m:
                    start = int(m.group(1))
                    end = int(m.group(2)) if m.group(2) else len(data) - 1
                    end = min(end, len(data) - 1)
                    if start <= end:
                        chunk = data[start:end + 1]
                        self.send_response(206)
                        self.send_header("Content-Type", ctype)
                        self.send_header("Accept-Ranges", "bytes")
                        self.send_header("Content-Range", f"bytes {start}-{end}/{len(data)}")
                        self.send_header("Content-Length", str(len(chunk)))
                        self.end_headers()
                        self.wfile.write(chunk)
                        return
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    return Handler


def main():
    ap = argparse.ArgumentParser(description="VoiceStick 调试音频频谱分析页")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--dir", default=None, help="调试音频目录（默认读 config.toml 的 debug_audio_dir）")
    ap.add_argument("--no-browser", action="store_true", help="不自动打开浏览器")
    args = ap.parse_args()

    audio_dir = find_debug_dir(args.dir)
    if not audio_dir.is_dir():
        print(f"错误：目录不存在 {audio_dir}")
        return 1

    server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(audio_dir))
    url = f"http://127.0.0.1:{args.port}/"
    print(f"音频目录: {audio_dir}")
    print(f"频谱调试页: {url}  (Ctrl+C 停止)")
    if not args.no_browser:
        threading.Timer(0.5, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
