/** 颜色在内部一律写成 #RRGGBBAA，两端比较与拼接时不必再判断长短。 */

export type Rgba = [number, number, number, number];

export const toHex = ([r, g, b, a]: Rgba): string =>
  `#${[r, g, b, a].map((part) => Math.round(part).toString(16).padStart(2, '0')).join('')}`.toUpperCase();

export const parseHex = (hex: string): Rgba => {
  const full = hex.length === 7 ? `${hex}FF` : hex;
  return [1, 3, 5, 7].map((at) => Number.parseInt(full.slice(at, at + 2), 16)) as Rgba;
};

export const isHex = (value: unknown): value is string =>
  typeof value === 'string' && /^#(?:[0-9a-f]{6}|[0-9a-f]{8})$/i.test(value);

/** 按比例把 a 混向 b；ratio 为 b 所占比例。 */
export const mix = (a: string, b: string, ratio: number): string => {
  const from = parseHex(a), to = parseHex(b);
  return toHex(from.map((part, i) => part + (to[i] - part) * ratio) as Rgba);
};

/** 半透明颜色叠在不透明底色上的结果。 */
export const flatten = (top: string, base: string): string => {
  const [r, g, b, a] = parseHex(top), under = parseHex(base), alpha = a / 255;
  return toHex([r, g, b].map((part, i) => part * alpha + under[i] * (1 - alpha)).concat(255) as Rgba);
};

export const luminance = (hex: string): number => {
  const [r, g, b] = parseHex(hex).slice(0, 3).map((part) => {
    const c = part / 255;
    return c <= 0.03928 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4;
  });
  return 0.2126 * r + 0.7152 * g + 0.0722 * b;
};

/** WCAG 对比度，1 到 21。 */
export const contrast = (a: string, b: string): number => {
  const [high, low] = [luminance(a), luminance(b)].sort((x, y) => y - x);
  return (high + 0.05) / (low + 0.05);
};
