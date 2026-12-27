import { useEffect } from 'react';
import { create } from 'zustand';
import { refreshActiveSkin, useLockedMode } from '@/skin/active';
import { syncSkinPulses } from '@/skin/motion';
import { trackPointer } from '@/skin/pointer';

const KEY = 'catofficial.theme';
const prefersDark = () => window.matchMedia('(prefers-color-scheme: dark)').matches;
/** 深浅色跟随上次的选择，没有选择过时跟随系统。index.html 在首次绘制前也按同样的规则设置。 */
function initial(): boolean {
  try {
    const saved = localStorage.getItem(KEY);
    if (saved) return saved === 'dark';
  } catch { /* 读不到存储时跟随系统 */ }
  return prefersDark();
}

const usePreference = create<{ dark: boolean; toggle: () => void }>()((set, get) => ({
  dark: initial(),
  toggle: () => {
    const dark = !get().dark;
    try { localStorage.setItem(KEY, dark ? 'dark' : 'light'); } catch { /* 只在本次打开期间生效 */ }
    set({ dark });
  },
}));

/** 当前的深浅色。locked 表示启用中的皮肤只提供这一种，不能切换。 */
export function useTheme() {
  const { dark, toggle } = usePreference(), locked = useLockedMode();
  return { dark: locked ? locked === 'dark' : dark, locked, toggle };
}

/** 把深浅色写到网页根元素，并启用皮肤需要的监听。只在应用最外层使用一次。 */
export function useDocumentTheme(): void {
  const { dark } = useTheme();
  useEffect(() => { document.documentElement.classList.toggle('dark', dark); }, [dark]);
  useEffect(() => { void refreshActiveSkin(); }, []);
  useEffect(() => syncSkinPulses(document), []);
  useEffect(() => trackPointer(document), []);
}
