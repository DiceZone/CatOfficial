import shapes from '../../skins/shapes.json';
import type { SkinFigure, SkinGlyphs } from './assets';
import { parseHex } from './color';
import { PAGES } from './product';
import { type FACES, HALFTONE_ROWS, LOGIN_NAME, SIGN_LABEL, type SkinEffect, type SkinFace, type SkinIndexMark, type SkinLabel, type SkinMark, type SkinShapeMark, type SkinTextMark, type SkinTexture, type Spot } from './spec';

/** 样式表里的一层背景：图片、位置、大小、重复方式。 */
export type Layer = [image: string, position: string, size: string, repeat: string];

export const round = (value: number): number => Math.round(value * 1000) / 1000;
const round1 = (value: number): number => Math.round(value * 10) / 10;
export const dataUrl = (svg: string): string => `url("data:image/svg+xml,${encodeURIComponent(svg).replace(/'/g, '%27')}")`;
export const paint = (attribute: 'fill' | 'stroke', hex: string): string => {
  const [, , , alpha] = parseHex(hex);
  return `${attribute}='${hex.slice(0, 7)}'${alpha === 255 ? '' : ` ${attribute}-opacity='${round(alpha / 255)}'`}`;
};
const svg = (width: number, height: number, body: string, box = ''): string =>
  dataUrl(`<svg xmlns='http://www.w3.org/2000/svg' width='${width}' height='${height}'${box}>${body}</svg>`);

/** line 是细线字母，只有中心线，需要描边；页码组合里的编号也使用它。 */
const GLYPHS = { bold: shapes.glyphs, mono: shapes.mono, line: shapes.line } as unknown as Record<(typeof FACES)[number], SkinGlyphs>;
/** 斜体的倾斜程度，约 10 度。 */
const SLANT = 0.18;

/** 从所在角或所在边量起的位置，居中的方向为偏移。负数会超出元件，由元件自身裁切。 */
const place = (at: Spot, x: number, y: number): string => {
  const axis = (far: boolean, middle: boolean, offset: number) => (far ? `calc(100% - ${round(offset)}px)` : middle ? `calc(50% + ${round(offset)}px)` : `${round(offset)}px`);
  return `${axis(/^(?:[tb]r|right)$/.test(at), across(at), x)} ${axis(at.startsWith('b'), down(at), y)}`;
};
/** 横向、纵向是否居中。 */
const across = (at: Spot): boolean => at === 'top' || at === 'center' || at === 'bottom';
const down = (at: Spot): boolean => at === 'left' || at === 'center' || at === 'right';

/** 一行字母的轮廓与宽度；size 为大写字母的高度。 */
function letters(content: string, { face, size, stretch, spacing, slant = 0, x: left, y: top }: {
  face: SkinFace; size: number; stretch: number; spacing: number; slant?: number; x: number; y: number;
}): [path: string, width: number] {
  const scale = size / 1000, glyphs = typeof face === 'string' ? GLYPHS[face] : face;
  let x = 0, path = '';
  for (const char of content) {
    // 自带的字体没有的字使用附带的粗体。
    const [advance, outline] = glyphs[char] ?? GLYPHS.bold[char] ?? [0, ''];
    path += outline.replace(/(-?\d+) (-?\d+)/g, (_, px: string, py: string) =>
      `${round1(left + x + (Number(px) * stretch + (1000 - Number(py)) * slant) * scale)} ${round1(top + Number(py) * scale)}`);
    x += advance * stretch * scale + spacing * size;
  }
  return [path, Math.max(0, x - spacing * size)];
}

