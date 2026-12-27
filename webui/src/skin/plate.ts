import { dataUrl, paint, round } from './draw';
import type { SkinPlate } from './spec';

/**
 * 自带图形作为元件的外形。四边各有一段不拉伸，其余随元件的大小伸缩；元件太小、放不下两侧不拉伸的部分时，按比例缩小。
 * App 的 skin_painter.dart 使用相同的换算。
 */

type Point = readonly [x: number, y: number];

/** 曲线换成折线；[scale] 为一单位对应的像素数，每段约三像素。 */
export function flatten(path: string, scale: number): Point[][] {
  const contours: Point[][] = [];
  for (const [, command, rest] of path.matchAll(/([MLQCZ])([^MLQCZ]*)/g)) {
    const numbers = (rest.match(/-?\d+/g) ?? []).map(Number), points = Array.from({ length: numbers.length / 2 }, (_, i): Point => [numbers[i * 2], numbers[i * 2 + 1]]);
    if (command === 'M') { contours.push([points[0]]); continue; }
    const contour = contours[contours.length - 1];
    if (command === 'L') contour.push(points[0]);
    else if (command !== 'Z') {
      const hull = [contour[contour.length - 1], ...points];
      const length = hull.slice(1).reduce((sum, [x, y], i) => sum + Math.hypot(x - hull[i][0], y - hull[i][1]), 0) * scale;
      const steps = Math.min(16, Math.max(2, Math.ceil(length / 3)));
      for (let step = 1; step <= steps; step++) contour.push(bezier(hull, step / steps));
    }
  }
  return contours.filter((contour) => contour.length > 2);
}
function bezier(points: readonly Point[], t: number): Point {
  let list = points;
  while (list.length > 1) list = list.slice(1).map(([x, y], i) => [list[i][0] + (x - list[i][0]) * t, list[i][1] + (y - list[i][1]) * t] as const);
  return list[0];
}

/** 两侧不拉伸的长度；合计超过图形原本的长度时按比例缩小。 */
const fit = (near: number, far: number, whole: number): [number, number] => {
  const ratio = Math.min(1, whole / Math.max(1e-6, near + far));
  return [near * ratio, far * ratio];
};

/** 图形上的一个坐标在元件上的位置。 */
function axis(value: number, whole: number, near: number, far: number): string {
  const share = (length: number) => `${round((length / (near + far)) * 100)}%`, both = near + far > 0;
  if (value <= 0) return '0';
  if (value >= whole) return '100%';
  if (value <= near) return `min(${round(value)}px,${share(value)})`;
  if (value >= whole - far) return `max(100% - ${round(whole - value)}px,100% - ${share(whole - value)})`;
  const part = (value - near) / (whole - near - far), middle = `${round(part * 100)}% + ${round(near - part * (near + far))}px`;
  return !both ? `${round(part * 100)}%` : `${part > near / (near + far) ? 'max' : 'min'}(${middle},${share(near)})`;
}

/** 裁切用的多边形。有多圈轮廓时以零宽的线相连。 */
export function platePolygon({ figure, height, slice: [top, right, bottom, left] }: SkinPlate): string {
  const scale = height / 1000, width = figure.width * scale, [l, r] = fit(left, right, width), [t, b] = fit(top, bottom, height);
  const contours = flatten(figure.path, scale), start = contours.map((contour) => contour[0]);
  const points = contours.length ? [...contours.flatMap((contour) => [...contour, contour[0]]), ...start.slice(0, -1).reverse()] : [];
  const list = points.map(([x, y]) => `${axis(x * scale, width, l, r)} ${axis(y * scale, height, t, b)}`);
  return list.length ? `polygon(${list.filter((point, i) => point !== list[i - 1]).join(',')})` : 'none';
}

/** 沿外形的描边。线条有一半在外形以外，由裁切去掉，因此画成两倍粗。 */
export function plateBorder({ figure, height, slice }: SkinPlate, color: string, width: number): string {
  const scale = height / 1000, wide = round(figure.width * scale), [l, r] = fit(slice[3], slice[1], wide), [t, b] = fit(slice[0], slice[2], height);
  const sides = [t, r, b, l].map(round);
  const image = dataUrl(`<svg xmlns='http://www.w3.org/2000/svg' width='${wide}' height='${height}'><path d='${figure.path}' transform='scale(${scale})' fill='none' ${paint('stroke', color)} stroke-width='${round((width * 2) / scale)}'/></svg>`);
  return `${image} ${sides.join(' ')} fill / ${sides.map((side) => `${side}px`).join(' ')} stretch`;
}
