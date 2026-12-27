import { useActiveSkin } from './active';
import type { PageNameMark } from './compile';
import { PAGE_NAMES } from './product';
import { useDraw } from './use-draw';

export function pageName(path: string): string {
  for (let at = path; at.length > 1; at = at.slice(0, at.lastIndexOf('/'))) if (PAGE_NAMES[at]) return PAGE_NAMES[at];
  return PAGE_NAMES['/'];
}

type Draw = typeof import('./draw');

/** 皮肤在页首使用页面名称时，返回写在页首元件上的变量；否则不返回任何内容。 */
export function usePageNameStyle(): Record<string, string> | undefined {
  const marks = useActiveSkin((state) => state.skin?.names);
  const draw = useDraw(!!marks?.length);
  if (!marks?.length || !draw) return undefined;
  return pageNameStyle(marks, pageName(location.hash.slice(1).split('?')[0]), draw);
}

export function pageNameStyle(marks: readonly PageNameMark[], name: string, draw: Draw): Record<string, string> {
  return Object.fromEntries(marks.flatMap(({ variable, mark }) => {
    const index = mark.kind === 'index', [image, , size] = index ? draw.indexLayer(mark, name) : draw.textLayer(mark, name), width = size.split(' ')[0];
    const separate = index || draw.separatePageName(mark);
    const span = separate ? draw.INDEX_SPAN : draw.PAGE_NAME_SPAN, height = draw.pageNameHeight(mark);
    return [[variable, image], [`${variable}-size`, `min(${width},${span}%) auto`], ...(separate ? [[`${variable}-width`, width]] : []),
      // 宽度受限时按比例缩小，高度也按同样的比例减少。
      [`${variable}-height`, `min(${height}px,${draw.round((span * height) / Number.parseFloat(width))}vw)`]];
  }));
}
