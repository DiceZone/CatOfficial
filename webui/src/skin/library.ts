import type { ActiveSkin } from './active';
import { compileSkin, skinExtras } from './compile';
import { cleanCss } from './extra';
import { checkSource, type SkinSource } from './pack';
import { STORAGE } from './product';
import type { Skin } from './spec';

/** 导入或自制的皮肤，保存在当前浏览器。 */
export interface SavedSkin extends SkinSource { id: string; updated: number }

/** 与内置皮肤区分：启用时 id 前面加上这个前缀。 */
export const USER_PREFIX = 'user:';

function open(): Promise<IDBDatabase> {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(STORAGE.library, 1);
    request.onupgradeneeded = () => request.result.createObjectStore('skins', { keyPath: 'id' });
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
    request.onblocked = () => reject(new Error('blocked'));
  });
}
async function run<T>(mode: IDBTransactionMode, work: (store: IDBObjectStore) => IDBRequest<T>): Promise<T> {
  const database = await open();
  try {
    return await new Promise<T>((resolve, reject) => {
      const transaction = database.transaction('skins', mode), request = work(transaction.objectStore('skins'));
      transaction.oncomplete = () => resolve(request.result);
      transaction.onerror = transaction.onabort = () => reject(transaction.error);
    });
  } finally { database.close(); }
}

export const listSkins = async (): Promise<SavedSkin[]> => (await run<SavedSkin[]>('readonly', (store) => store.getAll())).sort((a, b) => a.updated - b.updated);
export const loadSkin = (id: string): Promise<SavedSkin | undefined> => run('readonly', (store) => store.get(id) as IDBRequest<SavedSkin | undefined>);
export const removeSkin = (id: string): Promise<unknown> => run('readwrite', (store) => store.delete(id));
export async function saveSkin(id: string, { manifest, images, css }: SkinSource): Promise<void> {
  await run('readwrite', (store) => store.put({ id, manifest, images, css, updated: Date.now() } satisfies SavedSkin));
}

/** 每张图片只写一次，其他地方引用变量；这样样式表不会因为同一张图片重复而变大。 */
export function compileSource(skin: Skin, { images, css }: SkinSource): { css: string; images: string; removed: string[]; motion: boolean } {
  const names = new Map(Object.keys(images).map((path, i) => [path, `--skin-image-${i}`]));
  const asset = (path: string) => (names.has(path) ? `var(${names.get(path)})` : 'none');
  const extra = cleanCss(css, asset);
  const pictures = [...names].map(([path, name]) => `${name}:url("${images[path]}")`).join(';');
  return { css: [compileSkin(skin, asset), extra.css].filter(Boolean).join('\n'), images: pictures && `:root{${pictures}}`, removed: extra.removed, motion: extra.moves || skinExtras(skin).motion };
}

export async function compileSaved(id: string): Promise<ActiveSkin | null> {
  const saved = await loadSkin(id), skin = saved && checkSource(saved).skin;
  if (!saved || !skin) return null;
  const { css, images, motion } = compileSource(skin, saved);
  return { id: USER_PREFIX + id, modes: skin.modes, css, ...skinExtras(skin), motion, ...(images ? { images } : {}) };
}
