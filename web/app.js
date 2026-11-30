/* Systole dashboard - live view of the QNX target, fed by gatewayd's Server-Sent Events stream. */
'use strict';

const FS = 250;
const ALARMS = [  // order matches alarm_id_t in include/systole/alarms.h
  ['Asystole', 3], ['Ventricular fibrillation', 3], ['Ventricular tachycardia', 3], ['SpO2 critically low', 3],
  ['Extreme bradycardia', 3], ['ECG sensor not responding', 3], ['Tachycardia', 2], ['Bradycardia', 2],
  ['SpO2 low', 2], ['ECG lead off', 2], ['Possible atrial fibrillation (AI advisory)', 1],
];
const PRI = ['', 'LOW', 'MEDIUM', 'HIGH'];
const CLASSES = ['NSR', 'AFib', 'VT', 'Brady', 'Tachy', 'Artifact'];
const CLASS_NAMES = ['Normal sinus', 'Atrial fib.', 'Vent. tachy.', 'Bradycardia', 'Tachycardia', 'Artifact'];
const SCENARIOS = [
  ['normal', 'Normal'], ['afib', 'Atrial fib.'], ['vtach', 'V-tach'], ['vfib', 'V-fib'], ['brady', 'Brady'],
  ['tachy', 'Tachy'], ['asystole', 'Asystole'], ['desat', 'Desaturation'], ['artifact', 'Motion artifact'], ['leadoff', 'Lead off'],
];
const FAULTS = [
  ['kill vitalsd', 'Kill safety loop'], ['freeze vitalsd', 'Freeze safety loop'], ['kill ecgsimd', 'Kill sensor driver'],
  ['sensor fault 3000', 'Sensor fault 3 s'], ['load on 20', 'CPU storm 20 s'], ['ai runaway', 'AI runaway'], ['reset', 'Reset stats'],
];

const $ = (id) => document.getElementById(id);
const fmt = (v, d = 0) => (v === undefined || v === null || Number.isNaN(v)) ? '--' : Number(v).toFixed(d);

/* ------------------------------------------------------------------ sweeping trace -------- */
class Sweep {
  constructor(id, opts) {
    this.c = $(id);
    this.g = $(id + '-grid');
    this.ctx = this.c.getContext('2d');
    this.o = Object.assign({ seconds: 6, gap: 16, width: 2 }, opts);
    this.resize();
    new ResizeObserver(() => this.resize()).observe(this.c);
  }
  resize() {
    const dpr = window.devicePixelRatio || 1;
    const w = Math.max(10, Math.round(this.c.clientWidth * dpr));
    const h = Math.max(10, Math.round(this.c.clientHeight * dpr));
    if (w === this.w && h === this.h) return;
    this.w = w; this.h = h; this.dpr = dpr;
    for (const cv of [this.c, this.g]) { cv.width = w; cv.height = h; }
    this.step = w / (this.o.seconds * FS);
    this.x = 0;
    this.prev = null;
    this.drawGrid();
  }
  drawGrid() {
    const g = this.g.getContext('2d');
    g.clearRect(0, 0, this.w, this.h);
    if (!this.o.grid) return;
    const pxs = this.w / this.o.seconds;                      // pixels per second
    g.lineWidth = 1;
    for (let i = 0; i <= this.o.seconds * 5; i++) {           // 200 ms major, 40 ms minor
      const x = Math.round(i * pxs / 5) + 0.5;
      g.strokeStyle = i % 5 === 0 ? '#123222' : '#0b1d14';
      g.beginPath(); g.moveTo(x, 0); g.lineTo(x, this.h); g.stroke();
    }
    const range = this.o.max - this.o.min;
    for (let v = Math.ceil(this.o.min * 2) / 2; v <= this.o.max; v += 0.5) {
      const y = Math.round(this.y(v)) + 0.5;
      g.strokeStyle = Math.abs(v) < 1e-6 ? '#174a30' : '#0d2419';
      g.beginPath(); g.moveTo(0, y); g.lineTo(this.w, y); g.stroke();
    }
    void range;
  }
  y(v) {
    const t = (v - this.o.min) / (this.o.max - this.o.min);
    return this.h - Math.min(1, Math.max(0, t)) * (this.h - 12 * this.dpr) - 6 * this.dpr;
  }
  push(values) {
    const ctx = this.ctx;
    ctx.lineWidth = this.o.width * this.dpr;
    ctx.lineJoin = 'round';
    ctx.strokeStyle = this.o.color;
    ctx.shadowColor = this.o.color;
    ctx.shadowBlur = 4 * this.dpr;
    for (const v of values) {
      const nx = this.x + this.step;
      if (nx >= this.w) { this.x = 0; this.prev = null; ctx.clearRect(0, 0, this.o.gap * this.dpr, this.h); continue; }
      const ny = this.y(v);
      ctx.clearRect(nx, 0, this.o.gap * this.dpr, this.h);
      if (this.prev !== null) {
        ctx.beginPath(); ctx.moveTo(this.x, this.prev); ctx.lineTo(nx, ny); ctx.stroke();
      }
      this.x = nx;
      this.prev = ny;
    }
    ctx.shadowBlur = 0;
  }
}

