import { useEffect, useRef } from 'react';
import { useSkinExtra } from '@/skin/extras';

/** 底的边缘与对话框边缘、标题、按钮的距离。 */
const SIDE = 12, GAP = 12;

/**
 * 对话框内容区的底：从标题下方到按钮上方。只绘制底色，不改变对话框的结构；
 * 内容本身仍由各个对话框自行排版，因此这里按标题与按钮的实际位置摆放。
 */
export function DialogPanel() {
  const wanted = useSkinExtra((extras) => extras.dialogBody);
  return wanted ? <Panel /> : null;
}

function Panel() {
  const ref = useRef<HTMLDivElement>(null);
  useEffect(() => {
    const panel = ref.current, dialog = panel?.parentElement;
    if (!panel || !dialog) return;
    const own = (name: string) => Array.from(dialog.querySelectorAll<HTMLElement>(`[data-dialog-${name}]`)).filter((node) => node.closest('[role="dialog"],[role="alertdialog"],[data-dialog-sample]') === dialog);
    const place = () => {
      const style = getComputedStyle(dialog), frame = dialog.getBoundingClientRect(), pad = Number.parseFloat(style.paddingLeft);
      // 没有内距的对话框由内容自己铺满。
      if (pad < SIDE) { panel.style.display = 'none'; return; }
      // 打开时的缩放动画会影响量到的位置，换算回实际尺寸。
      const scale = dialog.offsetWidth ? frame.width / dialog.offsetWidth : 1, origin = frame.top + dialog.clientTop * scale;
      const at = (y: number) => (y - origin) / (scale || 1) + dialog.scrollTop;
      const title = own('title')[0], footer = own('footer').pop();
      const heading = title && title.offsetWidth > 1 ? title.getBoundingClientRect() : null, actions = footer?.offsetHeight ? footer.getBoundingClientRect() : null;
      const inside = Array.from(dialog.children).filter((node) => node !== panel && !node.hasAttribute('data-skin-backdrop') && getComputedStyle(node).position !== 'absolute');
      const end = Math.max(0, ...inside.map((node) => at(node.getBoundingClientRect().bottom)));
      const top = heading ? at(heading.bottom) + GAP : SIDE, bottom = actions ? at(actions.top) - GAP : end + GAP;
      panel.style.display = bottom - top < 24 ? 'none' : '';
      panel.style.top = `${top}px`;
      panel.style.height = `${bottom - top}px`;
      panel.style.insetInline = `${SIDE}px`;
    };
    const sizes = new ResizeObserver(place);
    const watch = () => {
      sizes.disconnect();
      for (const node of [dialog, ...dialog.children, ...own('title'), ...own('footer'), ...own('header')]) if (node !== panel) sizes.observe(node);
      place();
    };
    const nodes = new MutationObserver(watch);
    dialog.setAttribute('data-dialog-panel', '');
    nodes.observe(dialog, { childList: true });
    watch();
    return () => { sizes.disconnect(); nodes.disconnect(); dialog.removeAttribute('data-dialog-panel'); };
  }, []);
  return <div ref={ref} aria-hidden="true" data-skin="dialog.body" className="pointer-events-none absolute -z-10" />;
}
