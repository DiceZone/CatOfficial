import type { CSSProperties } from 'react';
import { useSkinExtra } from '@/skin/extras';
import { useDraw } from '@/skin/use-draw';

/** 逐个字母升起再退场的载入文字。皮肤没有使用这种动画时不显示任何内容。样式见 compile.ts 的 riseRules。 */
export function SkinLoader() {
  const look = useSkinExtra((extras) => extras.loader), draw = useDraw(!!look);
  if (!look || !draw) return null;
  const { width, height, stroke, paths } = draw.loaderLetters(look), paint = stroke ? { fill: 'none', stroke: 'currentColor', strokeWidth: stroke } : { fill: 'currentColor' };
  return <svg aria-hidden="true" data-loader="" width={width} height={height} {...paint}>{paths.map((path, i) => <path key={i} d={path} style={{ '--i': i } as CSSProperties} />)}</svg>;
}