/* ------------------------------------------------------------------ data-age chart -------- */
class LagChart {
  constructor(id) {
    this.c = $(id);
    this.v = [];
    this.s = [];
    this.max = 30 * 25;                                       // 30 s at 25 fps
  }
  add(v, s) {
    this.v.push(v); this.s.push(s);
    if (this.v.length > this.max) { this.v.shift(); this.s.shift(); }
  }
  draw() {
    const dpr = window.devicePixelRatio || 1;
    const w = Math.round(this.c.clientWidth * dpr), h = Math.round(this.c.clientHeight * dpr);
    if (this.c.width !== w || this.c.height !== h) { this.c.width = w; this.c.height = h; }
    const ctx = this.c.getContext('2d');
    ctx.clearRect(0, 0, w, h);
    const lo = Math.log10(1), hi = Math.log10(30000);         // 1 ms .. 30 s
    const pad = 34 * dpr;
    const y = (ms) => h - 6 * dpr - (Math.log10(Math.max(1, ms)) - lo) / (hi - lo) * (h - 14 * dpr);
    ctx.font = `${10 * dpr}px ui-monospace, Consolas, monospace`;
    ctx.fillStyle = '#5d6c78';
    for (const [ms, label] of [[1, '1 ms'], [10, '10 ms'], [100, '100 ms'], [1000, '1 s'], [10000, '10 s']]) {
      const yy = Math.round(y(ms)) + 0.5;
      ctx.strokeStyle = ms === 10 ? '#1d3a2a' : '#111b23';
      ctx.beginPath(); ctx.moveTo(pad, yy); ctx.lineTo(w, yy); ctx.stroke();
      ctx.fillText(label, 2 * dpr, yy + 3 * dpr);
    }
    const plot = (arr, color) => {
      if (arr.length < 2) return;
      ctx.strokeStyle = color; ctx.lineWidth = 2 * dpr; ctx.beginPath();
      const dx = (w - pad) / (this.max - 1);
      const off = this.max - arr.length;
      arr.forEach((ms, i) => { const xx = pad + (off + i) * dx; i ? ctx.lineTo(xx, y(ms)) : ctx.moveTo(xx, y(ms)); });
      ctx.stroke();
    };
    plot(this.s, '#ff8a3d');
    plot(this.v, '#35f08a');
  }
}

/* ------------------------------------------------------------------ alarm sound ----------- */
const sound = {
  on: false, ctx: null, next: 0,
  toggle() {
    this.on = !this.on;
    if (this.on && !this.ctx) this.ctx = new (window.AudioContext || window.webkitAudioContext)();
    $('sound').textContent = 'Alarm sound: ' + (this.on ? 'on' : 'off');
    $('sound').classList.toggle('on', this.on);
  },
  tone(t, f, d) {
    const o = this.ctx.createOscillator(), g = this.ctx.createGain();
    o.frequency.value = f; o.type = 'sine';
    g.gain.setValueAtTime(0.0001, t); g.gain.exponentialRampToValueAtTime(0.25, t + 0.02);
    g.gain.exponentialRampToValueAtTime(0.0001, t + d);
    o.connect(g).connect(this.ctx.destination); o.start(t); o.stop(t + d + 0.02);
  },
  tick(pri) {
    if (!this.on || !this.ctx || pri < 2) return;
    const now = this.ctx.currentTime;
    if (now < this.next) return;
    if (pri === 3) { [0, 0.18, 0.36].forEach((d) => this.tone(now + d, 880, 0.14)); this.next = now + 2.2; }
    else { [0, 0.25].forEach((d) => this.tone(now + d, 660, 0.18)); this.next = now + 4; }
  },
};

