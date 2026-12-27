/**
 * 让控制台撑到页面底部，页面不会因此出现滚动条；空间不足时由 CSS 的最小高度决定。
 * 上方内容增减、换行，以及窗口大小变化后会重新计算。[onResize] 在尺寸改变后调用，用来重排终端。返回停止函数。
 */
export function fillViewport(box: HTMLElement, onResize: () => void): () => void {
  const main = box.closest('main'), content = box.closest('.v2-card-content');
  if (!main?.firstElementChild || !content?.parentElement) return () => {};
  const card = content.parentElement, px = (value: string) => parseFloat(value) || 0;
  let timer = 0, last = '';
  const layout = () => {
    const area = main.getBoundingClientRect(), { top, bottom } = box.getBoundingClientRect();
    // 控制台下方还有外框、提示与页面边距。
    const below = content.getBoundingClientRect().bottom - bottom + px(getComputedStyle(card).borderBottomWidth) + px(getComputedStyle(main).paddingBottom);
    box.style.height = `${Math.max(0, Math.floor(area.bottom - below - top - main.scrollTop))}px`;
    const size = `${box.clientWidth}x${box.clientHeight}`;
    if (size === last) return;
    last = size;
    onResize();
  };
  const observer = new ResizeObserver(() => {
    window.clearTimeout(timer);
    timer = window.setTimeout(layout, 120);
  });
  observer.observe(main);
  observer.observe(main.firstElementChild);
  return () => {
    window.clearTimeout(timer);
    observer.disconnect();
  };
}