/** 会画到基线以下的字符。 */
const DESCENDS = /[()/[\]_|Q%&?,;@$gjpqy{}]/;
/** 一行文字超出大写字母上下边缘的高度，以字高为单位。自带字体里的汉字与带声调的字母会超出较多。App 的 skin_glyphs.dart 使用相同的算法。 */
function overhang(content: string, face: SkinFace): number {
  let most = DESCENDS.test(content) ? 0.25 : 0;
  if (typeof face === 'object') for (const char of new Set(content)) for (const [, y] of (face[char]?.[1] ?? '').matchAll(/-?\d+ (-?\d+)/g)) most = Math.max(most, -Number(y) / 1000, Number(y) / 1000 - 1);
  return most;
}
/** 自带图形的一条轮廓；[scale] 为一单位对应的像素数，[outline] 为描边的像素数。 */
const figurePath = ({ path, line }: SkinFigure, color: string, scale: number, outline = 0): string => {
  const width = outline ? round(outline / scale) : line;
  return `<path d='${path}' ${width ? `fill='none' ${paint('stroke', color)} stroke-width='${width}' stroke-linecap='round' stroke-linejoin='round'` : `${paint('fill', color)} fill-rule='nonzero'`}/>`;
};
/** 旋转后占用的宽度与高度，[size] 为图形的高度。App 的 skin_painter.dart 使用相同的算法。 */
function extent({ width }: SkinFigure, size: number, rotate: number): [width: number, height: number] {
  const turn = (rotate * Math.PI) / 180, sin = Math.abs(Math.sin(turn)), cos = Math.abs(Math.cos(turn)), wide = (width * size) / 1000;
  return [round(wide * cos + size * sin), round(wide * sin + size * cos)];
}
/** 以 (x, y) 为中心绘制。 */
const figureAt = (figure: SkinFigure, size: number, rotate: number, x: number, y: number): string =>
  `translate(${round(x)} ${round(y)})${rotate ? ` rotate(${rotate})` : ''} scale(${round4(size / 1000)}) translate(${-figure.width / 2} -500)`;
const round4 = (value: number): number => Math.round(value * 1e5) / 1e5;

/** 放在元件上的自带图形。 */
export function shapeLayer({ figure, at, size, color, outline, rotate, x, y }: SkinShapeMark): Layer {
  // 描边有一半画在轮廓以外；另外留出一像素，边缘不会被切平。
  const [wide, high] = extent(figure, size, rotate), margin = Math.ceil(outline / 2) + 1, width = Math.ceil(wide) + margin * 2, height = Math.ceil(high) + margin * 2;
  const [gapX, gapY] = [(width - wide) / 2, (height - high) / 2];
  return [svg(width, height, `<g transform='${figureAt(figure, size, rotate, width / 2, height / 2)}'>${figurePath(figure, color, size / 1000, outline)}</g>`),
    place(at, across(at) ? x : x - gapX, down(at) ? y : y - gapY), `${width}px ${height}px`, 'no-repeat'];
}

/** 重复排列的自带图形，一块图案的宽度与高度。App 的 skin_painter.dart 使用相同的排列。 */
export function shapeTile({ figure, size, gap, rotate, stagger }: Extract<SkinTexture, { kind: 'shape' }>): [width: number, height: number] {
  const [wide, high] = extent(figure, size, rotate);
  return [Math.max(2, Math.round(wide + gap)), Math.max(2, Math.round(high + gap)) * (stagger ? 2 : 1)];
}
export function shapeTexture(texture: Extract<SkinTexture, { kind: 'shape' }>): Layer {
  const { figure, size, rotate, stagger, color } = texture, [width, height] = shapeTile(texture), row = stagger ? height / 2 : height;
  // 错开的一行跨过图案的左右两侧，各画一次。
  const spots = [[width / 2, row / 2], ...(stagger ? [[0, row * 1.5], [width, row * 1.5]] : [])];
  const body = `<defs><g id='f'>${figurePath(figure, color, size / 1000)}</g></defs>${spots.map(([x, y]) => `<use href='#f' transform='${figureAt(figure, size, rotate, x, y)}'/>`).join('')}`;
  return [svg(width, height, body), '0 0', `${width}px ${height}px`, 'repeat'];
}

/** 只有外形的图片，用来遮住单色的底。 */
export const shapeMask = (figure: SkinFigure): string =>
  svg(figure.width, 1000, figurePath(figure, '#000000FF', 1), ` viewBox='0 0 ${figure.width} 1000'`);

