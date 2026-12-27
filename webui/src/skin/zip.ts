/** 皮肤包使用的 zip 读写。只支持不加密、不分卷的普通压缩包。 */

const TABLE = Uint32Array.from({ length: 256 }, (_, n) => {
  let c = n;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
  return c >>> 0;
});
function crc32(bytes: Uint8Array): number {
  let c = 0xffffffff;
  for (const byte of bytes) c = TABLE[(c ^ byte) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

/** 图片已经是压缩格式，因此一律直接存放。 */
export function writeZip(files: { name: string; data: Uint8Array }[]): Uint8Array {
  const parts: Uint8Array[] = [], directory: Uint8Array[] = [];
  let offset = 0, directorySize = 0;
  for (const { name, data } of files) {
    const title = new TextEncoder().encode(name), crc = crc32(data);
    const header = (signature: number, central: boolean) => {
      const view = new DataView(new ArrayBuffer((central ? 46 : 30) + title.length));
      let at = 0;
      const u16 = (value: number) => { view.setUint16(at, value, true); at += 2; };
      const u32 = (value: number) => { view.setUint32(at, value, true); at += 4; };
      u32(signature);
      if (central) u16(20);
      // 版本 2.0；文件名为 UTF-8；直接存放；时间固定为 1980-01-01，相同内容得到相同的文件。
      u16(20); u16(0x0800); u16(0); u16(0); u16(0x21); u32(crc); u32(data.length); u32(data.length); u16(title.length); u16(0);
      if (central) { u16(0); u16(0); u16(0); u32(0); u32(offset); }
      const bytes = new Uint8Array(view.buffer);
      bytes.set(title, at);
      return bytes;
    };
    const local = header(0x04034b50, false), central = header(0x02014b50, true);
    parts.push(local, data); directory.push(central);
    offset += local.length + data.length; directorySize += central.length;
  }
  const end = new DataView(new ArrayBuffer(22));
  end.setUint32(0, 0x06054b50, true);
  end.setUint16(8, files.length, true); end.setUint16(10, files.length, true);
  end.setUint32(12, directorySize, true); end.setUint32(16, offset, true);
  const all = [...parts, ...directory, new Uint8Array(end.buffer)];
  const out = new Uint8Array(all.reduce((sum, part) => sum + part.length, 0));
  let at = 0;
  for (const part of all) { out.set(part, at); at += part.length; }
  return out;
}

export interface ZipEntry { name: string; size: number; read: () => Promise<Uint8Array> }

/** 读取目录；内容在 read 时才解压，且不会超过目录里写明的大小。 */
export function readZip(bytes: Uint8Array): ZipEntry[] {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  let end = bytes.length - 22;
  while (end >= 0 && view.getUint32(end, true) !== 0x06054b50) end--;
  if (end < 0) throw new Error('zip');
  const count = view.getUint16(end + 10, true);
  let at = view.getUint32(end + 16, true);
  const entries: ZipEntry[] = [];
  for (let i = 0; i < count; i++) {
    if (at + 46 > bytes.length || view.getUint32(at, true) !== 0x02014b50) throw new Error('zip');
    const flags = view.getUint16(at + 8, true), method = view.getUint16(at + 10, true);
    const packed = view.getUint32(at + 20, true), size = view.getUint32(at + 24, true);
    const nameLength = view.getUint16(at + 28, true), local = view.getUint32(at + 42, true);
    const name = new TextDecoder().decode(bytes.subarray(at + 46, at + 46 + nameLength)).replace(/\\/g, '/');
    at += 46 + nameLength + view.getUint16(at + 30, true) + view.getUint16(at + 32, true);
    if (name.endsWith('/')) continue;
    entries.push({ name, size, read: async () => {
      if (flags & 1 || (method !== 0 && method !== 8) || local + 30 > bytes.length || view.getUint32(local, true) !== 0x04034b50) throw new Error('zip');
      const start = local + 30 + view.getUint16(local + 26, true) + view.getUint16(local + 28, true);
      const data = bytes.subarray(start, start + packed);
      if (data.length !== packed) throw new Error('zip');
      if (method === 0) { if (packed !== size) throw new Error('zip'); return data.slice(); }
      return inflate(data, size);
    } });
  }
  return entries;
}

async function inflate(data: Uint8Array, size: number): Promise<Uint8Array> {
  const reader = (new Response(data as BodyInit).body as ReadableStream<Uint8Array<ArrayBuffer>>).pipeThrough(new DecompressionStream('deflate-raw')).getReader();
  const out = new Uint8Array(size);
  let at = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    if (at + value.length > size) { void reader.cancel(); throw new Error('zip'); }
    out.set(value, at); at += value.length;
  }
  if (at !== size) throw new Error('zip');
  return out;
}
