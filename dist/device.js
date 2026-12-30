// device.js — 把網頁的書櫃作業流程接到實體 ESP32-S3 書櫃（USB Web Serial）
// 需要 Chrome 或 Edge，並以 http://localhost 開啟（見 README）。
// 韌體：firmware/SaveMyBookCabinet/SaveMyBookCabinet.ino
(() => {
  const dev = { port: null, writer: null, reader: null, connected: false, info: null,
                last: null, stageKey: '', sawOpen: false, buf: '' };
  const enc = new TextEncoder();

  // ───────── 狀態列 UI ─────────
  const bar = document.createElement('div');
  bar.id = 'device-bar';
  bar.style.cssText = 'position:fixed;right:16px;bottom:16px;z-index:9999;display:flex;align-items:center;gap:10px;' +
    'background:#fff;border:1px solid #c9d6dc;border-radius:14px;padding:8px 12px;box-shadow:0 6px 20px rgba(40,60,70,.15);' +
    'font:14px/1.4 system-ui,"Microsoft JhengHei",sans-serif;color:#2c4652;max-width:calc(100vw - 32px)';
  bar.innerHTML = '<span id="device-dot" style="width:10px;height:10px;border-radius:50%;background:#b9c4c9;flex:none"></span>' +
    '<span id="device-text">實體書櫃：未連接</span>' +
    '<button id="device-btn" type="button" style="border:0;border-radius:10px;padding:6px 12px;background:#607e8b;color:#fff;cursor:pointer;font:inherit">連接書櫃（USB）</button>';
  document.body.appendChild(bar);
  const $d = id => document.getElementById(id);

  function setBar(text, color) {
    $d('device-text').textContent = text;
    $d('device-dot').style.background = color;
    $d('device-btn').textContent = dev.connected ? '中斷連接' : '連接書櫃（USB）';
  }

  function describe(e) {
    const door = e.closed ? '門已關' : '門已開';
    const lock = e.servo >= 1950 || e.servo <= 1050 ? '開鎖中' : '已上鎖';
    const st = { idle: '待機', code: '顯示比對數字', unlocked: '等待開門', door_open: '等待關門' }[e.state] || e.state;
    return `實體書櫃 A0${e.door}：${st} · ${lock} · ${door}`;
  }

  // ───────── 序列埠 ─────────
  async function send(line) {
    if (!dev.connected || !dev.writer) return false;
    try { await dev.writer.write(enc.encode(line + '\n')); log('→ ' + line); return true; }
    catch (err) { log('送出失敗 ' + err); return false; }
  }

  function log(msg) { console.debug('[書櫃]', msg); }

  async function connect() {
    if (!('serial' in navigator)) {
      toastSafe('此瀏覽器不支援 Web Serial，請改用 Chrome 或 Edge，並從 http://localhost 開啟網頁');
      return;
    }
    try {
      dev.port = await navigator.serial.requestPort();
      await dev.port.open({ baudRate: 115200 });
      try { await dev.port.setSignals({ dataTerminalReady: false, requestToSend: false }); } catch {}
      dev.writer = dev.port.writable.getWriter();
      dev.connected = true;
      setBar('實體書櫃：連線中…', '#e2b13c');
      readLoop();
      setTimeout(() => send('HELLO'), 1200);
    } catch (err) {
      if (err && err.name === 'NotFoundError')
        toastSafe('沒有選到序列埠。若沒有跳出選擇視窗，請改用 Chrome 或 Edge 開啟 http://localhost:4173');
      else if (err) toastSafe('無法連接書櫃：' + err.message + '（Arduino IDE 序列監控請先關閉）');
      await disconnect();
    }
  }

  async function disconnect() {
    dev.connected = false;
    try { if (dev.reader) await dev.reader.cancel(); } catch {}
    try { if (dev.writer) dev.writer.releaseLock(); } catch {}
    try { if (dev.port) await dev.port.close(); } catch {}
    dev.port = dev.writer = dev.reader = null;
    setBar('實體書櫃：未連接', '#b9c4c9');
  }

  async function readLoop() {
    const dec = new TextDecoder();
    while (dev.connected && dev.port && dev.port.readable) {
      dev.reader = dev.port.readable.getReader();
      try {
        for (;;) {
          const { value, done } = await dev.reader.read();
          if (done) break;
          dev.buf += dec.decode(value, { stream: true });
          let i;
          while ((i = dev.buf.indexOf('\n')) >= 0) {
            const line = dev.buf.slice(0, i).trim();
            dev.buf = dev.buf.slice(i + 1);
            if (line.startsWith('{')) { try { onEvent(JSON.parse(line)); } catch {} }
          }
        }
      } catch (err) { log('讀取中斷 ' + err); break; }
      finally { try { dev.reader.releaseLock(); } catch {} }
    }
    if (dev.connected) { toastSafe('書櫃 USB 連線中斷'); await disconnect(); }
  }

  if ('serial' in navigator) navigator.serial.addEventListener('disconnect', e => { if (e.target === dev.port) disconnect(); });

  // ───────── 與 app.js 的流程整合 ─────────
  const inOpenStage = () => typeof session !== 'undefined' && session && session.stage === 'open';
  function toastSafe(t) { try { toast(t); } catch { alert(t); } }
  function eventSafe(t) { try { addEvent(t); save(); } catch {} }

  function onEvent(e) {
    dev.last = e;
    switch (e.evt) {
      case 'hello':
        dev.info = e;
        setBar(describe(e), '#4f9a6a');
        toastSafe(`已連接實體書櫃（韌體 ${e.fw}）`);
        eventSafe(`實體書櫃已連線 · 韌體 ${e.fw} · ${e.lock === 'servo' ? '舵機鎖扣' : '電磁鎖'}`);
        break;
      case 'status':
        setBar(describe(e), e.state === 'idle' ? '#4f9a6a' : '#e2b13c');
        break;
      case 'door_open':
        setBar(describe(e), '#e2b13c');
        if (inOpenStage()) {
          dev.sawOpen = true;
          session.expires = Math.max(session.expires, Date.now() + 90000);
          const hint = document.getElementById('device-door-hint');
          if (hint) hint.textContent = '書櫃回報：櫃門已開啟。放入／取出書籍後請關上櫃門。';
          eventSafe(`書櫃回報 A0${session.door + 1} 櫃門已開啟`);
        }
        break;
      case 'door_closed':
        setBar(describe(e), '#4f9a6a');
        if (inOpenStage() && dev.sawOpen) markClosed();
        break;
      case 'locked':
        setBar(describe(e), '#4f9a6a');
        break;
      case 'timeout':
        if (inOpenStage()) toastSafe('書櫃逾時未偵測到開門／關門，已自動上鎖');
        break;
      case 'error':
        log('裝置錯誤 ' + e.msg);
        break;
    }
  }

  function markClosed() {
    const box = document.getElementById('door-closed');
    if (box) {
      box.checked = true;
      box.dispatchEvent(new Event('change', { bubbles: true }));
    }
    const btn = document.getElementById('finish-session');
    if (btn) btn.disabled = false;
    const hint = document.getElementById('device-door-hint');
    if (hint) hint.textContent = '書櫃回報：櫃門已關閉並上鎖，請按「完成」提交。';
    eventSafe(`門磁關閉，書櫃已上鎖 · A0${session.door + 1}`);
    toastSafe('書櫃回報已關門並上鎖，請按「完成」');
  }

  // scanScreen：每次進入新階段時通知書櫃
  const origScanScreen = window.scanScreen;
  window.scanScreen = function () {
    const r = origScanScreen.apply(this, arguments);
    try {
      const s = session;
      if (!s || !dev.connected) return r;
      const key = `${s.mode}|${s.bookId}|${s.door}|${s.stage}`;
      if (key !== dev.stageKey) {
        dev.stageKey = key;
        if (s.stage === 'code') send(`SHOW ${s.code} ${s.door + 1}`);
        if (s.stage === 'open') { dev.sawOpen = false; send(`UNLOCK ${s.door + 1} 30`); }
      }
      if (s.stage === 'open') {
        const box = document.getElementById('door-closed');
        if (box) {
          box.disabled = true;                       // 改由書櫃門磁（光敏）回報
          const label = box.closest('label');
          if (label) label.lastChild.textContent = ' 等待書櫃回報「已關門」（自動勾選）';
          if (!document.getElementById('device-door-hint')) {
            const p = document.createElement('p');
            p.id = 'device-door-hint';
            p.className = 'saved-note';
            p.textContent = '書櫃已開鎖，請打開櫃門。';
            label.after(p);
          }
        }
      }
    } catch (err) { log(err); }
    return r;
  };

  const origCancel = window.cancelSession;
  window.cancelSession = function () {
    const had = typeof session !== 'undefined' && session;
    const r = origCancel.apply(this, arguments);
    if (had) { dev.stageKey = ''; send('IDLE'); }
    return r;
  };

  const origFinish = window.finishSession;
  window.finishSession = function () {
    const r = origFinish.apply(this, arguments);
    if (typeof session !== 'undefined' && !session) { dev.stageKey = ''; send('IDLE'); }
    return r;
  };

  // 管理後台「遠端開門」：連接書櫃時實際開鎖
  document.addEventListener('submit', e => {
    if (e.target.id !== 'remote-form' || !dev.connected) return;
    try { if (!state.online) return; } catch {}
    const door = Number(new FormData(e.target).get('door')) + 1;
    send(`UNLOCK ${door} 30`).then(ok => ok && toastSafe(`已送出實體開鎖指令 · A0${door}`));
  });

  window.SaveMyBookDevice = { dev, send, onEvent };   // 除錯用

  $d('device-btn').addEventListener('click', () => (dev.connected ? disconnect() : connect()));
})();