/** 页面名称最多占页首宽度的比例，避免在窄屏上压住标题。 */
export const PAGE_NAME_SPAN = 62;
/** 页码组合颜色较实，在页首里最多占的比例；标题会为它让出位置。 */
export const INDEX_SPAN = 40;

/** 右上实色页名和页码一样需要留出独立空间。水印仍绘制在标题下方。 */
export const separatePageName = (mark: SkinTextMark | SkinIndexMark) =>
  mark.kind === 'index' ? mark.at.endsWith('r') : mark.at === 'tr' && parseHex(mark.color)[3] === 255;

/** 装饰文字。用字母轮廓绘制，不受系统字体影响；[content] 必须先经过 drawableText。 */
export function textLayer(mark: SkinTextMark, content: string): Layer {
  // 细线字母的线条粗细，默认约为字高的八分之一。
  const { size } = mark, outline = mark.outline || (mark.face === 'line' ? round(size * 0.12) : 0);
  const margin = Math.ceil(overhang(content, mark.face) * size + outline), slant = mark.italic ? SLANT : 0;
  const [path, length] = letters(content, { ...mark, slant, x: margin, y: margin });
  const width = Math.ceil(length + slant * size) + margin * 2, height = Math.ceil(size) + margin * 2;
  const style = outline ? `fill='none' ${paint('stroke', mark.color)} stroke-width='${outline}'` : paint('fill', mark.color);
  const turned = mark.rotate !== 0;
  const turn = turned ? ` transform='${mark.rotate === 90 ? `translate(${height} 0) rotate(90)` : `translate(0 ${width}) rotate(-90)`}'` : '';
  const [w, h] = turned ? [height, width] : [width, height];
  return [svg(w, h, `<path d='${path}' ${style}${turn}/>`), place(mark.at, mark.x - margin, mark.y - margin), `${w}px ${h}px`, 'no-repeat'];
}

/** 页码组合的高度与页码字高之比。App 的 skin_painter.dart 使用相同的排版。 */
export const INDEX_HEIGHT = 0.95;
/** 页首里的装饰文字未缩小时的高度。 */
export const pageNameHeight = (mark: SkinTextMark | SkinIndexMark): number => Math.ceil(mark.size * (mark.kind === 'index' ? INDEX_HEIGHT : 1));
/** 编号字形右侧的空隙，靠右对齐时不计算在内。 */
const DIGIT_GAP = 0.14;
/** 页码与页面名称的组合。登录页为 00，其余页面按 PAGES 的顺序编号。 */
export function indexLayer(mark: SkinIndexMark, name: string): Layer {
  const { size, ink, face = 'bold' } = mark, two = (value: number) => String(value).padStart(2, '0');
  const at = name === LOGIN_NAME ? '00' : two(PAGES.indexOf(name) + 1);
  // 圆形数字会稍微超出上缘。
  const edge = Math.ceil(size * 0.02);
  const [number, reach] = letters(at, { face, size, stretch: 1, spacing: -0.03, x: 0, y: edge });
  const [title, titleWidth] = letters(name, { face, size: size * 0.25, stretch: 1, spacing: 0.1, x: size * 0.28, y: edge + size * 0.695 });
  // 编号与小字靠右对齐，名称较长时与名称的末尾对齐。
  const count = `// ${at} / ${two(PAGES.length)}`, counterLook = { face: 'line', size: size * 0.18, stretch: 1, spacing: 0, x: 0, y: edge + size * 0.22 } as const;
  const labelLook = { face, size: size * 0.095, stretch: 1, spacing: 0.4, x: 0, y: edge + size * 0.5 } as const;
  const [counterWidth, labelWidth] = [letters(count, counterLook)[1] - DIGIT_GAP * counterLook.size, letters(mark.label, labelLook)[1]];
  const right = Math.max(size * 0.28 + titleWidth, reach + size * 0.1 + Math.max(counterWidth, labelWidth));
  const [counter] = letters(count, { ...counterLook, x: right - counterWidth }), [label] = letters(mark.label, { ...labelLook, x: right - labelWidth });
  const width = Math.ceil(right), height = Math.ceil(size * INDEX_HEIGHT) + edge;
  // 数字在约三分之二高处平切，名称紧接在切口下方。
  const body = `<svg width='${width}' height='${round(edge + size * 0.68)}'><path d='${number}' ${paint('fill', mark.color)}/></svg><g ${paint('fill', ink)}><path d='${title}'/><path d='${label}'/></g><path d='${counter}' fill='none' ${paint('stroke', ink)} stroke-width='${round(counterLook.size * 0.13)}'/>`;
  return [svg(width, height, body), place(mark.at, mark.x, mark.y - (mark.at.startsWith('t') ? edge : 0)), `${width}px ${height}px`, 'no-repeat'];
}

