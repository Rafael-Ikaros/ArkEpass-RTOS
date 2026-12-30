// ArkEPass RTOS WebUSB EPM Binary Protocol Client
// 100% wire-compatible with tools/flasher_gui/core/epm_proto.go and port/usb_epm_responder.c

export const EPM_VID = 0x1d6b;
export const EPM_PID = 0x0203;
export const EPM_MAGIC = 0x45504153; // "EPAS" LE ("SAPE" on wire)
export const EPM_VERSION = 1;
export const EPM_HEADER_SIZE = 24;

export const EPM_MSG = Object.freeze({
  HELLO: 1,
  STATUS: 2,
  ERROR: 3,
  FILE_PUT_BEGIN: 10,
  FILE_PUT_CHUNK: 11,
  FILE_PUT_END: 12,
  FILE_GET: 13,
  FILE_LIST: 14,
  FILE_DELETE: 15,
  FILE_RENAME: 16,
  FILE_MKDIR: 17,
  FILE_STAT: 18,
  COMMAND_EXEC: 20,
  COMMAND_RES: 21,
  DEV_INFO: 30,
  SCREEN_FRAME: 31,
});

const textEncoder = new TextEncoder();
const textDecoder = new TextDecoder();

// Standard IEEE 802.3 CRC32 lookup table
const CRC32_TABLE = (() => {
  const tbl = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let k = 0; k < 8; k++) {
      c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    }
    tbl[i] = c >>> 0;
  }
  return tbl;
})();

