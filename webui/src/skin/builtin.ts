import type { ActiveSkin } from './active';
import { compileSkin, skinExtras } from './compile';
import { toDataUrl, imageType, type SkinSource } from './pack';
import { parseSkin } from './parse';
import type { Skin } from './spec';

const manifests = import.meta.glob<unknown>('../../skins/*/skin.json', { eager: true, import: 'default' });
const images = import.meta.glob<string>('../../skins/*/images/*.{png,webp,jpg,jpeg}', { eager: true, import: 'default', query: '?url' });

/** 随面板附带的皮肤，按文件夹名称排列。 */
export const builtinSkins: Skin[] = Object.values(manifests)
  .map((manifest) => parseSkin(manifest).skin)
  .filter((skin): skin is Skin => !!skin);

export function compileBuiltin(id: string): ActiveSkin | null {
  const skin = builtinSkins.find((item) => item.id === id);
  if (!skin) return null;
  const url = (path: string) => (images[`../../skins/${id}/${path}`] ? `url(${JSON.stringify(images[`../../skins/${id}/${path}`])})` : 'none');
  return { id, modes: skin.modes, css: compileSkin(skin, url), ...skinExtras(skin) };
}

/** 内置皮肤的原始内容，用来导出或作为新皮肤的起点。 */
export async function builtinSource(id: string): Promise<SkinSource | null> {
  const manifest = Object.values(manifests).find((item) => (item as { id?: unknown }).id === id);
  if (!manifest) return null;
  const prefix = `../../skins/${id}/`;
  const files = await Promise.all(Object.entries(images).filter(([path]) => path.startsWith(prefix)).map(async ([path, url]) => {
    const bytes = new Uint8Array(await (await fetch(url)).arrayBuffer());
    return [path.slice(prefix.length), toDataUrl(bytes, imageType(bytes) ?? 'image/png')] as const;
  }));
  return { manifest: manifest as Record<string, unknown>, images: Object.fromEntries(files), css: '' };
}