/** 载入文字的各个字母，空格只占位置。上下边缘贴着字母，移到范围之外的部分会被切掉。 */
export function loaderLetters(look: SkinLabel): { width: number; height: number; stroke: number; paths: string[] } {
  const { size, spacing } = look, slant = look.italic ? SLANT : 0, stroke = look.outline || (look.face === 'line' ? round(size * 0.12) : 0), margin = Math.ceil(stroke / 2 + size * (overhang(look.text, look.face) + 0.03));
  const paths: string[] = [];
  let x = margin;
  for (const char of look.text) {
    const [path, width] = letters(char, { ...look, spacing: 0, slant, x, y: margin });
    if (path) paths.push(path);
    x += width + spacing * size;
  }
  return { width: Math.ceil(x + (slant - spacing) * size) + margin, height: Math.ceil(size) + margin * 2, stroke, paths };
}

/** 从所在角向内逐渐变淡的点阵。 */
export function dotsLayer({ at, size, rows, color }: Extract<SkinMark, { kind: 'dots' }>): Layer {
  const reach = size * rows, x = at.endsWith('r') ? 1 : 0, y = at.startsWith('b') ? 1 : 0, all = `width='${reach}' height='${reach}'`;
  const body = `<defs><pattern id='p' width='${size}' height='${size}' patternUnits='userSpaceOnUse'><circle cx='${size / 2}' cy='${size / 2}' r='${round(size / 7)}' ${paint('fill', color)}/></pattern>`
    + `<radialGradient id='g' cx='${x}' cy='${y}' r='1'><stop stop-color='#fff'/><stop offset='1' stop-color='#fff' stop-opacity='0'/></radialGradient>`
    + `<mask id='m'><rect ${all} fill='url(#g)'/></mask></defs><rect ${all} fill='url(#p)' mask='url(#m)'/>`;
  return [svg(reach, reach, body), place(at, 0, 0), `${reach}px ${reach}px`, 'no-repeat'];
}

export function bracketLayer(mark: Extract<SkinMark, { kind: 'bracket' }>): Layer {
  const { at, size, width, inset } = mark, half = width / 2, far = size - half;
  const x = at.endsWith('r') ? far : half, y = at.startsWith('b') ? far : half;
  const path = `M${x} ${at.startsWith('b') ? 0 : size}V${y}H${at.endsWith('r') ? 0 : size}`;
  return [svg(size, size, `<path d='${path}' fill='none' ${paint('stroke', mark.color)} stroke-width='${width}'/>`), place(at, inset, inset), `${size}px ${size}px`, 'no-repeat'];
}

/** 等高线。图块的上下左右可以无缝拼接。 */
export const contourLayer = (color: string, size: number): Layer => [
  svg(size, size, `<path d='${shapes.contour}' fill='none' ${paint('stroke', color)} stroke-width='${round(1000 / size)}'/>`, " viewBox='0 0 1000 1000'"),
  '0 0', `${size}px ${size}px`, 'repeat'];

/** 方格加上两条对角线。 */
export const latticeLayer = (color: string, size: number): Layer => [
  svg(size, size, `<path d='M0 .5H${size}M.5 0V${size}M0 0L${size} ${size}M${size} 0L0 ${size}' fill='none' ${paint('stroke', color)}/>`), '0 0', `${size}px ${size}px`, 'repeat'];

