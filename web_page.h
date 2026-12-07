#pragma once
// Сторінка пристрою: HTML, CSS і JavaScript в одному рядку прошивки (сирий літерал R"PTIR(…)PTIR").
// Жодних зовнішніх бібліотек і шрифтів: сторінка має працювати без інтернету — лише пристрій і браузер.
// Частина для віджета варіанта (WEB_WIDGET) вмикається умовною компіляцією: у прошивці — лише свій віджет.
#include "variant.h"

static const char WEB_PAGE[] = R"PTIR(<!doctype html>
<html lang="uk"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ПЛК</title>
<style>
:root{--bg:#f3f4f6;--card:#fff;--text:#1f2937;--muted:#6b7280;--line:#e5e7eb;--acc:#2563eb;--ok:#15803d;--bad:#b91c1c;--warn:#b45309}
@media (prefers-color-scheme:dark){:root{--bg:#111827;--card:#1f2937;--text:#f3f4f6;--muted:#9ca3af;--line:#374151;--acc:#60a5fa;--ok:#4ade80;--bad:#f87171;--warn:#fbbf24}}
*{box-sizing:border-box}body{margin:0;font:15px/1.4 system-ui,sans-serif;background:var(--bg);color:var(--text)}
header{position:sticky;top:0;z-index:2;display:flex;flex-wrap:wrap;gap:8px 14px;align-items:center;padding:10px 16px;background:var(--card);border-bottom:1px solid var(--line)}
header h1{font-size:17px;margin:0 auto 0 0}.pill{font-size:13px;padding:2px 8px;border-radius:10px;background:var(--line)}
.pill.ok{color:var(--ok)}.pill.bad{color:var(--bad)}
main{display:grid;gap:12px;padding:12px 16px 24px;grid-template-columns:repeat(auto-fill,minmax(300px,1fr))}
section{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:12px 14px;min-width:0}
h2{font-size:15px;margin:0 0 10px}.big{font-size:28px;font-weight:600}.muted{color:var(--muted);font-size:13px}
.row{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin:6px 0}.row label{min-width:110px}
button,select,input{font:inherit;color:inherit;background:var(--bg);border:1px solid var(--line);border-radius:8px;padding:6px 10px;min-height:36px}
button{cursor:pointer}button.acc{background:var(--acc);border-color:var(--acc);color:#fff}button:disabled{opacity:.5}
input[type=range]{flex:1;min-width:120px;padding:0}input[type=number],input[type=text]{width:9em}
.kv{display:grid;grid-template-columns:auto 1fr;gap:3px 12px}.kv b{font-weight:600;overflow-wrap:anywhere}
table{width:100%;border-collapse:collapse;font-size:13px}td,th{text-align:left;padding:3px 4px;border-bottom:1px solid var(--line);vertical-align:top}
td.msg{overflow-wrap:anywhere}.scroll{max-height:320px;overflow:auto}.wide{grid-column:1/-1}a{color:var(--acc)}
#toast{position:fixed;left:50%;bottom:16px;transform:translateX(-50%);padding:8px 14px;border-radius:8px;background:var(--text);color:var(--bg);display:none;max-width:90vw}
#toast.bad{background:var(--bad);color:#fff}
svg{width:100%;height:160px;display:block}svg .ln{fill:none;stroke:var(--acc);stroke-width:2}svg text{fill:var(--muted);font-size:11px}
</style></head><body>
<header><h1 id="title">ПЛК</h1><span class="pill" id="pLive">живий канал: …</span>
<span class="pill" id="pWifi">Wi-Fi</span><span class="pill" id="pMqtt">MQTT</span></header>
<main>
<section><h2>Світлодіод</h2>
 <div class="row"><button id="ledBtn" class="acc">…</button><select id="ledFx"><option value="solid">постійно</option>
 <option value="blink">блимання</option><option value="breath">дихання</option></select></div>
 <div class="row"><label for="ledBr">Яскравість <b id="ledBrV"></b></label><input type="range" id="ledBr" min="0" max="100"></div>
 <div class="row" id="kitRow"></div></section>
<section><h2 id="fsmTitle">Об'єкт</h2><div class="big" id="fsmState">—</div><div class="muted" id="fsmInfo"></div>
 <div class="row" id="fsmBtns"></div></section>
<section><h2>Вимірювання</h2><div class="kv">
 <span id="senL">Датчик</span><b id="senV">—</b><span id="apiL">З інтернету</span><b id="apiV">—</b>
 <span>Час</span><b id="clk">—</b></div></section>
<section><h2>Налаштування</h2><form id="cfg"></form><div class="row"><button class="acc" form="cfg">Зберегти</button></div>
 <h2 style="margin-top:14px">Брокер MQTT</h2><form id="brk"><div class="row"><input type="text" id="bHost" style="width:14em" required>
 <input type="number" id="bPort" min="1" max="65535" style="width:6em" required></div>
 <div class="row"><button class="acc">Зберегти</button><button type="button" id="bDef">За замовчуванням</button></div></form>
 <div class="muted" id="brkNote"></div></section>
)PTIR"
#if WEB_WIDGET == 1
R"PTIR(<section class="wide"><h2>Графік датчика <span class="muted" id="chInfo"></span></h2><svg id="chart"></svg></section>
)PTIR"
#elif WEB_WIDGET == 2
R"PTIR(<section><h2>Лічильники ресурсу</h2><div class="kv"><span>Світіння</span><b id="cOn">—</b>
 <span>Вмикань</span><b id="cSt">—</b><span>Переходів автомата</span><b id="cFsm">—</b></div>
 <div class="muted" id="cSaved"></div><div class="row"><button id="cReset">Скинути лічильники</button></div></section>
)PTIR"
#elif WEB_WIDGET == 3
R"PTIR(<section><h2>Історія запусків</h2><div class="scroll"><table><thead><tr><th>№</th><th>Час</th><th>Причина</th>
 </tr></thead><tbody id="boots"></tbody></table></div></section>
)PTIR"
#elif WEB_WIDGET == 4
R"PTIR(<section><h2>Файли</h2><div class="kv"><span>LittleFS</span><b id="fFs">—</b><span>NVS</span><b id="fNvs">—</b></div>
 <div class="scroll"><table><tbody id="files"></tbody></table></div>
 <form id="upl" class="row"><input type="file" id="uplF" required><button class="acc">Вивантажити</button></form></section>
)PTIR"
#elif WEB_WIDGET == 5
R"PTIR(<section><h2>Резервна копія</h2><div class="row"><button id="bkSave" class="acc">Зберегти копію у файл</button></div>
 <div class="row"><input type="file" id="bkFile" accept=".json,application/json"><button id="bkLoad">Відновити</button></div>
 <div class="row"><button id="bkFactory" style="color:var(--bad)">Скинути до заводських</button></div>
 <div class="muted">Копія містить конфігурацію, брокер і стан світлодіода.</div></section>
)PTIR"
#elif WEB_WIDGET == 6
R"PTIR(<section><h2>Wi-Fi</h2><div class="kv" id="wifi"></div><div class="row"><button id="scan" class="acc">Сканувати мережі</button>
 <span class="muted" id="scanInfo"></span></div><div class="scroll"><table><thead><tr><th>Мережа</th><th>Канал</th><th>RSSI</th>
 <th>Захист</th></tr></thead><tbody id="nets"></tbody></table></div></section>
)PTIR"
#endif
R"PTIR(<section class="wide"><h2>Журнал подій <span class="muted" id="logInfo"></span></h2>
 <div class="row"><select id="logSrc"><option value="">усі джерела</option></select><button id="logRefresh">Оновити</button>
 <button id="logClear">Очистити</button></div>
 <div class="scroll"><table><thead><tr><th>№</th><th>Час</th><th>Джерело</th><th>Подія</th></tr></thead>
 <tbody id="log"></tbody></table></div></section>
