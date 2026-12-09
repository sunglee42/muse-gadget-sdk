// SPDX-License-Identifier: Apache-2.0
export const service = "8d53dc1d-1db7-4cd3-868b-8a527460aa84";
export const characteristic = "da2e7828-fbce-4e01-ae9e-261174997c48";
const delay = (ms) => new Promise(resolve => setTimeout(resolve, ms));
const digest = async bytes => new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
const equal = (a, b) => a?.length === b.length && b.every((value, i) => a[i] === value);
const join = (...parts) => {
  const out = new Uint8Array(parts.reduce((sum, part) => sum + part.length, 0));
  let at = 0;
  for (const part of parts) { out.set(part, at); at += part.length; }
  return out;
};

function encode(value) {
  function head(type, n) {
    if (n < 24) return Uint8Array.of(type * 32 + n);
    if (n < 256) return Uint8Array.of(type * 32 + 24, n);
    if (n < 65536) return Uint8Array.of(type * 32 + 25, n >> 8, n);
    return Uint8Array.of(type * 32 + 26, n >>> 24, n >>> 16, n >>> 8, n);
  }
  if (typeof value === "number") return head(0, value);
  if (typeof value === "boolean") return Uint8Array.of(value ? 245 : 244);
  if (typeof value === "string") {
    const bytes = new TextEncoder().encode(value);
    return join(head(3, bytes.length), bytes);
  }
  if (value instanceof Uint8Array) return join(head(2, value.length), value);
  const fields = Object.entries(value);
  return join(head(5, fields.length), ...fields.flatMap(([key, item]) => [encode(key), encode(item)]));
}

function decode(bytes) {
  let at = 0;
  function byte() {
    if (at >= bytes.length) throw Error("回覆資料不完整");
    return bytes[at++];
  }
  function read(depth) {
    if (depth > 8) throw Error("回覆結構無效");
    const first = byte(), type = first >> 5, size = first & 31;
    if (first === 244 || first === 245) return first === 245;
    let n = size;
    if (size >= 24 && size <= 26) {
      n = 0;
      for (let i = 0; i < (1 << (size - 24)); i++) n = n * 256 + byte();
    } else if (size >= 24 && size !== 31) throw Error("不支援的 SMP 回覆");
    if (type === 0 && size !== 31) return n;
    if ((type === 2 || type === 3) && size !== 31 && at + n <= bytes.length) {
      const data = bytes.slice(at, at + n);
      at += n;
      return type === 2 ? data : new TextDecoder().decode(data);
    }
    if (type === 4 || type === 5) {
      const out = type === 4 ? [] : Object.create(null);
      for (let i = 0; i < n || size === 31; i++) {
        if (size === 31 && bytes[at] === 255) { byte(); break; }
        const item = read(depth + 1);
        if (type === 4) out.push(item);
        else {
          if (typeof item !== "string") throw Error("回覆欄位無效");
          out[item] = read(depth + 1);
        }
      }
      return out;
    }
    throw Error("不支援的 SMP 回覆");
  }
  const result = read(0);
  if (at !== bytes.length) throw Error("SMP 回覆長度不符");
  return result;
}

export async function inspect(image) {
  const view = new DataView(image.buffer, image.byteOffset, image.byteLength);
  const u16 = offset => view.getUint16(offset, true);
  if (image.length < 32 || image.length > 4 * 1024 * 1024 + 4096 ||
      view.getUint32(0, true) !== 0x96f3b83d) throw Error("請選擇 RLCD42 Extra 的 .mcuboot.bin");
  const header = u16(8), end = header + view.getUint32(12, true) + u16(10);
  if (header < 32 || end + 4 > image.length || u16(end) !== 0x6907 ||
      end + u16(end + 2) !== image.length) throw Error("韌體檔案長度不符");
  const hash = await digest(image.subarray(0, end));
  for (let at = end + 4; at + 4 <= image.length;) {
    const type = u16(at), len = u16(at + 2);
    at += 4;
    if (at + len > image.length) break;
    if (type === 0x10 && equal(image.subarray(at, at + len), hash)) {
      return { hash, version: [image[20], image[21], u16(22)].join(".") };
    }
    at += len;
  }
  throw Error("韌體 SHA-256 驗證失敗");
}