/** 动态背景里横向重复的一行大字，与重复一次的宽度。垂直位置从顶栏下方算起。App 的 skin_effects.dart 使用相同的间隔。 */
export function marqueeLayer({ text, color, size, stretch, y, face }: Extract<SkinEffect, { kind: 'marquee' }>): [layer: Layer, period: number] {
  const room = face ? overhang(text, face) * size : 0;
  const [path, length] = letters(text, { face: face ?? 'bold', size, stretch, spacing: 0.02, x: 0, y: size * 0.02 + room });
  const period = Math.ceil(length + size * 0.4), height = Math.ceil(size * 1.04 + room * 2);
  return [[svg(period, height, `<path d='${path}' ${paint('fill', color)}/>`), `0 calc(${y}% + var(--topbar-under,0px)*${round(1 - y / 100)})`, `${period}px ${height}px`, 'repeat-x'], period];
}

/** 字带里两行小字的行距，相对本行高度；单行时字高等于本行高度。 */
const LINES = 0.18;
interface BandRow { size: number; gap: number; after: number; items: string[] }

/**
 * 斜排字带。各组轮流排列，每组是一行特大字与紧接着的中字、小字，下方留空。内容与间隔在 shapes.json 里，与 App 的 _BandTiles 共用。
 * 每组各占一张图片，高度都是各组合计的 [height]，不属于该组的部分留空；组内各行以最长的一行为准补足间隔，一起移动。
 */
export function bandTiles({ text, color, size, lines, shapes: own, face, figures: mixed }: Extract<SkinEffect, { kind: 'bands' }>) {
  // 自订的短句依次替换默认的短句，用完后从头开始。
  let next = 0, used = 0;
  const groups: BandRow[][] = (shapes.bands.groups as BandRow[][]).map((rows) => rows.map((row) => ({ ...row, items: row.items
    .filter((item) => mixed || item === '$text' || item.startsWith('='))
    .map((item) => (lines && item.startsWith('=') ? `=${lines[next++ % lines.length]}` : item)) }))), figures = shapes.bands.shapes as unknown as Record<string, [advance: number, path: string]>;
  const height = Math.ceil(groups.flat().reduce((sum, row) => sum + (row.size + row.after) * size, 0));
  // 最上面一行里超出字高的部分也要留在图片里。
  let top = face ? overhang(text + (lines?.join('') ?? ''), face) * groups[0][0].size * size : 0;
  return { height, groups: groups.map((rows) => {
    const drawn = rows.map((row) => {
      const high = row.size * size, y = top;
      top += high + row.after * size;
      return { y, high, gap: row.gap * high, items: row.items.map((item): [width: number, draw: (x: number) => string] => {
        const words = item === '$text' ? [text] : item.startsWith('=') ? item.slice(1).split('|') : null;
        if (!words) {
          const scale = round(high / 1000);
          if (own) {
            const figure = own[used++ % own.length];
            return [figure.width * scale, (x) => `<g transform='translate(${round(x)} ${round(y)}) scale(${scale})'>${figurePath(figure, color, scale)}</g>`];
          }
          const [advance, path] = figures[item];
          return [advance * scale, (x) => `<path d='${path}' transform='translate(${round(x)} ${round(y)}) scale(${scale})'/>`];
        }
        const cap = words.length > 1 ? (high * (1 - LINES * (words.length - 1))) / words.length : high;
        const line = (word: string, i: number, x: number) => letters(word, { face: face ?? 'bold', size: cap, stretch: 1, spacing: 0, x, y: y + i * (cap + high * LINES) });
        return [Math.max(...words.map((word, i) => line(word, i, 0)[1])), (x) => `<path d='${words.map((word, i) => line(word, i, x)[0]).join('')}'${face ? " fill-rule='nonzero'" : ''}/>`];
      }) };
    });
    const natural = drawn.map(({ gap, items }) => items.reduce((sum, [width]) => sum + width + gap, 0)), period = Math.ceil(Math.max(...natural));
    const body = drawn.map(({ gap, items }, i) => {
      const space = gap + (period - natural[i]) / items.length;
      let x = 0;
      return items.map(([width, draw]) => { const path = draw(x); x += width + space; return path; }).join('');
    }).join('');
    return { url: svg(period, height, `<g ${paint('fill', color)} fill-rule='evenodd'>${body}</g>`), period };
  }) };
}