<section><h2>Діагностика</h2><div class="kv" id="diag"></div></section>
</main><div id="toast"></div>
<script>
'use strict';
const $ = id => document.getElementById(id);
const el = (tag, props = {}, text) => { const e = Object.assign(document.createElement(tag), props); if (text !== undefined) e.textContent = text; return e; };
let info = {}, st = {}, live = null, seq = 0, lastMsg = 0;
const waiting = new Map();               // WebSocket: номер команди → очікування відповіді
// REST: топік команди → адреса і поле тіла (без поля — тіло і є вмістом команди, як у MQTT)
const ROUTES = {'led/set': ['/api/led'], 'fsm/set': ['/api/fsm', 'cmd'], 'config/set': ['/api/config'],
  'broker/set': ['/api/broker'], 'cmd': ['/api/cmd', 'cmd'], 'screen/set': ['/api/screen', 'state'],
  'page/set': ['/api/page', 'page'], 'lock/set': ['/api/lock', 'state'], 'wifi/scan': ['/api/wifi/scan', 'cmd'],
  'counters/reset': ['/api/counters/reset', 'confirm']};

function toast(text, bad) {
  const t = $('toast'); t.textContent = text; t.className = bad ? 'bad' : ''; t.style.display = 'block';
  clearTimeout(t.timer); t.timer = setTimeout(() => t.style.display = 'none', bad ? 5000 : 1500);
}
// Адреси — від location.origin: якщо сторінку відкрили як http://логін:пароль@адреса/, відносна адреса
// успадкувала б облікові дані, а fetch() такі адреси відхиляє.
const url = path => location.origin + path;
async function rest(method, path, body) {
  const opt = {method};
  if (body !== undefined) { opt.headers = {'Content-Type': 'application/json'}; opt.body = JSON.stringify(body); }
  const r = await fetch(url(path), opt);
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(j.error || 'HTTP ' + r.status);
  return j;
}
// Команда: по WebSocket, якщо він відкритий, інакше — REST. Результат однаковий: {ok, error}.
function send(topic, payload) {
  if (info.live === 'ws' && live && live.readyState === 1) {
    return new Promise((resolve, reject) => {
      const id = ++seq;
      const timer = setTimeout(() => { waiting.delete(id); reject(new Error('немає відповіді')); }, 5000);
      waiting.set(id, {resolve, reject, timer});
      live.send(JSON.stringify({id, topic, payload}));
    });
  }
  const [path, field] = ROUTES[topic];
  return rest('POST', path, field ? {[field]: payload} : payload);
}
async function act(topic, payload, okText) {
  try { await send(topic, payload); if (okText) toast(okText); } catch (e) { toast(e.message, true); }
}