/* ------------------------------------------------------------------ UI helpers ------------ */
function toast(msg, err) {
  const t = $('toast');
  t.textContent = msg;
  t.className = 'show' + (err ? ' err' : '');
  clearTimeout(toast.h);
  toast.h = setTimeout(() => { t.className = ''; }, 3200);
}

async function command(cmd) {
  try {
    const r = await fetch('/api/cmd', { method: 'POST', body: cmd, headers: { 'Content-Type': 'text/plain' } });
    const j = await r.json();
    toast(j.msg || (j.ok ? 'ok' : 'failed'), !j.ok);
  } catch (e) {
    toast('cannot reach the QNX target: ' + e, true);
  }
}

function buildControls() {
  const sc = $('scenarios');
  for (const [id, label] of SCENARIOS) {
    const b = document.createElement('button');
    b.type = 'button'; b.textContent = label; b.dataset.scn = id;
    b.onclick = () => command('scenario ' + id);
    sc.appendChild(b);
  }
  const fc = $('faults');
  for (const [cmd, label] of FAULTS) {
    const b = document.createElement('button');
    b.type = 'button'; b.textContent = label; b.className = cmd === 'reset' ? '' : 'fault';
    if (cmd === 'ai runaway') {
      b.id = 'btn-runaway';
      b.onclick = () => command('ai runaway ' + (b.classList.contains('on') ? 'off' : 'on'));
    } else if (cmd.startsWith('load')) {
      b.id = 'btn-load';
      b.onclick = () => command(b.classList.contains('on') ? 'load off' : cmd);
    } else {
      b.onclick = () => command(cmd);
    }
    fc.appendChild(b);
  }
  const bars = $('ai-bars');
  CLASSES.forEach((c, i) => {
    const row = document.createElement('div');
    row.className = 'bar'; row.id = 'bar-' + i;
    row.innerHTML = `<span class="name">${CLASS_NAMES[i]}</span><span class="track"><span class="fill"></span></span><span class="pct">0%</span>`;
    bars.appendChild(row);
  });
  $('sound').onclick = () => sound.toggle();
}

function rtCells(l, shadow) {
  const age = l.lag + l.age;                                  // a starved loop also stops heartbeating
  const cls = (ms, warn, bad) => (ms >= bad ? 'bad' : ms >= warn ? 'warn' : '');
  const t = (ms) => ms >= 1000 ? fmt(ms / 1000, 1) + ' s' : fmt(ms, ms < 10 ? 1 : 0) + ' ms';
  return `<div><span>data age now</span><b class="${cls(age, 50, 500)}">${t(age)}</b></div>`
       + `<div><span>worst wait</span><b class="${cls(l.lagmax, 50, 500)}">${t(l.lagmax)}</b></div>`
       + `<div><span>longest gap</span><b class="${cls(l.permax, 30, 500)}">${t(l.permax)}</b></div>`
       + `<div><span>${shadow ? 'its HR' : 'HR'}</span><b>${fmt(l.hr)}</b></div>`;
}

/* ------------------------------------------------------------------ state + rendering ----- */
const ecg = new Sweep('ecg', { color: '#35f08a', min: -1.2, max: 2.0, grid: true, width: 2 });
const pleth = new Sweep('pleth', { color: '#3fd2ff', min: -0.1, max: 1.5, grid: false, width: 2 });
const lag = new LagChart('lag');
const seenEvents = [];
let lastProcs = '', lastFrameAt = 0, procTick = 0, beatsSeen = 0;
const latencyMemo = { id: -1, v: 0, s: 0 };

