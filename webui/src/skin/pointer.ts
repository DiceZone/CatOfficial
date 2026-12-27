/** 用键盘移动焦点时使用的按键。 */
const MOVES = new Set(['Tab', 'ArrowUp', 'ArrowDown', 'ArrowLeft', 'ArrowRight', 'Home', 'End', 'PageUp', 'PageDown']);

/**
 * 点按之后在根元素写入 data-pointer，用键盘移动时移除。
 * 点按之后再按任意键（例如截图的快捷键），浏览器也会显示焦点框；皮肤的样式依此只在真正用键盘移动时显示。
 */
export function trackPointer(page: Document): () => void {
  const root = page.documentElement;
  const down = () => root.toggleAttribute('data-pointer', true);
  const key = (event: KeyboardEvent) => { if (MOVES.has(event.key) && !event.altKey && !event.metaKey) root.removeAttribute('data-pointer'); };
  page.addEventListener('pointerdown', down, true);
  page.addEventListener('keydown', key, true);
  return () => { page.removeEventListener('pointerdown', down, true); page.removeEventListener('keydown', key, true); };
}