export function crc32(bytes) {
  let c = 0xffffffff;
  for (let i = 0; i < bytes.length; i++) {
    c = CRC32_TABLE[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
  }
  return (c ^ 0xffffffff) >>> 0;
}

export function encodeKV(entries) {
  const enc = entries.map(([k, v]) => [
    textEncoder.encode(String(k)),
    textEncoder.encode(String(v)),
  ]);
  let total = 2;
  for (const [kb, vb] of enc) {
    total += 4 + kb.length + vb.length;
  }
  const out = new Uint8Array(total);
  const view = new DataView(out.buffer);
  view.setUint16(0, enc.length, true);
  let off = 2;
  for (const [kb, vb] of enc) {
    view.setUint16(off, kb.length, true);
    view.setUint16(off + 2, vb.length, true);
    off += 4;
    out.set(kb, off);
    off += kb.length;
    out.set(vb, off);
    off += vb.length;
  }
  return out;
}

export function decodeKV(bytes) {
  if (!bytes || bytes.length < 2) {
    throw new Error('KV payload too short');
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const count = view.getUint16(0, true);
  let off = 2;
  const out = {};
  for (let i = 0; i < count; i++) {
    if (off + 4 > bytes.length) {
      throw new Error(`KV truncated at entry ${i}`);
    }
    const kl = view.getUint16(off, true);
    const vl = view.getUint16(off + 2, true);
    off += 4;
    if (off + kl + vl > bytes.length) {
      throw new Error(`KV value truncated at entry ${i}`);
    }
    const k = textDecoder.decode(bytes.subarray(off, off + kl));
    off += kl;
    const v = textDecoder.decode(bytes.subarray(off, off + vl));
    off += vl;
    out[k] = v;
  }
  return out;
}

export function encodeFrame(msgType, reqID, payload) {
  const pl = payload && payload.length ? payload : new Uint8Array(0);
  const pkt = new Uint8Array(EPM_HEADER_SIZE + pl.length);
  const view = new DataView(pkt.buffer);
  view.setUint32(0, EPM_MAGIC, true);
  view.setUint16(4, EPM_VERSION, true);
  view.setUint16(6, msgType, true);
  view.setUint32(8, 0, true); // flags
  view.setUint32(12, reqID >>> 0, true);
  view.setUint32(16, pl.length >>> 0, true);
  const sum = pl.length > 0 ? crc32(pl) : 0;
  view.setUint32(20, sum >>> 0, true);
  if (pl.length > 0) {
    pkt.set(pl, EPM_HEADER_SIZE);
  }
  return pkt;
}

export function parseHeader(hdr) {
  if (!hdr || hdr.length < EPM_HEADER_SIZE) {
    throw new Error('EPM 响应头过短');
  }
  const view = new DataView(hdr.buffer, hdr.byteOffset, hdr.byteLength);
  const magic = view.getUint32(0, true);
  const version = view.getUint16(4, true);
  if (magic !== EPM_MAGIC || version !== EPM_VERSION) {
    throw new Error(`EPM 帧头无效: 0x${magic.toString(16)} v${version}`);
  }
  return {
    msgType: view.getUint16(6, true),
    flags: view.getUint32(8, true),
    reqID: view.getUint32(12, true),
    payloadLen: view.getUint32(16, true),
    payloadCRC: view.getUint32(20, true),
  };
}

export function parseCommandResult(body) {
  const HDR_LEN = 20;
  if (!body || body.length < HDR_LEN) {
    return { exitCode: 0, timedOut: false, durationMs: 0, stdout: '', stderr: '' };
  }
  const view = new DataView(body.buffer, body.byteOffset, body.byteLength);
  const exitCode = view.getInt32(0, true);
  const timedOut = body[4] !== 0;
  const durationMs = view.getUint32(8, true);
  const outLen = view.getUint32(12, true);
  const errLen = view.getUint32(16, true);
  let stdout = '';
  let stderr = '';
  if (outLen <= body.length - HDR_LEN) {
    stdout = textDecoder.decode(body.subarray(HDR_LEN, HDR_LEN + outLen));
  }
  if (errLen > 0 && HDR_LEN + outLen + errLen <= body.length) {
    stderr = textDecoder.decode(body.subarray(HDR_LEN + outLen, HDR_LEN + outLen + errLen));
  }
  return { exitCode, timedOut, durationMs, stdout, stderr };
}

export function parseScreenFrame(body) {
  const HDR_LEN = 12;
  if (!body || body.length < HDR_LEN) {
    throw new Error('实时画面帧头过短');
  }
  const view = new DataView(body.buffer, body.byteOffset, body.byteLength);
  const width = view.getUint16(0, true);
  const height = view.getUint16(2, true);
  const fmt = view.getUint16(4, true);
  const flags = view.getUint16(6, true);
  const seq = view.getUint32(8, true);
  if (fmt !== 1) {
    throw new Error(`不支持的画面像素格式: ${fmt}`);
  }
  const need = width * height * 2;
  if (width <= 0 || height <= 0 || body.length < HDR_LEN + need) {
    throw new Error(`实时画面帧长度无效: ${width}x${height} (${body.length} B)`);
  }
  return {
    width,
    height,
    fmt,
    flags,
    seq,
    pixels: body.subarray(HDR_LEN, HDR_LEN + need),
  };
}

export function normalizeEpmPath(raw) {
  let s = String(raw || '').trim();
  if (s.includes('\0')) throw new Error('路径包含非法空字节');
  s = s.replace(/\\/g, '/');

  let drive = '1:';
  let rest = s;
  if (s.startsWith('1:')) {
    drive = '1:';
    rest = s.slice(2);
  } else if (s.startsWith('0:')) {
    drive = '0:';
    rest = s.slice(2);
  } else if (s.includes(':')) {
    throw new Error(`不支持的盘符路径: ${raw}`);
  }

  const parts = [];
  for (const rawSeg of rest.split('/')) {
    const seg = rawSeg.trim();
    if (!seg || seg === '.') continue;
    if (seg === '..') throw new Error('非法路径：不允许包含上级目录遍历 (..)');
    if (seg.includes(':')) throw new Error(`路径段包含非法字符: ${seg}`);
    parts.push(seg);
  }

  if (drive === '1:' && parts.length > 0) {
    if (parts[0].toLowerCase() === 'sd') {
      drive = '0:';
      parts.shift();
    } else if (parts.length >= 2 && parts[0].toLowerCase() === 'mnt' && parts[1].toLowerCase() === 'epass-data') {
      parts.splice(0, 2);
    }
  }

  const sub = parts.join('/');
  if (drive === '0:') {
    return {
      drive: '0:',
      displayPath: sub ? `0:/${sub}` : '0:/',
      epmRelPath: sub ? `sd/${sub}` : 'sd',
    };
  }
  return {
    drive: '1:',
    displayPath: sub ? `1:/${sub}` : '1:/',
    epmRelPath: sub,
  };
}

export function isProtectedEpmPath(raw) {
  const s = String(raw || '').trim();
  if (!s || s === '/' || s === '.') return true;
  let norm;
  try {
    norm = normalizeEpmPath(s);
  } catch {
    return true;
  }
  if (norm.displayPath === '1:/' || norm.displayPath === '0:/' || !norm.epmRelPath || norm.epmRelPath === 'sd') {
    return true;
  }
  const low = norm.displayPath.toLowerCase();
  return low === '1:/epass_cfg_a.bin' || low === '1:/epass_cfg_b.bin' ||
         low === '0:/epass_cfg_a.bin' || low === '0:/epass_cfg_b.bin';
}

export function calcBulkInReadSize(remaining, mps = 512, maxChunk = 16384) {
  const pkt = mps > 0 ? mps : 512;
  const aligned = Math.ceil(Math.max(1, remaining) / pkt) * pkt;
  return Math.min(aligned, maxChunk);
}

export class EPMWebUSBClient {
  constructor() {
    this.device = null;
    this.interfaceNumber = 0;
    this.epOut = 2; // Bulk OUT 0x02
    this.epIn = 1;  // Bulk IN 0x81
    this.epOutPacketSize = 512;
    this.epInPacketSize = 512;
    this.reqSeq = 1;
    this._rxBuf = new Uint8Array(0);
    this._queue = Promise.resolve();
    this._nonFrameOps = 0;
    this.onDisconnect = null;
  }

  static isSupported() {
    return typeof navigator !== 'undefined' && Boolean(navigator.usb);
  }

  get connected() {
    return Boolean(this.device && this.device.opened);
  }

  get hasPendingOps() {
    return this._nonFrameOps > 0;
  }

  _enqueue(fn, { isLiveFrame = false } = {}) {
    if (!isLiveFrame) this._nonFrameOps++;
    const run = async () => {
      try {
        return await fn();
      } finally {
        if (!isLiveFrame) {
          this._nonFrameOps = Math.max(0, this._nonFrameOps - 1);
        }
      }
    };
    const next = this._queue.then(run, run);
    this._queue = next.catch(() => {});
    return next;
  }

  _findInterfaceAndEndpoints(dev) {
    const cfg = dev.configuration;
    let best = null;
    if (cfg && Array.isArray(cfg.interfaces)) {
      for (const iface of cfg.interfaces) {
        for (const alt of iface.alternates || []) {
          let hasOut = null;
          let hasIn = null;
          let outPkt = 512;
          let inPkt = 512;
          for (const ep of alt.endpoints || []) {
            if (ep.type !== 'bulk') continue;
            if (ep.direction === 'out' && (ep.endpointNumber === 2 || hasOut === null)) {
              hasOut = ep.endpointNumber;
              outPkt = ep.packetSize || 512;
            }
            if (ep.direction === 'in' && (ep.endpointNumber === 1 || hasIn === null)) {
              hasIn = ep.endpointNumber;
              inPkt = ep.packetSize || 512;
            }
          }
          if (hasOut !== null && hasIn !== null) {
            const score =
              (alt.interfaceClass === 0xff ? 10 : 0) +
              (hasOut === 2 && hasIn === 1 ? 5 : 0);
            if (!best || score > best.score) {
              best = {
                score,
                interfaceNumber: iface.interfaceNumber,
                alternateSetting: alt.alternateSetting || 0,
                epOut: hasOut,
                epIn: hasIn,
                epOutPacketSize: outPkt,
                epInPacketSize: inPkt,
              };
            }
          }
        }
      }
    }
    if (best) return best;
    return {
      interfaceNumber: 0,
      alternateSetting: 0,
      epOut: 2,
      epIn: 1,
      epOutPacketSize: 512,
      epInPacketSize: 512,
    };
  }

  async connect({ allowAny = false } = {}) {
    if (!EPMWebUSBClient.isSupported()) {
      throw new Error('当前浏览器不支持 WebUSB，请使用 Chrome / Edge 桌面端或 Android 浏览器');
    }
    const filters = allowAny ? [] : [{ vendorId: EPM_VID, productId: EPM_PID }];
    const dev = await navigator.usb.requestDevice({ filters });
    await this.openDevice(dev);
    return dev;
  }

  async openDevice(dev) {
    if (this.device && this.device !== dev) {
      await this.disconnect().catch(() => {});
    }
    await dev.open();
    if (!dev.configuration) {
      await dev.selectConfiguration(1);
    }
    const picked = this._findInterfaceAndEndpoints(dev);
    await dev.claimInterface(picked.interfaceNumber);
    if (picked.alternateSetting !== 0) {
      await dev.selectAlternateInterface(picked.interfaceNumber, picked.alternateSetting);
    }

    this.device = dev;
    this.interfaceNumber = picked.interfaceNumber;
    this.epOut = picked.epOut;
    this.epIn = picked.epIn;
    this.epOutPacketSize = picked.epOutPacketSize || 512;
    this.epInPacketSize = picked.epInPacketSize || 512;
    this.reqSeq = 1;
    this._rxBuf = new Uint8Array(0);

    await this.hello();
    return dev;
  }

  async disconnect() {
    const dev = this.device;
    this.device = null;
    this._rxBuf = new Uint8Array(0);
    this._nonFrameOps = 0;
    if (dev) {
      try {
        if (dev.opened) {
          await dev.releaseInterface(this.interfaceNumber).catch(() => {});
          await dev.close().catch(() => {});
        }
      } catch {
        // ignore close errors
      }
    }
  }

  _withTimeout(promise, ms, errMsg) {
    const limit = ms > 0 ? ms : 15000;
    let timer = null;
    return new Promise((resolve, reject) => {
      timer = setTimeout(() => {
        reject(new Error(`${errMsg} (超时 ${limit} ms)`));
      }, limit);
      Promise.resolve(promise).then(
        (val) => {
          clearTimeout(timer);
          resolve(val);
        },
        (err) => {
          clearTimeout(timer);
          reject(err);
        }
      );
    });
  }

  async _writeAll(bytes, timeoutMs = 15000) {
    if (!this.connected) throw new Error('WebUSB 设备未连接');
    const CHUNK = 8192;
    const deadline = Date.now() + (timeoutMs > 0 ? timeoutMs : 15000);
    for (let off = 0; off < bytes.length; off += CHUNK) {
      const slice = bytes.subarray(off, Math.min(off + CHUNK, bytes.length));
      const left = Math.max(500, deadline - Date.now());
      const res = await this._withTimeout(
        this.device.transferOut(this.epOut, slice),
        left,
        'USB Bulk OUT 写入超时'
      );
      if (res.status !== 'ok') {
        throw new Error(`USB transferOut 失败: ${res.status}`);
      }
    }
  }

  async _readExact(need, timeoutMs = 15000) {
    if (!this.connected) throw new Error('WebUSB 设备未连接');
    const deadline = Date.now() + (timeoutMs > 0 ? timeoutMs : 15000);
    while (this._rxBuf.length < need) {
      const ask = calcBulkInReadSize(need - this._rxBuf.length, this.epInPacketSize, 16384);
      const left = Math.max(500, deadline - Date.now());
      const res = await this._withTimeout(
        this.device.transferIn(this.epIn, ask),
        left,
        'USB Bulk IN 读取超时'
      );
      if (res.status === 'stall') {
        await this.device.clearHalt('in', this.epIn);
        throw new Error('USB Bulk IN 端点 Stall');
      }
      if (res.status !== 'ok') {
        throw new Error(`USB transferIn 失败: ${res.status}`);
      }
      if (res.data && res.data.byteLength > 0) {
        const chunk = new Uint8Array(res.data.buffer, res.data.byteOffset, res.data.byteLength);
        const merged = new Uint8Array(this._rxBuf.length + chunk.length);
        merged.set(this._rxBuf, 0);
        merged.set(chunk, this._rxBuf.length);
        this._rxBuf = merged;
      }
    }
    const out = this._rxBuf.slice(0, need);
    this._rxBuf = this._rxBuf.slice(need);
    return out;
  }

  async _roundtripRaw(msgType, payload, timeoutMs = 15000) {
    const tmo = timeoutMs > 0 ? timeoutMs : 15000;
    const reqID = this.reqSeq++;
    const frame = encodeFrame(msgType, reqID, payload);
    try {
      await this._writeAll(frame, tmo);
      const maxStaleSkips = 8;
      for (let skipped = 0; skipped <= maxStaleSkips; skipped++) {
        const hdrRaw = await this._readExact(EPM_HEADER_SIZE, tmo);
        const hdr = parseHeader(hdrRaw);
        let body = new Uint8Array(0);
        if (hdr.payloadLen > 0) {
          body = await this._readExact(hdr.payloadLen, tmo);
          const gotCrc = crc32(body);
          if (gotCrc !== hdr.payloadCRC) {
            throw new Error(`EPM 响应 CRC32 校验失败 (got 0x${gotCrc.toString(16)}, want 0x${hdr.payloadCRC.toString(16)})`);
          }
        }
        // Drain late stale frames from an earlier timed-out request to keep Bulk IN aligned.
        if (hdr.reqID < reqID) {
          continue;
        }
        if (hdr.reqID !== reqID) {
          throw new Error(`EPM reqID 不匹配: got ${hdr.reqID}, want ${reqID}`);
        }
        if (hdr.msgType === EPM_MSG.ERROR) {
          let msg = 'device error';
          try {
            const kv = decodeKV(body);
            if (kv.message) msg = kv.message;
          } catch {
            // fallback generic
          }
          const err = new Error(`设备返回错误: ${msg}`);
          err.epmError = true;
          err.epmMessage = msg;
          throw err;
        }
        return { msgType: hdr.msgType, reqID, body };
      }
      throw new Error(`EPM 连续丢弃过多过期响应帧 (want reqID=${reqID})`);
    } catch (err) {
      this._rxBuf = new Uint8Array(0);
      throw err;
    }
  }

  hello() {
    return this._enqueue(() => this._roundtripRaw(EPM_MSG.HELLO, null));
  }

  devInfo() {
    return this._enqueue(async () => {
      const { body } = await this._roundtripRaw(EPM_MSG.DEV_INFO, null);
      const kv = decodeKV(body);
      return {
        serial: (kv.serial || (this.device && this.device.serialNumber) || '').toUpperCase().trim(),
        model: kv.model || '',
        kernel: kv.kernel || '',
        platform: kv.platform || '',
        arch: kv.arch || '',
        screen: kv.screen || '',
        display: kv.display || '',
        sdMounted: kv.sd_mounted === '1',
        nandTotalBytes: Number(kv.nand_total_bytes || 0),
        nandFreeBytes: Number(kv.nand_free_bytes || 0),
        sdTotalBytes: Number(kv.sd_total_bytes || 0),
        sdFreeBytes: Number(kv.sd_free_bytes || 0),
        raw: kv,
      };
    });
  }

  fileStat(relPath) {
    return this._enqueue(async () => {
      const wire = relPath ? relPath : '.';
      const { body } = await this._roundtripRaw(EPM_MSG.FILE_STAT, encodeKV([['path', wire]]));
      const kv = decodeKV(body);
      return {
        size: Number(kv.size || 0),
        isDir: String(kv.type || '').toLowerCase() === 'dir',
      };
    });
  }

  fileList(rawPath) {
    return this._enqueue(async () => {
      const norm = normalizeEpmPath(rawPath);
      const wire = norm.epmRelPath || '.';
      const { body } = await this._roundtripRaw(EPM_MSG.FILE_LIST, encodeKV([['path', wire]]));
      const kv = decodeKV(body);
      const dirs = (kv.dirs || '')
        .split('\n')
        .map((s) => s.trim())
        .filter((s) => s && s !== '.' && s !== '..')
        .filter((s) => !(norm.drive === '1:' && !norm.epmRelPath && s.toLowerCase() === 'sd'));
      const files = (kv.files || '')
        .split('\n')
        .map((s) => s.trim())
        .filter((s) => s && s !== '.' && s !== '..');
      return { ...norm, dirs, files };
    });
  }

  async listEntries(rawPath) {
    const listed = await this.fileList(rawPath);
    const joinDisplay = (name) =>
      listed.displayPath.endsWith('/') ? `${listed.displayPath}${name}` : `${listed.displayPath}/${name}`;
    const joinRel = (name) => (listed.epmRelPath ? `${listed.epmRelPath}/${name}` : name);

    const dirEntries = listed.dirs
      .sort((a, b) => a.toLowerCase().localeCompare(b.toLowerCase()))
      .map((name) => {
        const path = joinDisplay(name);
        return { name, path, relPath: joinRel(name), isDir: true, size: 0, protected: isProtectedEpmPath(path) };
      });

    const fileEntries = listed.files
      .sort((a, b) => a.toLowerCase().localeCompare(b.toLowerCase()))
      .map((name) => {
        const path = joinDisplay(name);
        return { name, path, relPath: joinRel(name), isDir: false, size: 0, protected: isProtectedEpmPath(path) };
      });

    if (fileEntries.length <= 64) {
      for (const f of fileEntries) {
        try {
          const st = await this.fileStat(f.relPath);
          f.size = st.size;
        } catch {
          // ignore stat errors
        }
      }
    }
    return { ...listed, entries: [...dirEntries, ...fileEntries] };
  }

  fileMkdir(relPath, parents = true) {
    return this._enqueue(() =>
      this._roundtripRaw(
        EPM_MSG.FILE_MKDIR,
        encodeKV([
          ['path', relPath],
          ['parents', parents ? '1' : '0'],
        ])
      )
    );
  }

  fileDelete(relPath, timeoutMs = 60000) {
    return this._enqueue(() =>
      this._roundtripRaw(EPM_MSG.FILE_DELETE, encodeKV([['path', relPath]]), timeoutMs)
    );
  }

  fileGet(relPath) {
    return this._enqueue(async () => {
      const { body } = await this._roundtripRaw(EPM_MSG.FILE_GET, encodeKV([['path', relPath]]));
      return body;
    });
  }

  filePut(relPath, data, onProgress = null) {
    const bytes = data instanceof Uint8Array ? data : new Uint8Array(data);
    return this._enqueue(async () => {
      const tid = this.reqSeq;
      await this._roundtripRaw(
        EPM_MSG.FILE_PUT_BEGIN,
        encodeKV([
          ['path', relPath],
          ['perm', '0644'],
        ]),
        20000
      );

      const CHUNK = 8192;
      const total = bytes.length;
      for (let off = 0; off < total; off += CHUNK) {
        const end = Math.min(off + CHUNK, total);
        const payload = new Uint8Array(4 + (end - off));
        new DataView(payload.buffer).setUint32(0, tid >>> 0, true);
        payload.set(bytes.subarray(off, end), 4);
        await this._roundtripRaw(EPM_MSG.FILE_PUT_CHUNK, payload, 20000);
        if (onProgress) onProgress(end, total);
      }

      const endBuf = new Uint8Array(4);
      new DataView(endBuf.buffer).setUint32(0, tid >>> 0, true);
      await this._roundtripRaw(EPM_MSG.FILE_PUT_END, endBuf, 30000);
      if (onProgress && total === 0) onProgress(0, 0);
    });
  }

  execCommand(cmd, timeoutMs = 10000) {
    const trimmed = String(cmd || '').trim();
    const cmdBytes = textEncoder.encode(trimmed);
    const tmo = timeoutMs < 1000 ? 10000 : timeoutMs;
    return this._enqueue(async () => {
      const payload = new Uint8Array(16 + cmdBytes.length);
      const view = new DataView(payload.buffer);
      view.setUint32(0, tmo >>> 0, true);
      view.setUint32(4, 8192, true);
      view.setUint32(8, 0, true);
      view.setUint32(12, cmdBytes.length >>> 0, true);
      payload.set(cmdBytes, 16);
      const { body } = await this._roundtripRaw(
        EPM_MSG.COMMAND_EXEC,
        payload,
        Math.max(tmo + 5000, 15000)
      );
      return parseCommandResult(body);
    });
  }

  captureLiveFrame(maxW = 180, maxH = 320, timeoutMs = 6000) {
    const w = Math.max(16, Math.min(240, Math.round(Number(maxW) || 180)));
    const h = Math.max(16, Math.min(360, Math.round(Number(maxH) || 320)));
    const payload = encodeKV([
      ['max_w', String(w)],
      ['max_h', String(h)],
    ]);
    return this._enqueue(async () => {
      try {
        const { msgType, body } = await this._roundtripRaw(EPM_MSG.SCREEN_FRAME, payload, timeoutMs);
        if (msgType !== EPM_MSG.SCREEN_FRAME) {
          const err = new Error(`设备返回非预期帧类型: ${msgType}`);
          err.unsupported = true;
          throw err;
        }
        return parseScreenFrame(body);
      } catch (err) {
        if (err && err.epmError) {
          err.unsupported = true;
        }
        throw err;
      }
    }, { isLiveFrame: true });
  }
}
