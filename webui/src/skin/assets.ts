import { SKIN_PAGES, LOGIN_NAME, TEXT_CHARS } from './spec';

/**
 * 皮肤自带的图形与字体。保存的是轮廓而不是原来的文件：编辑器导入时转换一次，WebUI 与 App 直接绘制。
 * 轮廓的高度固定为 1000，只含整数、绝对坐标的 M、L、Q、C、Z，因此不会夹带脚本或外部网址。
 */
export interface SkinFigure {
  /** 高度为 1000 时的宽度。 */
  width: number;
  path: string;
  /** 线条图形的粗细；没有时为填满的图形。 */
  line?: number;
}
/** 大写字母的高度为 1000，基线在 1000。 */
export type SkinGlyphs = Record<string, readonly [advance: number, path: string]>;

export const ASSET_LIMITS = { shapes: 48, shape: 16 << 10, fonts: 4, glyphs: 400, glyph: 12 << 10, total: 448 << 10, width: [20, 20000], advance: 20000 } as const;

const POINT = '-?\\d{1,5} -?\\d{1,5}';
const PATH = new RegExp(`^(?:M${POINT}(?:L${POINT}|Q${POINT} ${POINT}|C${POINT} ${POINT} ${POINT})*Z?)+$`);
const NAME = /^[\p{L}\p{N}][\p{L}\p{N}_-]{0,31}$/u;
export const isAssetName = (name: string): boolean => NAME.test(name);
/** “@名称”引用皮肤自带的图形或字体；不是这种写法时返回空字符串。 */
export const assetName = (value: unknown): string => (typeof value === 'string' && value[0] === '@' && isAssetName(value.slice(1)) ? value.slice(1) : '');

export interface SkinAssets { shapes: Map<string, SkinFigure>; fonts: Map<string, SkinGlyphs> }
type Raw = Record<string, unknown>;
const isObject = (value: unknown): value is Raw => !!value && typeof value === 'object' && !Array.isArray(value);

/** 读取 skin.json 的 shapes 与 fonts。有问题的一项会被忽略，其余照常使用。 */
export function readAssets(input: Raw, report: (path: string, code: string) => void): SkinAssets {
  const shapes = new Map<string, SkinFigure>(), fonts = new Map<string, SkinGlyphs>();
  let total = 0;
  const fits = (length: number) => { if (total + length > ASSET_LIMITS.total) return false; total += length; return true; };
  for (const [table, most, add] of [
    ['shapes', ASSET_LIMITS.shapes, (name: string, raw: unknown) => {
      const { width, path, line } = isObject(raw) ? raw : {} as Raw, [low, high] = ASSET_LIMITS.width;
      if (typeof width !== 'number' || !(width >= low && width <= high) || typeof path !== 'string' || path.length > ASSET_LIMITS.shape || !PATH.test(path)
        || (line !== undefined && !(typeof line === 'number' && line >= 1 && line <= 2000))) return 'value';
      if (!fits(path.length)) return 'asset_limit';
      shapes.set(name, { width: Math.round(width), path, ...(line === undefined ? {} : { line: Math.round(line as number) }) });
      return '';
    }],
    ['fonts', ASSET_LIMITS.fonts, (name: string, raw: unknown) => {
      const entries = Object.entries(isObject(raw) ? raw : {}), glyphs: Record<string, [number, string]> = {};
      if (!entries.length) return 'value';
      let size = 0;
      for (const [char, text] of entries) {
        // 每个字写成“宽度 轮廓”，空格等没有轮廓的字只有宽度。
        const match = typeof text === 'string' && [...char].length === 1 && text.length <= ASSET_LIMITS.glyph ? /^(\d{1,5})(?: (M.+))?$/.exec(text) : null;
        if (!match || Number(match[1]) > ASSET_LIMITS.advance || (match[2] && !PATH.test(match[2]))) return 'value';
        glyphs[char] = [Number(match[1]), match[2] ?? ''];
        size += match[2]?.length ?? 0;
      }
      if (entries.length > ASSET_LIMITS.glyphs || !fits(size)) return 'asset_limit';
      fonts.set(name, glyphs);
      return '';
    }],
  ] as const) {
    const raw = input[table];
    if (raw === undefined) continue;
    if (!isObject(raw)) { report(table, 'value'); continue; }
    for (const [name, value] of Object.entries(raw)) {
      const problem = !isAssetName(name) ? 'value' : { shapes, fonts }[table].size >= most ? 'asset_limit' : add(name, value);
      if (problem) report(`${table}.${name}`, problem);
    }
  }
  return { shapes, fonts };
}

/** 页面名称与页码会用到的字。 */
export const PAGE_CHARS = [...new Set(`${SKIN_PAGES.join('')}${LOGIN_NAME}0123456789`)].join('');

/** 只留下用得到的字，保存启用中的皮肤时不必带上整套字体。 */
export function subset<T extends string>(face: T | SkinGlyphs, text: string): T | SkinGlyphs {
  return typeof face === 'string' ? face : Object.fromEntries([...new Set(text)].filter((char) => char in face).map((char) => [char, face[char]]));
}

/** 字体里有的字原样保留；其余转成大写，并去掉没有字形的字符。 */
export function drawableText(value: string, face?: string | SkinGlyphs, most = Number.POSITIVE_INFINITY): string {
  const own = typeof face === 'object' ? face : {};
  const kept = [...value].flatMap((char) => (char in own ? [char] : [...char.toUpperCase()].filter((upper) => TEXT_CHARS.includes(upper))));
  return [...kept.join('').replace(/ +/g, ' ').trim()].slice(0, most).join('').trim();
}

/** 图形与字体在 skin.json 里被引用的名称。 */
export function usedAssets(manifest: Raw): { shapes: Set<string>; fonts: Set<string> } {
  const used = { shapes: new Set<string>(), fonts: new Set<string>() };
  const walk = (value: unknown, key: string) => {
    if (typeof value === 'string') { const name = assetName(value); if (name) used[key === 'face' ? 'fonts' : 'shapes'].add(name); }
    else if (Array.isArray(value)) for (const item of value) walk(item, key);
    else if (isObject(value)) for (const [name, item] of Object.entries(value)) walk(item, name);
  };
  walk(manifest.parts, '');
  return used;
}