// Chrome can lose the first GATT link before discovery or subscriptions finish.
export async function connect(device, chunk, onRetry = () => {}, pause = delay) {
  for (let attempt = 1; ; attempt++) {
    try {
      const gatt = await device.gatt.connect();
      const updateService = await gatt.getPrimaryService(service);
      const io = await updateService.getCharacteristic(characteristic);
      await io.startNotifications();
      if (!gatt.connected) throw Error("藍牙連線已中斷");
      return new Transport(io, chunk);
    } catch (error) {
      const disconnected = !device.gatt.connected || error.name === "NetworkError";
      device.gatt.disconnect();
      if (!disconnected) {
        if (error.name === "NotFoundError") {
          throw Error("找不到 BLE OTA 服務，請確認裝置已用 USB 安裝支援 BLE OTA 的 RLCD42 Extra 韌體");
        }
        throw error;
      }
      if (attempt >= 4) {
        throw Error("無法維持藍牙連線。請確認板子已開機，並先讓手機上的 Muse App 或其他設定頁中斷連線");
      }
      onRetry(attempt);
      await pause(800 * attempt);
    }
  }
}

export class Transport {
  constructor(io, chunk = 180) {
    this.io = io;
    this.chunk = chunk;
    this.seq = 0;
  }
  async request(op, group, id, fields = {}) {
    const body = encode(fields), seq = this.seq++ & 255;
    const frame = join([op, 0, body.length >> 8, body.length & 255, 0, group, seq, id], body);
    let buffer = new Uint8Array();
    let receive;
    const reply = new Promise(resolve => { receive = resolve; });
    const notify = ({ target: { value } }) => {
      buffer = join(buffer, new Uint8Array(value.buffer, value.byteOffset, value.byteLength));
      if (buffer.length >= 8 && buffer.length >= 8 + buffer[2] * 256 + buffer[3]) receive(buffer);
    };
    this.io.addEventListener("characteristicvaluechanged", notify);
    let timer;
    try {
      for (let at = 0; at < frame.length; at += this.chunk) {
        await this.io.writeValueWithoutResponse(frame.subarray(at, at + this.chunk));
      }
      const data = await Promise.race([reply, new Promise((_, reject) => {
        timer = setTimeout(() => reject(Error("等待裝置回覆逾時")), 8000);
      })]);
      if ((data[0] & 7) !== op + 1 || data[4] !== 0 || data[5] !== group ||
          data[6] !== seq || data[7] !== id) throw Error("收到不同的 SMP 回覆");
      return decode(data.subarray(8));
    } finally {
      clearTimeout(timer);
      this.io.removeEventListener("characteristicvaluechanged", notify);
    }
  }
}

export async function update(smp, image, hash, status, progress) {
  async function request(op, group, id, fields) {
    const deadline = Date.now() + 35000;
    while (true) {
      const result = await smp.request(op, group, id, fields);
      const code = result.err?.rc ?? result.rc ?? 0;
      if (!code) return result;
      if (code !== 10 || Date.now() >= deadline) throw Error(`裝置拒絕更新（SMP ${code}）`);
      status("請依裝置畫面按鍵確認，或等待裝置結束手上的工作。");
      await delay(1000);
    }
  }

  const params = await request(0, 0, 6);
  if (!Number.isInteger(params.buf_size) || params.buf_size < 128) throw Error("裝置不支援此更新流程");
  const chunk = Math.min(params.buf_size - 96, 780);
  const sha = await digest(image);
  let off = 0;
  do {
    const next = Math.min(off + chunk, image.length);
    const fields = { off, data: image.subarray(off, next) };
    if (off === 0) Object.assign(fields, { len: image.length, sha, image: 0, upgrade: false });
    const result = await request(2, 1, 1, fields);
    if (!Number.isInteger(result.off) || result.off <= off || result.off > image.length ||
        (off !== 0 && result.off !== next)) throw Error("裝置回報的傳輸進度不符，請重新連線後重試");
    off = result.off;
    status("正在傳輸韌體…");
    progress(off / image.length);
  } while (off < image.length);

  status("正在核對寫入的韌體…");
  const { images } = await request(0, 1, 0);
  if (!images?.some(slot => slot.slot === 1 && equal(slot.hash, hash))) throw Error("備用分區的韌體雜湊不符");
  const marked = await request(2, 1, 0, { hash, confirm: false });
  if (!marked.images?.some(slot => slot.pending && equal(slot.hash, hash))) throw Error("未能安排試開機");
}
