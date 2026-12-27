import type { CSSProperties, ReactNode } from 'react';
import { cn } from '@/lib/utils';
import { useSkinExtra } from '@/skin/extras';
import { useDraw } from '@/skin/use-draw';

/**
 * “有新版本”与“需要留意”的标记。皮肤没有提供时显示 [children]，即面板默认的图标。
 * 皮肤提供的文字标记叠在所在元件的左上方，不占位置；所在元件要设为 relative，[className] 只用于调整它的位置。
 */
export function SkinSign({ kind, className, children }: { kind: 'new' | 'alert'; className?: string; children: ReactNode }) {
  const wanted = !!useSkinExtra((extras) => extras.signs)?.includes(kind), label = useSkinExtra((extras) => extras.signLabel), symbol = useSkinExtra((extras) => extras.symbols)?.[kind], draw = useDraw(wanted && !symbol);
  if (wanted && symbol) {
    // 线条图形以线条的颜色显示，不另外描边。
    const look = symbol.line ? { fill: 'none', stroke: 'currentColor', strokeWidth: symbol.line, strokeLinecap: 'round', strokeLinejoin: 'round' } as const
      : { fill: 'currentColor', stroke: 'var(--dn-sign-line)', strokeWidth: 'calc(var(--dn-sign-width)*2)', strokeLinejoin: 'round', vectorEffect: 'non-scaling-stroke', style: { paintOrder: 'stroke' } } as const;
    return <svg aria-hidden="true" data-skin={`sign.${kind}`} viewBox={`0 0 ${symbol.width} 1000`} className={cn('overflow-visible [&_:is(g,path)]:origin-bottom [&_:is(g,path)]:[transform-box:fill-box]',
      kind === 'new' ? 'pointer-events-none absolute -left-2 -top-1 h-3 w-auto' : 'shrink-0', className)}><g color="var(--dn-sign)"><path d={symbol.path} {...look} /></g></svg>;
  }
  if (!draw) return children;
  if (kind === 'new') {
    const { width, letters } = draw.newSign(label), order = (i: number) => ({ '--i': i }) as CSSProperties;
    return <svg aria-hidden="true" data-skin="sign.new" viewBox={`0 0 ${width} 100`} className={cn('pointer-events-none absolute -left-2 -top-1 h-3 w-auto overflow-visible [&_path]:origin-bottom [&_path]:[transform-box:fill-box]', className)}>
      <g fill="none" stroke="var(--dn-sign-line)" strokeWidth="calc(var(--dn-sign-width)*2)" strokeLinejoin="round">{letters.map((path, i) => <path key={i} d={path} style={order(i)} vectorEffect="non-scaling-stroke" />)}</g>
      <g fill="currentColor" color="var(--dn-sign)">{letters.map((path, i) => <path key={i} d={path} style={order(i)} />)}</g>
    </svg>;
  }
  const { body, bar, dot } = draw.alertSign;
  return <svg aria-hidden="true" data-skin="sign.alert" viewBox="0 0 1000 900" className={cn('shrink-0 overflow-visible [&_g]:origin-bottom [&_g]:[transform-box:fill-box]', className)}>
    <g><path d={body} fill="var(--dn-sign)" stroke="var(--dn-sign-line)" strokeWidth="calc(var(--dn-sign-width)*2)" strokeLinejoin="round" vectorEffect="non-scaling-stroke" style={{ paintOrder: 'stroke' }} />
      <g fill="var(--dn-sign-line)"><path d={bar} /><path d={dot} /></g></g>
  </svg>;
}
