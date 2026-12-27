import { useLayoutEffect, useRef } from 'react';
import { NavText } from '@/components/skin/nav-text';
import { useSkinExtra } from '@/skin/extras';

/** 图标与字样。[nav] 用在侧栏、顶栏与菜单，外观由皮肤的 brand 决定；其他位置只跟随配色。 */
export function Brand({ compact = false, nav = false }: { compact?: boolean; nav?: boolean }) {
  if (!nav) return (
    <span className="flex items-center gap-2 overflow-hidden">
      <img src="./favicon.svg" alt="" className="h-7 w-7 shrink-0" />
      <span className="v2-wordmark text-foreground">Cat<span className="text-primary">Official</span></span>
    </span>
  );
  return (
    <span className="flex min-w-0 items-center gap-2 overflow-hidden">
      <span data-skin="brand" className="relative block size-[var(--skin-logo-size,28px)] shrink-0">
        <img src="./favicon.svg" alt="" className="size-full" />
        <span aria-hidden="true" className="absolute inset-0"
          style={{ backgroundColor: 'var(--skin-logo-tint)', mask: 'url("./favicon.svg") center / contain no-repeat' }} />
      </span>
      {!compact && <Wordmark />}
    </span>
  );
}

function Wordmark() {
  const font = useSkinExtra((extras) => extras.brandFont);
  const ref = useRef<HTMLSpanElement>(null);
  // 皮肤可以更换字体与字号，放不下时整体缩小。
  useLayoutEffect(() => {
    const word = ref.current, slot = word?.parentElement;
    if (!word || !slot) return;
    const fit = () => {
      const ratio = slot.clientWidth / word.offsetWidth;
      word.style.transform = ratio > 0 && ratio < 1 ? `scale(${ratio})` : '';
    };
    fit();
    const observer = new ResizeObserver(fit);
    observer.observe(slot);
    observer.observe(word);
    return () => observer.disconnect();
  }, []);
  return <span className="block min-w-0 overflow-hidden">
    <span ref={ref} data-skin="brand" className="v2-wordmark w-max origin-left text-[color:var(--skin-bar-text,var(--foreground))]" role="img" aria-label="CatOfficial">
      <NavText text="Cat" font={font} /><span className="text-[color:var(--skin-nav-accent,var(--skin-bar-text,var(--primary-text,var(--primary))))]"><NavText text="Official" font={font} /></span>
    </span>
  </span>;
}