function renderAlarm(v) {
  const el = $('alarm');
  const active = v.al || [];
  if (!active.length) {
    el.className = 'alarm none';
    $('alarm-pri').textContent = 'MONITORING';
    $('alarm-text').textContent = v.lead ? 'ECG lead off' : 'No active alarms';
    $('alarm-more').textContent = '';
    return 0;
  }
  const sorted = active.slice().sort((a, b) => ALARMS[b][1] - ALARMS[a][1]);
  const top = sorted[0], pri = ALARMS[top][1];
  el.className = 'alarm ' + ['none', 'low', 'medium', 'high'][pri];
  $('alarm-pri').textContent = PRI[pri];
  $('alarm-text').textContent = ALARMS[top][0];
  $('alarm-more').textContent = sorted.length > 1 ? '+ ' + sorted.slice(1).map((i) => ALARMS[i][0]).join(', ') : '';
  return pri;
}

function renderLatency(f) {
  const v = f.v, s = f.s;
  const active = (v.al || []).filter((i) => ALARMS[i][1] >= 2 && v.lat[i] > 0);
  if (active.length) {
    const id = active.sort((a, b) => ALARMS[b][1] - ALARMS[a][1])[0];
    if (latencyMemo.id !== id || latencyMemo.v !== v.lat[id]) { latencyMemo.id = id; latencyMemo.v = v.lat[id]; latencyMemo.s = 0; }
  }
  if (latencyMemo.id >= 0) {
    const id = latencyMemo.id;
    if ((s.al || []).includes(id) && s.lat[id] > 0) latencyMemo.s = s.lat[id];
    const sv = (latencyMemo.v / 1000).toFixed(2), ss = latencyMemo.s ? (latencyMemo.s / 1000).toFixed(2) + ' s' : 'still waiting…';
    $('latency').innerHTML = `<b>${ALARMS[id][0]}</b> alarm raised after the rhythm changed: `
      + `<span class="s">safety loop <b>${sv} s</b></span> · <span class="o">shadow loop <b>${ss}</b></span>`;
  }
}

function renderAI(ai) {
  ai.p.forEach((p, i) => {
    const row = $('bar-' + i);
    row.classList.toggle('top', i === ai.top);
    row.querySelector('.fill').style.width = (p * 100).toFixed(1) + '%';
    row.querySelector('.pct').textContent = (p * 100).toFixed(0) + '%';
  });
  const verdict = ai.top >= 0 ? `${CLASS_NAMES[ai.top]} (${(ai.conf * 100).toFixed(0)}%)` : 'abstains';
  $('ai-meta').innerHTML =
    `<div><span>opinion</span>${verdict}</div>`
    + `<div><span>inference p99</span>${fmt(ai.inf99, 2)} ms</div>`
    + `<div><span>budget (SCHED_SPORADIC)</span>${fmt(ai.bud, 0)} ms / ${fmt(ai.rep, 0)} ms</div>`
    + `<div><span>AI CPU use</span><b class="${ai.run ? 'run' : ''}">${fmt(ai.cpu, 0)}%</b></div>`
    + `<div><span>mode</span><b class="${ai.run ? 'run' : ''}">${ai.run ? 'RUNAWAY ×' + ai.thr : 'normal'}</b></div>`
    + `<div><span>model</span>${ai.trained ? (ai.acc * 100).toFixed(0) + '% test acc.' : 'placeholder'}</div>`;
  const b = $('btn-runaway');
  if (b) { b.classList.toggle('on', !!ai.run); b.textContent = ai.run ? 'Stop AI runaway' : 'AI runaway'; }
}

