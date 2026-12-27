import { createContext, useContext } from 'react';
import { type ActiveSkin, useActiveSkin } from './active';

/** 需要元件配合绘制的部分；其余外观都在样式表里。 */
export type SkinExtras = Pick<ActiveSkin, 'signs' | 'signLabel' | 'words' | 'dialogBody' | 'loader' | 'frame' | 'sweep' | 'sweepInk' | 'sweepFace' | 'symbols' | 'brandFont' | 'breadcrumbFont'>;

/** 编辑器的预览使用编辑中的皮肤，而不是当前启用的皮肤。 */
export const PreviewExtras = createContext<SkinExtras | null>(null);

export function useSkinExtra<T>(pick: (extras: SkinExtras) => T): T | undefined {
  const preview = useContext(PreviewExtras), active = useActiveSkin((state) => (state.skin ? pick(state.skin) : undefined));
  return preview ? pick(preview) : active;
}