// ---------- Живий канал ----------
function setLive(ok, text) { const p = $('pLive'); p.textContent = text; p.className = 'pill ' + (ok ? 'ok' : 'bad'); }
function connect() {
  if (info.live === 'ws') {
    live = new WebSocket(`ws://${location.host}/ws`);
    live.onopen = () => { setLive(true, 'WebSocket'); refresh(); };   // після обриву — дочитати пропущене
    live.onclose = () => { setLive(false, 'WebSocket: немає'); setTimeout(connect, 2000); };
    live.onmessage = e => {
      const m = JSON.parse(e.data);
      if (m.type === 'reply') {
        const w = waiting.get(m.id);
        if (w) { clearTimeout(w.timer); waiting.delete(m.id); m.ok ? w.resolve(m) : w.reject(new Error(m.error)); }
      } else if (m.type !== 'hello') on(m.type, m.data);
    };
  } else {
    live = new EventSource(url('/events'));   // браузер перепідключається сам і надсилає Last-Event-ID
    live.onopen = () => setLive(true, 'SSE');
    live.onerror = () => setLive(false, 'SSE: перепідключення');
    for (const t of ['state', 'log', 'config', 'point', 'scan']) live.addEventListener(t, e => on(t, JSON.parse(e.data)));
  }
}
function on(type, data) {
  lastMsg = Date.now();
  if (type === 'state') renderState(data);
  else if (type === 'log') addLog(data);
  else if (type === 'config') renderConfig(data);
  else if (typeof widgetOn === 'function') widgetOn(type, data);
}

