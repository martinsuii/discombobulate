/* discombobulate — browser front end.
   File mode is a port of corrupt.cpp (probe, text shuffle, binary chunk shuffle).
   Drug mode is a port of fun.cpp's effects. Everything happens locally. */

(function () {
  'use strict';

  const $ = (sel, root = document) => root.querySelector(sel);

  /* ----------------------------------------------------------- formatting */

  function fmtBytes(n) {
    if (n < 1024) return n + ' B';
    const units = ['KiB', 'MiB', 'GiB', 'TiB'];
    let v = n, i = -1;
    while (v >= 1024 && i < units.length - 1) { v /= 1024; i++; }
    return (v >= 100 ? v.toFixed(0) : v.toFixed(1)) + ' ' + units[i];
  }

  function hex2(b) { return b.toString(16).toUpperCase().padStart(2, '0'); }

  function el(tag, cls, text) {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text != null) node.textContent = text;
    return node;
  }

  /* ------------------------------------------------------------ byte tools */

  function isWs(c) { return c === 32 || c === 9 || c === 10 || c === 13 || c === 11 || c === 12; }

  function utf8Unit(d, i) {
    const c = d[i];
    if (c < 0x80) return 1;
    let n = 1;
    if ((c & 0xE0) === 0xC0) n = 2;
    else if ((c & 0xF0) === 0xE0) n = 3;
    else if ((c & 0xF8) === 0xF0) n = 4;
    if (i + n > d.length) return 1;
    for (let k = 1; k < n; k++) if ((d[i + k] & 0xC0) !== 0x80) return 1;
    return n;
  }

  function matches(d, s, off = 0) {
    if (off + s.length > d.length) return false;
    for (let i = 0; i < s.length; i++) if (d[off + i] !== s.charCodeAt(i)) return false;
    return true;
  }

  function looksText(d) {
    if (!d.length) return true;
    let good = 0, total = 0;
    for (let i = 0; i < d.length;) {
      const c = d[i];
      if (c === 0) return false;
      const n = utf8Unit(d, i);
      if (n === 1 && (c < 0x20 ? isWs(c) : true)) good++;
      else if (n > 1) good++;
      total++;
      i += n;
    }
    return total > 0 && good / total > 0.96;
  }

  /* Probe mirroring corrupt.cpp::probe. Returns { kind, header, text }. */
  function probe(d) {
    const sz = d.length;
    let kind = 'unknown', header = 16, text = false;

    if (matches(d, '\x89PNG\r\n\x1a\n')) {
      kind = 'PNG'; header = 33;
    } else if (matches(d, '\xFF\xD8\xFF')) {
      kind = 'JPEG';
      let i = 2;
      header = Math.min(sz, 4);
      while (i + 4 <= sz) {
        if (d[i] !== 0xFF) { i++; continue; }
        const m = d[i + 1];
        if (m === 0xFF) { i++; continue; }
        if (m === 0xD8 || m === 0x01 || (m >= 0xD0 && m <= 0xD7)) { i += 2; continue; }
        const len = (d[i + 2] << 8) | d[i + 3];
        if (m === 0xDA) { header = Math.min(sz, i + 2 + len); break; }
        if (len < 2) break;
        i += 2 + len;
      }
    } else if (matches(d, 'GIF87a') || matches(d, 'GIF89a')) {
      kind = 'GIF'; header = 13;
    } else if (matches(d, '%PDF-')) {
      kind = 'PDF';
      let e = 5;
      while (e < sz && d[e] !== 10 && e < 64) e++;
      if (e < sz) e++;
      header = e;
    } else if (matches(d, 'PK\x03\x04')) {
      kind = 'ZIP'; header = 4;
      if (sz >= 30) {
        const nlen = d[26] | (d[27] << 8);
        const elen = d[28] | (d[29] << 8);
        header = Math.min(sz, 30 + nlen + elen);
      }
    } else if (matches(d, '\x7fELF')) {
      kind = 'ELF'; header = 64;
    } else if (matches(d, '\x1f\x8b')) {
      kind = 'gzip'; header = 10;
    } else if (matches(d, 'BM') && sz >= 54) {
      kind = 'BMP'; header = 54;
    } else if (matches(d, 'RIFF') && sz >= 12 && matches(d, 'WEBP', 8)) {
      kind = 'WebP'; header = 12;
    } else if (matches(d, '\x00\x00\x01\x00')) {
      kind = 'ICO'; header = 6;
    } else if (matches(d, 'ID3')) {
      kind = 'MP3'; header = 10;
    } else if (matches(d, 'OggS')) {
      kind = 'Ogg'; header = 27;
    } else if (matches(d, 'fLaC')) {
      kind = 'FLAC'; header = 4;
    } else if (matches(d, '\xCA\xFE\xBA\xBE') || matches(d, '\xBE\xBA\xFE\xCA') ||
               matches(d, '\xCF\xFA\xED\xFE') || matches(d, '\xFE\xED\xFA\xCF')) {
      kind = 'Mach-O'; header = 8;
    }

    if (kind === 'unknown' && looksText(d)) {
      kind = 'text'; text = true;
      let e = 0;
      while (e < sz && d[e] !== 10) e++;
      if (e < sz) e++;
      if (e === 0) e = Math.min(sz, 64);
      header = e;
    } else if (kind !== 'unknown') {
      text = false;
    } else {
      text = looksText(d);
      header = 16;
    }

    if (header > sz) header = sz;
    return { kind, header, text };
  }

  /* ------------------------------------------------------------------- rng */

  function makeRng(seed) {
    let s = (seed >>> 0) || 1;
    return function () {
      s = (s + 0x6D2B79F5) >>> 0;
      let t = s;
      t = Math.imul(t ^ (t >>> 15), t | 1);
      t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
      return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
  }
  const ri = (rng, lo, hi) => lo + Math.floor(rng() * (hi - lo + 1));
  const rf = (rng, lo, hi) => lo + rng() * (hi - lo);

  function shuffle(arr, rng) {
    for (let i = arr.length - 1; i > 0; i--) {
      const j = Math.floor(rng() * (i + 1));
      const t = arr[i]; arr[i] = arr[j]; arr[j] = t;
    }
  }

  function concatBytes(a, b) {
    const out = new Uint8Array(a.length + b.length);
    out.set(a, 0);
    out.set(b, a.length);
    return out;
  }

  /* --------------------------------------------------------- file scrambling */

  function scrambleBinary(body, rng) {
    const n = body.length;
    if (!n) return { data: body, chunks: 0, reversed: 0, touched: 0 };

    const maxchunk = Math.max(8, Math.min(65536, Math.floor(n / 24)));
    const minchunk = Math.max(4, Math.floor(maxchunk / 6));

    const chunks = [];
    for (let pos = 0; pos < n;) {
      let len = ri(rng, minchunk, maxchunk);
      if (pos + len > n) len = n - pos;
      chunks.push({ off: pos, len, rev: false });
      pos += len;
    }

    let reversed = 0;
    for (let k = 1; k < chunks.length; k++) {
      if (rng() < 0.5) { chunks[k].rev = true; reversed++; }
    }
    shuffle(chunks, rng);

    const out = new Uint8Array(n);
    let o = 0;
    for (const c of chunks) {
      if (c.rev) {
        for (let k = c.len - 1; k >= 0; k--) out[o++] = body[c.off + k];
      } else {
        out.set(body.subarray(c.off, c.off + c.len), o);
        o += c.len;
      }
    }

    let touched = 0;
    for (let i = 0; i < n; i++) {
      const r = Math.floor(rng() * 100);
      if (r < 32) { out[i] ^= Math.floor(rng() * 256); touched++; }
      else if (r < 40) { out[i] = Math.floor(rng() * 256); touched++; }
      else if (r < 58 && i + 1 < n) {
        const t = out[i]; out[i] = out[i + 1]; out[i + 1] = t;
        touched++;
      }
    }
    return { data: out, chunks: chunks.length, reversed, touched };
  }

  function scrambleText(body, rng) {
    const n = body.length;
    const gaps = [];
    const words = [];
    let gap = new Uint8Array(0);
    gaps.push(gap);

    let i = 0;
    while (i < n) {
      const ws = isWs(body[i]);
      let j = i;
      while (j < n) {
        if (ws) { if (!isWs(body[j])) break; j++; }
        else { if (isWs(body[j])) break; j += utf8Unit(body, j); }
      }
      const tok = body.slice(i, j);
      if (ws) gaps[gaps.length - 1] = concatBytes(gaps[gaps.length - 1], tok);
      else { words.push(tok); gaps.push(new Uint8Array(0)); }
      i = j;
    }

    if (!words.length) return { data: body, words: 0, swaps: 0 };

    shuffle(words, rng);

    let swaps = 0;
    for (let w = 0; w < words.length; w++) {
      const word = words[w];
      const units = [];
      for (let k = 0; k < word.length;) {
        const u = utf8Unit(word, k);
        units.push({ off: k, len: u });
        k += u;
      }
      if (units.length >= 2) {
        const count = 1 + ri(rng, 0, 2);
        for (let t = 0; t < count; t++) {
          const a = Math.floor(rng() * units.length);
          const b = Math.floor(rng() * units.length);
          if (a !== b) {
            const tmp = units[a]; units[a] = units[b]; units[b] = tmp;
            swaps++;
          }
        }
      }
      const out = new Uint8Array(word.length);
      let o = 0;
      for (const u of units) {
        if (u.len === 1 && rng() < 0.35) {
          const c = word[u.off];
          const isUpper = c >= 65 && c <= 90;
          const isLower = c >= 97 && c <= 122;
          if (isUpper || isLower) {
            out[o++] = rng() < 0.5 ? (c | 0x20) : (c & ~0x20);
            swaps++;
            continue;
          }
        }
        out.set(word.subarray(u.off, u.off + u.len), o);
        o += u.len;
      }
      words[w] = out;
    }

    const parts = [];
    for (let k = 0; k < words.length; k++) {
      parts.push(gaps[k], words[k]);
    }
    parts.push(gaps[words.length]);

    const data = new Uint8Array(n);
    let o = 0;
    for (const p of parts) { data.set(p, o); o += p.length; }
    return { data, words: words.length, swaps };
  }

  function corruptData(bytes, opts, seed) {
    const rng = makeRng(seed);
    const pr = probe(bytes);
    let header = opts.noHeader ? 0 : pr.header;
    header = Math.min(header, bytes.length);
    const mode = opts.mode === 'auto' ? (pr.text ? 'text' : 'binary') : opts.mode;

    const body = bytes.slice(header);
    const out = bytes.slice();
    const stats = {
      size: bytes.length, header, kind: pr.kind, mode,
      chunks: 0, reversed: 0, touched: 0, words: 0
    };

    if (mode === 'text') {
      const r = scrambleText(body, rng);
      out.set(r.data, header);
      stats.words = r.words;
      stats.touched = r.swaps;
    } else {
      const r = scrambleBinary(body, rng);
      out.set(r.data, header);
      stats.chunks = r.chunks;
      stats.reversed = r.reversed;
      stats.touched = r.touched;
    }
    return { bytes: out, stats, probe: pr, seed };
  }

  function corruptedName(name) {
    const i = name.lastIndexOf('.');
    return i > 0 ? name.slice(0, i) + '.discombobulated' + name.slice(i) : name + '.discombobulated';
  }

  /* ============================================================== file mode */

  const els = {
    fileInput: $('#fileInput'),
    dropzone: $('#dropzone'),
    sampleBtn: $('#sampleBtn'),
    panelName: $('#panelName'),
    panelKind: $('#panelKind'),
    rHeaderLabel: $('#rHeaderLabel'),
    rBodyLabel: $('#rBodyLabel'),
    rModeLabel: $('#rModeLabel'),
    rHeader: $('#rHeader'),
    rBody: $('#rBody'),
    rMode: $('#rMode'),
    byteGrid: $('#byteGrid'),
    gridCaption: $('#gridCaption'),
    fileFun: $('#fileFun'),
    fileBeforeCanvas: $('#fileBeforeCanvas'),
    fileAfterCanvas: $('#fileAfterCanvas'),
    fileFunCaption: $('#fileFunCaption'),
    optKeepHeader: $('#optKeepHeader'),
    optMode: $('#optMode'),
    actionArea: $('#actionArea'),
    promptArea: $('#promptArea')
  };

  const DEMO = (() => {
    const d = new Uint8Array(256);
    const head = [
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
      0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x30,
      0x08, 0x06, 0x00, 0x00, 0x00, 0x57, 0x02, 0xF9, 0x87
    ];
    d.set(head, 0);
    const r = makeRng(0xC0FFEE);
    for (let i = head.length; i < d.length; i++) d[i] = Math.floor(r() * 256);
    return d;
  })();

  const state = {
    file: null,
    bytes: null,
    probe: null,
    step: 'idle', // idle | report | confirm1 | confirm2 | done
    result: null,
    spared: false,
    promptError: ''
  };

  const fileFun = {
    orig: null, w: 0, h: 0, type: 'image/png', base: '',
    result: null, url: null, failed: false, busy: false, token: 0
  };

  function readOptions() {
    return {
      keepHeader: els.optKeepHeader.checked,
      mode: els.optMode.value
    };
  }

  function renderGrid(bytes, headerLen) {
    const frag = document.createDocumentFragment();
    const n = Math.min(bytes.length, 192);
    for (let i = 0; i < n; i++) {
      const cell = el('span', 'cell' + (i < headerLen ? ' h' : ''), hex2(bytes[i]));
      frag.appendChild(cell);
    }
    els.byteGrid.replaceChildren(frag);
  }

  function kindLabel(kind) { return kind === 'unknown' ? 'opaque' : kind; }
  function funFormatName(mime) {
    return mime === 'image/jpeg' ? 'JPEG' : mime === 'image/webp' ? 'WebP' : 'PNG';
  }

  function showCanvas(canvas, visible) {
    canvas.hidden = !visible;
    canvas.parentElement.classList.toggle('has-image', visible);
  }

  function paintPostcard(canvas) {
    canvas.width = 720; canvas.height = 480;
    const x = canvas.getContext('2d');
    const sky = x.createLinearGradient(0, 0, 0, 480);
    sky.addColorStop(0, '#1c3a5e');
    sky.addColorStop(0.65, '#d98a5b');
    sky.addColorStop(1, '#f2c14e');
    x.fillStyle = sky;
    x.fillRect(0, 0, 720, 480);
    x.fillStyle = '#ffe9a8';
    x.beginPath(); x.arc(520, 150, 78, 0, Math.PI * 2); x.fill();
    x.fillStyle = '#2b4636';
    x.beginPath();
    x.moveTo(0, 380); x.quadraticCurveTo(180, 280, 360, 360);
    x.quadraticCurveTo(540, 430, 720, 330);
    x.lineTo(720, 480); x.lineTo(0, 480); x.fill();
    x.fillStyle = '#1e3328';
    x.beginPath();
    x.moveTo(0, 430); x.quadraticCurveTo(240, 360, 480, 420);
    x.quadraticCurveTo(600, 450, 720, 400);
    x.lineTo(720, 480); x.lineTo(0, 480); x.fill();
    x.fillStyle = '#e8dcc4';
    x.fillRect(150, 330, 110, 80);
    x.fillStyle = '#a6432f';
    x.beginPath(); x.moveTo(135, 330); x.lineTo(205, 280); x.lineTo(275, 330); x.fill();
    x.fillStyle = '#3a3026';
    x.fillRect(195, 360, 28, 50);
  }

  function renderDemo() {
    els.panelName.textContent = 'example.png';
    els.panelKind.textContent = 'PNG \u00b7 256 B';
    els.rHeader.textContent = '33 B';
    els.rBody.textContent = '223 B';
    els.rMode.textContent = 'binary';
    renderGrid(DEMO, 33);
    els.gridCaption.textContent = 'example \u00b7 first 33 bytes locked, the rest shuffled';
  }

  function renderFileFun() {
    if (fileFun.orig) {
      if (els.fileBeforeCanvas.width !== fileFun.w || els.fileBeforeCanvas.height !== fileFun.h) {
        els.fileBeforeCanvas.width = fileFun.w;
        els.fileBeforeCanvas.height = fileFun.h;
      }
      els.fileBeforeCanvas.getContext('2d').putImageData(fileFun.orig, 0, 0);
      showCanvas(els.fileBeforeCanvas, true);
    } else {
      showCanvas(els.fileBeforeCanvas, false);
    }

    if (fileFun.result) {
      showCanvas(els.fileAfterCanvas, true);
      const chain = fileFun.result.chain.map((n) => FX_NAMES[n] || n).join(' \u2192 ');
      els.fileFunCaption.textContent = 'after \u00b7 ' + chain;
    } else {
      showCanvas(els.fileAfterCanvas, false);
      if (fileFun.failed) els.fileFunCaption.textContent = 'this file could not be decoded as an image';
      else if (fileFun.orig) els.fileFunCaption.textContent = 'before \u00b7 press Drug it';
      else els.fileFunCaption.textContent = 'reading the image\u2026';
    }
  }

  function refreshPreview() {
    const opts = readOptions();
    const funMode = opts.mode === 'fun';
    els.optKeepHeader.disabled = funMode;

    if (!state.bytes) {
      els.fileFun.hidden = true;
      els.byteGrid.hidden = false;
      els.gridCaption.hidden = false;
      els.rHeaderLabel.textContent = 'Header kept';
      els.rBodyLabel.textContent = 'Body';
      els.rModeLabel.textContent = 'Mode';
      els.rHeader.classList.add('accent');
      renderDemo();
      if (!opts.keepHeader) {
        els.rHeader.textContent = '0 B';
        els.rHeader.classList.remove('accent');
        renderGrid(DEMO, 0);
        els.gridCaption.textContent = 'example \u00b7 whole file scrambled';
      }
      return;
    }

    const pr = state.probe;
    const size = state.bytes.length;

    els.panelName.textContent = state.file.name;
    els.panelKind.textContent = kindLabel(pr.kind) + ' \u00b7 ' + fmtBytes(size);

    if (funMode) {
      els.rHeaderLabel.textContent = 'Image';
      els.rBodyLabel.textContent = 'Size';
      els.rModeLabel.textContent = 'Mode';
      els.rHeader.textContent = funFormatName(fileFun.type);
      els.rBody.textContent = fileFun.w ? (fileFun.w + ' \u00d7 ' + fileFun.h) : '\u2026';
      els.rMode.textContent = 'fun';
      els.rHeader.classList.add('accent');
      els.fileFun.hidden = false;
      els.byteGrid.hidden = true;
      els.gridCaption.hidden = true;
      renderFileFun();
      return;
    }

    els.fileFun.hidden = true;
    els.byteGrid.hidden = false;
    els.gridCaption.hidden = false;
    els.rHeaderLabel.textContent = 'Header kept';
    els.rBodyLabel.textContent = 'Body';
    els.rModeLabel.textContent = 'Mode';

    const header = opts.keepHeader ? Math.min(pr.header, size) : 0;
    const mode = opts.mode === 'auto' ? (pr.text ? 'text' : 'binary') : opts.mode;

    els.rHeader.textContent = header + ' B';
    els.rBody.textContent = fmtBytes(size - header);
    els.rMode.textContent = mode;
    els.rHeader.classList.toggle('accent', header > 0);

    if (state.step === 'done' && state.result) {
      const st = state.result.stats;
      renderGrid(state.result.bytes, st.header);
      els.rHeader.textContent = st.header + ' B';
      els.rBody.textContent = fmtBytes(st.size - st.header);
      els.rMode.textContent = st.mode;
      els.rHeader.classList.toggle('accent', st.header > 0);
      const changed = st.mode === 'text'
        ? st.words + ' words shuffled, ' + st.touched + ' letter swaps'
        : st.chunks + ' chunks shuffled, ' + st.reversed + ' reversed, ' + st.touched + ' bytes mangled';
      els.gridCaption.textContent = 'after \u00b7 ' + changed;
    } else {
      renderGrid(state.bytes, header);
      const shown = Math.min(size, 192);
      els.gridCaption.textContent = 'bytes 0\u2013' + (shown - 1) + ' of ' + fmtBytes(size) +
        ' \u00b7 ' + header + ' B header locked';
    }
  }

  function renderAction() {
    const opts = readOptions();
    els.actionArea.replaceChildren();
    els.promptArea.replaceChildren();

    if (state.step === 'idle' || !state.bytes) {
      const btn = el('button', 'btn btn-primary', 'Discombobulate');
      btn.type = 'button';
      btn.disabled = true;
      els.actionArea.append(btn, el('span', 'action-hint', 'Choose a file to begin'));
      els.promptArea.hidden = true;
      return;
    }

    if (opts.mode === 'fun') {
      els.promptArea.hidden = true;
      if (fileFun.failed) {
        const btn = el('button', 'btn btn-primary', 'Drug it');
        btn.type = 'button';
        btn.disabled = true;
        els.actionArea.append(btn, el('span', 'action-hint', 'Not a decodable image'));
        return;
      }
      if (!fileFun.orig) {
        const btn = el('button', 'btn btn-primary', 'Drug it');
        btn.type = 'button';
        btn.disabled = true;
        els.actionArea.append(btn, el('span', 'action-hint', 'Reading image\u2026'));
        return;
      }
      if (fileFun.result) {
        const dl = el('a', 'btn btn-primary', 'Download drugged image');
        dl.href = fileFun.result.url;
        dl.download = fileFun.base + '.fun.' + fileFun.result.ext;
        const again = el('button', 'btn btn-secondary', 'Again');
        again.type = 'button';
        again.disabled = fileFun.busy;
        again.addEventListener('click', runFileFun);
        els.actionArea.append(dl, again);
      } else {
        const btn = el('button', 'btn btn-primary', fileFun.busy ? 'Working\u2026' : 'Drug it');
        btn.type = 'button';
        btn.disabled = fileFun.busy;
        btn.addEventListener('click', runFileFun);
        els.actionArea.append(btn);
      }
      return;
    }

    if (state.step === 'report') {
      els.promptArea.hidden = true;
      const btn = el('button', 'btn btn-primary', 'Discombobulate');
      btn.type = 'button';
      btn.addEventListener('click', () => { state.step = 'confirm1'; state.spared = false; renderAll(); });
      els.actionArea.append(btn);
      if (state.spared) {
        els.promptArea.hidden = false;
        els.promptArea.append(el('p', 'prompt-line', 'Fine, spared. The file is untouched.'));
      }
      return;
    }

    if (state.step === 'confirm1') {
      els.promptArea.hidden = false;
      els.promptArea.append(el('p', 'prompt-line',
        'About to discombobulate "' + state.file.name + '" with the above.'));
      const row = el('div', 'prompt-row');
      const yes = el('button', 'btn btn-primary', 'y \u2014 do it');
      yes.type = 'button';
      yes.addEventListener('click', () => { state.step = 'confirm2'; state.promptError = ''; renderAll(); });
      const no = el('button', 'btn btn-secondary', 'N \u2014 spare it');
      no.type = 'button';
      no.addEventListener('click', () => { state.step = 'report'; state.spared = true; renderAll(); });
      row.append(yes, no);
      els.promptArea.append(row);
      return;
    }

    if (state.step === 'confirm2') {
      els.promptArea.hidden = false;
      els.promptArea.append(el('p', 'prompt-line',
        'The result is a new download; your original stays put. Type yes to proceed:'));
      const word = 'yes';

      const row = el('div', 'prompt-row');
      const input = el('input', 'prompt-input mono');
      input.type = 'text';
      input.autocomplete = 'off';
      input.spellcheck = false;
      input.placeholder = word;
      input.setAttribute('aria-label', 'Type ' + word + ' to proceed');
      const confirm = el('button', 'btn btn-primary', 'Confirm');
      confirm.type = 'button';
      const cancel = el('button', 'btn btn-secondary', 'Cancel');
      cancel.type = 'button';
      cancel.addEventListener('click', () => { state.step = 'report'; renderAll(); });

      const err = el('p', 'prompt-error');
      err.hidden = !state.promptError;
      err.textContent = state.promptError;

      const submit = () => {
        const value = input.value.trim().toLowerCase();
        if (value === word) {
          runFileCorruption();
        } else {
          state.promptError = 'Nope. Type ' + word + ' exactly.';
          err.hidden = false;
          err.textContent = state.promptError;
          input.focus();
        }
      };
      confirm.addEventListener('click', submit);
      input.addEventListener('keydown', (e) => { if (e.key === 'Enter') submit(); });

      row.append(input, confirm, cancel);
      els.promptArea.append(row, err);
      input.focus();
      return;
    }

    if (state.step === 'done' && state.result) {
      els.promptArea.hidden = false;
      const st = state.result.stats;
      const lines = el('div', 'result-lines mono');
      const head = st.mode === 'text'
        ? st.words + ' words shuffled \u00b7 ' + st.touched + ' letter swaps'
        : st.chunks + ' chunks shuffled \u00b7 ' + st.reversed + ' reversed \u00b7 ' + st.touched + ' bytes mangled';
      const seedHex = (state.result.seed >>> 0).toString(16).padStart(8, '0');
      lines.append(
        el('span', null, 'done \u00b7 ' + kindLabel(st.kind) + ' \u00b7 ' + st.header + ' B header kept'),
        el('span', null, head + ' \u00b7 seed ' + seedHex)
      );
      els.promptArea.append(lines);

      const download = el('a', 'btn btn-primary', 'Download ruined file');
      download.href = state.result.url;
      download.download = corruptedName(state.file.name);
      const again = el('button', 'btn btn-secondary', 'Start over');
      again.type = 'button';
      again.addEventListener('click', resetFileMode);
      els.actionArea.append(download, again);
    }
  }

  function renderAll() {
    refreshPreview();
    renderAction();
  }

  function runFileCorruption() {
    const seed = (crypto.getRandomValues(new Uint32Array(1))[0]) || 1;
    const opts = readOptions();
    const res = corruptData(state.bytes, {
      noHeader: !opts.keepHeader,
      mode: opts.mode === 'fun' ? 'auto' : opts.mode
    }, seed);
    if (state.result && state.result.url) URL.revokeObjectURL(state.result.url);
    const blob = new Blob([res.bytes], { type: 'application/octet-stream' });
    state.result = { ...res, blob, url: URL.createObjectURL(blob) };
    state.step = 'done';
    state.promptError = '';
    renderAll();
  }

  function runFileFun() {
    if (!fileFun.orig || fileFun.busy) return;
    fileFun.busy = true;
    renderAction();
    requestAnimationFrame(() => setTimeout(() => {
      try {
        const seed = (crypto.getRandomValues(new Uint32Array(1))[0]) || 1;
        const { img, chain } = drugPixels(fileFun.orig, fileFun.w, fileFun.h, seed);
        els.fileAfterCanvas.width = fileFun.w;
        els.fileAfterCanvas.height = fileFun.h;
        els.fileAfterCanvas.getContext('2d').putImageData(img, 0, 0);
        showCanvas(els.fileAfterCanvas, true);

        const mime = fileFun.type;
        const quality = mime === 'image/jpeg' ? 0.91 : 0.88;
        const ext = mime === 'image/jpeg' ? 'jpg' : mime === 'image/webp' ? 'webp' : 'png';
        els.fileAfterCanvas.toBlob((blob) => {
          if (!blob) { fileFun.busy = false; renderAll(); return; }
          if (fileFun.url) URL.revokeObjectURL(fileFun.url);
          fileFun.url = URL.createObjectURL(blob);
          fileFun.result = { blob, url: fileFun.url, chain, seed, ext };
          fileFun.busy = false;
          renderAll();
        }, mime, quality);
      } catch (e) {
        fileFun.busy = false;
        fileFun.failed = true;
        renderAll();
      }
    }, 20));
  }

  function resetFileFun() {
    fileFun.token++;
    if (fileFun.url) URL.revokeObjectURL(fileFun.url);
    fileFun.orig = null;
    fileFun.w = 0; fileFun.h = 0;
    fileFun.type = 'image/png';
    fileFun.base = '';
    fileFun.result = null;
    fileFun.url = null;
    fileFun.failed = false;
    fileFun.busy = false;
  }

  function resetFileMode() {
    if (state.result && state.result.url) URL.revokeObjectURL(state.result.url);
    resetFileFun();
    state.file = null;
    state.bytes = null;
    state.probe = null;
    state.result = null;
    state.step = 'idle';
    state.spared = false;
    state.promptError = '';
    els.fileInput.value = '';
    syncModeOptions();
    renderAll();
  }

  function isImageState() {
    if (!state.file || !state.probe) return false;
    if (state.file.type && state.file.type.startsWith('image/')) return true;
    return ['PNG', 'JPEG', 'WebP', 'BMP', 'GIF'].includes(state.probe.kind);
  }

  function syncModeOptions() {
    const sel = els.optMode;
    const existing = sel.querySelector('option[value="fun"]');
    const shouldHave = isImageState();
    if (shouldHave && !existing) {
      const opt = el('option', null, 'Drug pixels');
      opt.value = 'fun';
      sel.append(opt);
    } else if (!shouldHave && existing) {
      if (sel.value === 'fun') sel.value = 'auto';
      existing.remove();
    }
  }

  async function ensureFileFunDecoded() {
    if (fileFun.orig || !state.file) return;
    const token = ++fileFun.token;
    fileFun.failed = false;
    renderAll();
    let dec = null;
    try { dec = await decodeImageFile(state.file); } catch (e) { dec = null; }
    if (token !== fileFun.token) return;
    if (!dec) {
      fileFun.failed = true;
      renderAll();
      return;
    }
    fileFun.orig = dec.data;
    fileFun.w = dec.w; fileFun.h = dec.h;
    fileFun.type = ['image/png', 'image/jpeg', 'image/webp'].includes(state.file.type) ? state.file.type : 'image/png';
    fileFun.base = state.file.name.replace(/\.[^.]+$/, '') || 'image';
    renderAll();
  }

  async function loadFile(file) {
    if (!file) return;
    let buf;
    try { buf = await file.arrayBuffer(); } catch (e) { return; }
    if (state.result && state.result.url) URL.revokeObjectURL(state.result.url);
    resetFileFun();
    state.file = file;
    state.bytes = new Uint8Array(buf);
    state.probe = probe(state.bytes);
    state.result = null;
    state.step = 'report';
    state.spared = false;
    state.promptError = '';
    syncModeOptions();
    renderAll();
    if (els.optMode.value === 'fun') ensureFileFunDecoded();
  }

  function wireDropzone(zone, input, onFile) {
    zone.addEventListener('click', () => input.click());
    zone.addEventListener('keydown', (e) => {
      if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); input.click(); }
    });
    input.addEventListener('change', () => {
      const f = input.files && input.files[0];
      if (f) onFile(f);
      input.value = '';
    });
    ['dragenter', 'dragover'].forEach((ev) => zone.addEventListener(ev, (e) => {
      e.preventDefault();
      zone.classList.add('is-over');
    }));
    ['dragleave', 'dragend'].forEach((ev) => zone.addEventListener(ev, () => zone.classList.remove('is-over')));
    zone.addEventListener('drop', (e) => {
      e.preventDefault();
      zone.classList.remove('is-over');
      const f = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];
      if (f) onFile(f);
    });
  }

  wireDropzone(els.dropzone, els.fileInput, loadFile);

  [els.optKeepHeader, els.optMode].forEach((c) => c.addEventListener('change', () => {
    const mode = readOptions().mode;
    if (mode === 'fun') {
      state.step = 'report';
      state.promptError = '';
      if (state.result && state.result.url) { URL.revokeObjectURL(state.result.url); state.result = null; }
      renderAll();
      ensureFileFunDecoded();
      return;
    }
    if (state.step === 'done' && state.result) {
      if (state.result.url) URL.revokeObjectURL(state.result.url);
      state.result = null;
      state.step = 'report';
    }
    if (state.step === 'confirm1' || state.step === 'confirm2') state.step = 'report';
    state.promptError = '';
    renderAll();
  }));

  els.sampleBtn.addEventListener('click', async () => {
    await loadFile(await makeSampleFile());
  });

  async function makeSampleFile() {
    const canvas = document.createElement('canvas');
    paintPostcard(canvas);
    const blob = await new Promise((res) => canvas.toBlob(res, 'image/png'));
    return new File([blob], 'sample-postcard.png', { type: 'image/png' });
  }

  /* ================================================================ fun mode */

  const fx = {
    panel: $('#funPanel'),
    input: $('#imgInput'),
    drop: $('#imgDrop'),
    sample: $('#imgSample'),
    run: $('#funBtn'),
    download: $('#funDownload'),
    name: $('#funName'),
    meta: $('#funMeta'),
    before: $('#beforeCanvas'),
    after: $('#afterCanvas'),
    list: $('#fxList')
  };

  const fun = {
    orig: null, w: 0, h: 0, type: 'image/png', base: 'image', busy: false, url: null
  };

  const FX_NAMES = {
    swirl: 'swirl', ripple: 'ripple', fisheye: 'fisheye', kaleidoscope: 'kaleidoscope',
    doubleVision: 'double-vision', hue: 'hue-shift', plasma: 'plasma',
    gradientMap: 'gradient-map', channelSplit: 'channel-split', noise: 'noise',
    posterize: 'posterize', solarize: 'solarize', saturation: 'saturation'
  };
  const WARPS = ['swirl', 'ripple', 'fisheye', 'kaleidoscope', 'doubleVision'];
  const COLORS = ['hue', 'plasma', 'gradientMap', 'channelSplit', 'noise', 'posterize', 'solarize'];

  /* --- colour helpers --- */

  function rgb2hsv(r, g, b) {
    const mx = Math.max(r, g, b), mn = Math.min(r, g, b);
    const v = mx / 255;
    const d = mx - mn;
    const s = mx <= 0 ? 0 : d / mx;
    let h = 0;
    if (d > 0) {
      if (mx === r) h = ((g - b) / d) % 6;
      else if (mx === g) h = (b - r) / d + 2;
      else h = (r - g) / d + 4;
      h *= 60;
      if (h < 0) h += 360;
    }
    return [h, s, v];
  }

  function hsv2rgb(h, s, v) {
    h = ((h % 360) + 360) % 360;
    const c = v * s;
    const x = c * (1 - Math.abs(((h / 60) % 2) - 1));
    const m = v - c;
    let r = 0, g = 0, b = 0;
    if (h < 60) { r = c; g = x; }
    else if (h < 120) { r = x; g = c; }
    else if (h < 180) { g = c; b = x; }
    else if (h < 240) { g = x; b = c; }
    else if (h < 300) { r = x; b = c; }
    else { r = c; b = x; }
    return [(r + m) * 255, (g + m) * 255, (b + m) * 255];
  }

  function mapColor(img, fn) {
    const d = img.data;
    for (let i = 0; i < d.length; i += 4) {
      const out = fn(d[i], d[i + 1], d[i + 2], d[i + 3]);
      d[i] = out[0]; d[i + 1] = out[1]; d[i + 2] = out[2];
    }
    return img;
  }

  /* --- geometry --- */

  function warp(img, fn) {
    const w = img.width, h = img.height;
    const src = img.data;
    const out = new ImageData(w, h);
    const od = out.data;
    const pt = [0, 0];
    for (let y = 0; y < h; y++) {
      for (let x = 0; x < w; x++) {
        fn(x, y, pt);
        bilinear(src, w, h, pt[0], pt[1], od, (y * w + x) * 4);
      }
    }
    return out;
  }

  function bilinear(src, w, h, x, y, out, o) {
    const x0 = Math.floor(x), y0 = Math.floor(y);
    const ax = x - x0, ay = y - y0;
    let ix0 = x0 < 0 ? 0 : x0 >= w ? w - 1 : x0;
    let ix1 = x0 + 1 < 0 ? 0 : x0 + 1 >= w ? w - 1 : x0 + 1;
    let iy0 = y0 < 0 ? 0 : y0 >= h ? h - 1 : y0;
    let iy1 = y0 + 1 < 0 ? 0 : y0 + 1 >= h ? h - 1 : y0 + 1;
    const a = (iy0 * w + ix0) * 4, b = (iy0 * w + ix1) * 4;
    const c = (iy1 * w + ix0) * 4, d = (iy1 * w + ix1) * 4;
    const w00 = (1 - ax) * (1 - ay), w10 = ax * (1 - ay);
    const w01 = (1 - ax) * ay, w11 = ax * ay;
    out[o] = src[a] * w00 + src[b] * w10 + src[c] * w01 + src[d] * w11;
    out[o + 1] = src[a + 1] * w00 + src[b + 1] * w10 + src[c + 1] * w01 + src[d + 1] * w11;
    out[o + 2] = src[a + 2] * w00 + src[b + 2] * w10 + src[c + 2] * w01 + src[d + 2] * w11;
    out[o + 3] = src[a + 3] * w00 + src[b + 3] * w10 + src[c + 3] * w01 + src[d + 3] * w11;
  }

  const FX = {
    swirl(img, rng, s) {
      const w = img.width, h = img.height;
      const cx = rf(rng, 0.25, 0.75) * w;
      const cy = rf(rng, 0.25, 0.75) * h;
      const rad = Math.max(w, h) * rf(rng, 0.35, 0.9);
      const twist = rf(rng, 1.8, 5.0) * s * (rng() < 0.5 ? 1 : -1);
      return warp(img, (x, y, p) => {
        const dx = x - cx, dy = y - cy;
        const r = Math.sqrt(dx * dx + dy * dy);
        const f = Math.max(0, 1 - r / rad);
        const a = twist * f * f;
        const ca = Math.cos(a), sa = Math.sin(a);
        p[0] = cx + dx * ca - dy * sa;
        p[1] = cy + dx * sa + dy * ca;
      });
    },

    ripple(img, rng, s) {
      const amp = rf(rng, 4, 26) * s;
      const fx1 = rf(rng, 0.006, 0.05), fy = rf(rng, 0.006, 0.05);
      const ph = rf(rng, 0, 6.28), ph2 = rf(rng, 0, 6.28);
      return warp(img, (x, y, p) => {
        p[0] = x + amp * Math.sin(y * fy + ph);
        p[1] = y + amp * Math.sin(x * fx1 + ph2);
      });
    },

    fisheye(img, rng, s) {
      const w = img.width, h = img.height;
      const cx = w * 0.5, cy = h * 0.5;
      const norm = 0.5 * Math.sqrt(w * w + h * h);
      let k = rf(rng, 0.25, 0.8) * s;
      if (rng() < 0.33) k = -k;
      return warp(img, (x, y, p) => {
        const dx = (x - cx) / norm, dy = (y - cy) / norm;
        const r = Math.sqrt(dx * dx + dy * dy);
        const f = 1 + k * r * r;
        p[0] = cx + dx * f * norm;
        p[1] = cy + dy * f * norm;
      });
    },

    kaleidoscope(img, rng, s) {
      const w = img.width, h = img.height;
      const cx = w * 0.5, cy = h * 0.5;
      const wedges = ri(rng, 3, 8);
      const step = (Math.PI * 2) / wedges;
      return warp(img, (x, y, p) => {
        const dx = x - cx, dy = y - cy;
        const r = Math.sqrt(dx * dx + dy * dy);
        let a = Math.atan2(dy, dx);
        const seg = Math.floor(a / step);
        a = a - seg * step;
        if (seg & 1) a = step - a;
        p[0] = cx + r * Math.cos(a);
        p[1] = cy + r * Math.sin(a);
      });
    },

    doubleVision(img, rng, s) {
      const w = img.width, h = img.height;
      let dx = ri(rng, 4, Math.max(4, Math.floor(w * 0.06))) * (rng() < 0.5 ? 1 : -1);
      let dy = ri(rng, 4, Math.max(4, Math.floor(h * 0.06))) * (rng() < 0.5 ? 1 : -1);
      const a = rf(rng, 0.3, 0.65) * s;
      const out = new ImageData(w, h);
      const src = img.data, od = out.data;
      for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
          const sx = Math.min(w - 1, Math.max(0, x + dx));
          const sy = Math.min(h - 1, Math.max(0, y + dy));
          const d = (y * w + x) * 4;
          const so = (sy * w + sx) * 4;
          for (let c = 0; c < 3; c++) od[d + c] = src[d + c] * (1 - a) + src[so + c] * a;
          od[d + 3] = src[d + 3];
        }
      }
      return out;
    },

    /* --- colour --- */

    hue(img, rng, s) {
      let dh = rf(rng, 40, 220) * s;
      if (rng() < 0.5) dh = -dh;
      const sat = rf(rng, 1.1, 1.55);
      const val = rf(rng, 0.85, 1.15);
      return mapColor(img, (r, g, b) => {
        const [h, ss, v] = rgb2hsv(r, g, b);
        return hsv2rgb(h + dh, Math.min(1, ss * sat), Math.min(1, v * val));
      });
    },

    plasma(img, rng, s) {
      const w = img.width, h = img.height;
      const f1 = rf(rng, 0.004, 0.02), f2 = rf(rng, 0.004, 0.02), f3 = rf(rng, 0.004, 0.02);
      const p1 = rf(rng, 0, 6.28), p2 = rf(rng, 0, 6.28), p3 = rf(rng, 0, 6.28);
      const amp = rf(rng, 30, 85) * s;
      const d = img.data;
      for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
          const wave = (Math.sin(x * f1 + p1) + Math.sin(y * f2 + p2) + Math.sin((x + y) * f3 + p3)) * amp / 3;
          const i = (y * w + x) * 4;
          d[i] = d[i] + wave;
          d[i + 1] = d[i + 1] + wave * 0.85;
          d[i + 2] = d[i + 2] - wave * 0.9;
        }
      }
      return img;
    },

    gradientMap(img, rng, s) {
      const h1 = rf(rng, 0, 360), h2 = rf(rng, 0, 360);
      const c1 = hsv2rgb(h1, 0.9, 0.6), c2 = hsv2rgb(h2, 0.9, 1.0);
      const a = rf(rng, 0.45, 0.85) * s;
      return mapColor(img, (r, g, b) => {
        const lum = (0.299 * r + 0.587 * g + 0.114 * b) / 255;
        return [
          r * (1 - a) + (c1[0] + (c2[0] - c1[0]) * lum) * a,
          g * (1 - a) + (c1[1] + (c2[1] - c1[1]) * lum) * a,
          b * (1 - a) + (c1[2] + (c2[2] - c1[2]) * lum) * a
        ];
      });
    },

    channelSplit(img, rng, s) {
      const w = img.width, h = img.height;
      const dx = Math.round(rf(rng, 5, 45) * s);
      const dy = Math.round(rf(rng, 0, 12) * s);
      const sg = rng() < 0.5 ? 1 : -1;
      const src = img.data;
      const out = new ImageData(w, h);
      const d = out.data;
      const sample = (x, y, c) => {
        const cx = Math.min(w - 1, Math.max(0, x)), cy = Math.min(h - 1, Math.max(0, y));
        return src[(cy * w + cx) * 4 + c];
      };
      for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
          const o = (y * w + x) * 4;
          d[o] = sample(x + dx * sg, y, 0);
          d[o + 1] = sample(x, y + dy, 1);
          d[o + 2] = sample(x - dx * sg, y, 2);
          d[o + 3] = src[o + 3];
        }
      }
      return out;
    },

    noise(img, rng, s) {
      const sigma = rf(rng, 8, 38) * s;
      const d = img.data;
      for (let i = 0; i < d.length; i += 4) {
        for (let c = 0; c < 3; c++) {
          // sum of 3 uniforms ~ gaussian enough
          const g = (rng() + rng() + rng() - 1.5) * 2 * sigma;
          d[i + c] = d[i + c] + g;
        }
      }
      return img;
    },

    posterize(img, rng, s) {
      const levels = Math.max(2, Math.round(rf(rng, 3, 7) * (1 - 0.3 * s)));
      const step = 255 / (levels - 1);
      return mapColor(img, (r, g, b) => [
        Math.round(r / step) * step, Math.round(g / step) * step, Math.round(b / step) * step
      ]);
    },

    solarize(img, rng, s) {
      const a = rf(rng, 0.25, 0.7) * s;
      return mapColor(img, (r, g, b) => [
        r * (1 - a) + (255 - r) * a,
        g * (1 - a) + (255 - g) * a,
        b * (1 - a) + (255 - b) * a
      ]);
    },

    saturation(img, rng) {
      const boost = rf(rng, 1.15, 1.7);
      return mapColor(img, (r, g, b) => {
        const [h, s, v] = rgb2hsv(r, g, b);
        return hsv2rgb(h, Math.min(1, s * boost), v);
      });
    }
  };

  function renderFxList(chain) {
    fx.list.replaceChildren();
    if (!chain) {
      fx.list.append(el('li', 'muted', 'Pick an image, then the chain appears here.'));
      return;
    }
    chain.forEach((name, i) => {
      const li = el('li');
      li.append(el('span', 'n', String(i + 1).padStart(2, '0')), el('span', null, FX_NAMES[name] || name));
      fx.list.append(li);
    });
  }

  async function decodeImageFile(file) {
    const bmp = await createImageBitmap(file);
    const MAX = 1280;
    const scale = Math.min(1, MAX / Math.max(bmp.width, bmp.height));
    const w = Math.max(1, Math.round(bmp.width * scale));
    const h = Math.max(1, Math.round(bmp.height * scale));
    const c = document.createElement('canvas');
    c.width = w; c.height = h;
    const ctx = c.getContext('2d', { willReadFrequently: true });
    ctx.drawImage(bmp, 0, 0, w, h);
    if (bmp.close) bmp.close();
    return { data: ctx.getImageData(0, 0, w, h), w, h };
  }

  function drugPixels(orig, w, h, seed) {
    const rng = makeRng(seed);
    let img = new ImageData(new Uint8ClampedArray(orig.data), w, h);
    const chain = [];

    const warpName = WARPS[Math.floor(rng() * WARPS.length)];
    const colorName = COLORS[Math.floor(rng() * COLORS.length)];
    img = FX[warpName](img, rng, 1); chain.push(warpName);
    img = FX[colorName](img, rng, 1); chain.push(colorName);

    const extra = 1 + Math.floor(rng() * 3);
    for (let i = 0; i < extra; i++) {
      const useWarp = rng() < 0.35;
      const list = useWarp ? WARPS : COLORS;
      const name = list[Math.floor(rng() * list.length)];
      img = FX[name](img, rng, 0.55);
      chain.push(name);
    }
    img = FX.saturation(img, rng);
    chain.push('saturation');
    return { img, chain, seed };
  }

  async function loadImageFile(file) {
    if (!file || !file.type.startsWith('image/')) return;
    let dec;
    try { dec = await decodeImageFile(file); } catch (e) { return; }

    fun.orig = dec.data;
    fun.w = dec.w; fun.h = dec.h;
    fun.type = ['image/png', 'image/jpeg', 'image/webp'].includes(file.type) ? file.type : 'image/png';
    fun.base = file.name.replace(/\.[^.]+$/, '') || 'image';

    fx.before.width = dec.w;
    fx.before.height = dec.h;
    fx.before.getContext('2d').putImageData(fun.orig, 0, 0);
    showCanvas(fx.before, true);

    fx.after.width = dec.w;
    fx.after.height = dec.h;
    fx.after.getContext('2d').clearRect(0, 0, dec.w, dec.h);
    showCanvas(fx.after, false);

    if (fun.url) { URL.revokeObjectURL(fun.url); fun.url = null; }
    fx.download.hidden = true;
    fx.run.disabled = false;
    fx.run.textContent = 'Drug it';
    fx.name.textContent = file.name;
    fx.meta.textContent = funFormatName(fun.type) + ' \u00b7 ' + dec.w + ' \u00d7 ' + dec.h;
    renderFxList(null);
  }

  function runFun() {
    if (!fun.orig || fun.busy) return;
    fun.busy = true;
    fx.run.disabled = true;
    fx.run.textContent = 'Working\u2026';

    requestAnimationFrame(() => setTimeout(() => {
      try {
        const seed = (crypto.getRandomValues(new Uint32Array(1))[0]) || 1;
        const { img, chain } = drugPixels(fun.orig, fun.w, fun.h, seed);

        fx.after.width = fun.w;
        fx.after.height = fun.h;
        fx.after.getContext('2d').putImageData(img, 0, 0);
        showCanvas(fx.after, true);
        renderFxList(chain);

        const mime = fun.type;
        const quality = mime === 'image/jpeg' ? 0.91 : 0.88;
        const ext = mime === 'image/jpeg' ? 'jpg' : mime === 'image/webp' ? 'webp' : 'png';

        fx.after.toBlob((blob) => {
          if (!blob) { finishFun(); return; }
          if (fun.url) URL.revokeObjectURL(fun.url);
          fun.url = URL.createObjectURL(blob);
          fx.download.href = fun.url;
          fx.download.download = fun.base + '.fun.' + ext;
          fx.download.hidden = false;
          fx.run.textContent = 'Again';
          finishFun();
        }, mime, quality);
      } catch (e) {
        finishFun();
      }

      function finishFun() {
        fun.busy = false;
        fx.run.disabled = false;
      }
    }, 20));
  }

  wireDropzone(fx.drop, fx.input, (file) => loadImageFile(file));
  fx.run.addEventListener('click', runFun);

  fx.sample.addEventListener('click', async () => {
    const canvas = document.createElement('canvas');
    paintPostcard(canvas);
    const blob = await new Promise((res) => canvas.toBlob(res, 'image/png'));
    const file = new File([blob], 'sample-postcard.png', { type: 'image/png' });
    await loadImageFile(file);
  });

  /* =============================================================== disk copy */

  const copyBtn = $('#copyInstall');
  copyBtn.addEventListener('click', async () => {
    const text = $('#installCode').textContent;
    let ok = false;
    try {
      await navigator.clipboard.writeText(text);
      ok = true;
    } catch (e) {
      const ta = document.createElement('textarea');
      ta.value = text;
      ta.style.position = 'fixed';
      ta.style.opacity = '0';
      document.body.appendChild(ta);
      ta.select();
      try { ok = document.execCommand('copy'); } catch (e2) { ok = false; }
      ta.remove();
    }
    copyBtn.textContent = ok ? 'Copied' : 'Copy failed';
    setTimeout(() => { copyBtn.textContent = 'Copy commands'; }, 1600);
  });

  /* ----------------------------------------------------------------- start */

  renderAll();

})();
