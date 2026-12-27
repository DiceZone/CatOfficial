import { parseSkin } from './parse';
import type { Skin, SkinIssue } from './spec';
import { readZip, writeZip } from './zip';

/** 编辑与保存时使用的完整皮肤。manifest 保留作者写的原文，不是解析后的结果。 */
export interface SkinSource {
  manifest: Record<string, unknown>;
  /** 键为 images/…，值为 data: 网址。 */
  images: Record<string, string>;
  /** 附加样式表，只有 WebUI 使用。 */
  css: string;
}

export const PACK_LIMITS = { file: 8 << 20, manifest: 1 << 20, css: 64 << 10, image: 1 << 20, images: 3 << 20, count: 64, side: 4096 };
export type PackProblem = 'too_large' | 'not_pack' | 'no_manifest' | 'manifest' | 'image' | 'rejected';
export class PackError extends Error {
  constructor(readonly problem: PackProblem, readonly detail = '', readonly issues: SkinIssue[] = []) { super(problem); }
}

const IMAGE_NAME = /^images\/[A-Za-z0-9][A-Za-z0-9._-]{0,79}\.(?:png|webp|jpe?g)$/;
/** 以文件内容而不是扩展名判断图片格式。 */
export function imageType(bytes: Uint8Array): string | null {
  const text = String.fromCharCode(...bytes.subarray(0, 12));
  if (text.startsWith('\x89PNG\r\n\x1a\n')) return 'image/png';
  if (text.startsWith('\xff\xd8\xff')) return 'image/jpeg';
  if (text.startsWith('RIFF') && text.slice(8) === 'WEBP') return 'image/webp';
  return null;
}

export function toDataUrl(bytes: Uint8Array, type: string): string {
  let text = '';
  for (let at = 0; at < bytes.length; at += 0x8000) text += String.fromCharCode(...bytes.subarray(at, at + 0x8000));
  return `data:${type};base64,${btoa(text)}`;
}
export const fromDataUrl = (url: string): Uint8Array => Uint8Array.from(atob(url.slice(url.indexOf(',') + 1)), (char) => char.charCodeAt(0));

/** 检查一张图片并转成 data: 网址。 */
export async function readImage(bytes: Uint8Array, name: string): Promise<string> {
  const type = imageType(bytes);
  if (!type || bytes.length > PACK_LIMITS.image) throw new PackError('image', name);
  const url = toDataUrl(bytes, type);
  const picture = new Image();
  picture.src = url;
  try { await picture.decode(); } catch { throw new PackError('image', name); }
  if (Math.max(picture.naturalWidth, picture.naturalHeight) > PACK_LIMITS.side) throw new PackError('image', name);
  return url;
}

export interface OpenedPack { source: SkinSource; skin: Skin; issues: SkinIssue[] }

/** 打开皮肤包；也接受单独的 skin.json。 */
export async function openPack(file: Blob): Promise<OpenedPack> {
  if (file.size > PACK_LIMITS.file) throw new PackError('too_large');
  const bytes = new Uint8Array(await file.arrayBuffer());
  const source: SkinSource = { manifest: {}, images: {}, css: '' };
  if (bytes[0] !== 0x50 || bytes[1] !== 0x4b) source.manifest = readManifest(bytes);
  else {
    let entries;
    try { entries = readZip(bytes); } catch { throw new PackError('not_pack'); }
    // 压缩文件夹时，内容可能多套一层目录。
    const manifest = entries.filter(({ name }) => /^(?:[^/]+\/)?skin\.json$/.test(name)).sort((a, b) => a.name.length - b.name.length)[0];
    if (!manifest) throw new PackError('no_manifest');
    const root = manifest.name.slice(0, -'skin.json'.length);
    const read = async (entry: (typeof entries)[number], limit: number, problem: PackProblem) => {
      if (entry.size > limit) throw new PackError(problem, entry.name.slice(root.length));
      try { return await entry.read(); } catch { throw new PackError('not_pack'); }
    };
    source.manifest = readManifest(await read(manifest, PACK_LIMITS.manifest, 'too_large'));
    const css = entries.find(({ name }) => name === `${root}web.css`);
    if (css) source.css = new TextDecoder().decode(await read(css, PACK_LIMITS.css, 'too_large'));
    const images = entries.filter(({ name }) => name.startsWith(root) && IMAGE_NAME.test(name.slice(root.length)));
    if (images.length > PACK_LIMITS.count || images.reduce((sum, { size }) => sum + size, 0) > PACK_LIMITS.images) throw new PackError('too_large');
    for (const entry of images) {
      const name = entry.name.slice(root.length);
      source.images[name] = await readImage(await read(entry, PACK_LIMITS.image, 'image'), name);
    }
  }
  const { skin, issues } = checkSource(source);
  if (!skin) throw new PackError('rejected', '', issues);
  return { source, skin, issues };
}

function readManifest(bytes: Uint8Array): Record<string, unknown> {
  if (bytes.length > PACK_LIMITS.manifest) throw new PackError('too_large');
  try {
    const value: unknown = JSON.parse(new TextDecoder().decode(bytes).replace(/^\ufeff/, ''));
    if (value && typeof value === 'object' && !Array.isArray(value)) return value as Record<string, unknown>;
  } catch { /* 下面统一报告 */ }
  throw new PackError('manifest');
}

/** 解析，并补上“引用了包里没有的图片”的提示。 */
export function checkSource(source: SkinSource): { skin: Skin | null; issues: SkinIssue[] } {
  const { skin, issues } = parseSkin(source.manifest);
  if (!skin) return { skin, issues };
  const missing = new Set(usedImages(skin).filter((src) => !source.images[src]));
  return { skin, issues: [...issues, ...[...missing].map((src): SkinIssue => ({ level: 'warning', path: src, code: 'missing_image' }))] };
}

export function usedImages(skin: Skin): string[] {
  const boxes = Object.values(skin.parts).flatMap((modes) => Object.values(modes)).flatMap(({ normal, states }) => [normal, ...Object.values(states)]);
  return [...new Set(boxes.flatMap(({ image, texture, frame }) => [image?.src, texture?.kind === 'image' ? texture.src : undefined, frame?.src]).filter((src): src is string => !!src))];
}

export function buildPack({ manifest, images, css }: SkinSource): Blob {
  const files = [{ name: 'skin.json', data: new TextEncoder().encode(`${JSON.stringify(manifest, null, 2)}\n`) }];
  if (css.trim()) files.push({ name: 'web.css', data: new TextEncoder().encode(css) });
  for (const [name, url] of Object.entries(images)) files.push({ name, data: fromDataUrl(url) as Uint8Array<ArrayBuffer> });
  return new Blob([writeZip(files) as BlobPart], { type: 'application/zip' });
}

export const packName = (skin: Skin): string => `${skin.id}${skin.version ? `-${skin.version.replace(/[^A-Za-z0-9._-]+/g, '_')}` : ''}.zip`;