/** 主按钮底纹里循环的英文：倾斜的粗体字，左右各重复一次也不会断开。 */
export const WORDS_HEIGHT = 34;
export function wordsLayer(text: string, face: SkinFace = 'bold'): [url: string, period: number] {
  const size = 30, top = (WORDS_HEIGHT - size) / 2, look = { face, size, stretch: 1, spacing: 0.01, slant: SLANT, y: top } as const;
  const [, width] = letters(text, { ...look, x: 0 }), period = Math.ceil(width + size * 0.45);
  // 斜体会伸到下一段里，前面多画一段。
  return [svg(period, WORDS_HEIGHT, `<path d='${letters(text, { ...look, x: 0 })[0]}${letters(text, { ...look, x: -period })[0]}' fill='#fff'/>`), period];
}

/** 底边水平，斜体只有字母本身略微倾斜。 */
const SIGN_SLANT = 0.12;
/** “有新版本”标记的字母，字高 100，依次返回轮廓。 */
export function newSign({ text, face, stretch, spacing, italic }: SkinLabel = SIGN_LABEL): { width: number; letters: string[] } {
  const slant = italic ? SIGN_SLANT : 0;
  let x = 0;
  return { letters: [...text].map((char) => {
    const [path, width] = letters(char, { face, size: 100, stretch, spacing: 0, slant, x, y: 0 });
    x += width + spacing * 100;
    return path;
  }), width: Math.ceil(x + (slant - spacing) * 100) };
}
export const alertSign = shapes.signs;

/** 登录卡片外框上压印的文字，字高 100。 */
export function stamp(text: string, face: SkinFace = 'bold'): { width: number; path: string } {
  const [path, width] = letters(text, { face, size: 100, stretch: 1, spacing: 0.02, x: 0, y: 0 });
  return { width: Math.ceil(width), path };
}

/** 过场横带上的页面名称，字母间隔很宽。 */
export const sweepName = (name: string, ink = '#FFFFFFFF', face: SkinFace = 'bold'): Layer => textLayer({ kind: 'text', text: name, at: 'tl', face, size: 15, color: ink, outline: 0, stretch: 1, spacing: 1.1, italic: true, rotate: 0, x: 0, y: 0 }, name);

export function crossLayer(color: string, size: number): Layer {
  const middle = Math.floor(size / 2) + 0.5, arm = Math.max(2.5, Math.round(size / 10) + 0.5);
  return [svg(size, size, `<path d='M${middle - arm} ${middle}H${middle + arm}M${middle} ${middle - arm}V${middle + arm}' ${paint('stroke', color)}/>`), '0 0', `${size}px ${size}px`, 'repeat'];
}

/** 半调网点：靠边缘的一行最大，向内逐行缩小，单双行错开半格。 */
export function halftoneLayer(color: string, size: number, side: 'top' | 'bottom'): Layer {
  const height = size * HALFTONE_ROWS;
  let dots = '';
  for (let row = 0; row < HALFTONE_ROWS; row++) {
    const y = round((row + 0.5) * size), radius = round((size / 2) * (1 - (row + 0.5) / HALFTONE_ROWS));
    for (const x of row % 2 ? [0, size] : [size / 2]) dots += `<circle cx='${x}' cy='${side === 'top' ? y : height - y}' r='${radius}'/>`;
  }
  return [svg(size, height, `<g ${paint('fill', color)}>${dots}</g>`), side === 'top' ? '0 0' : '0 100%', `${size}px ${height}px`, 'repeat-x'];
}