// ---------- Стан ----------
function pill(id, text, ok) { const p = $(id); p.textContent = text; p.className = 'pill ' + (ok ? 'ok' : 'bad'); }
function fmtS(s) { const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60; return (h ? h + ' год ' : '') + m + ' хв ' + s % 60 + ' с'; }
function renderState(s) {
  st = s;
  const on = s.led.state === 'ON';
  $('ledBtn').textContent = on ? 'Вимкнути' : 'Увімкнути';
  if (document.activeElement !== $('ledBr')) $('ledBr').value = s.led.brightness;
  $('ledBrV').textContent = s.led.brightness + ' %';
  $('ledFx').value = s.led.effect;
  $('fsmState').textContent = s.fsm.state;
  $('fsmInfo').textContent = `причина: ${s.fsm.cause}` + (s.fsm.left ? `, до переходу ${s.fsm.left} с` : '') +
    (s.fsm.safe ? ', БЕЗПЕЧНИЙ РЕЖИМ' : '') + (s.fsm.frozen ? ', ПАУЗА' : '');
  $('senV').textContent = s.sensor === null ? '—' : s.sensor + ' ' + info.sensor.unit;
  $('apiV').textContent = s.api === null ? '—' : s.api + ' ' + info.api.unit;
  $('clk').textContent = s.time || '—';
  pill('pWifi', 'Wi-Fi ' + (s.wifi === 'ONLINE' ? s.rssi + ' дБм' : s.wifi), s.wifi === 'ONLINE');
  pill('pMqtt', 'MQTT ' + s.mqtt, s.mqtt === 'ONLINE');
  const d = $('diag'); d.textContent = '';
  const rows = [['Час роботи', fmtS(s.uptime)], ['Запуск №', s.boots], ['Причина запуску', s.reset],
    ['Купа, вільно / мінімум', `${s.heap} / ${s.heapMin} Б`], ['Home Assistant', s.ha],
    ['Офлайн-буфер', `${s.buffer.n} з ${s.buffer.size}, втрачено ${s.buffer.dropped}, переслано ${s.buffer.sent}`],
    ['Журнал', `${info.log}, подій ${s.log.records}`], ['Веб-клієнтів', s.web.clients]];
  for (const [k, v] of rows) { d.append(el('span', {}, k), el('b', {}, v)); }
  if (s.kit) renderKit(s.kit);
  if (typeof widgetState === 'function') widgetState(s.widget || {});
}
function renderKit(k) {                   // сутності набору з роботи №4 — ті самі команди, що й у HA
  const row = $('kitRow'); if (row.dataset.ready) {
    if ($('kScreen')) $('kScreen').checked = k.screen === 'ON';
    if ($('kLock')) $('kLock').checked = k.lock === 'ON';
    if ($('kPage') && document.activeElement !== $('kPage')) $('kPage').value = k.page;
    return;
  }
  row.dataset.ready = 1;
  const sw = (id, label, topic) => { const c = el('input', {type: 'checkbox', id}); c.onchange = () => act(topic, c.checked ? 'ON' : 'OFF');
    row.append(el('label', {}, label), c); };
  if ('screen' in k) sw('kScreen', 'Екран', 'screen/set');
  if ('lock' in k) sw('kLock', 'Блокування кнопки', 'lock/set');
  if ('page' in k) { const s = el('select', {id: 'kPage'}); for (const v of ['auto', '1', '2', '3', '4']) s.append(el('option', {value: v}, v));
    s.onchange = () => act('page/set', s.value); row.append(el('label', {}, 'Сторінка'), s); }
  if (info.kit.fetch) { const b = el('button', {}, 'Оновити дані'); b.onclick = () => act('cmd', 'fetch', 'Запит надіслано'); row.append(b); }
  renderKit(k);
}