function renderProcs(procs) {
  const key = JSON.stringify(procs.map((p) => [p.pid, p.st, p.rs]));
  const rows = procs.map((p) => {
    const rec = p.rs ? `${fmt(p.rus, 1)} ms${p.det > 0 && p.why.startsWith('watchdog') ? ' (+' + fmt(p.det, 0) + ' ms detect)' : ''}` : '-';
    return `<tr data-n="${p.n}"><td>${p.n}</td><td>${p.pid || '-'}</td><td>${p.pr}</td><td class="st-${p.st}">${p.st}</td><td>${p.rs}</td><td title="${p.why}">${rec}</td></tr>`;
  }).join('');
  if (key !== lastProcs) {
    const old = lastProcs ? JSON.parse(lastProcs) : null;
    $('procs').innerHTML = rows;
    if (old) procs.forEach((p, i) => { if (old[i] && old[i][2] !== p.rs) $('procs').rows[i].classList.add('flash'); });
    lastProcs = key;
  } else if (procTick % 5 === 0) {
    $('procs').innerHTML = rows;
  }
}

function renderEvents(evs) {
  if (!evs || !evs.length) return;
  const ol = $('events');
  for (const e of evs) {
    const li = document.createElement('li');
    li.className = 'l' + e.l;
    li.innerHTML = `<time>${e.t.toFixed(1)}s</time><span class="src">${e.src}</span><span></span>`;
    li.lastChild.textContent = e.m;
    ol.insertBefore(li, ol.firstChild);
    seenEvents.push(e);
  }
  while (ol.children.length > 80) ol.removeChild(ol.lastChild);
}

function onFrame(f) {
  lastFrameAt = performance.now();
  if (f.ecg) ecg.push(f.ecg);
  if (f.pl) pleth.push(f.pl);

  const v = f.v, s = f.s;
  $('hr').textContent = v.hr > 0 ? fmt(v.hr) : (v.since > 4 && !v.lead ? '0' : '--');
  $('spo2').textContent = v.spo2 ? v.spo2 : '--';
  $('qrs').textContent = v.hr > 0 ? fmt(v.qrs) : '--';
  $('cv').textContent = v.hr > 0 ? fmt(v.cv, 2) : '--';
  $('beats').textContent = v.beats;
  $('scn').textContent = f.scn + (f.frozen ? ' · SENSOR FAULT' : '');
  document.querySelectorAll('#scenarios button').forEach((b) => b.classList.toggle('active', b.dataset.scn === f.scn));
  if (f.beats && f.beats.length && v.beats !== beatsSeen) {
    beatsSeen = v.beats;
    const h = $('heart'); h.classList.add('beat'); setTimeout(() => h.classList.remove('beat'), 120);
  }
  const pri = renderAlarm(v);
  sound.tick(pri);

  $('rt-v').innerHTML = rtCells(v, false);
  $('rt-s').innerHTML = rtCells(s, true);
  lag.add(Math.max(0.5, v.lag + v.age), Math.max(0.5, s.lag + s.age));
  renderLatency(f);
  renderAI(f.ai);
  const lb = $('btn-load');
  if (lb) { lb.classList.toggle('on', f.load > 0); lb.textContent = f.load > 0 ? `Stop CPU storm (${f.load} cores)` : 'CPU storm 20 s'; }

  if (++procTick % 5 === 0 || procTick < 3) renderProcs(f.procs);
  renderEvents(f.ev);

  $('node').textContent = f.node;
  $('cpus').textContent = f.ncpu + ' CPUs · QNX 8.0';
  const up = Math.floor(f.t / 1000);
  $('uptime').textContent = 'up ' + [up / 3600, (up / 60) % 60, up % 60].map((x) => String(Math.floor(x)).padStart(2, '0')).join(':');
}

function connect() {
  const es = new EventSource('/events');
  es.onopen = () => { $('conn').textContent = 'live'; $('conn').className = 'chip conn live'; };
  es.onmessage = (m) => { try { onFrame(JSON.parse(m.data)); } catch (e) { console.error(e); } };
  es.onerror = () => { $('conn').textContent = 'reconnecting'; $('conn').className = 'chip conn lost'; };
}

function animate() {
  lag.draw();
  if (lastFrameAt && performance.now() - lastFrameAt > 2000) { $('conn').textContent = 'no data'; $('conn').className = 'chip conn lost'; }
  requestAnimationFrame(animate);
}

buildControls();
connect();
requestAnimationFrame(animate);
