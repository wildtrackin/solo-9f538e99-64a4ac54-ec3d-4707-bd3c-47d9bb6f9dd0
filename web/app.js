(() => {
  'use strict';

  const $ = (id) => document.getElementById(id);
  const N_FINE = 64;

  const els = {
    form: $('solveForm'), solveBtn: $('solveBtn'), sequenceBtn: $('sequenceBtn'),
    m: $('m'), mNum: $('mNum'), mOut: $('mOut'),
    U: $('U'), UNum: $('UNum'), uOut: $('uOut'),
    tau: $('tau'), tauNum: $('tauNum'), tauOut: $('tauOut'),
    resetBtn: $('resetBtn'), refillBtn: $('refillBtn'),
    stateE: $('stateE'), stateS: $('stateS'), stateCMin: $('stateCMin'),
    badge: $('badge'), message: $('resultMessage'),
    qStar: $('qStar'), qMeta: $('qMeta'), fineE: $('fineE'), fineS: $('fineS'),
    fineCMin: $('fineCMin'), fineCMinMeta: $('fineCMinMeta'), cumE: $('cumE'), elapsed: $('elapsed'),
    g32: {}, g64: {},
    scanChart: $('scanChart'), heatmap: $('heatmap'), heatMeta: $('heatMeta'),
    scanTableBody: document.querySelector('#scanTable tbody'),
    historyList: $('historyList'), toast: $('toast'), serverTime: $('serverTime')
  };
  for (const k of ['q', 'E', 's', 'c', 'err', 'steps', 'ms']) {
    els.g32[k] = $('g32' + k);
    els.g64[k] = $('g64' + k);
  }

  let lastResult = null;
  let lastState = null;
  let resizeTimer = null;

  const fmt = (x, digits = 4) => (typeof x === 'number' && Number.isFinite(x) ? x.toFixed(digits) : '—');
  const fmtMaybe = (x, digits = 4) => (typeof x === 'number' && Number.isFinite(x) ? Number(x).toFixed(digits) : 'null');

  function showToast(message, kind = '', duration = 4200) {
    els.toast.textContent = message;
    els.toast.className = 'toast' + (kind ? ' ' + kind : '');
    els.toast.hidden = false;
    clearTimeout(showToast._timer);
    showToast._timer = setTimeout(() => { els.toast.hidden = true; }, duration);
  }

  async function api(path, options = {}) {
    const res = await fetch(path, {
      headers: { 'Content-Type': 'application/json' },
      ...options
    });
    let data = null;
    try { data = await res.json(); } catch (_) { /* non-JSON error */ }
    if (!res.ok || (data && data.ok === false)) {
      const err = new Error((data && (data.error || data.message)) || `请求失败（HTTP ${res.status}）`);
      err.data = data;
      err.status = res.status;
      throw err;
    }
    return data;
  }

  function bindPair(rangeId, numberId, outId, digits) {
    const range = $(rangeId), number = $(numberId), out = $(outId);
    const updateOut = () => { out.textContent = Number(range.value).toFixed(digits); };
    range.addEventListener('input', () => {
      number.value = Number(range.value).toFixed(digits);
      updateOut();
    });
    number.addEventListener('input', () => {
      const v = Number(number.value);
      if (Number.isFinite(v)) {
        range.value = Math.min(Number(range.max), Math.max(Number(range.min), v));
        updateOut();
      }
    });
    updateOut();
  }
  bindPair('m', 'mNum', 'mOut', 2);
  bindPair('U', 'UNum', 'uOut', 2);
  bindPair('tau', 'tauNum', 'tauOut', 2);

  function setForm(m, U, tau) {
    els.m.value = m; els.mNum.value = Number(m).toFixed(2); els.mOut.textContent = Number(m).toFixed(2);
    els.U.value = U; els.UNum.value = Number(U).toFixed(2); els.uOut.textContent = Number(U).toFixed(2);
    els.tau.value = tau; els.tauNum.value = Number(tau).toFixed(2); els.tauOut.textContent = Number(tau).toFixed(2);
  }

  function readParams() {
    const m = Number(els.mNum.value);
    const U = Number(els.UNum.value);
    const tau = Number(els.tauNum.value);
    if (!Number.isFinite(m) || m <= 0 || m > 0.8) throw new Error('m 必须在 (0, 0.8] 内。');
    if (!Number.isFinite(U) || U < 0.5 || U > 1.4) throw new Error('U 必须在 [0.5, 1.4] 内。');
    if (!Number.isFinite(tau) || tau <= 0 || tau > 2) throw new Error('τ 必须在 (0, 2] 内。');
    return { m, U, tau };
  }

  function setBadge(kind, text) {
    els.badge.className = 'badge ' + kind;
    els.badge.textContent = text;
  }

  function renderState(state) {
    lastState = state;
    els.stateE.textContent = fmt(state.E, 6);
    els.stateS.textContent = fmt(state.s, 6);
    els.stateCMin.textContent = fmt(state.cMin, 6);
    renderHistory(state.history || []);
    if (Array.isArray(state.c64)) drawHeatmap(state.c64, state);
  }

  function renderHistory(history) {
    if (!history.length) {
      els.historyList.innerHTML = '<p class="muted">暂无操作。</p>';
      return;
    }
    const actionName = {
      solve: '工况寻优',
      reset: '复位',
      refill_tank: '补罐'
    };
    els.historyList.innerHTML = history.slice().reverse().map((h) => {
      const cls = h.action === 'solve' ? (h.accepted ? 'accepted' : 'rejected') : h.action;
      const time = h.time ? new Date(h.time * 1000).toLocaleTimeString('zh-CN', { hour12: false }) : '';
      const params = h.action === 'solve'
        ? `m=${fmt(h.m, 3)}，U=${fmt(h.U, 2)}，τ=${fmt(h.tau, 2)}${Number.isFinite(h.qStar) && h.qStar ? `，q*=${fmt(h.qStar, 4)}` : ''}`
        : '';
      const metrics = h.action === 'solve' && h.accepted
        ? `ΔE=${fmt(h.deltaE, 6)}，s=${fmt(h.s, 6)}，c_min=${fmt(h.cMin, 6)}，累计 E=${fmt(h.cumulativeE, 6)}`
        : (h.action === 'refill_tank' ? `s=1，累计 E=${fmt(h.cumulativeE, 6)}（c、E 保留）`
          : (h.action === 'reset' ? 'c=s=1，E=0' : ''));
      return `<div class="history-item ${cls}">
        <div class="history-top">
          <span class="history-action">${actionName[h.action] || h.action} · ${h.status || ''}</span>
          <span class="history-time">${time}</span>
        </div>
        <div class="history-meta">${params}${params && metrics ? '<br>' : ''}${metrics}</div>
        ${h.message ? `<div class="history-message">${escapeHtml(h.message)}</div>` : ''}
      </div>`;
    }).join('');
  }

  function escapeHtml(s) {
    return String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  }

  function renderGridRow(prefix, g) {
    if (!g) {
      for (const k of ['q', 'E', 's', 'c', 'err', 'steps', 'ms']) els[prefix][k].textContent = '—';
      return;
    }
    els[prefix].q.textContent = fmt(g.q, 4);
    els[prefix].E.textContent = fmt(g.deltaE, 6);
    els[prefix].s.textContent = fmt(g.s, 6);
    els[prefix].c.textContent = fmt(g.cMin, 6);
    els[prefix].err.textContent = g.conservationError < 1e-7 ? g.conservationError.toExponential(1) : fmt(g.conservationError, 3);
    els[prefix].steps.textContent = g.steps;
    els[prefix].ms.textContent = fmt(g.elapsedMs, 1);
  }

  function renderResult(data) {
    lastResult = data;
    const m = data.request ? data.request.m : NaN;
    if (data.accepted) {
      setBadge('accepted', `已采纳 · q*=${fmt(data.qStar, 3)}`);
      els.message.textContent = data.message || '求解成功，细格状态与累计 E 已保存。';
      els.message.className = 'muted';
      els.qStar.textContent = fmt(data.qStar, 4);
      els.qMeta.textContent = `约束 m=${fmt(m, 3)}，细格 64 阶`;
      const g32 = data.grids && data.grids['32'];
      const g64 = data.grids && data.grids['64'];
      renderGridRow('g32', g32);
      renderGridRow('g64', g64);
      els.fineE.textContent = fmt(g64 && g64.deltaE, 6);
      els.fineS.textContent = fmt(g64 && g64.s, 6);
      els.fineCMin.textContent = fmt(g64 && g64.cMin, 6);
      if (g64) els.fineCMinMeta.textContent = `出现于 t=${fmt(g64.cMinTime, 3)}，网格 (i,j)=(${g64.cMinI},${g64.cMinJ})`;
      els.cumE.textContent = fmt(data.cumulativeE, 6);
      els.elapsed.textContent = `${fmt(data.elapsedMs, 0)} ms`;
      renderScanTable(data.coarseScan || [], m);
      drawScanChart(data);
      els.heatMeta.textContent = '已提交的 64×64 期末浓度场；红框为本次轨迹最低浓度位置。';
    } else {
      setBadge('rejected', '已拒收 · 原态保留');
      els.message.textContent = data.message || data.status;
      els.message.className = 'muted';
      els.qStar.textContent = '无解';
      els.qMeta.textContent = data.status || 'no feasible q';
      renderGridRow('g32', null);
      renderGridRow('g64', null);
      els.fineE.textContent = '—';
      els.fineS.textContent = fmt(lastState && lastState.s, 6);
      els.fineCMin.textContent = fmt(lastState && lastState.cMin, 6);
      els.fineCMinMeta.textContent = '当前保留状态';
      els.cumE.textContent = fmt(data.cumulativeE ?? (lastState && lastState.E), 6);
      els.elapsed.textContent = `${fmt(data.elapsedMs, 0)} ms`;
      renderScanTable(data.coarseScan || [], m);
      drawScanChart(data);
      els.heatMeta.textContent = '请求被拒收，热图仍显示上一次已提交状态。';
    }
  }

  function renderScanTable(scan, m) {
    els.scanTableBody.innerHTML = scan.map((p) => `
      <tr>
        <td>${fmt(p.q, 2)}</td>
        <td>${fmt(p.deltaE, 5)}</td>
        <td>${fmt(p.s, 5)}</td>
        <td>${fmt(p.cMin, 5)}</td>
        <td class="${p.feasible ? 'yes' : 'no'}">${p.feasible ? '是' : '否'}</td>
        <td class="${p.positive ? 'yes' : 'no'}">${p.positive ? '是' : '否'}</td>
      </tr>`).join('');
  }

  function drawScanChart(data) {
    const canvas = els.scanChart;
    const ctx = canvas.getContext('2d');
    const dpr = Math.max(1, window.devicePixelRatio || 1);
    const W = Math.max(320, canvas.clientWidth || 720);
    const H = 360;
    canvas.width = Math.round(W * dpr);
    canvas.height = H * dpr;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, W, H);

    const pad = { l: 58, r: 62, t: 18, b: 42 };
    const pw = W - pad.l - pad.r;
    const ph = H - pad.t - pad.b;
    const scan = data.coarseScan || [];
    const m = Number(data.request && data.request.m) || 0.16;

    let eLo = -0.05, eHi = 0.85, cLo = 0, cHi = Math.max(0.8, m + 0.1);
    for (const p of scan) {
      if (Number.isFinite(p.deltaE)) { eLo = Math.min(eLo, p.deltaE - 0.04); eHi = Math.max(eHi, p.deltaE + 0.04); }
      if (Number.isFinite(p.cMin)) { cLo = Math.min(cLo, p.cMin - 0.03); cHi = Math.max(cHi, p.cMin + 0.04); }
    }
    if (data.grids && data.grids['64']) {
      eHi = Math.max(eHi, data.grids['64'].deltaE + 0.04);
      cHi = Math.max(cHi, data.grids['64'].cMin + 0.04);
    }
    cLo = Math.max(0, cLo);
    const x = (q) => pad.l + (q / 4) * pw;
    const yE = (v) => pad.t + ph - ((v - eLo) / (eHi - eLo)) * ph;
    const yC = (v) => pad.t + ph - ((v - cLo) / (cHi - cLo)) * ph;

    ctx.fillStyle = '#0a1322';
    ctx.fillRect(0, 0, W, H);
    ctx.font = '11px "Segoe UI", sans-serif';
    ctx.textBaseline = 'middle';

    // Grid and left energy axis.
    for (let i = 0; i <= 5; i++) {
      const y = pad.t + (ph * i) / 5;
      ctx.strokeStyle = 'rgba(148,163,184,.16)';
      ctx.lineWidth = 1;
      ctx.beginPath(); ctx.moveTo(pad.l, y); ctx.lineTo(W - pad.r, y); ctx.stroke();
      const ev = eHi - ((eHi - eLo) * i) / 5;
      ctx.fillStyle = '#8fb8ef'; ctx.textAlign = 'right';
      ctx.fillText(ev.toFixed(2), pad.l - 8, y);
      const cv = cHi - ((cHi - cLo) * i) / 5;
      ctx.fillStyle = '#e8b36a'; ctx.textAlign = 'left';
      ctx.fillText(cv.toFixed(2), W - pad.r + 8, y);
    }
    // x axis ticks.
    ctx.textAlign = 'center'; ctx.fillStyle = '#93a4bd';
    for (let q = 0; q <= 4; q += 0.5) {
      const xx = x(q);
      ctx.strokeStyle = 'rgba(148,163,184,.12)';
      ctx.beginPath(); ctx.moveTo(xx, pad.t); ctx.lineTo(xx, pad.t + ph); ctx.stroke();
      ctx.fillText(q.toFixed(q % 1 === 0 ? 0 : 1), xx, pad.t + ph + 18);
    }
    ctx.fillStyle = '#c7d5ea';
    ctx.fillText('q', pad.l + pw / 2, H - 10);
    ctx.save();
    ctx.translate(15, pad.t + ph / 2); ctx.rotate(-Math.PI / 2);
    ctx.fillStyle = '#8fb8ef'; ctx.textAlign = 'center'; ctx.fillText('ΔE', 0, 0);
    ctx.restore();
    ctx.save();
    ctx.translate(W - 14, pad.t + ph / 2); ctx.rotate(Math.PI / 2);
    ctx.fillStyle = '#e8b36a'; ctx.textAlign = 'center'; ctx.fillText('c_min', 0, 0);
    ctx.restore();

    // m threshold on concentration scale.
    ctx.strokeStyle = 'rgba(255,107,107,.9)'; ctx.lineWidth = 1.6; ctx.setLineDash([7, 5]);
    ctx.beginPath(); ctx.moveTo(pad.l, yC(m)); ctx.lineTo(W - pad.r, yC(m)); ctx.stroke();
    ctx.setLineDash([]);
    ctx.fillStyle = '#ff8a8a'; ctx.textAlign = 'left';
    ctx.fillText('m=' + m.toFixed(2), pad.l + 8, yC(m) - 9);

    function line(points, yFn, color, width) {
      ctx.strokeStyle = color; ctx.lineWidth = width; ctx.lineJoin = 'round'; ctx.lineCap = 'round';
      ctx.beginPath();
      points.forEach((p, i) => {
        const xx = x(p.q), yy = yFn(p.value);
        if (i === 0) ctx.moveTo(xx, yy); else ctx.lineTo(xx, yy);
      });
      ctx.stroke();
    }
    line(scan.map((p) => ({ q: p.q, value: p.deltaE })), yE, '#4ea1ff', 2.4);
    line(scan.map((p) => ({ q: p.q, value: p.cMin })), yC, '#ffb454', 2.2);

    // Fine-grid trace points for ΔE.
    const trace = data.fineTrace || [];
    ctx.fillStyle = '#9ed0ff';
    for (const p of trace) {
      ctx.beginPath(); ctx.arc(x(p.q), yE(p.r ? p.r.deltaE : p.deltaE), 2.6, 0, Math.PI * 2); ctx.fill();
    }

    if (Number.isFinite(data.qStar)) {
      const qs = data.qStar;
      ctx.strokeStyle = 'rgba(70,209,138,.95)'; ctx.lineWidth = 2; ctx.setLineDash([4, 4]);
      ctx.beginPath(); ctx.moveTo(x(qs), pad.t); ctx.lineTo(x(qs), pad.t + ph); ctx.stroke();
      ctx.setLineDash([]);
      const g64 = data.grids && data.grids['64'];
      const yy = g64 ? yE(g64.deltaE) : pad.t + 12;
      ctx.fillStyle = '#46d18a';
      ctx.beginPath(); ctx.arc(x(qs), yy, 5, 0, Math.PI * 2); ctx.fill();
      ctx.strokeStyle = '#06281a'; ctx.lineWidth = 1.5; ctx.stroke();
      ctx.fillStyle = '#9df0c4'; ctx.textAlign = 'center';
      ctx.fillText('q*=' + qs.toFixed(3), Math.min(W - pad.r - 42, Math.max(pad.l + 42, x(qs))), pad.t + 12);
    }

    // Border.
    ctx.strokeStyle = 'rgba(38,54,80,.9)'; ctx.lineWidth = 1;
    ctx.strokeRect(pad.l, pad.t, pw, ph);
  }

  function colorScale(t) {
    t = Math.max(0, Math.min(1, t));
    const stops = [
      [49, 54, 149], [69, 117, 180], [116, 173, 209], [171, 217, 233],
      [255, 255, 191], [254, 224, 144], [253, 174, 97], [244, 109, 67], [215, 48, 39]
    ];
    const pos = t * (stops.length - 1);
    const i = Math.min(stops.length - 2, Math.floor(pos));
    const f = pos - i;
    const a = stops[i], b = stops[i + 1];
    const r = Math.round(a[0] + (b[0] - a[0]) * f);
    const g = Math.round(a[1] + (b[1] - a[1]) * f);
    const bl = Math.round(a[2] + (b[2] - a[2]) * f);
    return `rgb(${r},${g},${bl})`;
  }

  function drawHeatmap(c64, state) {
    const canvas = els.heatmap;
    const ctx = canvas.getContext('2d');
    const image = ctx.createImageData(N_FINE, N_FINE);
    for (let j = 0; j < N_FINE; ++j) {
      for (let i = 0; i < N_FINE; ++i) {
        const v = c64[j * N_FINE + i];
        const t = Number.isFinite(v) ? Math.max(0, Math.min(1, v)) : 0;
        const rgb = colorScale(t).match(/\d+/g).map(Number);
        const k = (j * N_FINE + i) * 4;
        image.data[k] = rgb[0]; image.data[k + 1] = rgb[1]; image.data[k + 2] = rgb[2]; image.data[k + 3] = 255;
      }
    }
    ctx.putImageData(image, 0, 0);
    if (Number.isInteger(state.cMinI) && Number.isInteger(state.cMinJ)) {
      ctx.strokeStyle = 'rgba(255,255,255,.95)';
      ctx.lineWidth = 1;
      ctx.strokeRect(state.cMinI + 0.5, state.cMinJ + 0.5, 1, 1);
      ctx.strokeStyle = 'rgba(0,0,0,.65)';
      ctx.strokeRect(state.cMinI + 1.5, state.cMinJ + 1.5, 1, 1);
    }
  }

  async function loadState() {
    try {
      const s = await api('/api/state?field=1');
      renderState(s);
      return s;
    } catch (e) {
      showToast('状态加载失败：' + e.message, 'error', 6000);
      return null;
    }
  }

  async function runSolve() {
    const params = readParams();
    els.solveBtn.disabled = true;
    els.sequenceBtn.disabled = true;
    setBadge('running', '正在求解…');
    els.message.textContent = `正在以 32 阶扫描并在 64 阶上细化 q*，请稍候（通常 < 1.5 s）…`;
    const started = performance.now();
    try {
      const data = await api('/api/solve', { method: 'POST', body: JSON.stringify(params) });
      renderResult(data);
      await loadState();
      if (data.accepted) showToast(`已采纳 q*=${fmt(data.qStar, 4)}，ΔE=${fmt(data.grids['64'].deltaE, 4)}。`, 'success');
      else showToast(data.message || '已拒收并保留原态。', 'error', 6000);
      return data;
    } catch (e) {
      setBadge('error', '请求失败');
      els.message.textContent = e.message;
      showToast(e.message, 'error', 7000);
      throw e;
    } finally {
      els.solveBtn.disabled = false;
      els.sequenceBtn.disabled = false;
      console.debug('solve wall ms', performance.now() - started);
    }
  }

  els.form.addEventListener('submit', (e) => {
    e.preventDefault();
    runSolve().catch(() => {});
  });

  els.resetBtn.addEventListener('click', async () => {
    if (!window.confirm('确定复位吗？将把 c=s=1、E=0 并清空审计记录。')) return;
    els.resetBtn.disabled = true;
    try {
      await api('/api/reset', { method: 'POST' });
      setForm(0.16, 0.8, 1.5);
      await loadState();
      setBadge('idle', '已复位');
      els.message.textContent = '已复位到初始状态：毡内 c=1、罐 s=1、累计 E=0。';
      els.qStar.textContent = '—'; els.fineE.textContent = '—'; els.fineS.textContent = '—';
      els.fineCMin.textContent = '—'; els.cumE.textContent = '0.000000'; els.elapsed.textContent = '—';
      renderGridRow('g32', null); renderGridRow('g64', null);
      els.scanTableBody.innerHTML = '';
      const ctx = els.scanChart.getContext('2d');
      ctx.clearRect(0, 0, els.scanChart.width, els.scanChart.height);
      showToast('已复位。', 'success');
    } catch (e) { showToast(e.message, 'error'); }
    finally { els.resetBtn.disabled = false; }
  });

  els.refillBtn.addEventListener('click', async () => {
    els.refillBtn.disabled = true;
    try {
      await api('/api/refill', { method: 'POST' });
      await loadState();
      showToast('补罐完成：s=1；毡内 c 场与累计 E 已保留。', 'success');
    } catch (e) { showToast(e.message, 'error'); }
    finally { els.refillBtn.disabled = false; }
  });

  els.sequenceBtn.addEventListener('click', async () => {
    if (!window.confirm('将复位当前状态并自动执行题目验收序列：(0.16;0.8,1.5) → (0.6,1) 拒收 → 补罐 → (0.8,1)。继续？')) return;
    els.sequenceBtn.disabled = true;
    try {
      await api('/api/reset', { method: 'POST' });
      setForm(0.16, 0.8, 1.5);
      await loadState();
      const r1 = await runSolve();

      setForm(0.16, 0.6, 1.0);
      const r2 = await runSolve();

      await api('/api/refill', { method: 'POST' });
      await loadState();
      setForm(0.16, 0.8, 1.0);
      const r3 = await runSolve();

      const pass = r1.accepted &&
        Math.abs(r1.qStar - 0.78) <= 0.03 &&
        r2.accepted === false &&
        r3.accepted &&
        Math.abs(r3.qStar - 1.05) <= 0.03 &&
        Math.abs(r3.grids['64'].deltaE - 0.296) <= 0.01 &&
        Math.abs(r3.grids['64'].s - 0.783) <= 0.01;
      showToast(pass ? '题目验收序列通过：锚点与拒收/补罐状态规则一致。' : '序列已执行，但部分锚点超出界面容差，请查看记录表。',
        pass ? 'success' : 'error', 10000);
    } catch (e) {
      showToast('验收序列中断：' + e.message, 'error', 8000);
    } finally {
      els.sequenceBtn.disabled = false;
    }
  });

  window.addEventListener('resize', () => {
    clearTimeout(resizeTimer);
    resizeTimer = setTimeout(() => { if (lastResult) drawScanChart(lastResult); }, 180);
  });

  function tickClock() {
    els.serverTime.textContent = new Date().toLocaleString('zh-CN', { hour12: false });
  }
  setInterval(tickClock, 1000); tickClock();

  loadState();
})();