// ---------- Налаштування ----------
function field(form, key, label, attrs, value) {
  const r = el('div', {className: 'row'});
  const inp = el('input', Object.assign({name: key, id: 'f_' + key, required: true}, attrs));
  inp.value = value ?? '';
  r.append(el('label', {htmlFor: inp.id}, label), inp); form.append(r);
}
function renderConfig(c) {
  const f = $('cfg');
  if (document.activeElement && f.contains(document.activeElement)) return;   // не заважати введенню
  f.textContent = '';
  field(f, 'telemetry_s', 'Телеметрія, с', {type: 'number', min: 5, max: 3600}, c.config.telemetry_s);
  const p = info.param;
  field(f, p.key, `${p.label}, ${p.unit}`, {type: 'number', min: p.min, max: p.max}, c.config[p.key]);
  const x = info.extra;
  if (x.key === 'name') field(f, 'name', 'Ім\'я пристрою', {type: 'text', maxLength: 20, pattern: '[A-Za-z0-9_\\-]+'}, c.config.name);
  if (x.key === 'api_s') field(f, 'api_s', 'Період запиту, с', {type: 'number', min: 30, max: 3600}, c.config.api_s);
  if (x.key === 'report') {
    field(f, 'report', 'Звіти (periodic/change)', {type: 'text', pattern: 'periodic|change'}, c.config.report);
    field(f, 'delta', 'Поріг зміни', {type: 'number', step: 0.1, min: 0.1}, c.config.delta);
  }
  $('bHost').value = c.broker.host; $('bPort').value = c.broker.port;
  $('brkNote').textContent = c.broker.default ? 'брокер з прошивки (variant.h)' : 'брокер збережено в NVS';
}
$('cfg').onsubmit = e => {
  e.preventDefault();
  const out = {};
  for (const i of $('cfg').elements) if (i.name) out[i.name] = i.type === 'number' ? Number(i.value) : i.value;
  act('config/set', out, 'Збережено');
};
$('brk').onsubmit = e => { e.preventDefault(); act('broker/set', {host: $('bHost').value.trim(), port: Number($('bPort').value)}, 'Брокер змінено'); };
$('bDef').onclick = () => act('broker/set', {host: 'default'}, 'Брокер за замовчуванням');

// ---------- Журнал ----------
const logRows = [];
function addLog(r) {
  if (logRows.length && r.n <= logRows[0].n) return;   // уже є (після дочитування)
  logRows.unshift(r); if (logRows.length > 100) logRows.pop();
  const s = $('logSrc');
  if (![...s.options].some(o => o.value === r.src)) s.append(el('option', {value: r.src}, r.src));
  drawLog();
}
function drawLog() {
  const src = $('logSrc').value, tb = $('log'); tb.textContent = '';
  for (const r of logRows) {
    if (src && r.src !== src) continue;
    const tr = el('tr');
    tr.append(el('td', {}, r.n), el('td', {}, r.time || `+${r.up} с (запуск ${r.boot})`), el('td', {}, r.src), el('td', {className: 'msg'}, r.msg));
    tb.append(tr);
  }
  $('logInfo').textContent = `(${info.log}, показано ${logRows.length})`;
}
async function loadLog() {
  const rows = await rest('GET', '/api/log?n=30');
  logRows.length = 0; rows.reverse().forEach(r => logRows.push(r)); drawLog();
}
$('logSrc').onchange = drawLog;
$('logRefresh').onclick = () => loadLog().catch(e => toast(e.message, true));
$('logClear').onclick = async () => {
  if (!confirm('Очистити журнал на пристрої?')) return;
  try { await rest('DELETE', '/api/log'); await loadLog(); toast('Журнал очищено'); } catch (e) { toast(e.message, true); }
};

// ---------- Керування ----------
$('ledBtn').onclick = () => act('led/set', {state: st.led.state === 'ON' ? 'OFF' : 'ON'});
$('ledBr').onchange = () => act('led/set', {brightness: Number($('ledBr').value)});
$('ledBr').oninput = () => { $('ledBrV').textContent = $('ledBr').value + ' %'; };
$('ledFx').onchange = () => act('led/set', {state: 'ON', effect: $('ledFx').value});

