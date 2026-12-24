(() => {
  'use strict';

  const $ = (sel, root = document) => root.querySelector(sel);
  const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));

  const ACCENTS = {
    champagne: { main: '#e6d0a8', rgb: '230,208,168', ink: '#1b1710' },
    ice: { main: '#a9d8f5', rgb: '169,216,245', ink: '#0c1a24' },
    lavender: { main: '#b9a8ff', rgb: '185,168,255', ink: '#15122a' },
    lime: { main: '#c8eb87', rgb: '200,235,135', ink: '#131a0b' },
    rose: { main: '#f2a3b3', rgb: '242,163,179', ink: '#241015' },
    mono: { main: '#e9e5dc', rgb: '233,229,220', ink: '#151413' },
  };

  const STARTER_SCRIPT =
    '-- bewst.me - Luau script\n' +
    'local players = game:GetService("Players")\n' +
    'local me = players.LocalPlayer\n' +
    'local part = Instance.new("Part")\n' +
    'part.Name = "bewst_example"\n' +
    'print("Hello from bewst.me!", part.ClassName, me and me.Name)\n' +
    'return part.ClassName\n';

  const state = {
    info: null,
    config: { dim: 30, blur: 12, accent: 'champagne', devMode: false, backgroundUrl: null, background: '' },
    status: { ready: false, pid: 0, running: false },
    busy: 0,
    page: 'editor',
    files: { workspace: [], autoexec: [], scripts: [] },
    current: { folder: null, name: '', path: '' },
    tabs: [],
    activeTabId: 0,
    tabSeq: 0,
    untitledSeq: 1,
    collapsed: { workspace: false, autoexec: false, scripts: false },
    dirty: false,
    watch: false,
    watchBusy: false,
    lastReport: null,
    findings: [],
    selectedFinding: -1,
    logs: null,
    versions: null,
    filesBusy: false,
  };

  // ------------------------------------------------------------------ bridge

  let msgSeq = 0;
  const pending = new Map();

  function call(cmd, args = {}) {
    return new Promise((resolve, reject) => {
      const id = 'm' + (++msgSeq);
      pending.set(id, { resolve, reject });
      try {
        window.chrome.webview.postMessage({ id, cmd, args });
      } catch (err) {
        pending.delete(id);
        reject(err);
      }
    });
  }

  window.chrome.webview.addEventListener('message', (ev) => {
    const msg = ev.data;
    if (!msg || typeof msg !== 'object') return;
    if (msg.event) {
      if (msg.event === 'maximized') {
        $('#winMaxIcon').setAttribute('href', msg.data ? '#i-restore' : '#i-max');
      }
      return;
    }
    const p = pending.get(msg.id);
    if (!p) return;
    pending.delete(msg.id);
    if (msg.ok) p.resolve(msg.data);
    else p.reject(new Error(msg.error || 'Request failed'));
  });

  // ------------------------------------------------------------------ helpers

  function esc(s) {
    return String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  }

  function truncate(s, max) {
    s = String(s || '');
    return s.length <= max ? s : s.slice(0, max - 1) + '…';
  }

  function toast(message, kind = 'info') {
    const el = document.createElement('div');
    el.className = 'toast ' + kind;
    const icon = kind === 'ok' ? 'check' : kind === 'err' ? 'alert' : 'sparkle';
    el.innerHTML = `<svg class="ic"><use href="#i-${icon}"/></svg><span></span>`;
    el.querySelector('span').textContent = message;
    $('#toasts').appendChild(el);
    setTimeout(() => {
      el.classList.add('out');
      setTimeout(() => el.remove(), 260);
    }, 3200);
  }

  let modalResolve = null;

  function showConfirm({ title = 'Confirm', text = '', confirmLabel = 'Confirm', icon = 'alert' } = {}) {
    const backdrop = $('#modalBackdrop');
    $('#modalTitle').textContent = title;
    $('#modalText').textContent = text;
    $('#modalConfirm').textContent = confirmLabel;
    $('#modalIconUse').setAttribute('href', '#i-' + icon);
    backdrop.hidden = false;
    requestAnimationFrame(() => backdrop.classList.add('open'));
    setTimeout(() => {
      try { $('#modalCancel').focus(); } catch { /* ignore */ }
    }, 40);
    return new Promise((resolve) => { modalResolve = resolve; });
  }

  function closeModal(result) {
    const resolve = modalResolve;
    if (!resolve) return;
    modalResolve = null;
    const backdrop = $('#modalBackdrop');
    backdrop.classList.remove('open');
    setTimeout(() => {
      backdrop.hidden = true;
      resolve(result);
    }, 170);
  }

  function buildEmptyPanel({ icon = 'file', title = '', desc = '', compact = false } = {}) {
    const wrap = document.createElement('div');
    wrap.className = 'empty-panel' + (compact ? ' compact' : '');
    wrap.innerHTML = `<div class="empty-glyph"><svg class="ic"><use href="#i-${icon}"/></svg></div><div class="empty-title"></div><div class="empty-desc"></div>`;
    wrap.querySelector('.empty-title').textContent = title;
    wrap.querySelector('.empty-desc').textContent = desc;
    return wrap;
  }

  function spinOnce(btn) {
    if (!btn) return;
    const icon = btn.querySelector('.ic');
    if (!icon) return;
    icon.classList.remove('spin');
    void icon.getBoundingClientRect();
    icon.classList.add('spin');
    setTimeout(() => icon.classList.remove('spin'), 560);
  }

  function setBusy(on) {
    state.busy = Math.max(0, state.busy + (on ? 1 : -1));
    const busy = state.busy > 0;
    document.body.classList.toggle('is-busy', busy);
    $('#topProgress').classList.toggle('on', busy);
    refreshActionButtons();
  }

  async function busyTask(fn) {
    if (state.busy > 0) return;
    setBusy(true);
    try { await fn(); }
    finally { setBusy(false); }
  }

  function refreshActionButtons() {
    const busy = state.busy > 0;
    $$('[data-hub-action="run"], [data-hub-action="load"], #hubDetailRun, #hubDetailLoad, #hubDetailQueue, #hubUrlFetch, [data-launch-place], #runBtn, #attachBtn, #launchPinnedBtn').forEach((b) => { b.disabled = busy; });
    $$('.v-launch').forEach((b) => { b.disabled = busy; });
    const vBusy = busy || state.watchBusy;
    $('#checkBtn').disabled = vBusy;
    $('#selftestBtn').disabled = vBusy;
  }

  // ------------------------------------------------------------------ syntax highlighting

  const TOKEN_RE = /(--\[\[[\s\S]*?\]\]|--[^\n]*)|("(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*')|(\b(?:0[xX][0-9a-fA-F]+|\d+(?:\.\d+)?)\b)|(\b(?:and|break|continue|do|else|elseif|end|false|for|function|if|in|local|nil|not|or|repeat|return|then|true|until|while|export|type)\b)|(\b(?:print|warn|error|assert|pcall|xpcall|select|type|typeof|tostring|tonumber|pairs|ipairs|next|Instance|Vector3|Vector2|CFrame|Color3|UDim2|UDim|Enum|task|game|workspace|script|require|setmetatable|getmetatable|rawget|rawset|string|table|math|os|coroutine|debug|getgenv|getthreadidentity|setthreadidentity|request|http_request|identifyexecutor|loadstring|tick|time|wait|spawn|delay)\b)/g;

  function highlightLua(src) {
    let out = '';
    let last = 0;
    TOKEN_RE.lastIndex = 0;
    let m;
    while ((m = TOKEN_RE.exec(src))) {
      if (m.index > last) out += esc(src.slice(last, m.index));
      const cls = m[1] ? 'tok-comment' : m[2] ? 'tok-string' : m[3] ? 'tok-number' : m[4] ? 'tok-keyword' : 'tok-builtin';
      out += `<span class="${cls}">${esc(m[0])}</span>`;
      last = m.index + m[0].length;
      if (m[0].length === 0) TOKEN_RE.lastIndex++;
    }
    if (last < src.length) out += esc(src.slice(last));
    return out;
  }

  // ------------------------------------------------------------------ code editor component

  function createEditor(shell, opts = {}) {
    const gutter = shell.querySelector('.gutter');
    const zone = shell.querySelector('.code-zone');
    const pre = shell.querySelector('.code-highlight');
    const code = pre.querySelector('code');
    const ta = shell.querySelector('.code-input');
    let raf = 0;
    const LINE_HEIGHT = 18;
    const PAD_TOP = 9;

    const activeLine = document.createElement('div');
    activeLine.className = 'active-line';
    zone.insertBefore(activeLine, zone.firstChild);

    function updateActiveLine() {
      if (!opts.activeLine) { activeLine.style.opacity = '0'; return; }
      const caret = ta.selectionDirection === 'backward' ? ta.selectionStart : ta.selectionEnd;
      const before = ta.value.slice(0, caret);
      const line = before.split('\n').length - 1;
      const top = PAD_TOP + line * LINE_HEIGHT - ta.scrollTop;
      if (top + LINE_HEIGHT < 0 || top > zone.clientHeight) {
        activeLine.style.opacity = '0';
        return;
      }
      activeLine.style.opacity = '1';
      activeLine.style.transform = `translateY(${top}px)`;
    }

    function renderGutter() {
      const n = Math.max(1, ta.value.split('\n').length);
      let out = '';
      for (let i = 1; i <= n; i++) out += i + (i < n ? '\n' : '');
      gutter.textContent = out;
    }

    function renderHighlight() {
      const src = ta.value;
      if (!src) { code.textContent = ''; return; }
      if (src.length > 250000) { code.textContent = src + '\n'; return; }
      code.innerHTML = highlightLua(src) + '\n';
    }

    function syncScroll() {
      pre.scrollTop = ta.scrollTop;
      pre.scrollLeft = ta.scrollLeft;
      gutter.scrollTop = ta.scrollTop;
      updateActiveLine();
    }

    function refresh() {
      renderGutter();
      renderHighlight();
      syncScroll();
    }

    function schedule() {
      if (raf) return;
      raf = requestAnimationFrame(() => {
        raf = 0;
        refresh();
        if (opts.onCursor) opts.onCursor();
      });
    }

    function emitInput() {
      ta.dispatchEvent(new Event('input', { bubbles: true }));
    }

    function insertText(text) {
      const s = ta.selectionStart;
      const e = ta.selectionEnd;
      ta.setRangeText(text, s, e, 'end');
      emitInput();
    }

    function autoIndent() {
      const s = ta.selectionStart;
      const before = ta.value.slice(0, s);
      const lineStart = before.lastIndexOf('\n') + 1;
      const line = before.slice(lineStart);
      const indent = (line.match(/^[ \t]*/) || [''])[0];
      const trimmed = line.trimEnd();
      const extra = /(?:\b(?:then|do|function|repeat)|[{(])\s*$/.test(trimmed) ? '    ' : '';
      ta.setRangeText('\n' + indent + extra, ta.selectionStart, ta.selectionEnd, 'end');
      emitInput();
    }

    ta.addEventListener('scroll', syncScroll, { passive: true });
    ta.addEventListener('input', () => {
      schedule();
      if (opts.onInput) opts.onInput();
    });
    ta.addEventListener('keydown', (e) => {
      if (e.key === 'Tab' && !e.ctrlKey && !e.altKey && !e.metaKey) {
        e.preventDefault();
        insertText('    ');
        return;
      }
      if (e.key === 'Enter' && !e.ctrlKey && !e.metaKey && !e.altKey && !e.isComposing) {
        e.preventDefault();
        autoIndent();
        return;
      }
      if (e.key === 'Backspace' && ta.selectionStart === ta.selectionEnd) {
        const s = ta.selectionStart;
        const before = ta.value.slice(0, s);
        const lineStart = before.lastIndexOf('\n') + 1;
        if (s - lineStart >= 4 && /^[ ]+$/.test(before.slice(lineStart, s)) && / {4}$/.test(before)) {
          e.preventDefault();
          ta.setRangeText('', s - 4, s, 'end');
          emitInput();
        }
      }
    });
    ta.addEventListener('keyup', () => { updateActiveLine(); if (opts.onCursor) opts.onCursor(); });
    ta.addEventListener('click', () => { updateActiveLine(); if (opts.onCursor) opts.onCursor(); });
    ta.addEventListener('select', () => { updateActiveLine(); if (opts.onCursor) opts.onCursor(); });

    return {
      ta,
      get value() { return ta.value; },
      set value(v) {
        ta.value = v || '';
        refresh();
        ta.scrollTop = 0;
        ta.scrollLeft = 0;
        syncScroll();
        if (opts.onCursor) opts.onCursor();
      },
      refresh,
      focus() { ta.focus(); },
      insert(text) { insertText(text); },
      setView({ selectionStart, selectionEnd, scrollTop, scrollLeft }) {
        const len = ta.value.length;
        const s = Math.max(0, Math.min(len, selectionStart || 0));
        const e = Math.max(s, Math.min(len, selectionEnd ?? s));
        ta.selectionStart = s;
        ta.selectionEnd = e;
        ta.scrollTop = Math.max(0, scrollTop || 0);
        ta.scrollLeft = Math.max(0, scrollLeft || 0);
        syncScroll();
        if (opts.onCursor) opts.onCursor();
      },
    };
  }

  // ------------------------------------------------------------------ background / appearance

  function applyAppearance(cfg) {
    const c = Object.assign({ dim: 30, blur: 12, accent: 'champagne', devMode: false, backgroundUrl: null, background: '' }, state.config || {}, cfg || {});
    c.dim = Math.max(0, Math.min(90, Number(c.dim ?? 30)));
    c.blur = Math.max(0, Math.min(32, Number(c.blur ?? 12)));
    if (!ACCENTS[c.accent]) c.accent = 'champagne';
    c.devMode = !!c.devMode;
    state.config = c;

    const root = document.documentElement.style;
    root.setProperty('--bg-blur', c.blur + 'px');
    const d = c.dim / 100;
    root.setProperty('--bg-dim-top', Math.min(0.95, d + 0.08).toFixed(2));
    root.setProperty('--bg-dim-mid', d.toFixed(2));
    root.setProperty('--bg-dim-bot', Math.min(0.97, d + 0.14).toFixed(2));
    const acc = ACCENTS[c.accent] || ACCENTS.champagne;
    root.setProperty('--accent', acc.main);
    root.setProperty('--accent-rgb', acc.rgb);
    root.setProperty('--accent-ink', acc.ink);

    const url = c.backgroundUrl || 'assets/default-bg.svg';
    $('#bg-image').style.backgroundImage = `url("${url}")`;
    const preview = $('#bgPreview');
    if (preview) preview.style.backgroundImage = `url("${url}")`;
    if ($('#dimSlider')) {
      $('#dimSlider').value = String(c.dim);
      $('#dimValue').textContent = c.dim + '%';
      $('#blurSlider').value = String(c.blur);
      $('#blurValue').textContent = c.blur + 'px';
    }
    $$('.swatch').forEach((b) => b.classList.toggle('active', b.dataset.accent === c.accent));
    applyDevMode(c.devMode);
  }

  function applyDevMode(enabled) {
    const on = !!enabled;
    const btn = $('#navViolations');
    if (btn) btn.hidden = !on;
    // The executor log viewer is a build-time tool, not part of the shipped
    // loader UI, so it stays behind the same switch as the Violations tab.
    const logBtn = $('#navLogs');
    if (logBtn) logBtn.hidden = !on;
    const toggle = $('#devToggle');
    if (toggle) toggle.checked = on;
    if (!on && (state.page === 'violations' || state.page === 'logs')) {
      showPage('editor');
    } else {
      updateNavIndicator();
    }
  }

  let appearanceTimer = 0;
  function queuePersistAppearance() {
    clearTimeout(appearanceTimer);
    appearanceTimer = setTimeout(async () => {
      try {
        const res = await call('setAppearance', {
          dim: state.config.dim,
          blur: state.config.blur,
          accent: state.config.accent,
          devMode: !!state.config.devMode,
        });
        if (res) {
          state.config = Object.assign({}, state.config, res);
          if (!state.config.backgroundUrl) state.config.backgroundUrl = null;
        }
      } catch (err) { /* silent */ }
    }, 160);
  }

  async function chooseBackground() {
    try {
      const res = await call('pickBackground');
      if (!res.cancelled) {
        applyAppearance(res.config);
        toast('Background updated', 'ok');
      }
    } catch (err) {
      toast('Background failed: ' + err.message, 'err');
    }
  }

  async function clearBackground() {
    try {
      const res = await call('clearBackground');
      applyAppearance(res.config);
      toast('Background cleared', 'ok');
    } catch (err) {
      toast('Could not clear background: ' + err.message, 'err');
    }
  }

  // ------------------------------------------------------------------ terminal

  function lineClassFor(text) {
    const t = String(text).trimStart();
    if (t.startsWith('[+]')) return 't-ok';
    if (t.startsWith('[-]')) return 't-err';
    if (t.startsWith('[!]')) return 't-warn';
    if (t.startsWith('> ')) return 't-cmd';
    if (t.startsWith('[*]')) return 't-muted';
    return '';
  }

  function appendTermText(text, forceClass = '') {
    if (text === null || text === undefined || text === '') return;
    const body = $('#termBody');
    const lines = String(text).replace(/\r\n/g, '\n').replace(/\r/g, '\n').split('\n');
    for (const raw of lines) {
      if (raw.length === 0 && forceClass) continue;
      const div = document.createElement('div');
      div.className = 'term-line ' + (forceClass || lineClassFor(raw));
      div.textContent = raw.length ? raw : ' ';
      body.appendChild(div);
    }
    while (body.children.length > 900) body.removeChild(body.firstChild);
    body.scrollTop = body.scrollHeight;
  }

  // ------------------------------------------------------------------ status

  function applyStatus(st) {
    state.status = st || { ready: false, pid: 0, running: false };
    const pill = $('#statusPill');
    pill.classList.remove('attached', 'running', 'busy', 'error');
    let text = 'Not connected';
    if (state.status.ready) {
      pill.classList.add('attached');
      text = state.status.pid ? `Attached · PID ${state.status.pid}` : 'Attached';
    } else if (state.status.running) {
      pill.classList.add('running');
      text = 'Running · not attached';
    }
    $('#statusText').textContent = text;
    $('#termStatus').textContent = text;
    const ab = $('#attachBtn');
    ab.classList.toggle('attached', !!state.status.ready);
    $('#attachBtnText').textContent = state.status.ready ? 'Attached' : 'Attach';
  }

  function setStatusBusy(text) {
    const pill = $('#statusPill');
    pill.classList.remove('attached', 'running', 'error');
    pill.classList.add('busy');
    $('#statusText').textContent = text;
    $('#termStatus').textContent = text;
  }

  let statusProbeBusy = false;
  async function refreshStatus(manual = false) {
    if (statusProbeBusy) return null;
    statusProbeBusy = true;
    try {
      const st = await call('status');
      applyStatus(st);
      return st;
    } catch (err) {
      if (manual) toast('Status failed: ' + err.message, 'err');
      return null;
    } finally {
      statusProbeBusy = false;
    }
  }

  // ------------------------------------------------------------------ files / editor

  const mainEditor = createEditor($('#mainEditorShell'), {
    activeLine: true,
    onInput: () => {
      const tab = activeTab();
      if (tab) {
        tab.content = mainEditor.value;
        if (!tab.dirty) {
          tab.dirty = true;
          state.dirty = true;
          syncCurrent(false);
          updateEditorChrome();
          renderTabs();
        }
      }
      updateCursorStatus();
    },
    onCursor: () => updateCursorStatus(),
  });

  function activeTab() {
    return state.tabs.find((t) => t.id === state.activeTabId) || null;
  }

  function tabDisplayName(tab) {
    if (!tab) return 'Untitled';
    if (tab.folder || tab.path || tab.name) return tab.name || 'untitled.lua';
    return tab.untitledNumber ? `Untitled ${tab.untitledNumber}` : 'Untitled';
  }

  function syncCurrent(saveView = false) {
    const tab = activeTab();
    if (!tab) {
      state.current = { folder: null, name: '', path: '' };
      state.dirty = false;
      return;
    }
    if (saveView) {
      tab.selectionStart = mainEditor.ta.selectionStart;
      tab.selectionEnd = mainEditor.ta.selectionEnd;
      tab.scrollTop = mainEditor.ta.scrollTop;
      tab.scrollLeft = mainEditor.ta.scrollLeft;
    }
    state.current = { folder: tab.folder || null, name: tab.name || '', path: tab.path || '' };
    state.dirty = !!tab.dirty;
  }

  function updateCursorStatus() {
    const ta = mainEditor.ta;
    const pos = Math.min(ta.selectionStart, ta.value.length);
    const before = ta.value.slice(0, pos);
    const line = before.split('\n').length;
    const col = pos - before.lastIndexOf('\n');
    $('#editorStatus').textContent = `Ln ${line}, Col ${col} · Spaces: 4 · UTF-8 · Luau`;
  }

  function updateEditorChrome() {
    const tab = activeTab();
    const hint = !tab
      ? 'unsaved'
      : tab.path
        ? tab.path
        : tab.folder
          ? `${tab.folder} / ${tab.name}`
          : tab.name
            ? `${tab.name} · unsaved`
            : 'unsaved';
    const hintEl = $('#editorPathHint');
    if (hintEl) hintEl.textContent = hint;
  }

  function renderTabs() {
    const strip = $('#tabStrip');
    if (!strip) return;
    strip.innerHTML = '';
    for (const tab of state.tabs) {
      const el = document.createElement('div');
      el.className = 'tab' + (tab.id === state.activeTabId ? ' active' : '');
      el.dataset.tabId = String(tab.id);
      el.title = tab.path || tabDisplayName(tab);

      const main = document.createElement('button');
      main.type = 'button';
      main.className = 'tab-main';
      main.innerHTML = '<svg class="ic"><use href="#i-file"/></svg><span class="tab-name"></span>';
      main.querySelector('.tab-name').textContent = tabDisplayName(tab);
      main.addEventListener('click', () => switchTab(tab.id));
      el.appendChild(main);

      if (tab.dirty) {
        const dot = document.createElement('span');
        dot.className = 'dirty-dot';
        dot.title = 'Unsaved changes';
        el.appendChild(dot);
      }

      const close = document.createElement('button');
      close.type = 'button';
      close.className = 'tab-close';
      close.title = 'Close tab';
      close.innerHTML = '<svg class="ic"><use href="#i-x"/></svg>';
      close.addEventListener('click', (e) => {
        e.stopPropagation();
        closeTab(tab.id);
      });
      el.appendChild(close);
      el.addEventListener('auxclick', (e) => {
        if (e.button === 1) {
          e.preventDefault();
          closeTab(tab.id);
        }
      });
      strip.appendChild(el);
    }
    requestAnimationFrame(scrollActiveTabIntoView);
  }

  function scrollActiveTabIntoView() {
    const strip = $('#tabStrip');
    if (!strip) return;
    const active = strip.querySelector('.tab.active');
    if (!active) return;
    const left = active.offsetLeft;
    const right = left + active.offsetWidth;
    if (left < strip.scrollLeft) strip.scrollLeft = Math.max(0, left - 8);
    else if (right > strip.scrollLeft + strip.clientWidth) strip.scrollLeft = right - strip.clientWidth + 8;
  }

  function loadActiveTabIntoEditor(restoreView = false) {
    const tab = activeTab();
    if (!tab) return;
    mainEditor.value = tab.content || '';
    if (restoreView) {
      mainEditor.setView({
        selectionStart: tab.selectionStart ?? 0,
        selectionEnd: tab.selectionEnd ?? tab.selectionStart ?? 0,
        scrollTop: tab.scrollTop ?? 0,
        scrollLeft: tab.scrollLeft ?? 0,
      });
    } else {
      mainEditor.focus();
    }
    syncCurrent(false);
    updateEditorChrome();
    updateCursorStatus();
    renderTabs();
    renderFiles();
  }

  function addTab(meta = {}) {
    const tab = {
      id: ++state.tabSeq,
      folder: meta.folder || null,
      name: meta.name || '',
      path: meta.path || '',
      content: meta.content || '',
      dirty: !!meta.dirty,
      untitledNumber: meta.untitledNumber || 0,
      sourceKey: meta.sourceKey || '',
      selectionStart: 0,
      selectionEnd: 0,
      scrollTop: 0,
      scrollLeft: 0,
    };
    state.tabs.push(tab);
    return tab;
  }

  function switchTab(id) {
    if (id === state.activeTabId) return;
    if (!state.tabs.some((t) => t.id === id)) return;
    syncCurrent(true);
    state.activeTabId = id;
    loadActiveTabIntoEditor(true);
    mainEditor.focus();
  }

  function newTab() {
    syncCurrent(true);
    const tab = addTab({ untitledNumber: ++state.untitledSeq, content: '' });
    state.activeTabId = tab.id;
    loadActiveTabIntoEditor(false);
    mainEditor.focus();
  }

  async function closeTab(id) {
    const initial = state.tabs.findIndex((t) => t.id === id);
    if (initial < 0) return;
    const tab0 = state.tabs[initial];
    if (tab0.dirty) {
      const ok = await showConfirm({
        title: 'Close unsaved tab?',
        text: `"${tabDisplayName(tab0)}" has unsaved changes. Closing it will discard them.`,
        confirmLabel: 'Discard & Close',
        icon: 'trash',
      });
      if (!ok) return;
    }
    const idx = state.tabs.findIndex((t) => t.id === id);
    if (idx < 0) return;
    const tab = state.tabs[idx];
    if (state.activeTabId === id) syncCurrent(true);
    state.tabs.splice(idx, 1);
    if (state.tabs.length === 0) {
      const fresh = addTab({ untitledNumber: 1, content: '' });
      state.untitledSeq = Math.max(state.untitledSeq, 1);
      state.activeTabId = fresh.id;
      loadActiveTabIntoEditor(false);
      return;
    }
    if (state.activeTabId === id) {
      const next = state.tabs[Math.min(idx, state.tabs.length - 1)];
      state.activeTabId = next.id;
      loadActiveTabIntoEditor(false);
    } else {
      renderTabs();
    }
  }

  function openTab(meta, switchTo = true) {
    let existing = null;
    if (meta.sourceKey) existing = state.tabs.find((t) => t.sourceKey && t.sourceKey === meta.sourceKey);
    else if (meta.folder && meta.name) existing = state.tabs.find((t) => t.folder === meta.folder && t.name === meta.name);
    else if (meta.path) existing = state.tabs.find((t) => t.path && t.path === meta.path);
    if (existing) {
      if (!existing.dirty && typeof meta.content === 'string') {
        existing.content = meta.content;
        if (existing.id === state.activeTabId) loadActiveTabIntoEditor(false);
      }
      if (switchTo && existing.id !== state.activeTabId) switchTab(existing.id);
      return existing;
    }
    syncCurrent(true);
    const tab = addTab(meta);
    state.activeTabId = tab.id;
    loadActiveTabIntoEditor(false);
    mainEditor.focus();
    return tab;
  }

  function startUntitled() {
    state.tabs = [];
    state.tabSeq = 0;
    state.untitledSeq = 1;
    const tab = addTab({ untitledNumber: 1, content: STARTER_SCRIPT });
    state.activeTabId = tab.id;
    loadActiveTabIntoEditor(false);
  }

  async function refreshFiles() {
    if (state.filesBusy) return;
    state.filesBusy = true;
    try {
      const data = await call('listFiles');
      state.files = { workspace: data.workspace || [], autoexec: data.autoexec || [], scripts: data.scripts || [] };
      renderFiles();
    } catch (err) {
      toast('Could not list files: ' + err.message, 'err');
    } finally {
      state.filesBusy = false;
    }
  }

  function renderFiles() {
    const list = $('#filesList');
    if (!list) return;
    const filter = ($('#fileSearch').value || '').trim().toLowerCase();
    list.innerHTML = '';
    const saveCollapsed = () => {
      try { localStorage.setItem('bewst.collapsed', JSON.stringify(state.collapsed)); } catch { /* ignore */ }
    };

    const addFolder = (folder, label, files) => {
      const isCollapsed = !!state.collapsed[folder];
      const head = document.createElement('div');
      head.className = 'folder-head' + (isCollapsed ? ' collapsed' : '');

      const toggle = document.createElement('button');
      toggle.className = 'folder-toggle';
      toggle.title = isCollapsed ? `Expand ${label}` : `Collapse ${label}`;
      toggle.innerHTML = '<svg class="ic chev"><use href="#i-chevron"/></svg><svg class="ic fold-ic"><use href="#i-folder"/></svg><span class="fold-label"></span><span class="count"></span>';
      toggle.querySelector('.fold-label').textContent = label;
      toggle.querySelector('.count').textContent = String(files.length);
      toggle.addEventListener('click', (e) => {
        e.stopPropagation();
        state.collapsed[folder] = !state.collapsed[folder];
        saveCollapsed();
        renderFiles();
      });
      head.appendChild(toggle);

      const add = document.createElement('button');
      add.className = 'folder-add';
      add.title = `New script in ${label}`;
      add.innerHTML = '<svg class="ic"><use href="#i-plus"/></svg>';
      add.addEventListener('click', (e) => {
        e.stopPropagation();
        createFileIn(folder);
      });
      head.appendChild(add);
      list.appendChild(head);

      if (isCollapsed) return;

      const shown = files.filter((n) => !filter || n.toLowerCase().includes(filter));
      if (!shown.length) {
        const empty = document.createElement('div');
        empty.className = 'empty-mini';
        empty.textContent = filter ? 'No matching files' : 'Empty — click + to add a script';
        list.appendChild(empty);
        return;
      }
      for (const name of shown) {
        const active = state.current.folder === folder && state.current.name === name;
        const b = document.createElement('button');
        b.className = 'file-item' + (active ? ' active' : '');
        b.innerHTML = '<svg class="ic"><use href="#i-file"/></svg><span></span>';
        b.querySelector('span').textContent = name;
        b.title = `${folder}/${name}`;
        b.addEventListener('click', () => openFile(folder, name));
        list.appendChild(b);
      }
    };

    addFolder('workspace', 'Workspace', state.files.workspace || []);
    addFolder('autoexec', 'AutoExec', state.files.autoexec || []);
    addFolder('scripts', 'Scripts', state.files.scripts || []);
  }

  async function openFile(folder, name) {
    const existing = state.tabs.find((t) => t.folder === folder && t.name === name);
    if (existing) {
      switchTab(existing.id);
      return;
    }
    try {
      const data = await call('readFile', { folder, name });
      openTab({ folder: data.folder, name: data.name, path: data.path, content: data.content }, true);
      appendTermText(`[*] Opened ${data.path}`, 't-muted');
    } catch (err) {
      toast('Open failed: ' + err.message, 'err');
    }
  }

  async function createFileIn(folder) {
    try {
      const data = await call('createFile', { folder });
      const files = await call('listFiles');
      state.files = { workspace: files.workspace || [], autoexec: files.autoexec || [], scripts: files.scripts || [] };
      const existing = state.tabs.find((t) => t.folder === data.folder && t.name === data.name);
      if (existing) switchTab(existing.id);
      else openTab({ folder: data.folder, name: data.name, path: data.path, content: data.content }, true);
      renderFiles();
      toast(`Created ${data.name}`, 'ok');
      mainEditor.focus();
    } catch (err) {
      toast('Create failed: ' + err.message, 'err');
    }
  }

  async function openScriptDialog() {
    try {
      const res = await call('pickOpen');
      if (res.cancelled) return;
      openTab({ folder: res.folder || null, name: res.name, path: res.path, content: res.content }, true);
      appendTermText(`[*] Opened ${res.path}`, 't-muted');
    } catch (err) {
      toast('Open failed: ' + err.message, 'err');
    }
  }

  async function saveScript() {
    const tab = activeTab();
    if (!tab) return;
    const content = mainEditor.value;
    tab.content = content;
    try {
      if (tab.folder && tab.name) {
        const res = await call('writeFile', { folder: tab.folder, name: tab.name, content });
        tab.name = res.name;
        tab.path = res.path;
        tab.dirty = false;
        syncCurrent(false);
        updateEditorChrome();
        renderTabs();
        await refreshFiles();
        appendTermText(`[+] Saved ${res.path}`, 't-ok');
        toast('Script saved', 'ok');
      } else if (tab.path) {
        const res = await call('saveAbsolute', { path: tab.path, content });
        tab.folder = res.folder || null;
        tab.name = res.name;
        tab.path = res.path;
        tab.dirty = false;
        syncCurrent(false);
        updateEditorChrome();
        renderTabs();
        await refreshFiles();
        appendTermText(`[+] Saved ${res.path}`, 't-ok');
        toast('Script saved', 'ok');
      } else {
        const ext = /\.[a-z0-9]+$/i.test(tab.name || '');
        const def = tab.name && ext ? tab.name : (tab.untitledNumber ? `script_${tab.untitledNumber}.lua` : 'script.lua');
        const res = await call('pickSave', {
          defaultName: def,
          content,
        });
        if (res.cancelled) return;
        tab.folder = res.folder || null;
        tab.name = res.name;
        tab.path = res.path;
        tab.dirty = false;
        syncCurrent(false);
        updateEditorChrome();
        renderTabs();
        await refreshFiles();
        appendTermText(`[+] Saved ${res.path}`, 't-ok');
        toast('Script saved', 'ok');
      }
    } catch (err) {
      appendTermText('[-] Failed to save: ' + err.message, 't-err');
      toast('Save failed: ' + err.message, 'err');
    }
  }

  async function attachRoblox() {
    await busyTask(async () => {
      setStatusBusy('Attaching...');
      appendTermText('> rbx-exec inject', 't-cmd');
      try {
        const res = await call('attach');
        if (res.already) {
          appendTermText('[*] Already attached.', 't-muted');
          toast('Already attached', 'info');
        } else if (res.ok) {
          if (res.output) appendTermText(res.output);
          appendTermText(`[+] Attached${res.pid ? ` · PID ${res.pid}` : ''}. The executor is ready.`, 't-ok');
          toast(`Attached${res.pid ? ` · PID ${res.pid}` : ''}`, 'ok');
        } else {
          if (res.output) appendTermText(res.output);
          appendTermText(`[-] Attach failed${res.timedOut ? ' (timed out)' : ` (exit ${res.exitCode})`}.`, 't-err');
          toast('Attach failed', 'err');
        }
      } catch (err) {
        appendTermText('[-] Attach error: ' + err.message, 't-err');
        toast('Attach failed', 'err');
      } finally {
        await refreshStatus();
      }
    });
  }

  async function runCurrent(mode) {
    const source = mainEditor.value;
    if (!source.trim()) {
      appendTermText('[!] Script is empty.', 't-warn');
      toast('Script is empty', 'err');
      return;
    }
    await busyTask(async () => {
      appendTermText(`> ${mode === 'eval' ? 'Evaluate' : 'Execute'} · ${state.current.path || state.current.name || 'untitled'}`, 't-cmd');
      try {
        const res = await call('run', { source, mode });
        if (res.attachLog) appendTermText(res.attachLog);
        if (res.command) appendTermText(res.command, 't-cmd');
        if (!res.ok && !res.command && res.error) appendTermText('[-] ' + res.error, 't-err');
        if (res.stdout) appendTermText(res.stdout);
        if (res.stderr) appendTermText(res.stderr);
        if (res.ok && !String(res.stdout || '').trim() && !String(res.stderr || '').trim()) {
          appendTermText(mode === 'eval' ? '[+] ok (no return value)' : '[+] ok', 't-ok');
        }
        if (res.timedOut) appendTermText('[!] Command timed out.', 't-warn');
        if (!res.ok) {
          appendTermText(`[-] ${res.error || `rbx-exec exited with code ${res.exitCode}`}`, 't-err');
          toast(mode === 'eval' ? 'Evaluate failed' : 'Execute failed', 'err');
        } else {
          toast(mode === 'eval' ? 'Evaluated' : 'Executed', 'ok');
        }
      } catch (err) {
        appendTermText('[-] ' + err.message, 't-err');
        toast('Run failed: ' + err.message, 'err');
      } finally {
        await refreshStatus();
      }
    });
  }

  function clearEditor() {
    const tab = activeTab();
    if (!tab) return;
    const hadContent = mainEditor.value.length > 0;
    mainEditor.value = '';
    tab.content = '';
    if (hadContent) tab.dirty = true;
    syncCurrent(false);
    updateEditorChrome();
    updateCursorStatus();
    renderTabs();
    renderFiles();
  }

  // ------------------------------------------------------------------ hub (ScriptBlox)

  const HUB_STORAGE = {
    favorites: 'bewst.hub.favorites.v2',
    usage: 'bewst.hub.usage.v2',
  };
  const HUB_PAGE_SIZE = 12;
  const HUB_DETAIL_CACHE_LIMIT = 8;
  const HUB_COLORS = [
    '230, 208, 168',
    '152, 190, 255',
    '242, 163, 179',
    '132, 214, 172',
    '230, 194, 130',
    '185, 168, 255',
    '124, 210, 214',
    '236, 168, 170',
  ];
  const HUB_FILTERS = [
    { id: 'all', label: 'All' },
    { id: 'verified', label: 'Verified' },
    { id: 'keyless', label: 'Keyless' },
    { id: 'unpatched', label: 'Unpatched' },
    { id: 'universal', label: 'Universal' },
    { id: 'free', label: 'Free' },
    { id: 'paid', label: 'Paid' },
  ];
  const HUB_URL_HINT_DEFAULT = 'Paste a raw Lua/Luau script URL. GitHub blob links are converted to raw automatically. The script opens in the editor and is not added to the ScriptBlox library.';

  function readHubJson(key, fallback) {
    try {
      const raw = localStorage.getItem(key);
      if (!raw) return fallback;
      const value = JSON.parse(raw);
      return value == null ? fallback : value;
    } catch { return fallback; }
  }

  function writeHubJson(key, value) {
    try { localStorage.setItem(key, JSON.stringify(value)); } catch { /* ignore */ }
  }

  // The old bundled hub stored premade-script favorites/imports; drop those once.
  for (const legacyKey of ['bewst.hub.favorites.v1', 'bewst.hub.imports.v1', 'bewst.hub.usage.v1']) {
    try { localStorage.removeItem(legacyKey); } catch { /* ignore */ }
  }

  const hubState = {
    query: '',
    feedQuery: '',
    sort: 'views',
    filters: { verified: false, keyless: false, unpatched: false, universal: false, mode: '' },
    page: 1,
    totalPages: 1,
    hasMore: false,
    max: HUB_PAGE_SIZE,
    scripts: [],
    loading: false,
    error: '',
    endpoint: '',
    favoritesOnly: false,
    favorites: readHubJson(HUB_STORAGE.favorites, []),
    usage: readHubJson(HUB_STORAGE.usage, {}),
    trending: [],
    trendingLoading: false,
    trendingError: '',
    feedToken: 0,
    trendToken: 0,
    searchTimer: 0,
    detailKey: null,
    detailCache: new Map(),
    detailPending: new Map(),
  };
  if (!Array.isArray(hubState.favorites)) hubState.favorites = [];
  if (!hubState.usage || typeof hubState.usage !== 'object' || Array.isArray(hubState.usage)) hubState.usage = {};

  function hubKey(entry) {
    if (!entry || typeof entry !== 'object') return '';
    return String(entry.id || entry._id || entry.slug || '').trim();
  }

  function hubHash(value) {
    const s = String(value || '');
    let h = 0;
    for (let i = 0; i < s.length; i++) h = ((h << 5) - h + s.charCodeAt(i)) | 0;
    return Math.abs(h);
  }

  function hubColorFor(entry) {
    return HUB_COLORS[hubHash(hubKey(entry) || entry.title || 'scriptblox') % HUB_COLORS.length];
  }

  function hubMonogram(entry) {
    const words = String(entry.title || entry.slug || 'SB')
      .replace(/[^a-z0-9]+/gi, ' ')
      .trim()
      .split(/\s+/)
      .filter(Boolean);
    if (!words.length) return 'SB';
    if (words.length >= 2) return (words[0][0] + words[1][0]).toUpperCase();
    return words[0].slice(0, 2).toUpperCase();
  }

  function formatBytes(count) {
    const n = Number(count) || 0;
    if (n < 1024) return `${n} B`;
    if (n < 1024 * 1024) return `${(n / 1024).toFixed(n < 10240 ? 1 : 0)} KB`;
    return `${(n / (1024 * 1024)).toFixed(1)} MB`;
  }

  function formatCount(value) {
    const n = Number(value) || 0;
    if (n < 1000) return String(n);
    if (n < 1000000) return `${(n / 1000).toFixed(n < 10000 ? 1 : 0).replace(/\.0$/, '')}K`;
    if (n < 1000000000) return `${(n / 1000000).toFixed(n < 10000000 ? 1 : 0).replace(/\.0$/, '')}M`;
    return `${(n / 1000000000).toFixed(1).replace(/\.0$/, '')}B`;
  }

  function formatHubDate(raw) {
    if (!raw) return '';
    const d = new Date(raw);
    if (Number.isNaN(d.getTime())) return '';
    try {
      return d.toLocaleDateString(undefined, { year: 'numeric', month: 'short', day: 'numeric' });
    } catch { return d.toISOString().slice(0, 10); }
  }

  function hubCleanText(raw, maxLen = 1400) {
    let text = String(raw || '')
      .replace(/\r\n?/g, '\n')
      .replace(/[ \t]+\n/g, '\n')
      .replace(/\n{3,}/g, '\n\n')
      .trim();
    if (!text) return '';
    if (text.length > maxLen) {
      text = text.slice(0, maxLen).replace(/\s+\S*$/, '').trimEnd() + '…';
    }
    return text;
  }

  function hubOneLine(raw, maxLen = 150) {
    let text = String(raw || '')
      .replace(/[#>*_`~]+/g, ' ')
      .replace(/\s+/g, ' ')
      .trim();
    if (text.length > maxLen) text = text.slice(0, maxLen - 1).trimEnd() + '…';
    return text;
  }

  function safeHubFileName(raw) {
    const name = String(raw || '')
      .replace(/[^a-z0-9._-]+/gi, '-')
      .replace(/^-+|-+$/g, '')
      .slice(0, 64);
    return name || 'scriptblox';
  }

  function hubSummary(entry) {
    const id = hubKey(entry);
    return {
      id,
      slug: entry.slug || '',
      title: entry.title || 'Untitled script',
      gameId: Number(entry.gameId) || 0,
      gameName: entry.gameName || '',
      gameImage: entry.gameImage || '',
      verified: !!entry.verified,
      key: !!entry.key,
      keyless: !!entry.keyless,
      views: Number(entry.views) || 0,
      executes: Number(entry.executes) || 0,
      likes: Number(entry.likes) || 0,
      dislikes: Number(entry.dislikes) || 0,
      scriptType: entry.scriptType || '',
      isUniversal: !!entry.isUniversal,
      isPatched: !!entry.isPatched,
      image: entry.image || '',
      createdAt: entry.createdAt || '',
      updatedAt: entry.updatedAt || '',
      owner: entry.owner || '',
      ownerVerified: !!entry.ownerVerified,
      rawUrl: entry.rawUrl || '',
      features: entry.features || '',
      tags: Array.isArray(entry.tags) ? entry.tags.slice(0, 16) : [],
    };
  }

  function hubFavoritesList() {
    return Array.isArray(hubState.favorites) ? hubState.favorites.filter((item) => item && hubKey(item)) : [];
  }

  function hubIsFavorite(key) {
    const id = String(key || '');
    return !!id && hubState.favorites.some((item) => hubKey(item) === id);
  }

  function saveHubFavorites() {
    hubState.favorites = hubFavoritesList().slice(0, 100);
    writeHubJson(HUB_STORAGE.favorites, hubState.favorites);
  }

  function hubUsageFor(key) {
    const raw = key && hubState.usage ? hubState.usage[key] || {} : {};
    return {
      runs: Number(raw.runs) || 0,
      loads: Number(raw.loads) || 0,
      lastUsed: Number(raw.lastUsed) || 0,
    };
  }

  function markHubUsage(key, kind) {
    if (!key) return;
    const usage = Object.assign({ runs: 0, loads: 0, lastUsed: 0 }, hubState.usage[key] || {});
    if (kind === 'runs') usage.runs = (Number(usage.runs) || 0) + 1;
    else if (kind === 'loads') usage.loads = (Number(usage.loads) || 0) + 1;
    usage.lastUsed = Date.now();
    hubState.usage[key] = usage;
    writeHubJson(HUB_STORAGE.usage, hubState.usage);
  }

  function hubFilterActiveCount() {
    const f = hubState.filters;
    let count = 0;
    for (const key of ['verified', 'keyless', 'unpatched', 'universal']) if (f[key]) count++;
    if (f.mode === 'free' || f.mode === 'paid') count++;
    return count;
  }

  function hubPassesFilters(entry) {
    const f = hubState.filters;
    if (f.verified && !entry.verified) return false;
    if (f.keyless && entry.key) return false;
    if (f.unpatched && entry.isPatched) return false;
    if (f.universal && !entry.isUniversal) return false;
    if (f.mode === 'free' && entry.scriptType === 'paid') return false;
    if (f.mode === 'paid' && entry.scriptType !== 'paid') return false;
    return true;
  }

  function hubFavoritesEntries() {
    let list = hubFavoritesList().slice().filter(hubPassesFilters);
    const query = hubState.query.trim().toLowerCase();
    if (query) {
      list = list.filter((entry) => {
        const haystack = [
          entry.title, entry.gameName, entry.owner, entry.features,
          entry.slug, (entry.tags || []).join(' '),
        ].join(' ').toLowerCase();
        return haystack.includes(query);
      });
    }
    const sort = hubState.sort;
    list.sort((a, b) => {
      if (sort === 'likeCount') return (Number(b.likes) || 0) - (Number(a.likes) || 0) || String(a.title || '').localeCompare(String(b.title || ''));
      if (sort === 'createdAt') return (Date.parse(b.createdAt) || 0) - (Date.parse(a.createdAt) || 0) || String(a.title || '').localeCompare(String(b.title || ''));
      if (sort === 'updatedAt') return (Date.parse(b.updatedAt) || 0) - (Date.parse(a.updatedAt) || 0) || String(a.title || '').localeCompare(String(b.title || ''));
      return (Number(b.views) || 0) - (Number(a.views) || 0) || String(a.title || '').localeCompare(String(b.title || ''));
    });
    return list;
  }

  function hubFindEntry(key) {
    const id = String(key || '');
    if (!id) return null;
    const findIn = (list) => (Array.isArray(list) ? list.find((entry) => entry && hubKey(entry) === id) : null);
    return findIn(hubState.scripts) || findIn(hubState.trending) || findIn(hubState.favorites) || hubState.detailCache.get(id) || null;
  }

  function hubSubtitle(entry) {
    const bits = [];
    if (entry.owner) bits.push('@' + entry.owner + (entry.ownerVerified ? ' ✓' : ''));
    if (entry.gameName) bits.push(entry.gameName);
    if (!bits.length) bits.push(entry.slug || 'ScriptBlox');
    return bits.join(' · ');
  }

  function hubBadgesHtml(entry) {
    const badges = [];
    if (entry.verified) badges.push('<span class="hub-badge verified">Verified</span>');
    if (entry.scriptType === 'paid') badges.push('<span class="hub-badge paid">Paid</span>');
    if (entry.key) badges.push('<span class="hub-badge key">Key</span>');
    if (entry.isPatched) badges.push('<span class="hub-badge patched">Patched</span>');
    return badges.join('');
  }

  function hubCardTags(entry) {
    const tags = [];
    if (Array.isArray(entry.tags)) {
      for (const tag of entry.tags) {
        const value = String(tag || '').trim();
        if (value && !tags.includes(value)) tags.push(value);
      }
    }
    if (tags.length) return tags.slice(0, 4);
    tags.push(entry.scriptType === 'paid' ? 'Paid' : 'Free');
    if (entry.key) tags.push('Key system');
    else if (entry.keyless) tags.push('Keyless');
    else tags.push('No key');
    if (entry.isUniversal) tags.push('Universal');
    if (entry.isPatched) tags.push('Patched');
    else tags.push('Unpatched');
    return tags.slice(0, 4);
  }

  function hubTagsHtml(tags) {
    return (Array.isArray(tags) ? tags : []).map((tag) => `<span class="script-tag">${esc(tag)}</span>`).join('');
  }

  function hubDescription(entry) {
    const fromApi = hubOneLine(entry.features || entry.description || '', 150);
    if (fromApi) return fromApi;
    const type = entry.scriptType === 'paid' ? 'Paid' : 'Free';
    const scope = entry.isUniversal ? 'universal' : 'game-specific';
    const game = entry.gameName ? ` for ${entry.gameName}` : '';
    const bits = [`${type} ${scope} script${game}`];
    if (Number(entry.views)) bits.push(`${formatCount(entry.views)} views`);
    if (Number(entry.executes)) bits.push(`${formatCount(entry.executes)} executes`);
    return bits.join(' · ') + '.';
  }

  function hubDetailDescription(entry) {
    const features = hubCleanText(entry.features || entry.description || '', 1400);
    return features || hubDescription(entry);
  }

  function hubEntryMeta(entry) {
    const bits = [];
    if (Number(entry.views)) bits.push(`${formatCount(entry.views)} views`);
    if (Number(entry.executes)) bits.push(`${formatCount(entry.executes)} executes`);
    if (Number(entry.likes)) bits.push(`${formatCount(entry.likes)} likes`);
    const usage = hubUsageFor(hubKey(entry));
    if (usage.runs + usage.loads > 0) bits.push(`${usage.runs + usage.loads} local use${usage.runs + usage.loads === 1 ? '' : 's'}`);
    if (!bits.length) bits.push(entry.scriptType ? `${entry.scriptType} script` : 'ScriptBlox');
    return bits.join(' · ');
  }

  function hubCardHtml(entry, featured = false) {
    const key = hubKey(entry);
    const color = hubColorFor(entry);
    const title = entry.title || 'Untitled script';
    const fav = hubIsFavorite(key);
    const icon = `<div class="script-icon" style="--script-rgb:${color}">${esc(hubMonogram(entry))}</div>`;
    return `<article class="${featured ? 'featured-card' : 'script-card'}" style="--script-rgb:${color}">
      ${featured ? '<div class="featured-glow" aria-hidden="true"></div>' : ''}
      <div class="${featured ? 'featured-top' : 'script-card-top'}">
        ${icon}
        <div class="${featured ? 'featured-heading' : 'script-heading'}">
          <div class="hub-title-line"><h3>${esc(title)}</h3>${hubBadgesHtml(entry)}</div>
          <span class="hub-author">${esc(hubSubtitle(entry))}</span>
        </div>
        <button type="button" class="fav-btn ${fav ? 'active' : ''}" data-hub-action="favorite" data-hub-key="${esc(key)}" title="${fav ? 'Remove from favorites' : 'Add to favorites'}" aria-label="${fav ? 'Remove from favorites' : 'Add to favorites'}" aria-pressed="${fav ? 'true' : 'false'}"><svg class="ic"><use href="#i-sparkle"/></svg></button>
      </div>
      <p class="${featured ? 'featured-desc' : 'script-desc'}">${esc(hubDescription(entry))}</p>
      <div class="script-tags">${hubTagsHtml(hubCardTags(entry))}</div>
      <div class="${featured ? 'featured-footer' : 'script-footer'}">
        <span class="script-meta">${esc(hubEntryMeta(entry))}</span>
        <div class="script-actions">
          <button type="button" class="btn ghost xs" data-hub-action="details" data-hub-key="${esc(key)}">Details</button>
          <button type="button" class="btn outline xs" data-hub-action="load" data-hub-key="${esc(key)}"><svg class="ic"><use href="#i-file"/></svg>Load</button>
          <button type="button" class="btn primary xs" data-hub-action="run" data-hub-key="${esc(key)}"><svg class="ic fill"><use href="#i-play"/></svg>Run</button>
        </div>
      </div>
    </article>`;
  }

  function hubFeaturedSkeletonHtml(count) {
    const card = `<div class="featured-card hub-skeleton-card" aria-hidden="true">
      <div class="sk sk-icon"></div>
      <div class="sk sk-line w80"></div>
      <div class="sk sk-line w55"></div>
      <div class="sk sk-line w95"></div>
      <div class="sk sk-line w70"></div>
      <div class="sk sk-actions"></div>
    </div>`;
    return Array.from({ length: count }, () => card).join('');
  }

  function hubGridSkeletonHtml(count) {
    const card = `<div class="script-card hub-skeleton-card" aria-hidden="true">
      <div class="sk-top"><div class="sk sk-icon"></div><div class="sk-lines"><div class="sk sk-line w70"></div><div class="sk sk-line w45"></div></div></div>
      <div class="sk sk-line w95"></div>
      <div class="sk sk-line w75"></div>
      <div class="sk sk-actions"></div>
    </div>`;
    return Array.from({ length: count }, () => card).join('');
  }

  function buildHubEmptyPanel({ icon = 'search', title = '', desc = '', actionLabel = '', action = '' } = {}) {
    const wrap = document.createElement('div');
    wrap.className = 'empty-panel hub-empty';
    wrap.innerHTML = `<div class="empty-glyph"><svg class="ic"><use href="#i-${icon}"/></svg></div><div class="empty-title"></div><div class="empty-desc"></div>`;
    wrap.querySelector('.empty-title').textContent = title;
    wrap.querySelector('.empty-desc').textContent = desc;
    if (actionLabel && action) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'btn outline sm empty-action';
      btn.dataset.hubAction = action;
      btn.textContent = actionLabel;
      wrap.appendChild(btn);
    }
    return wrap;
  }

  function renderHubFilters() {
    const host = $('#hubFilters');
    if (!host) return;
    host.innerHTML = HUB_FILTERS.map((filter) => {
      let active;
      if (filter.id === 'all') active = hubFilterActiveCount() === 0;
      else if (filter.id === 'free' || filter.id === 'paid') active = hubState.filters.mode === filter.id;
      else active = !!hubState.filters[filter.id];
      return `<button type="button" class="hub-category ${active ? 'active' : ''}" data-hub-filter="${filter.id}" aria-pressed="${active ? 'true' : 'false'}"><span>${esc(filter.label)}</span></button>`;
    }).join('');
  }

  function hubShouldShowTrending() {
    return !hubState.favoritesOnly &&
      hubState.page === 1 &&
      !hubState.feedQuery &&
      !hubState.query.trim() &&
      hubFilterActiveCount() === 0;
  }

  function renderHubTrending() {
    const wrap = $('#hubTrendingWrap');
    const host = $('#hubTrending');
    if (!wrap || !host) return;
    if (!hubShouldShowTrending()) {
      wrap.hidden = true;
      host.innerHTML = '';
      return;
    }
    if (hubState.trendingLoading && !hubState.trending.length) {
      wrap.hidden = false;
      host.innerHTML = hubFeaturedSkeletonHtml(3);
      return;
    }
    if (hubState.trendingError && !hubState.trending.length) {
      wrap.hidden = false;
      host.innerHTML = `<div class="hub-trending-error"><span>Trending unavailable: ${esc(hubState.trendingError)}</span><button type="button" class="btn ghost xs" data-hub-action="retry-trending"><svg class="ic"><use href="#i-refresh"/></svg>Retry</button></div>`;
      return;
    }
    const entries = hubState.trending.slice(0, 3);
    if (!entries.length) {
      wrap.hidden = true;
      host.innerHTML = '';
      return;
    }
    wrap.hidden = false;
    host.innerHTML = entries.map((entry) => hubCardHtml(entry, true)).join('');
  }

  function renderHubGrid() {
    const grid = $('#hubGrid');
    if (!grid) return;
    if (hubState.favoritesOnly) {
      const list = hubFavoritesEntries();
      if (!list.length) {
        const saved = hubFavoritesList().length;
        const filtered = !!hubState.query.trim() || hubFilterActiveCount() > 0;
        grid.innerHTML = '';
        grid.appendChild(buildHubEmptyPanel({
          icon: 'sparkle',
          title: saved && filtered ? 'No favorites match' : 'No favorites yet',
          desc: saved && filtered
            ? 'Try clearing the search or filters to see every saved favorite.'
            : 'Tap the star on any ScriptBlox script to save it here for quick access.',
          actionLabel: saved && filtered ? 'Clear search & filters' : '',
          action: saved && filtered ? 'clear-filters' : '',
        }));
      } else {
        grid.innerHTML = list.map((entry) => hubCardHtml(entry, false)).join('');
      }
      return;
    }
    if (hubState.loading) {
      grid.innerHTML = hubGridSkeletonHtml(6);
      return;
    }
    if (hubState.error) {
      grid.innerHTML = '';
      grid.appendChild(buildHubEmptyPanel({
        icon: 'alert',
        title: 'ScriptBlox request failed',
        desc: hubState.error,
        actionLabel: 'Retry',
        action: 'retry-feed',
      }));
      return;
    }
    if (!hubState.scripts.length) {
      grid.innerHTML = '';
      const hasCriteria = !!hubState.feedQuery || hubFilterActiveCount() > 0;
      grid.appendChild(buildHubEmptyPanel({
        icon: 'search',
        title: 'No scripts found',
        desc: hasCriteria ? 'Try a different search term or clear the active filters.' : 'ScriptBlox returned no scripts for this page.',
        actionLabel: hasCriteria ? 'Clear search & filters' : '',
        action: hasCriteria ? 'clear-filters' : '',
      }));
      return;
    }
    grid.innerHTML = hubState.scripts.map((entry) => hubCardHtml(entry, false)).join('');
  }

  function renderHubPagination() {
    const pag = $('#hubPagination');
    if (!pag) return;
    const prev = $('#hubPrevBtn');
    const next = $('#hubNextBtn');
    const info = $('#hubPageInfo');
    const visible = !hubState.favoritesOnly && !hubState.loading && !hubState.error &&
      hubState.scripts.length > 0 && (hubState.totalPages > 1 || hubState.page > 1);
    pag.hidden = !visible;
    if (!visible) return;
    if (info) info.textContent = `Page ${formatCount(hubState.page)} of ${formatCount(Math.max(1, hubState.totalPages))}`;
    if (prev) prev.disabled = hubState.page <= 1;
    if (next) next.disabled = !hubState.hasMore;
  }

  function renderHubMeta() {
    const titleEl = $('#hubGridTitle');
    const subEl = $('#hubGridSub');
    const countEl = $('#hubCountPill');
    if (hubState.favoritesOnly) {
      const shown = hubFavoritesEntries().length;
      const total = hubFavoritesList().length;
      const filtered = !!hubState.query.trim() || hubFilterActiveCount() > 0;
      if (titleEl) titleEl.textContent = 'Favorite scripts';
      if (subEl) subEl.textContent = filtered
        ? `${shown} shown of ${total} saved favorite${total === 1 ? '' : 's'} · stored on this PC`
        : `${total} saved favorite${total === 1 ? '' : 's'} · stored on this PC`;
      if (countEl) countEl.textContent = `${shown} favorite${shown === 1 ? '' : 's'}`;
      return;
    }
    if (hubState.loading) {
      if (titleEl) titleEl.textContent = hubState.feedQuery ? `Results for "${hubState.feedQuery}"` : 'Browse scripts';
      if (subEl) subEl.textContent = 'Fetching from ScriptBlox...';
      if (countEl) countEl.textContent = '…';
      return;
    }
    if (hubState.error) {
      if (titleEl) titleEl.textContent = hubState.feedQuery ? `Results for "${hubState.feedQuery}"` : 'Browse scripts';
      if (subEl) subEl.textContent = 'ScriptBlox request failed · use Retry below';
      if (countEl) countEl.textContent = '0 scripts';
      return;
    }
    const count = hubState.scripts.length;
    if (titleEl) titleEl.textContent = hubState.feedQuery ? `Results for "${hubState.feedQuery}"` : 'Browse scripts';
    const bits = [`${count} script${count === 1 ? '' : 's'} from ScriptBlox`];
    if (hubState.totalPages > 1) bits.push(`page ${formatCount(hubState.page)} of ${formatCount(hubState.totalPages)}`);
    if (hubState.endpoint === 'search') bits.push('search API');
    else if (hubState.endpoint === 'fetch') bits.push('live catalogue');
    if (subEl) subEl.textContent = bits.join(' · ');
    if (countEl) countEl.textContent = `${count} shown`;
  }

  function renderHubResults() {
    renderHubTrending();
    renderHubGrid();
    renderHubPagination();
    renderHubMeta();
  }

  function renderHub() {
    renderHubFilters();
    renderHubResults();
    const favBtn = $('#hubFavFilter');
    if (favBtn) {
      favBtn.classList.toggle('active', hubState.favoritesOnly);
      favBtn.setAttribute('aria-pressed', hubState.favoritesOnly ? 'true' : 'false');
    }
  }

  function setHubStatus(text, kind = '') {
    const el = $('#hubStatus');
    if (!el) return;
    el.textContent = text;
    el.className = 'section-status hub-status ' + kind;
  }

  async function loadScriptBloxTrending(force = false) {
    if (hubState.trendingLoading && !force) return;
    const token = ++hubState.trendToken;
    hubState.trendingLoading = true;
    hubState.trendingError = '';
    renderHubTrending();
    try {
      const res = await call('scriptbloxTrending', {});
      if (token !== hubState.trendToken) return;
      hubState.trending = Array.isArray(res && res.scripts) ? res.scripts : [];
    } catch (err) {
      if (token !== hubState.trendToken) return;
      hubState.trendingError = (err && err.message) || String(err);
    } finally {
      if (token === hubState.trendToken) {
        hubState.trendingLoading = false;
        renderHubTrending();
      }
    }
  }

  async function loadScriptBloxFeed({ reset = false, page = null } = {}) {
    if (hubState.favoritesOnly) {
      hubState.loading = false;
      hubState.error = '';
      renderHub();
      return;
    }
    const token = ++hubState.feedToken;
    const previousPage = hubState.page;
    const nextPage = reset ? 1 : Math.max(1, Number(page) || hubState.page || 1);
    const query = reset ? hubState.query.trim() : (hubState.feedQuery || '');
    hubState.feedQuery = query;
    hubState.page = nextPage;
    hubState.loading = true;
    hubState.error = '';
    setHubStatus(query ? `Searching ScriptBlox for "${truncate(query, 32)}"...` : 'Loading ScriptBlox catalogue...', 'busy');
    renderHub();
    if (reset || nextPage !== previousPage) {
      const scrollEl = $('#hubScroll');
      if (scrollEl) scrollEl.scrollTop = 0;
    }
    try {
      const filters = hubState.filters;
      const res = await call('scriptbloxScripts', {
        query,
        page: nextPage,
        max: HUB_PAGE_SIZE,
        sortBy: hubState.sort,
        order: 'desc',
        verified: !!filters.verified,
        keyless: !!filters.keyless,
        unpatched: !!filters.unpatched,
        universal: !!filters.universal,
        mode: filters.mode || '',
      });
      if (token !== hubState.feedToken) return;
      hubState.scripts = Array.isArray(res && res.scripts) ? res.scripts : [];
      hubState.page = Math.max(1, Number(res && res.page) || nextPage);
      hubState.totalPages = Math.max(1, Number(res && res.totalPages) || 1);
      hubState.hasMore = !!(res && res.hasMore);
      hubState.endpoint = (res && res.endpoint) || (query ? 'search' : 'fetch');
      hubState.loading = false;
      hubState.error = '';
      if (!hubState.favoritesOnly) {
        const count = hubState.scripts.length;
        setHubStatus(
          query
            ? `ScriptBlox search: ${count} result${count === 1 ? '' : 's'} on page ${hubState.page}.`
            : `ScriptBlox catalogue: ${count} script${count === 1 ? '' : 's'} on page ${hubState.page}.`,
          ''
        );
      }
    } catch (err) {
      if (token !== hubState.feedToken) return;
      hubState.loading = false;
      hubState.scripts = [];
      hubState.error = (err && err.message) || String(err);
      hubState.hasMore = false;
      if (!hubState.favoritesOnly) setHubStatus('ScriptBlox request failed.', 'err');
      appendTermText(`[-] ScriptBlox: ${hubState.error}`, 't-err');
    }
    if (token === hubState.feedToken) renderHub();
  }

  function clearHubSearchAndFilters() {
    clearTimeout(hubState.searchTimer);
    hubState.query = '';
    hubState.feedQuery = '';
    hubState.filters = { verified: false, keyless: false, unpatched: false, universal: false, mode: '' };
    const input = $('#hubSearchInput');
    if (input) input.value = '';
    if (hubState.favoritesOnly) {
      renderHub();
      return;
    }
    loadScriptBloxFeed({ reset: true });
  }

  function toggleHubFilter(id) {
    if (id === 'all') {
      hubState.filters = { verified: false, keyless: false, unpatched: false, universal: false, mode: '' };
    } else if (id === 'free' || id === 'paid') {
      hubState.filters.mode = hubState.filters.mode === id ? '' : id;
    } else if (Object.prototype.hasOwnProperty.call(hubState.filters, id) && id !== 'mode') {
      hubState.filters[id] = !hubState.filters[id];
    } else {
      return;
    }
    if (hubState.favoritesOnly) {
      renderHub();
      setHubStatus(`${hubFavoritesEntries().length} favorite${hubFavoritesEntries().length === 1 ? '' : 's'} shown.`, '');
      return;
    }
    loadScriptBloxFeed({ reset: true });
  }

  function toggleHubFavoritesOnly() {
    hubState.favoritesOnly = !hubState.favoritesOnly;
    clearTimeout(hubState.searchTimer);
    renderHub();
    if (hubState.favoritesOnly) {
      const count = hubFavoritesEntries().length;
      setHubStatus(`${count} favorite${count === 1 ? '' : 's'} stored on this PC.`, '');
      return;
    }
    const currentQuery = hubState.query.trim();
    if (!hubState.loading && currentQuery !== hubState.feedQuery) {
      loadScriptBloxFeed({ reset: true });
    } else {
      renderHub();
      if (hubState.loading) setHubStatus('Loading ScriptBlox...', 'busy');
      else if (hubState.error) setHubStatus('ScriptBlox request failed.', 'err');
      else setHubStatus(hubState.feedQuery ? `ScriptBlox search: ${hubState.feedQuery}` : 'Live ScriptBlox library.', '');
    }
  }

  function toggleHubFavorite(key) {
    const id = String(key || '').trim();
    if (!id) return;
    const entry = hubFindEntry(id) || { id, title: 'Script' };
    const index = hubState.favorites.findIndex((item) => hubKey(item) === id);
    if (index >= 0) {
      hubState.favorites.splice(index, 1);
      saveHubFavorites();
      toast(`Removed ${entry.title || 'script'} from favorites`, 'info');
    } else {
      const cached = hubState.detailCache.get(id);
      const sourceEntry = cached ? Object.assign({}, entry, cached) : entry;
      hubState.favorites.unshift(hubSummary(sourceEntry));
      saveHubFavorites();
      toast(`Favorited ${entry.title || 'script'}`, 'ok');
    }
    renderHub();
    if (hubState.detailKey === id) {
      const updated = hubFindEntry(id) || entry;
      renderHubDetailHeader(updated);
    }
  }

  async function fetchScriptBloxDetail(entry, { force = false } = {}) {
    const key = hubKey(entry);
    if (!key) throw new Error('Missing ScriptBlox script id.');
    if (!force && hubState.detailCache.has(key)) return hubState.detailCache.get(key);
    if (!force && hubState.detailPending.has(key)) return hubState.detailPending.get(key);
    const promise = (async () => {
      const detail = await call('scriptbloxDetail', { id: key });
      if (!detail || typeof detail !== 'object') throw new Error('ScriptBlox returned no detail data.');
      const merged = Object.assign({}, hubSummary(entry), detail);
      merged.id = hubKey(detail) || key;
      hubState.detailCache.set(key, merged);
      if (hubState.detailCache.size > HUB_DETAIL_CACHE_LIMIT) {
        const oldest = hubState.detailCache.keys().next().value;
        if (oldest && oldest !== hubState.detailKey) hubState.detailCache.delete(oldest);
      }
      return merged;
    })();
    hubState.detailPending.set(key, promise);
    try { return await promise; }
    finally { if (hubState.detailPending.get(key) === promise) hubState.detailPending.delete(key); }
  }

  function renderHubDetailHeader(entry) {
    const key = hubKey(entry) || hubState.detailKey || '';
    const cached = key ? hubState.detailCache.get(key) : null;
    const data = cached ? Object.assign({}, entry, cached) : Object.assign({}, entry);
    if (!data.id && key) data.id = key;

    const icon = $('#hubDetailIcon');
    if (icon) {
      icon.textContent = hubMonogram(data);
      icon.style.setProperty('--script-rgb', hubColorFor(data));
    }
    const title = $('#hubDetailTitle');
    if (title) title.textContent = data.title || 'ScriptBlox Script';
    const badges = $('#hubDetailBadge');
    if (badges) badges.innerHTML = hubBadgesHtml(data);
    const meta = $('#hubDetailMeta');
    if (meta) {
      const bits = [];
      if (data.gameName) bits.push(data.gameName);
      if (data.owner) bits.push('@' + data.owner + (data.ownerVerified ? ' (verified)' : ''));
      if (data.scriptType) bits.push(data.scriptType === 'paid' ? 'Paid' : 'Free');
      bits.push('ScriptBlox');
      meta.textContent = bits.join(' · ');
    }
    const desc = $('#hubDetailDesc');
    if (desc) desc.textContent = hubDetailDescription(data);
    const tags = $('#hubDetailTags');
    if (tags) tags.innerHTML = hubTagsHtml(hubCardTags(data));

    const stats = $('#hubDetailStats');
    if (stats) {
      const usage = hubUsageFor(key);
      const lines = [];
      lines.push(`Views ${formatCount(data.views)} · Executes ${formatCount(data.executes)} · Likes ${formatCount(data.likes)}`);
      if (Number(data.dislikes)) lines.push(`Dislikes ${formatCount(data.dislikes)}`);
      const stateBits = [data.key ? 'Key system' : 'No key', data.isPatched ? 'Patched' : 'Unpatched'];
      if (data.isUniversal) stateBits.push('Universal');
      if (data.scriptType === 'paid') stateBits.push('Paid');
      lines.push(stateBits.join(' · '));
      const updated = formatHubDate(data.updatedAt);
      if (updated) lines.push(`Updated ${updated}`);
      lines.push(`${usage.runs} local run${usage.runs === 1 ? '' : 's'} · ${usage.loads} local load${usage.loads === 1 ? '' : 's'}${usage.lastUsed ? ' · last used ' + new Date(usage.lastUsed).toLocaleString() : ''}`);
      if (data.keyLink) lines.push(`Key link: ${data.keyLink}`);
      if (data.rawUrl) lines.push(data.rawUrl);
      stats.innerHTML = lines.map((line) => `<span>${esc(line)}</span>`).join('');
    }

    const favBtn = $('#hubDetailFav');
    if (favBtn) {
      const active = !!key && hubIsFavorite(key);
      favBtn.classList.toggle('active', active);
      favBtn.setAttribute('aria-pressed', active ? 'true' : 'false');
      favBtn.innerHTML = `<svg class="ic"><use href="#i-sparkle"/></svg>${active ? 'Favorited' : 'Favorite'}`;
    }
  }

  function showHubDetailSource(entry, detail) {
    const code = $('#hubDetailCode');
    const meta = $('#hubDetailCodeMeta');
    if (!code || !meta) return;
    const source = String((detail && detail.script) || '');
    if (!source.trim()) {
      code.textContent = 'ScriptBlox did not return readable source for this script.';
      meta.textContent = 'No source available';
      return;
    }
    const lines = source.split(/\r?\n/);
    const maxLines = 180;
    const maxChars = 14000;
    let preview = lines.slice(0, maxLines).join('\n');
    let truncated = lines.length > maxLines;
    if (preview.length > maxChars) {
      preview = preview.slice(0, maxChars);
      truncated = true;
    }
    code.textContent = preview + (truncated ? '\n\n-- ... preview truncated ...' : '');
    const fileName = safeHubFileName(detail.slug || detail.title || entry.slug || entry.title) + '.lua';
    meta.textContent = `${fileName} · ${lines.length} line${lines.length === 1 ? '' : 's'} · ${formatBytes(source.length)}${truncated ? ' · preview' : ''}`;
  }

  async function openHubDetail(key, opts = {}) {
    const id = String(key || '').trim();
    if (!id) return;
    const entry = hubFindEntry(id) || { id, title: 'ScriptBlox Script' };
    hubState.detailKey = id;
    const backdrop = $('#hubDetailBackdrop');
    if (!backdrop) return;
    backdrop.hidden = false;
    requestAnimationFrame(() => backdrop.classList.add('open'));
    renderHubDetailHeader(entry);
    const code = $('#hubDetailCode');
    const meta = $('#hubDetailCodeMeta');
    if (code) code.textContent = 'Loading script from ScriptBlox...';
    if (meta) meta.textContent = 'ScriptBlox · loading source';
    try {
      const detail = await fetchScriptBloxDetail(entry, { force: !!opts.force });
      if (hubState.detailKey !== id) return;
      if (hubIsFavorite(id)) {
        hubState.favorites = hubFavoritesList().map((item) => hubKey(item) === id ? hubSummary(detail) : item);
        saveHubFavorites();
      }
      renderHubDetailHeader(detail);
      showHubDetailSource(entry, detail);
      if (hubState.favoritesOnly) renderHubResults();
    } catch (err) {
      if (hubState.detailKey !== id) return;
      const message = (err && err.message) || String(err);
      renderHubDetailHeader(entry);
      if (meta) meta.textContent = 'Source unavailable';
      if (code) code.textContent = 'Could not load this script from ScriptBlox:\n' + message + '\n\nUse Reload to try again.';
      toast(`ScriptBlox detail failed: ${message}`, 'err');
    }
  }

  function closeHubDetail() {
    const backdrop = $('#hubDetailBackdrop');
    if (!backdrop || backdrop.hidden) return;
    backdrop.classList.remove('open');
    hubState.detailKey = null;
    setTimeout(() => {
      if (hubState.detailKey === null) backdrop.hidden = true;
    }, 170);
  }

  async function copyTextToClipboard(text) {
    try {
      if (navigator.clipboard && navigator.clipboard.writeText) {
        await navigator.clipboard.writeText(text);
        return true;
      }
    } catch { /* fall through */ }
    try {
      const area = document.createElement('textarea');
      area.value = text;
      area.style.position = 'fixed';
      area.style.top = '-1000px';
      area.style.opacity = '0';
      document.body.appendChild(area);
      area.focus();
      area.select();
      const ok = document.execCommand('copy');
      area.remove();
      return ok;
    } catch { return false; }
  }

  async function hubLoadEntry(entry) {
    await busyTask(async () => {
      const title = entry.title || 'ScriptBlox script';
      setHubStatus(`Loading ${title} from ScriptBlox...`, 'busy');
      try {
        const detail = await fetchScriptBloxDetail(entry);
        const source = String(detail.script || '');
        if (!source.trim()) throw new Error('ScriptBlox returned no source for this script.');
        const fileName = safeHubFileName(detail.slug || detail.title || title) + '.lua';
        openTab({
          folder: null,
          name: fileName,
          path: '',
          content: source,
          sourceKey: 'scriptblox:' + hubKey(entry),
        }, true);
        markHubUsage(hubKey(entry), 'loads');
        renderHubResults();
        showPage('editor');
        appendTermText(`[*] Loaded '${detail.title || title}' from ScriptBlox into Script Editor.`, 't-muted');
        setHubStatus(`${title}: loaded into editor.`, 'ok');
        toast(`Loaded ${title}`, 'ok');
      } catch (err) {
        const message = (err && err.message) || String(err);
        appendTermText(`[-] Failed to load ${title}: ${message}`, 't-err');
        setHubStatus(`${title}: load failed - ${message}`, 'err');
        toast(`Load failed: ${message}`, 'err');
      }
    });
  }

  async function hubRunEntry(entry) {
    await busyTask(async () => {
      const title = entry.title || 'ScriptBlox script';
      setHubStatus(`Dispatching ${title}...`, 'busy');
      appendTermText(`> dispatch ${title} (ScriptBlox)`, 't-cmd');
      try {
        const detail = await fetchScriptBloxDetail(entry);
        const source = String(detail.script || '');
        if (!source.trim()) throw new Error('ScriptBlox returned no source for this script.');
        const res = await call('run', { source, mode: 'exec' });
        if (res.attachLog) appendTermText(res.attachLog);
        if (!res.ok && !res.command && res.error) appendTermText('[-] ' + res.error, 't-err');
        if (res.command) appendTermText(res.command, 't-cmd');
        if (res.stdout) appendTermText(res.stdout);
        if (res.stderr) appendTermText(res.stderr);
        if (res.ok) {
          markHubUsage(hubKey(entry), 'runs');
          renderHubResults();
          appendTermText(`[+] ${title} dispatched to the attached client. Results appear in the Roblox console (F9).`, 't-ok');
          setHubStatus(`${title}: dispatched. Check the Roblox console (F9).`, 'ok');
          toast(`${title} dispatched`, 'ok');
        } else {
          appendTermText(`[-] ${title} failed (exit ${res.exitCode ?? '?'}).`, 't-err');
          setHubStatus(`${title}: failed (exit ${res.exitCode ?? '?'}).`, 'err');
          toast(`${title} failed`, 'err');
        }
      } catch (err) {
        const message = (err && err.message) || String(err);
        appendTermText(`[-] Failed to run ${title}: ${message}`, 't-err');
        setHubStatus(`${title}: ${message}`, 'err');
        toast('Run failed', 'err');
      } finally {
        await refreshStatus();
      }
    });
  }

  async function hubQueueEntry(entry) {
    await busyTask(async () => {
      const title = entry.title || 'ScriptBlox script';
      setHubStatus(`Queueing ${title}...`, 'busy');
      try {
        const detail = await fetchScriptBloxDetail(entry);
        const source = String(detail.script || '');
        if (!source.trim()) throw new Error('ScriptBlox returned no source for this script.');
        const res = await call('queueScript', { source });
        if (res.command) appendTermText(res.command, 't-cmd');
        if (res.output) appendTermText(res.output);
        if (res.ok) {
          appendTermText(`[*] Queued '${title}' for the next teleport.`, 't-ok');
          setHubStatus(`${title}: queued for next teleport.`, 'ok');
          toast(`${title} queued`, 'ok');
        } else {
          const why = res.error || `exit ${res.exitCode ?? '?'}`;
          appendTermText(`[-] Failed to queue ${title}: ${why}`, 't-err');
          setHubStatus(`${title}: queue failed (${why}).`, 'err');
          toast('Queue failed', 'err');
        }
      } catch (err) {
        const message = (err && err.message) || String(err);
        appendTermText(`[-] Failed to queue ${title}: ${message}`, 't-err');
        setHubStatus(`${title}: ${message}`, 'err');
        toast('Queue failed', 'err');
      }
    });
  }

  function setHubUrlBusy(busy) {
    const btn = $('#hubUrlFetch');
    const input = $('#hubUrlInput');
    if (input) input.disabled = busy;
    if (btn) {
      btn.disabled = busy;
      btn.innerHTML = busy
        ? '<svg class="ic spin"><use href="#i-refresh"/></svg>Fetching...'
        : '<svg class="ic"><use href="#i-bolt"/></svg>Load in Editor';
    }
  }

  function closeHubUrlBar() {
    const bar = $('#hubUrlBar');
    if (bar) bar.hidden = true;
    const toggle = $('#hubLoadUrlToggle');
    if (toggle) {
      toggle.classList.remove('active');
      toggle.setAttribute('aria-expanded', 'false');
    }
    const input = $('#hubUrlInput');
    if (input) input.value = '';
    const hint = $('#hubUrlHint');
    if (hint) {
      hint.textContent = HUB_URL_HINT_DEFAULT;
      hint.classList.remove('err');
    }
  }

  async function loadHubFromUrl(rawUrl) {
    const url = String(rawUrl || '').trim();
    const hint = $('#hubUrlHint');
    if (!url) {
      if (hint) { hint.textContent = 'Paste a raw script URL first.'; hint.classList.add('err'); }
      return;
    }
    await busyTask(async () => {
      setHubUrlBusy(true);
      if (hint) { hint.textContent = 'Fetching ' + url + ' ...'; hint.classList.remove('err'); }
      try {
        const data = await call('fetchScriptUrl', { url });
        openTab({
          folder: null,
          name: data.fileName,
          path: '',
          content: data.source,
          sourceKey: 'url:' + data.url,
        }, true);
        appendTermText(`[*] Loaded '${data.title || data.fileName}' from URL into Script Editor.`, 't-muted');
        setHubStatus(`${data.title || data.fileName}: loaded from URL.`, 'ok');
        toast(`Loaded ${data.fileName}`, 'ok');
        closeHubUrlBar();
        showPage('editor');
      } catch (err) {
        const message = (err && err.message) || String(err);
        if (hint) { hint.textContent = message; hint.classList.add('err'); }
        appendTermText('[-] URL load failed: ' + message, 't-err');
        toast(`URL load failed: ${message}`, 'err');
      } finally {
        setHubUrlBusy(false);
      }
    });
  }

  function initHub() {
    renderHub();

    const page = $('#page-hub');
    if (page) {
      page.addEventListener('click', (e) => {
        const filterBtn = e.target.closest('[data-hub-filter]');
        if (filterBtn) {
          toggleHubFilter(filterBtn.dataset.hubFilter || 'all');
          return;
        }
        const actionBtn = e.target.closest('[data-hub-action]');
        if (!actionBtn) return;
        e.preventDefault();
        const action = actionBtn.dataset.hubAction || '';
        if (action === 'retry-feed') { loadScriptBloxFeed({ page: hubState.page }); return; }
        if (action === 'retry-trending') { loadScriptBloxTrending(true); return; }
        if (action === 'clear-filters') { clearHubSearchAndFilters(); return; }
        const key = actionBtn.dataset.hubKey || '';
        const entry = hubFindEntry(key);
        if (!entry) {
          toast('That script is no longer in the loaded results.', 'err');
          return;
        }
        if (action === 'details') openHubDetail(key);
        else if (action === 'load') hubLoadEntry(entry);
        else if (action === 'run') hubRunEntry(entry);
        else if (action === 'favorite') toggleHubFavorite(key);
      });
    }

    const search = $('#hubSearchInput');
    if (search) {
      search.addEventListener('input', () => {
        hubState.query = search.value || '';
        renderHubResults();
        clearTimeout(hubState.searchTimer);
        if (hubState.favoritesOnly) {
          renderHub();
          return;
        }
        hubState.searchTimer = setTimeout(() => { loadScriptBloxFeed({ reset: true }); }, 420);
      });
      search.addEventListener('keydown', (e) => {
        if (e.key === 'Enter') {
          e.preventDefault();
          clearTimeout(hubState.searchTimer);
          if (hubState.favoritesOnly) renderHub();
          else loadScriptBloxFeed({ reset: true });
        } else if (e.key === 'Escape' && search.value) {
          e.preventDefault();
          search.value = '';
          hubState.query = '';
          clearTimeout(hubState.searchTimer);
          if (hubState.favoritesOnly) renderHub();
          else loadScriptBloxFeed({ reset: true });
        }
      });
    }
    window.addEventListener('keydown', (e) => {
      if (state.page !== 'hub' || e.altKey) return;
      if ((e.ctrlKey || e.metaKey) && !e.shiftKey && (e.key === 'k' || e.key === 'K')) {
        const detailBackdrop = $('#hubDetailBackdrop');
        if (detailBackdrop && !detailBackdrop.hidden) return;
        e.preventDefault();
        if (search) {
          search.focus();
          search.select();
        }
      }
    });

    const sort = $('#hubSort');
    if (sort) {
      sort.value = hubState.sort;
      sort.addEventListener('change', () => {
        hubState.sort = sort.value || 'views';
        if (hubState.favoritesOnly) renderHub();
        else loadScriptBloxFeed({ reset: true });
      });
    }

    const favFilter = $('#hubFavFilter');
    if (favFilter) favFilter.addEventListener('click', toggleHubFavoritesOnly);

    const refresh = $('#hubRefreshBtn');
    if (refresh) refresh.addEventListener('click', () => {
      spinOnce(refresh);
      if (hubState.favoritesOnly) {
        hubState.favorites = readHubJson(HUB_STORAGE.favorites, []);
        hubState.usage = readHubJson(HUB_STORAGE.usage, {}) || {};
        if (!Array.isArray(hubState.favorites)) hubState.favorites = [];
        renderHub();
        toast('Favorites refreshed', 'info');
        return;
      }
      loadScriptBloxTrending(true);
      loadScriptBloxFeed({ reset: true });
    });

    const prevBtn = $('#hubPrevBtn');
    const nextBtn = $('#hubNextBtn');
    const scrollEl = $('#hubScroll');
    if (prevBtn) prevBtn.addEventListener('click', () => {
      if (hubState.page <= 1 || hubState.loading) return;
      if (scrollEl) scrollEl.scrollTo({ top: 0, behavior: 'smooth' });
      loadScriptBloxFeed({ page: hubState.page - 1 });
    });
    if (nextBtn) nextBtn.addEventListener('click', () => {
      if (!hubState.hasMore || hubState.loading) return;
      if (scrollEl) scrollEl.scrollTo({ top: 0, behavior: 'smooth' });
      loadScriptBloxFeed({ page: hubState.page + 1 });
    });

    const urlToggle = $('#hubLoadUrlToggle');
    const urlBar = $('#hubUrlBar');
    const urlInput = $('#hubUrlInput');
    const urlClose = $('#hubUrlClose');
    const urlFetch = $('#hubUrlFetch');
    const urlHint = $('#hubUrlHint');
    if (urlToggle && urlBar) urlToggle.addEventListener('click', () => {
      const open = urlBar.hidden;
      urlBar.hidden = !open;
      urlToggle.classList.toggle('active', open);
      urlToggle.setAttribute('aria-expanded', open ? 'true' : 'false');
      if (urlHint) { urlHint.textContent = HUB_URL_HINT_DEFAULT; urlHint.classList.remove('err'); }
      if (open && urlInput) urlInput.focus();
    });
    if (urlClose) urlClose.addEventListener('click', closeHubUrlBar);
    if (urlFetch) urlFetch.addEventListener('click', () => loadHubFromUrl(urlInput ? urlInput.value : ''));
    if (urlInput) urlInput.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') {
        e.preventDefault();
        loadHubFromUrl(urlInput.value);
      } else if (e.key === 'Escape') {
        e.preventDefault();
        closeHubUrlBar();
      }
    });

    const backdrop = $('#hubDetailBackdrop');
    const closeBtn = $('#hubDetailClose');
    if (closeBtn) closeBtn.addEventListener('click', closeHubDetail);
    if (backdrop) backdrop.addEventListener('click', (e) => {
      if (e.target === backdrop) closeHubDetail();
    });
    window.addEventListener('keydown', (e) => {
      if (e.key === 'Escape' && backdrop && !backdrop.hidden) closeHubDetail();
    });

    const detailFav = $('#hubDetailFav');
    if (detailFav) detailFav.addEventListener('click', () => {
      if (hubState.detailKey) toggleHubFavorite(hubState.detailKey);
    });
    const detailRun = $('#hubDetailRun');
    if (detailRun) detailRun.addEventListener('click', async () => {
      try {
        const key = hubState.detailKey;
        if (!key) throw new Error('No script selected.');
        const entry = hubFindEntry(key) || { id: key, title: textOf('#hubDetailTitle') || 'ScriptBlox Script' };
        closeHubDetail();
        await hubRunEntry(entry);
      } catch (err) { toast((err && err.message) || String(err), 'err'); }
    });
    const detailLoad = $('#hubDetailLoad');
    if (detailLoad) detailLoad.addEventListener('click', async () => {
      try {
        const key = hubState.detailKey;
        if (!key) throw new Error('No script selected.');
        const entry = hubFindEntry(key) || { id: key, title: textOf('#hubDetailTitle') || 'ScriptBlox Script' };
        closeHubDetail();
        await hubLoadEntry(entry);
      } catch (err) { toast((err && err.message) || String(err), 'err'); }
    });
    const detailQueue = $('#hubDetailQueue');
    if (detailQueue) detailQueue.addEventListener('click', async () => {
      try {
        const key = hubState.detailKey;
        if (!key) throw new Error('No script selected.');
        const entry = hubFindEntry(key) || { id: key, title: textOf('#hubDetailTitle') || 'ScriptBlox Script' };
        await hubQueueEntry(entry);
      } catch (err) { toast((err && err.message) || String(err), 'err'); }
    });
    const detailCopy = $('#hubDetailCopy');
    if (detailCopy) detailCopy.addEventListener('click', async () => {
      try {
        const key = hubState.detailKey;
        if (!key) throw new Error('No script selected.');
        const entry = hubFindEntry(key) || { id: key, title: textOf('#hubDetailTitle') || 'ScriptBlox Script' };
        const detail = await fetchScriptBloxDetail(entry);
        const source = String(detail.script || '');
        if (!source.trim()) throw new Error('ScriptBlox returned no source for this script.');
        if (await copyTextToClipboard(source)) toast('Script source copied', 'ok');
        else throw new Error('Clipboard unavailable');
      } catch (err) { toast(`Copy failed: ${(err && err.message) || String(err)}`, 'err'); }
    });
    const detailReload = $('#hubDetailReload');
    if (detailReload) detailReload.addEventListener('click', () => {
      const key = hubState.detailKey;
      if (key) openHubDetail(key, { force: true });
    });

    setHubStatus('Connecting to ScriptBlox...', '');
    loadScriptBloxTrending();
    loadScriptBloxFeed({ reset: true });
  }

  function textOf(sel) {
    const el = $(sel);
    return el ? (el.textContent || '').trim() : '';
  }

  async function launchPlace(placeId, label) {
    await busyTask(async () => {
      setHubStatus(`Launching ${label}...`, 'busy');
      appendTermText(placeId ? `> rbx-exec inject --place ${placeId}   (${label})` : `> rbx-exec inject   (${label} · home)`, 't-cmd');
      try {
        const res = await call('launchPlace', { placeId, label });
        if (res.output) appendTermText(res.output);
        if (res.ok) {
          appendTermText(`[+] ${label} launched and attached.`, 't-ok');
          setHubStatus(placeId ? `${label} (${placeId}): launched and attached.` : `${label} (home): launched and attached.`, 'ok');
          toast(`${label} launched`, 'ok');
        } else {
          appendTermText(`[-] ${label} launch failed (exit ${res.exitCode}).`, 't-err');
          setHubStatus(`${label}: launch failed (exit ${res.exitCode}).`, 'err');
          toast('Launch failed', 'err');
        }
      } catch (err) {
        appendTermText('[-] Failed to launch ' + label + ': ' + err.message, 't-err');
        setHubStatus(`${label}: ${err.message}`, 'err');
        toast('Launch failed', 'err');
      } finally {
        await refreshStatus();
      }
    });
  }

  // ------------------------------------------------------------------ violations

  function setViolationStatus(text, kind = '') {
    const el = $('#violationStatus');
    el.textContent = text;
    el.className = 'viol-status ' + kind;
  }

  function setStat(sel, value, cls = '') {
    const el = $(sel);
    el.className = 'stat-value ' + cls;
    el.textContent = value;
  }

  function addCheckRow(container, key, value, cls = '') {
    const row = document.createElement('div');
    row.className = 'check-row';
    const k = document.createElement('div');
    k.className = 'check-key';
    k.textContent = key;
    const v = document.createElement('div');
    v.className = 'check-val ' + cls;
    v.textContent = value;
    row.append(k, v);
    container.appendChild(row);
  }

  async function runViolationCheck(kind, silent = false) {
    if (state.watchBusy) return;
    state.watchBusy = true;
    refreshActionButtons();
    if (!silent) setViolationStatus(kind === 'selftest' ? 'Running simulated self-test...' : 'Checking target...', 'busy');
    try {
      const res = await call('violations', { kind });
      if (!silent) {
        appendTermText(res.command, 't-cmd');
        if (res.output) appendTermText(res.output);
      }
      if (!res.report) {
        const msg = res.parseError || `no JSON report (exit ${res.exitCode})`;
        setViolationStatus('Check failed: ' + truncate(msg, 90), 'err');
        if (!silent) toast('Violations check failed', 'err');
        return;
      }
      renderViolations(res.report, kind, res);
    } catch (err) {
      setViolationStatus('Check failed: ' + truncate(err.message, 90), 'err');
      if (!silent) toast('Violations check failed', 'err');
    } finally {
      state.watchBusy = false;
      refreshActionButtons();
    }
  }

  function renderViolations(report, kind, res) {
    state.lastReport = report;
    const sum = report.summary || {};
    const target = report.target || {};
    const checks = report.checks || {};
    const byfron = checks.byfron || {};
    const mods = checks.modules || {};
    const modSusp = Array.isArray(mods.suspicious) ? mods.suspicious : [];
    const th = checks.threads || {};
    const thSusp = Array.isArray(th.suspicious) ? th.suspicious : [];
    const cd = checks.crashDumps || {};
    const dumps = Array.isArray(cd.newDumps) ? cd.newDumps : [];
    const pl = checks.playerLog || {};
    const plMatches = Array.isArray(pl.matches) ? pl.matches : [];
    const findings = Array.isArray(report.findings) ? report.findings : [];
    const violations = Number(sum.violations || 0);
    const warnings = Number(sum.warnings || 0);
    const sim = !!report.selftest;
    const exitCode = report.exitCode ?? (res ? res.exitCode : 0);

    let verdict, vCls;
    if (report.error && violations === 0) { verdict = 'ERROR'; vCls = 'bad'; }
    else if (sim && report.simulated_violation && violations > 0) { verdict = 'SIMULATED'; vCls = 'warn'; }
    else if (sum.clean) { verdict = 'CLEAN'; vCls = 'good'; }
    else { verdict = 'VIOLATIONS'; vCls = 'bad'; }

    setStat('#statVerdict', verdict, vCls);
    $('#statVerdictSub').textContent = report.error
      ? truncate(report.error, 44)
      : verdict === 'CLEAN'
        ? 'Target matches clean state'
        : sim
          ? 'Simulated self-test'
          : 'Inspect findings';

    setStat('#statViolations', String(violations), violations > 0 ? 'bad' : 'good');
    $('#statViolSub').textContent = `${warnings} warning${warnings === 1 ? '' : 's'} · exit ${exitCode}`;

    const patches = byfron.found && byfron.patchesTotal > 0 ? `${byfron.patchesMatched}/${byfron.patchesTotal}` : '—';
    setStat('#statPatches', patches, '');
    $('#statPatchSub').textContent = byfron.found
      ? byfron.patchesTotal > 0
        ? `${byfron.patchesMismatched || 0} mismatched · .byfron`
        : '.byfron found · no patch data'
      : '.byfron not found';

    if (target.simulated) {
      setStat('#statTarget', 'Simulated', 'warn');
      $('#statTargetSub').textContent = 'synthetic self-test target';
    } else if (target.found) {
      setStat('#statTarget', `PID ${target.pid}`, target.versionMatch ? 'good' : 'bad');
      $('#statTargetSub').textContent = target.versionMatch
        ? (target.version || 'version match')
        : `expected ${target.expectedVersion || 'pinned version'}`;
    } else {
      setStat('#statTarget', 'No target', '');
      $('#statTargetSub').textContent = 'Roblox client not running';
    }

    // Findings list
    $('#findingsTitle').textContent = `Findings (${findings.length})`;
    $('#findingsHint').textContent = findings.length
      ? sim ? 'Simulated self-test' : 'Select a finding to inspect'
      : 'No findings';
    const list = $('#findingsList');
    list.innerHTML = '';
    state.findings = findings;
    state.selectedFinding = findings.length ? 0 : -1;
    if (!findings.length) {
      list.appendChild(buildEmptyPanel({
        icon: sum.clean ? 'check' : 'shield',
        title: sum.clean ? 'Clean check' : 'No findings',
        desc: sum.clean ? 'The target matches the clean state for this check.' : 'No findings were returned by this check.',
        compact: true,
      }));
    } else {
      findings.forEach((f, i) => {
        const sev = String(f.severity || '').toLowerCase();
        const sevCls = sev === 'warning' ? 'warning' : sev === 'info' ? 'info' : '';
        const b = document.createElement('button');
        b.className = 'finding-item' + (i === 0 ? ' active' : '');
        b.innerHTML = `<span class="sev-dot ${sevCls}"></span><div class="finding-body"><div class="finding-title"></div><div class="finding-meta"></div></div>`;
        b.querySelector('.finding-title').textContent = f.title || f.id || 'Finding';
        b.querySelector('.finding-meta').textContent = `${String(f.severity || 'finding').toUpperCase()} · ${f.id || ''}`;
        b.addEventListener('click', () => selectFinding(i));
        list.appendChild(b);
      });
    }
    renderFindingDetail();

    // Checks summary
    const cbox = $('#checksSummary');
    cbox.innerHTML = '';
    const add = (k, v, cls) => addCheckRow(cbox, k, v, cls);
    if (target.simulated) {
      add('TARGET', `simulated target (self-test) · ${target.name || 'synthetic'}`, 'muted');
      if (target.version) add('', target.version);
    } else if (target.found) {
      add('TARGET', `PID ${target.pid} · ${target.name || 'RobloxPlayerBeta'} · ${target.versionMatch ? 'match' : 'VERSION MISMATCH'}`, target.versionMatch ? 'strong' : 'bad');
      let ver = target.version || '';
      if (!target.versionMatch && target.expectedVersion) ver += `  (expected ${target.expectedVersion})`;
      if (ver) add('', ver, target.versionMatch ? '' : 'warn');
    } else {
      add('TARGET', 'no Roblox process found', 'muted');
    }
    if (report.error) add('ERROR', report.error, 'bad');
    if (!byfron.found) {
      add('.BYFRON', byfron.error ? 'error: ' + byfron.error : 'not found', byfron.error ? 'bad' : 'muted');
    } else {
      let mem = `${byfron.memoryType || 'unknown'} · ${byfron.pagesPrivate || 0}/${byfron.pagesTotal || 0} private`;
      if (byfron.pagesImage > 0) mem += ` · image ${byfron.pagesImage}`;
      if (byfron.pagesMapped > 0) mem += ` · mapped ${byfron.pagesMapped}`;
      add('.BYFRON', mem, (byfron.pagesPrivate || 0) > 0 ? 'bad' : 'strong');
      const sizeHex = '0x' + Number(byfron.sectionSize || 0).toString(16).toUpperCase();
      add('BASE', `${byfron.sectionBase || '—'}  ·  size ${sizeHex}`, 'muted');
      const patchText = byfron.patchesTotal > 0
        ? `${byfron.patchesMatched || 0}/${byfron.patchesTotal} matched · ${byfron.patchesMismatched || 0} mismatched`
        : 'no patch table data';
      add('PATCHES', patchText, (byfron.patchesMismatched || 0) > 0 ? 'bad' : 'good');
    }
    add('MODULES', `${mods.total || 0} loaded · ${modSusp.length} flagged`, modSusp.length > 0 ? 'warn' : 'good');
    modSusp.slice(0, 4).forEach((sm) => add('FLAG', `${sm.name || 'module'} · ${sm.reason || 'flagged'}`, 'warn'));
    add('THREADS', `${th.total || 0} total · ${thSusp.length} flagged`, thSusp.length > 0 ? 'warn' : 'good');
    thSusp.slice(0, 4).forEach((st) => add('FLAG', `TID ${st.tid ?? '?'} · ${st.module || 'unknown'} · suspicious thread`, 'warn'));
    add('CRASH DUMPS', `${cd.newCount || 0} new`, (cd.newCount || 0) > 0 ? 'bad' : 'good');
    dumps.slice(0, 3).forEach((d) => add('DUMP', String(d), 'warn'));
    add('PLAYER LOG', pl.found
      ? `found · ${pl.blockedDllCount || 0} blocked DLL line(s) · ${pl.flaggedBlockedDllCount || 0} flagged`
      : 'not found',
      (pl.flaggedBlockedDllCount || 0) > 0 ? 'bad' : pl.found ? 'strong' : 'muted');
    plMatches.slice(0, 3).forEach((m) => add('MATCH', String(m), 'warn'));
    add('SUMMARY', `${violations} violation(s) · ${warnings} warning(s) · exit ${exitCode}`, violations > 0 ? 'bad' : 'good');

    // Status line
    const now = new Date();
    const stamp = now.toLocaleTimeString([], { hour12: false });
    let statusText = `${sim ? 'self-test' : 'check'} @ ${stamp} · exit ${exitCode}`;
    if (warnings > 0) statusText += ` · ${warnings} warning${warnings === 1 ? '' : 's'}`;
    if (report.error) statusText += ' · ' + truncate(report.error, 56);
    setViolationStatus(statusText, violations > 0 ? 'warn' : report.error ? 'err' : 'ok');
  }

  function selectFinding(i) {
    state.selectedFinding = i;
    $$('#findingsList .finding-item').forEach((el, idx) => el.classList.toggle('active', idx === i));
    renderFindingDetail();
  }

  function renderFindingDetail() {
    const box = $('#findingDetail');
    box.innerHTML = '';
    $('#detailTitle').textContent = state.lastReport && state.lastReport.selftest ? 'Simulated finding detail' : 'Finding detail';
    const f = state.findings[state.selectedFinding];
    if (!f) {
      const clean = !!(state.lastReport && state.lastReport.summary && state.lastReport.summary.clean);
      box.appendChild(buildEmptyPanel({
        icon: clean ? 'check' : 'file',
        title: state.lastReport ? (clean ? 'Nothing to inspect' : 'No finding selected') : 'Nothing selected',
        desc: state.lastReport
          ? clean
            ? 'This check returned no findings. Run Simulate Self-Test to preview finding details.'
            : 'Pick a finding from the list to inspect its detail and evidence.'
          : 'Run a check, then pick a finding to inspect its detail and evidence.',
        compact: true,
      }));
      return;
    }
    const sev = String(f.severity || '').toLowerCase();
    const sevCls = sev === 'warning' ? 'warning' : sev === 'info' ? 'info' : '';
    const badge = document.createElement('div');
    badge.className = 'detail-sev ' + sevCls;
    badge.innerHTML = `<span class="sev-dot ${sevCls}"></span><span></span>`;
    badge.querySelector('span:last-child').textContent = sev || 'finding';
    box.appendChild(badge);

    const title = document.createElement('div');
    title.className = 'detail-title';
    title.textContent = f.title || f.id || 'Finding';
    box.appendChild(title);

    const meta = document.createElement('div');
    meta.className = 'detail-meta';
    meta.textContent = `${String(f.severity || '').toUpperCase()} · ${f.id || ''}`;
    box.appendChild(meta);

    if (f.detail) {
      const d = document.createElement('div');
      d.className = 'detail-desc';
      d.textContent = f.detail;
      box.appendChild(d);
    }
    const ev = Array.isArray(f.evidence) ? f.evidence : [];
    if (ev.length) {
      const h = document.createElement('div');
      h.className = 'evidence-title';
      h.textContent = 'Evidence';
      box.appendChild(h);
      ev.forEach((item) => {
        const d = document.createElement('div');
        d.className = 'evidence-item';
        d.textContent = String(item);
        box.appendChild(d);
      });
    }
  }

  // ------------------------------------------------------------------ logs

  async function refreshLogs() {
    try {
      const data = await call('getLogs');
      state.logs = data;
      $('#logPath').textContent = data.path || '';
      renderLogs();
    } catch (err) {
      toast('Could not read log: ' + err.message, 'err');
    }
  }

  function logClassFor(line) {
    const t = line.trimStart();
    if (t.startsWith('[+]')) return 'ok';
    if (t.startsWith('[-]')) return 'err';
    if (t.startsWith('[!]')) return 'warn';
    if (t.startsWith('[*]')) return 'muted';
    if (/error|failed|exception/i.test(line)) return 'err';
    return '';
  }

  function renderLogs() {
    const body = $('#logBody');
    body.innerHTML = '';
    const data = state.logs;
    if (!data) return;
    const openLogsFolder = () => {
      call('openFolder', { which: 'logs' }).catch((err) => toast('Folder failed: ' + err.message, 'err'));
    };
    if (!data.exists) {
      const empty = buildEmptyPanel({
        icon: 'terminal',
        title: 'No log output yet',
        desc: 'Attach to Roblox or launch a place from the Hub — executor messages will appear here.',
      });
      const action = document.createElement('button');
      action.type = 'button';
      action.className = 'btn outline sm empty-action';
      action.textContent = 'Open logs folder';
      action.addEventListener('click', openLogsFolder);
      empty.appendChild(action);
      const p = document.createElement('div');
      p.className = 'empty-path mono';
      p.textContent = data.path || '';
      empty.appendChild(p);
      body.appendChild(empty);
      return;
    }
    const filter = ($('#logFilter').value || '').trim().toLowerCase();
    let lines = String(data.text || '').replace(/\r\n/g, '\n').replace(/\r/g, '\n').split('\n');
    if (lines.length && lines[lines.length - 1] === '') lines.pop();
    let shown = 0;
    lines.forEach((line, idx) => {
      if (filter && !line.toLowerCase().includes(filter)) return;
      shown++;
      const row = document.createElement('div');
      row.className = 'log-line ' + logClassFor(line);
      const num = document.createElement('span');
      num.className = 'log-num';
      num.textContent = String(idx + 1);
      const txt = document.createElement('span');
      txt.className = 'log-text';
      txt.textContent = line;
      row.append(num, txt);
      body.appendChild(row);
    });
    if (!shown) {
      body.appendChild(buildEmptyPanel({
        icon: filter ? 'search' : 'terminal',
        title: filter ? 'No matching lines' : 'Log is empty',
        desc: filter ? 'No log line contains that filter. Clear the search to see everything.' : 'The log file exists but has no content yet.',
      }));
    }
  }

  // ------------------------------------------------------------------ settings / versions

  async function refreshVersions() {
    try {
      const data = await call('getVersions');
      renderVersions(data);
    } catch (err) {
      toast('Version scan failed: ' + err.message, 'err');
    }
  }

  function renderVersions(data) {
    state.versions = data;
    $('#pinnedBadge').textContent = `pinned ${data.folderVersion}`;
    $('#profileMeta').textContent = `Client ${data.robloxVersion} · offset-dumper profile`;
    const note = $('#profileNote');
    if (note) note.textContent = `Pinned to ${data.robloxVersion} (${data.folderVersion}). After a Roblox update, re-dump offsets and rebuild with -RefreshProfile.`;
    const list = $('#installedList');
    list.innerHTML = '';
    const installed = Array.isArray(data.installed) ? data.installed : [];
    if (!installed.length) {
      const e = document.createElement('div');
      e.className = 'empty-state';
      e.textContent = 'No Roblox installations were found.';
      list.appendChild(e);
      return;
    }
    installed.forEach((v) => {
      const row = document.createElement('div');
      row.className = 'version-row ' + (v.supported ? 'supported' : 'unsupported');
      row.innerHTML = `<div class="version-info">
          <div class="version-name"><span class="vname"></span><span class="state ${v.supported ? 'ok' : 'bad'}">${v.supported ? 'Supported' : 'Unsupported'}</span></div>
          <div class="version-folder"></div>
        </div>
        <div class="version-actions">
          <button class="btn ghost xs v-launch"><svg class="ic fill"><use href="#i-play"/></svg>Launch</button>
          <button class="btn ghost xs v-folder"><svg class="ic"><use href="#i-folder"/></svg>Folder</button>
        </div>`;
      row.querySelector('.vname').textContent = v.supported ? 'Roblox (bewst.me target)' : 'Roblox';
      row.querySelector('.version-folder').textContent = v.name;
      row.querySelector('.v-launch').addEventListener('click', () => launchVersion(v));
      row.querySelector('.v-folder').addEventListener('click', () => {
        call('openFolder', { which: 'version', version: v.name }).catch((err) => toast('Folder failed: ' + err.message, 'err'));
      });
      list.appendChild(row);
    });
    refreshActionButtons();
  }

  async function launchVersion(v) {
    await busyTask(async () => {
      try {
        const res = await call('launchVersion', { name: v.name, supported: !!v.supported });
        if (res.ok) {
          appendTermText(`[+] ${res.output || ('Launched ' + v.name)}`, 't-ok');
          toast(v.supported ? 'Launching pinned Roblox...' : `Launching ${v.name}...`, 'ok');
        }
      } catch (err) {
        toast('Launch failed: ' + err.message, 'err');
        appendTermText('[-] Launch failed: ' + err.message, 't-err');
      } finally {
        await refreshStatus();
      }
    });
  }

  async function refreshSettings() {
    if (state.info) {
      $('#settingsDataPath').textContent = state.info.dataDir;
      $('#profileMeta').textContent = `Client ${state.info.robloxVersion} · profile generated by offset-dumper`;
    }
    await refreshVersions();
  }

  // ------------------------------------------------------------------ navigation

  const PAGE_ORDER = ['editor', 'hub', 'violations', 'logs', 'settings'];

  function updateNavIndicator() {
    const ind = document.getElementById('navIndicator');
    const capsule = document.getElementById('nav');
    if (!ind || !capsule) return;
    const active = capsule.querySelector('.nav-item.active:not([hidden])');
    if (!active) {
      ind.style.opacity = '0';
      return;
    }
    ind.style.width = active.offsetWidth + 'px';
    ind.style.transform = `translateX(${active.offsetLeft}px)`;
    ind.style.opacity = '1';
  }

  function showPage(page) {
    if (page === 'violations' && !state.config.devMode) page = 'editor';
    if (page === 'logs' && !state.config.devMode) page = 'editor';
    if (!document.querySelector(`.page[data-page="${page}"]`)) return;
    const previous = state.page;
    const from = PAGE_ORDER.indexOf(previous);
    const to = PAGE_ORDER.indexOf(page);
    state.page = page;

    $$('.page').forEach((p) => {
      p.classList.remove('active', 'slide-left', 'slide-right');
      p.classList.toggle('active', p.dataset.page === page);
    });
    const activePage = document.querySelector(`.page[data-page="${page}"]`);
    if (activePage && previous !== page && from !== -1 && to !== -1) {
      activePage.classList.add(to > from ? 'slide-right' : 'slide-left');
      activePage.addEventListener('animationend', () => activePage.classList.remove('slide-left', 'slide-right'), { once: true });
    }

    $$('.nav-item').forEach((b) => b.classList.toggle('active', b.dataset.page === page));
    $('#settingsBtn').classList.toggle('active', page === 'settings');
    updateNavIndicator();
    if (page === 'logs') refreshLogs();
    if (page === 'settings') refreshSettings();
    if (page === 'editor') refreshFiles();
  }

  // ------------------------------------------------------------------ events

  function bindEvents() {
    // custom confirm dialog
    $('#modalConfirm').addEventListener('click', () => closeModal(true));
    $('#modalCancel').addEventListener('click', () => closeModal(false));
    $('#modalBackdrop').addEventListener('click', (e) => {
      if (e.target === e.currentTarget) closeModal(false);
    });
    window.addEventListener('keydown', (e) => {
      const backdrop = $('#modalBackdrop');
      if (!backdrop || backdrop.hidden) return;
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        closeModal(false);
      } else if (e.key === 'Enter') {
        e.preventDefault();
        e.stopPropagation();
        closeModal(true);
      } else if (e.key === 'Tab') {
        e.preventDefault();
        e.stopPropagation();
        const next = document.activeElement === $('#modalCancel') ? $('#modalConfirm') : $('#modalCancel');
        next.focus();
      }
    }, true);

    // navigation tabs: react on pointerdown so a tab always switches, with click fallback for keyboard
    let navPointerSwitch = false;
    document.addEventListener('pointerdown', (e) => {
      const b = e.target.closest('button[data-page]');
      if (!b || e.button !== 0) return;
      navPointerSwitch = true;
      showPage(b.dataset.page);
      setTimeout(() => { navPointerSwitch = false; }, 450);
    }, true);
    document.addEventListener('click', (e) => {
      const b = e.target.closest('button[data-page]');
      if (!b) return;
      if (navPointerSwitch) { navPointerSwitch = false; return; }
      showPage(b.dataset.page);
    });

    // custom window chrome: drag only from the brand area / empty bar so nav clicks are never intercepted
    const topbar = $('#topbar');
    topbar.addEventListener('mousedown', (e) => {
      if (e.button !== 0) return;
      const t = e.target;
      const canDrag = t === topbar || !!(t.closest && t.closest('.brand'));
      if (!canDrag || t.closest('button, input, select, textarea, a')) return;
      call('drag').catch(() => {});
    });
    topbar.addEventListener('dblclick', (e) => {
      const t = e.target;
      const canDrag = t === topbar || !!(t.closest && t.closest('.brand'));
      if (!canDrag || t.closest('button, input, select, textarea, a')) return;
      call('winMax').catch(() => {});
    });
    window.addEventListener('resize', updateNavIndicator);
    if (document.fonts && document.fonts.ready) document.fonts.ready.then(updateNavIndicator).catch(() => {});
    $('#winMinBtn').addEventListener('click', () => call('winMin').catch(() => {}));
    $('#winMaxBtn').addEventListener('click', () => call('winMax').catch(() => {}));
    $('#winCloseBtn').addEventListener('click', () => call('winClose').catch(() => {}));

    $('#statusPill').addEventListener('click', () => refreshStatus(true));
    $('#quickBgBtn').addEventListener('click', chooseBackground);

    // editor toolbar
    $('#runBtn').addEventListener('click', () => runCurrent('exec'));
    $('#saveBtn').addEventListener('click', saveScript);
    $('#openBtn').addEventListener('click', openScriptDialog);
    $('#clearEditorBtn').addEventListener('click', clearEditor);
    $('#copyBtn').addEventListener('click', async () => {
      try {
        await navigator.clipboard.writeText(mainEditor.value);
        appendTermText('[*] Script copied to clipboard.', 't-muted');
        toast('Copied to clipboard', 'ok');
      } catch (err) {
        toast('Copy failed', 'err');
      }
    });
    $('#attachBtn').addEventListener('click', attachRoblox);
    $('#clearOutputBtn').addEventListener('click', () => { $('#termBody').innerHTML = ''; });
    $('#newTabBtn').addEventListener('click', newTab);
    const tabStripEl = $('#tabStrip');
    tabStripEl.addEventListener('wheel', (e) => {
      if (Math.abs(e.deltaY) > Math.abs(e.deltaX)) {
        e.preventDefault();
        tabStripEl.scrollLeft += e.deltaY;
      }
    }, { passive: false });
    $('#refreshFilesBtn').addEventListener('click', () => {
      spinOnce($('#refreshFilesBtn'));
      refreshFiles();
    });
    $('#openFolderBtn').addEventListener('click', () => {
      call('openFolder', { which: 'workspace' }).catch((err) => toast('Folder failed: ' + err.message, 'err'));
    });
    $('#fileSearch').addEventListener('input', renderFiles);

    // hub
    $$('[data-launch-place]').forEach((b) => b.addEventListener('click', () => launchPlace(b.dataset.launchPlace, b.dataset.launchLabel || 'Roblox')));
    $$('[data-open-folder]').forEach((b) => b.addEventListener('click', () => {
      call('openFolder', { which: b.dataset.openFolder }).catch((err) => toast('Folder failed: ' + err.message, 'err'));
    }));

    // violations
    $('#checkBtn').addEventListener('click', () => runViolationCheck('check', false));
    $('#selftestBtn').addEventListener('click', () => {
      const watch = $('#watchToggle');
      if (watch.checked) { watch.checked = false; state.watch = false; }
      runViolationCheck('selftest', false);
    });
    $('#watchToggle').addEventListener('change', (e) => {
      state.watch = e.target.checked;
      if (state.watch) runViolationCheck('check', false);
    });

    // logs
    $('#logsRefreshBtn').addEventListener('click', () => {
      spinOnce($('#logsRefreshBtn'));
      refreshLogs();
    });
    $('#logFilter').addEventListener('input', renderLogs);
    $('#logsFolderBtn').addEventListener('click', () => {
      call('openFolder', { which: 'logs' }).catch((err) => toast('Folder failed: ' + err.message, 'err'));
    });

    // settings / appearance
    $('#chooseBgBtn').addEventListener('click', chooseBackground);
    $('#clearBgBtn').addEventListener('click', clearBackground);
    $('#dimSlider').addEventListener('input', () => {
      const dim = Number($('#dimSlider').value);
      applyAppearance(Object.assign({}, state.config, { dim }));
      queuePersistAppearance();
    });
    $('#blurSlider').addEventListener('input', () => {
      const blur = Number($('#blurSlider').value);
      applyAppearance(Object.assign({}, state.config, { blur }));
      queuePersistAppearance();
    });
    $$('.swatch').forEach((b) => b.addEventListener('click', () => {
      applyAppearance(Object.assign({}, state.config, { accent: b.dataset.accent }));
      queuePersistAppearance();
    }));
    $('#openAssetsBtn').addEventListener('click', () => {
      call('openFolder', { which: 'assets' }).catch((err) => toast('Folder failed: ' + err.message, 'err'));
    });
    $('#openDataFolderBtn').addEventListener('click', () => {
      call('openFolder', { which: 'data' }).catch((err) => toast('Folder failed: ' + err.message, 'err'));
    });
    $('#devToggle').addEventListener('change', (e) => {
      state.config.devMode = e.target.checked;
      applyDevMode(state.config.devMode);
      queuePersistAppearance();
      toast(state.config.devMode ? 'Developer mode enabled — Violations and Logs tabs shown' : 'Developer mode disabled', 'info');
    });
    $('#refreshVersionsBtn').addEventListener('click', () => {
      spinOnce($('#refreshVersionsBtn'));
      refreshVersions();
    });
    $('#launchPinnedBtn').addEventListener('click', () => launchPlace('', 'Pinned Roblox'));

    // keyboard shortcuts
    window.addEventListener('keydown', (e) => {
      if (e.key === 'F5') {
        e.preventDefault();
        if (state.page === 'editor' && state.busy === 0) runCurrent('exec');
      } else if (e.ctrlKey && !e.shiftKey && !e.altKey && (e.key === 's' || e.key === 'S')) {
        e.preventDefault();
        if (state.page === 'editor') saveScript();
      } else if (e.ctrlKey && !e.shiftKey && !e.altKey && (e.key === 't' || e.key === 'T')) {
        e.preventDefault();
        showPage('editor');
        newTab();
      } else if (e.ctrlKey && !e.shiftKey && !e.altKey && (e.key === 'w' || e.key === 'W')) {
        if (state.page === 'editor' && activeTab()) {
          e.preventDefault();
          closeTab(state.activeTabId);
        }
      }
    });
  }

  // ------------------------------------------------------------------ init

  async function init() {
    bindEvents();
    initHub();
    try {
      const saved = JSON.parse(localStorage.getItem('bewst.collapsed') || '{}');
      state.collapsed.workspace = !!saved.workspace;
      state.collapsed.autoexec = !!saved.autoexec;
      state.collapsed.scripts = !!saved.scripts;
    } catch { /* ignore */ }
    startUntitled();
    applyAppearance(state.config);
    requestAnimationFrame(() => requestAnimationFrame(updateNavIndicator));
    try {
      const info = await call('init');
      state.info = info;
      state.config = Object.assign({}, state.config, info.config || {});
      applyAppearance(state.config);
      const setStoragePath = (sel, sub) => {
        const el = $(sel);
        if (el) el.textContent = info.dataDir ? `${info.dataDir}\\${sub}` : sub;
      };
      setStoragePath('#storageWorkspace', 'workspace');
      setStoragePath('#storageAutoexec', 'autoexec');
      setStoragePath('#storageScripts', 'scripts');
      setStoragePath('#storageLogs', 'logs');
      $('#settingsDataPath').textContent = info.dataDir || '';
      $('#pinnedBadge').textContent = `pinned ${info.folderVersion}`;
      $('#profileMeta').textContent = `Client ${info.robloxVersion} · offset-dumper profile`;
      appendTermText(`[*] bewst.me ready. Target profile: Roblox ${info.robloxVersion} (${info.folderVersion}).`, 't-muted');
      appendTermText('[*] Execute or Attach to connect — scripts auto-attach to Roblox or launch the pinned client.', 't-muted');
      if (!info.cliExists) appendTermText('[-] rbx-exec.exe was not found: ' + info.cliPath, 't-err');
      else appendTermText('[*] Using ' + info.cliPath, 't-muted');
    } catch (err) {
      appendTermText('[-] Initialization failed: ' + err.message, 't-err');
      toast('Initialization failed', 'err');
    }
    await Promise.allSettled([refreshFiles(), refreshStatus(true), refreshLogs()]);
    setInterval(() => {
      if (state.watch && !state.watchBusy && state.busy === 0) runViolationCheck('check', true);
    }, 2500);
    setInterval(() => {
      if (!document.hidden && state.busy === 0 && !state.watchBusy) refreshStatus(false);
    }, 4500);
  }

  init();
})();
