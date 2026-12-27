import { create } from 'zustand';
import type { SkinFigure, SkinGlyphs } from './assets';
import type { PageNameMark, SkinEffects } from './compile';
import { STORAGE } from './product';
import type { SkinLabel, SkinMode } from './spec';

/**
 * 当前启用的皮肤。保存的是编译好的样式：index.html 在首次绘制前直接写入页面，
 * 刷新时不会先闪过默认外观。没有启用皮肤时，这里什么都不做。
 */
export const SKIN_STORAGE_KEY = STORAGE.skin;
export interface NavFont { glyphs: SkinGlyphs; upper?: boolean; italic?: boolean; spacing?: number }
export const SKIN_STYLE_ID = 'dn-skin';

export interface ActiveSkin {
  brandFont?: NavFont;
  breadcrumbFont?: NavFont;
  id: string; modes: SkinMode[]; css: string;
  /** 页首里显示页面英文名称的装饰文字。 */
  names?: PageNameMark[];
  /** 动态背景；motion 表示皮肤含有可以停止的特效。 */
  effects?: SkinEffects;
  motion?: boolean;
  /** 切换页面的过场，全长的秒数。 */
  sweep?: number;
  /** 过场里页面名称的颜色，没有时为白色。 */
  sweepInk?: string;
  /** 页面名称使用的自带字体。 */
  sweepFace?: SkinGlyphs;
  /** 皮肤提供的标记。 */
  signs?: ('new' | 'alert')[];
  /** “有新版本”标记的文字，没有时为 NEW!。 */
  signLabel?: SkinLabel;
  /** 代替标记默认样子的自带图形。 */
  symbols?: Partial<Record<'new' | 'alert', SkinFigure>>;
  /** 登录卡片有外框，text 为压印的文字。 */
  frame?: { text: string; face?: SkinGlyphs };
  /** 主按钮带有流动的英文；使用自带字体时为它的字形。 */
  words?: true | SkinGlyphs;
  /** 对话框内容区有自己的底。 */
  dialogBody?: boolean;
  /** 逐个字母升起的载入文字。 */
  loader?: SkinLabel;
  /** 自制皮肤的图片，与样式分开存放。 */
  images?: string;
}

function read(): ActiveSkin | null {
  try {
    const value = JSON.parse(localStorage.getItem(SKIN_STORAGE_KEY) ?? 'null') as Partial<ActiveSkin> | null;
    return typeof value?.id === 'string' && typeof value.css === 'string' && Array.isArray(value.modes) ? value as ActiveSkin : null;
  } catch { return null; }
}

function paint(skin: ActiveSkin | null): void {
  const css = skin && [skin.images, skin.css].filter(Boolean).join('');
  let style = document.getElementById(SKIN_STYLE_ID);
  if (css === null) { style?.remove(); return; }
  if (!style) {
    style = document.createElement('style');
    style.id = SKIN_STYLE_ID;
    document.head.appendChild(style);
  }
  if (style.textContent !== css) style.textContent = css;
}

/** 图片较多时可能超出浏览器存储的上限：先不存图片，下次打开后再补上。仍然无法写入时，皮肤只在本次打开期间生效。 */
function remember(skin: ActiveSkin | null): void {
  for (const value of skin?.images ? [skin, { ...skin, images: undefined }] : [skin]) {
    try {
      if (value) localStorage.setItem(SKIN_STORAGE_KEY, JSON.stringify(value)); else localStorage.removeItem(SKIN_STORAGE_KEY);
      return;
    } catch { /* 换下一种 */ }
  }
}

export const useActiveSkin = create<{ skin: ActiveSkin | null; set: (skin: ActiveSkin | null) => void }>()((set) => ({
  skin: read(),
  set: (skin) => {
    remember(skin);
    paint(skin);
    set({ skin });
  },
}));

/** 只提供一种明暗的皮肤会固定面板的明暗模式。 */
export const lockedMode = (skin: ActiveSkin | null): SkinMode | null => (skin?.modes.length === 1 ? skin.modes[0] : null);
export const useLockedMode = (): SkinMode | null => useActiveSkin((state) => lockedMode(state.skin));

export async function compileById(id: string): Promise<ActiveSkin | null> {
  if (id.startsWith('user:')) return (await import('./library')).compileSaved(id.slice('user:'.length));
  return (await import('./builtin')).compileBuiltin(id);
}

/** 面板更新后编译结果可能不同；启动后重新编译一次，有变化才替换。 */
export async function refreshActiveSkin(): Promise<void> {
  const current = useActiveSkin.getState().skin;
  if (!current) return;
  let next: ActiveSkin | null;
  // 读取失败（例如浏览器暂时不允许访问存储）时保留现有外观。
  try { next = await compileById(current.id); } catch { return; }
  if (useActiveSkin.getState().skin !== current) return;
  if (!next || JSON.stringify(next) !== JSON.stringify(current)) useActiveSkin.getState().set(next);
}