// Повний стан — на старті і після кожного перепідключення (пристрій міг перезапуститися).
// Запити — по одному, а не паралельно: кожна відповідь займає купу пристрою, а її на S2 обмаль.
async function refresh() {
  renderState(await rest('GET', '/api/state'));
  renderConfig(await rest('GET', '/api/config'));
  await loadLog();
  // віджет — окремо: його помилка не має ламати решту сторінки
  if (typeof widgetInit === 'function') { try { await widgetInit(); } catch (e) { toast('Віджет: ' + e.message, true); } }
}
async function start() {
  try {
    info = await rest('GET', '/api/info');
    document.title = $('title').textContent = `ПЛК ${info.prefix}`;
    $('fsmTitle').textContent = info.object;
    $('senL').textContent = info.sensor.label; $('apiL').textContent = info.api.label;
    for (const b of info.buttons) { const x = el('button', {}, b.label); x.onclick = () => act('fsm/set', b.cmd); $('fsmBtns').append(x); }
    await refresh();
    connect();
  } catch (e) { toast('Немає зв\'язку з пристроєм: ' + e.message, true); setTimeout(start, 3000); }
}
setInterval(() => { if (lastMsg && Date.now() - lastMsg > 6000) setLive(false, 'немає оновлень ' + Math.round((Date.now() - lastMsg) / 1000) + ' с'); }, 1000);
)PTIR"
#if WEB_WIDGET == 1
R"PTIR(// ---------- Віджет 1: графік датчика ----------
// TODO (Л5, завдання 7): widgetInit() — GET /api/history, намалювати лінію в <svg id="chart"> (елемент polyline,
//   координати — з масштабу: час роботи по X, значення по Y; підписи мін/макс); widgetOn(type, data) —
//   для type === 'point' додати точку [up, value] (не більше 120) і перемалювати.
)PTIR"
#elif WEB_WIDGET == 2
R"PTIR(// ---------- Віджет 2: лічильники ресурсу ----------
// TODO (Л5, завдання 7): widgetState(w) — показати w.counters (on_s — fmtS(), starts, fsm, saved_ago) у #cOn, #cSt,
//   #cFsm, #cSaved; кнопка #cReset — confirm(), потім rest('POST', '/api/counters/reset', {confirm: 'yes'}).
)PTIR"
#elif WEB_WIDGET == 3
R"PTIR(// ---------- Віджет 3: історія запусків ----------
// TODO (Л5, завдання 7): widgetInit() — GET /api/boots і рядки таблиці #boots: номер, час (або «—»), причина.
//   Таблицю спершу очистити: widgetInit() викликається й після кожного перепідключення.
let bootsVer = null;
async function widgetInit() {
  const rows = await rest('GET', '/api/boots');
  const tb = $('boots'); tb.textContent = '';
  for (const b of rows) {
    const tr = el('tr');
    tr.append(el('td', {}, b.boot), el('td', {}, b.time || '—'), el('td', {}, b.reason));
    tb.append(tr);
  }
}
// Пристрій перезапустився або дописав час запуску — перечитати таблицю (SSE після перезапуску не робить refresh()).
function widgetState(w) {
  if (w.ver === undefined) return;
  if (bootsVer !== null && w.ver !== bootsVer) widgetInit().catch(e => toast('Віджет: ' + e.message, true));
  bootsVer = w.ver;
}
)PTIR"
#elif WEB_WIDGET == 4
R"PTIR(// ---------- Віджет 4: файли ----------
// TODO (Л5, завдання 7): widgetInit() — GET /api/files: місце LittleFS і записи NVS (#fFs, #fNvs), рядки таблиці
//   #files (посилання на /api/file?name=…, розмір, кнопка «Видалити» — DELETE; для locked — неактивна);
//   форма #upl — FormData з полем file, fetch(url('/api/file'), {method: 'POST', body: fd}), потім widgetInit().
)PTIR"
#elif WEB_WIDGET == 5
R"PTIR(// ---------- Віджет 5: резервна копія і скидання ----------
// TODO (Л5, завдання 7): #bkSave — GET /api/backup і збереження у файл (Blob + <a download>);
//   #bkLoad — прочитати вибраний файл (await file.text()), JSON.parse, POST /api/restore, потім refresh();
//   #bkFactory — prompt(...) === 'FACTORY', потім POST /api/factory {confirm: 'FACTORY'}.
)PTIR"
#elif WEB_WIDGET == 6
R"PTIR(// ---------- Віджет 6: Wi-Fi і сканер ----------
// TODO (Л5, завдання 7): widgetInit() — GET /api/wifi у #wifi (пари «назва — значення») і GET /api/wifi/scan у
//   таблицю #nets (сортування за RSSI); кнопка #scan — act('wifi/scan', 'start'); widgetOn('scan', data) —
//   нова таблиця; widgetState(w) — кнопка неактивна, поки w.scanning.
)PTIR"
#endif
R"PTIR(start();
</script></body></html>
)PTIR";
