import { mix } from './color';
import {
  bandTiles, bracketLayer, contourLayer, crossLayer, dataUrl, dotsLayer, halftoneLayer, INDEX_SPAN, indexLayer, latticeLayer, type Layer, loaderLetters, marqueeLayer, PAGE_NAME_SPAN, pageNameHeight, paint, round, separatePageName, shapeLayer, shapeMask, shapeTexture, shapeTile, textLayer,
} from './draw';
import { plateBorder, platePolygon } from './plate';
import {
  clipped, type Corner, type DRIFTS, DRIVE_SPEED, LOGIN_NAME, MOTION_OFF, motionGrow, motionSeconds, PAGE_NAME, SKIN_MODES, SKIN_PART_NAMES, SKIN_STATES, type Skin, type SkinBox, type SkinColorKey, type BackdropEffect, type SkinImage, type SkinIndexMark, type SkinLabel, type SkinMark, type SkinMode, type SkinMotion,
  type SkinPart, type SkinPlate, type SkinShape, type SkinSpinner, type SkinState, type SkinTextMark,
} from './spec';

/**
 * 把皮肤编译成一段样式表。
 *
 * 面板自身的样式都在 @layer 里，这段样式不在任何层，因此总是优先。
 * 没有启用皮肤时不生成任何样式，面板外观与引入皮肤系统之前完全相同。
 * assetUrl 返回可以直接写进样式的图片，例如 url("…") 或 var(--…)。
 */
export function compileSkin(skin: Skin, assetUrl: (path: string) => string = () => 'none'): string {
  const out: string[] = [], effects = skinEffects(skin);
  // 点按之后再按任意键时，浏览器会把焦点当成键盘操作而画出焦点框；用键盘移动之前一律不显示。输入框不受影响。
  out.push(`html[data-pointer] [data-skin]:not(input,textarea,[data-skin="input"])${PRIORITY}:focus-visible{outline-color:transparent;--tw-ring-shadow:0 0 #0000;--tw-ring-offset-shadow:0 0 #0000}`);
  // 两种明暗结果相同的规则只写一次。
  const perMode = (build: (mode: SkinMode) => string[]) => {
    const [light, dark] = SKIN_MODES.map(build);
    for (let i = 0; i < Math.max(light.length, dark.length); i++) {
      const rule = light[i], other = dark[i];
      if (rule === other) { if (rule) out.push(rule.replace(/%MODE%/g, '')); continue; }
      if (rule) out.push(rule.replace(/%MODE%/g, ':where(html:not(.dark)) '));
      if (other) out.push(other.replace(/%MODE%/g, ':where(html.dark) '));
    }
  };
  for (const [mode, selector] of [['light', ':root'], ['dark', ':root.dark']] as const)
    out.push(`${selector}{${variables(skin, mode)}}`);
  out.push(`[data-skin="sidebar"]${PRIORITY}{background-color:var(--sidebar)}`);
  out.push(ICONS);
  for (const part of SKIN_PART_NAMES) {
    const entry = skin.parts[part];
    if (!entry) continue;
    if (part === 'sign.new' || part === 'sign.alert') { perMode((mode) => signRules(part, entry[mode].normal)); continue; }
    if (part === 'scrollbar') { perMode((mode) => scrollbarRules(entry[mode])); continue; }
    if (part === 'progress.bar') perMode((mode) => {
      const { normal } = entry[mode], thickness = skin.parts.progress?.[mode].normal.thickness;
      return normal.motion?.kind === 'march' ? marchRules(thickness, normal.motion) : normal.motion ? tipRules(normal, thickness) : [];
    });
    else if (entry.light.normal.motion || entry.dark.normal.motion) perMode((mode) => motionRules(part, entry[mode].normal, entry[mode].states));
    // 有动态背景时，标记由动态背景绘制，盖在图案之上。
    const backdrop = part in effects;
    perMode((mode) => rules(part, null, backdrop ? { ...entry[mode].normal, marks: undefined } : entry[mode].normal, assetUrl, mode));
    for (const state of SKIN_STATES) if (entry.light.states[state] || entry.dark.states[state])
      perMode((mode) => rules(part, state, entry[mode].states[state] ?? entry[mode].normal, assetUrl, mode));
  }
  for (const part of BACKDROPS) {
    const entry = skin.parts[part];
    if (!entry || !(part in effects)) continue;
    perMode((mode) => effectRules(part, entry[mode].normal, assetUrl));
    // 页面会滚动，动态背景放在它的下层，由下层绘制页面的底色。
    if (part === 'page') out.push(`[data-skin="page"]${PRIORITY}{background:transparent}`);
  }
  if (hasGlass(skin)) out.push(GLASS);
  perMode((mode) => sweepRules(sweepOf(skin, mode)));
  if (skin.parts['dialog.body']) out.push(DIALOG_BODY);
  // 弹窗打开时，后方的动态背景停在原处，遮罩不必每一帧都重新模糊。
  if (skin.parts.overlay) out.push(`:where(body:has([data-skin="overlay"])) [data-skin-backdrop="page"]${PRIORITY} *{animation-play-state:paused!important}`);
  const motions = SKIN_PART_NAMES.map((part) => skin.parts[part]?.light.normal.motion?.kind);
  if (motions.some((kind) => kind === 'pop' || kind === 'drive' || kind === 'halo')) {
    out.push('@keyframes dn-skin-tint{to{background-color:var(--dn-tint)}}',
      '@keyframes dn-skin-rim{to{outline-color:var(--dn-tint)}}');
    out.push('@keyframes dn-skin-tab{from{scale:var(--dn-grow)}to{scale:1 1;background-color:var(--dn-tint)}}');
    if (motions.includes('drive')) out.push('@keyframes dn-skin-drive{to{background-position:var(--dn-words-w,32px) 50%}}');
  }
  // 没有说明文字的页首较矮，留出装饰文字的高度；窄屏上文字会缩小，高度由页首元件按页面名称的长短提供。
  perMode((mode) => {
    const heights = pageNameMarks(skin, [mode]).map(pageNameRoom);
    return heights.length ? [`%MODE%[data-skin="page.header"]${PRIORITY}{min-height:max(${heights.join(',')})}`] : [];
  });
  perMode((mode) => indexRoom(skin, mode));
  out.push(loginRules(skin));
  perMode((mode) => frameRules(skin, mode, assetUrl));
  perMode((mode) => loadingRules(skin, mode));
  if (clipped(skin.parts.toast?.light.normal.shape)) out.push(TOAST_CLOSE);
  out.push(focusRules(skin));
  if (hasMotion(skin)) out.push(`html[${MOTION_OFF}] [data-skin-backdrop]>*{animation-play-state:paused!important}html[${MOTION_OFF}] [data-effect="particles"]{display:none}`);
  const plates = plateRules(skin);
  return [plates, ...out].filter(Boolean).join('\n');
}

/** 页首里显示页面英文名称的装饰文字。文字随页面变化，由页首元件写入对应的变量。 */
export interface PageNameMark { variable: string; mark: SkinTextMark | SkinIndexMark }
const pageNameVariable = (mode: SkinMode, index: number): string => `--skin-page-${mode}-${index}`;
export function pageNameMarks(skin: Skin, modes: readonly SkinMode[] = SKIN_MODES): PageNameMark[] {
  return modes.flatMap((mode) => (skin.parts['page.header']?.[mode].normal.marks ?? []).flatMap((mark, i) =>
    (mark.kind === 'index' || (mark.kind === 'text' && mark.text === PAGE_NAME) ? [{ variable: pageNameVariable(mode, i), mark }] : [])));
}

/** 页面名称占用的高度，随文字缩小。 */
const pageNameRoom = ({ variable, mark }: PageNameMark): string => `var(${variable}-height,min(${pageNameHeight(mark)}px,10vw))`;

const BACKDROPS = ['page', 'login', 'dialog'] as const;
export type SkinEffects = Partial<Record<(typeof BACKDROPS)[number], BackdropEffect[]>>;
/** 动态背景的种类与参数。两种明暗只有颜色不同，颜色写在样式里。 */
export function skinEffects(skin: Skin): SkinEffects {
  return Object.fromEntries(BACKDROPS.flatMap((part) => {
    // 文字与图形已经画在样式里，不必随种类一起保存。
    const list = playable(skin.parts[part]?.[skin.modes[0]].normal).map(({ ...effect }) => {
      if (effect.kind === 'marquee' || effect.kind === 'bands') delete effect.face;
      if (effect.kind === 'bands') delete effect.shapes;
      return effect;
    });
    return list.length ? [[part, list]] : [];
  }));
}
const navOutline = (box?: SkinBox) => {
  const font = box?.font;
  return typeof font?.face === 'object' ? { glyphs: font.face, spacing: font.spacing, italic: font.italic, upper: font.upper } : undefined;
};

/** 样式之外，元件需要知道的内容。 */
export const skinExtras = (skin: Skin) => {
  const mode = skin.modes[0], transition = sweepOf(skin, mode), sweep = transition?.seconds, signs = SIGNS.filter((kind) => skin.parts[`sign.${kind}`]);
  const drives = SKIN_PART_NAMES.map((part) => skin.parts[part]?.[mode].normal.motion).filter((motion) => motion?.words);
  const symbols = Object.fromEntries(SIGNS.flatMap((kind) => { const symbol = skin.parts[`sign.${kind}`]?.[mode].normal.symbol; return symbol ? [[kind, symbol]] : []; }));
  const brandFont = navOutline(skin.parts.brand?.[mode].normal), breadcrumbFont = navOutline(skin.parts.breadcrumb?.[mode].normal);
  const signLabel = skin.parts['sign.new']?.[mode].normal.label, frame = skin.parts['login.card']?.[mode].normal.frame;
  return { names: pageNameMarks(skin), effects: skinEffects(skin), motion: hasMotion(skin),
    ...(sweep ? { sweep } : {}), ...(transition && transition.ink !== '#FFFFFFFF' ? { sweepInk: transition.ink } : {}), ...(transition?.face ? { sweepFace: transition.face } : {}), ...(signs.length ? { signs } : {}), ...(Object.keys(symbols).length ? { symbols } : {}),
    ...(brandFont ? { brandFont } : {}), ...(breadcrumbFont ? { breadcrumbFont } : {}),
    ...(signLabel?.text ? { signLabel } : {}), ...(frame ? { frame: { text: frame.text, ...(frame.face ? { face: frame.face } : {}) } } : {}),
    ...(drives.length ? { words: drives.find((motion) => motion?.face)?.face ?? (true as const) } : {}), ...(skin.parts['dialog.body'] ? { dialogBody: true } : {}), ...(risingLabel(skin, skin.modes[0]) ? { loader: risingLabel(skin, skin.modes[0]) } : {}) };
};
const sweepOf = (skin: Skin, mode: SkinMode) => skin.parts.page?.[mode].normal.effects?.find((effect) => effect.kind === 'sweep');
/** 顶栏会模糊下方内容，或在页面滚动后有另外的样子时，页面内容从顶栏下方经过，顶部留出同样的高度。 */
const hasGlass = ({ parts: { topbar } }: Skin): boolean => !!topbar && SKIN_MODES.some((mode) => !!topbar[mode].states.scrolled || !!topbar[mode].normal.blur);
const GLASS = '[data-skin="topbar"]{transition:background-color .2s}[data-skin="topbar"]+*{--topbar-under:var(--topbar-height);margin-top:calc(-1*var(--topbar-height));isolation:isolate}';
/** 皮肤是否含有可以停止的特效。 */
const hasMotion = (skin: Skin): boolean => !!Object.keys(skinEffects(skin)).length || hasGlass(skin) || !!sweepOf(skin, skin.modes[0])
  || SKIN_PART_NAMES.some((part) => skin.parts[part]?.light.normal.motion || skin.parts[part]?.dark.normal.motion);

/** 标题给右侧的实色页名或页码让出位置，窄屏上说明从下方开始。 */
function indexRoom(skin: Skin, mode: SkinMode): string[] {
  const mark = pageNameMarks(skin, [mode]).find(({ mark }) => separatePageName(mark));
  if (!mark) return [];
  const target = `%MODE%[data-skin="page.header"]${PRIORITY}`, room = `padding-right:calc(min(var(${mark.variable}-width,0px),${INDEX_SPAN}%) + 12px)`;
  return [`@media (min-width:640px){${target}{${room}}}`, `@media (max-width:639px){${target}>:first-child{${room};min-height:${pageNameRoom(mark)}}}`];
}

/* ── 颜色变量 ─────────────────────────────────────────────── */

const VARIABLES: Partial<Record<SkinColorKey, string>> = {
  background: 'background', foreground: 'foreground', card: 'card', cardForeground: 'card-foreground', popover: 'popover',
  popoverForeground: 'popover-foreground', primary: 'primary', primaryForeground: 'primary-foreground', primaryText: 'primary-text',
  secondary: 'secondary', secondaryForeground: 'secondary-foreground', muted: 'muted', mutedForeground: 'muted-foreground',
  accent: 'accent', accentForeground: 'accent-foreground', destructive: 'destructive', destructiveForeground: 'destructive-foreground',
  border: 'border', input: 'input', ring: 'ring', sidebar: 'sidebar',
  loadLow: 'load-low', loadMedium: 'load-medium', loadHigh: 'load-high', chart1: 'chart-1', chart2: 'chart-2', chart3: 'chart-3',
};
/** 页面里直接写 amber、gray 等色名的地方，随皮肤的状态色、强调色与次要文字色一起变化。 */
const NAMED_SCALES: [SkinColorKey, string[]][] = [
  ['success', ['green', 'emerald', 'teal']], ['warning', ['amber', 'yellow', 'orange']],
  ['destructive', ['red', 'rose']], ['info', ['blue', 'sky', 'cyan', 'indigo']],
  ['primaryText', ['violet', 'purple']], ['mutedForeground', ['slate', 'gray', 'zinc', 'neutral']],
];
const SHADES: [number, '#FFFFFFFF' | '#000000FF', number][] = [
  [50, '#FFFFFFFF', 0.92], [100, '#FFFFFFFF', 0.84], [200, '#FFFFFFFF', 0.68], [300, '#FFFFFFFF', 0.46], [400, '#FFFFFFFF', 0.22], [500, '#FFFFFFFF', 0],
  [600, '#000000FF', 0.32], [700, '#000000FF', 0.46], [800, '#000000FF', 0.58], [900, '#000000FF', 0.68], [950, '#000000FF', 0.8],
];

function variables(skin: Skin, mode: SkinMode): string {
  const colors = skin.colors[mode];
  const list = Object.entries(VARIABLES).map(([key, name]) => `--${name}:${colors[key as SkinColorKey]}`);
  for (const [key, families] of NAMED_SCALES) for (const [shade, toward, ratio] of SHADES)
    for (const family of families) list.push(`--color-${family}-${shade}:${mix(colors[key], toward, ratio)}`);
  // 浏览器自带的复选框与单选框。
  list.push('accent-color:var(--primary)');
  // 手写的圆角方框跟随卡片外形；切角皮肤里它们保持直角。
  const card = skin.parts.card?.[mode].normal.shape;
  if (card) {
    const radius = clipped(card) ? 0 : Math.min(16, Math.max(...card.corners));
    // 面板以 --radius + 4px 作为卡片圆角，较小的元件再依次递减。
    list.push(`--radius:${radius - 4}px`, `--radius-2xl:${radius}px`, `--radius-3xl:${radius}px`);
  }
  return list.join(';');
}

/* ── 零件 ────────────────────────────────────────────────── */

const SELECTORS: Partial<Record<SkinPart, string[]>> = {
  'table.header': ['.v2-shell table > thead'],
  // 页面已经给个别行指定底色时保留。
  'table.row': ['.v2-shell table > tbody > tr:not([class^="bg-"],[class*=" bg-"])'],
  toast: ['[data-sonner-toast][data-styled="true"]'],
};
/** 用键盘移动到的元件。点按之后再按任意键时，浏览器也会当成键盘操作；data-pointer 由 lib/input-modality.ts 写入。 */
const KEYED = ':focus-visible:where(html:not([data-pointer]) *)';
/** 每个状态的优先级相同，由输出顺序决定谁生效（见 SKIN_STATES）。 */
const STATE_SELECTORS: Record<SkinState, string> = {
  hover: ':hover:where(:not(:disabled))',
  selected: ':is([data-state="active"],[data-state="checked"],[data-state="selected"],[aria-current="page"],[aria-checked="true"])',
  pressed: ':active:where(:not(:disabled))',
  focus: `${KEYED}`,
  disabled: ':is(:disabled,[data-disabled],[aria-disabled="true"])',
  // 模糊会占用较多显示性能，停止特效后顶栏保持平时的样子。
  scrolled: `:where(html:not([${MOTION_OFF}]) [data-scrolled] *)`,
};
const STATE_OVERRIDES: Partial<Record<SkinPart, Partial<Record<SkinState, string>>>> = {
  'menu.item': { hover: ':is(:hover,:focus,[data-highlighted]):where(:not([data-disabled]))' },
  input: { focus: ':is(:focus-visible,[data-state="open"])' },
};

/** 面板自己的样式表里有几条不在层内的规则；加上不存在的 id 使皮肤始终优先。 */
const PRIORITY = ':not(#_)';

/** 页面在这个元件上另外指定了颜色时（见 skinPart），对应的一组声明不生效。 */
const OWNERS = { bg: ':not([data-skin-own~="bg"])', text: ':not([data-skin-own~="text"])', border: ':not([data-skin-own~="border"])', all: '' };
/** 成功、失败等提示保留各自的状态色，只套用外形。 */
const PLAIN_TOAST = ':not([data-type="success"],[data-type="error"],[data-type="warning"],[data-type="info"])';

const MOVING = `:where(html:not([${MOTION_OFF}]) *)`;
/** 停止特效，或系统要求减少动态效果时的样子。 */
const stillRule = (selector: string, body: string): string =>
  `${selector}:where(html[${MOTION_OFF}] *){${body}}@media (prefers-reduced-motion:reduce){${selector}{${body}}}`;
const HOVER = ':hover:where(:not(:disabled,[data-disabled]))';
/** 选中的元件保持选中的样子，悬停时不展开底色。 */
const UNSELECTED = `${HOVER}:where(:not(${STATE_SELECTORS.selected}))`;

/** 横排底板的高度与斜边的斜率、圆角；斜边比方框多伸出的宽度为 LEAN。 */
const PLATE = 44, SLOPE = 0.325, CORNER = 7, LEAN = round(SLOPE * PLATE / 2);
/**
 * 横排底板的轮廓。[radius] 为靠边一侧的圆角，与轨道相同；其余为斜边，圆角随斜边倾斜。
 * 竖向按高度的百分比、横向从最近的一侧以像素计算，标签再长也不会变形。
 */
function plateShape(left: number | null, right: number | null): string {
  const arc = (side: 1 | -1, radius: number | null) => [-1, 1].flatMap((half) => {
    const r = radius ?? CORNER, steps = Math.ceil(r / 1.4);
    return Array.from({ length: steps + 1 }, (_, i) => {
      // 右侧由上往下，左侧由下往上，合起来绕一圈。
      const angle = (half < 0 ? i / steps - 1 : i / steps) * Math.PI / 2 * side;
      const y = half * side < 0 ? r + r * Math.sin(angle) * side * -half : PLATE - r + r * Math.sin(angle) * side * half;
      const inward = r - r * Math.cos(angle), lean = radius === null ? LEAN - side * SLOPE * (PLATE / 2 - y) : 0;
      const x = round(inward + lean);
      return `${side > 0 ? `calc(100% - ${x}px)` : `${x}px`} ${round(100 * y / PLATE)}%`;
    });
  });
  return `polygon(${[...arc(1, right), ...arc(-1, left)].join(',')})`;
}

/** 选项卡列表的方向。 */
const ROW = ':is([data-skin="tabs"]:not([aria-orientation="vertical"])>*)', COLUMN = ':is([data-skin="tabs"][aria-orientation="vertical"]>*)';

/** 横排的选项卡。底板盖住整条轨道，缩到最小时也不小于轨道的外框；靠边的一侧与轨道的圆角重合，另一侧为斜边。 */
function railRules(face: string, enabled: string, fill: string, hover: SkinBox['fill']): string[] {
  const rail = `%MODE%[data-skin="tabs"]${PRIORITY}`, layer = 'content:"";position:absolute;background:var(--dn-face);pointer-events:none;z-index:-1';
  const shapes = (radius: number) => `--dn-first:${plateShape(radius, null)};--dn-last:${plateShape(null, radius)};--dn-only:${plateShape(radius, radius)}`;
  const inset = 'var(--dn-inset,-5px)';
  const plates = (target: string, gap: number) => [
    `${target}::before{${layer};inset:${inset} ${round(-LEAN - gap)}px;clip-path:var(--dn-middle);transform:scale(var(--dn-pop,1))}`,
    `${target}:first-child::before{left:${inset};clip-path:var(--dn-first)}`,
    `${target}:last-child::before{right:${inset};clip-path:var(--dn-last)}`,
    `${target}:only-child::before{clip-path:var(--dn-only)}`,
  ];
  const over = `${enabled}:not([data-skin-own])[data-skin]${UNSELECTED}${ROW}`;
  return [
    `${rail}{--dn-middle:${plateShape(null, null)};${shapes(PLATE / 2)}}`,
    // 整行能放下时解除裁切。放不下时可以左右滚动，折成多行时各行独立，两种情况都改用较小的圆角。
    `${rail}[data-tabs-fit]{overflow:visible}`,
    `${rail}:not([data-tabs-fit],[aria-orientation="vertical"]){border-radius:${CORNER}px;${shapes(CORNER)}}`,
    `${rail}[data-variant="compact"]:not([data-tabs-fit]){border-radius:11px;--dn-inset:-1px}`,
    `${face}{background-color:transparent;--dn-face:${fill};z-index:1}`,
    ...plates(face, 0),
    // 悬停的底色同样盖住轨道，并伸到相邻的底板下面，两块之间不留缝。
    ...(typeof hover === 'string' ? [`${over}{background-color:transparent;--dn-face:${hover}}`, ...plates(over, 8)] : []),
  ];
}

/** 竖排的选项卡：各项都是圆角方块，以细线分隔。[caps] 时轨道的上下两端各有一根带三角的横条，内容较长时停在边缘。 */
function columnRules(enabled: string, hover: SkinBox['fill'], caps: boolean): string[] {
  const rail = `%MODE%[data-skin="tabs"]${PRIORITY}[aria-orientation="vertical"]`;
  const cap = (path: string) => `${dataUrl(`<svg xmlns='http://www.w3.org/2000/svg' width='30' height='8'><path d='${path}' fill='#000'/></svg>`)} 50%/30px 8px no-repeat ${typeof hover === 'string' ? hover : 'var(--secondary)'}`;
  return [
    `${rail}{border-radius:16px;gap:0;padding:6px}`,
    ...(!caps ? [] : [`${rail}::before,${rail}::after{content:"";position:sticky;z-index:2;flex:none;height:20px;border-radius:10px;pointer-events:none}`,
    `${rail}::before{top:0;margin-bottom:5px;background:${cap('M15 0Q17 0 19 2L30 8H0L11 2Q13 0 15 0Z')}}`,
    `${rail}::after{bottom:0;margin-top:5px;background:${cap('M15 8Q17 8 19 6L30 0H0L11 6Q13 8 15 8Z')}}`]),
    `${enabled}${COLUMN}:not(:last-child)::after{content:"";position:absolute;inset:auto 8px 0;height:2px;border-radius:1px;background:#FFFFFF14;pointer-events:none}`,
    `${enabled}${STATE_SELECTORS.selected}${COLUMN}::after{opacity:0}`,
  ];
}

/** 只改变绘制大小。文字和点击区域不跟随斜边倾斜，邻近元件不需要重新排版。 */
function popRules(part: SkinPart, box: SkinBox, at: string, states: Partial<Record<SkinState, SkinBox>>): string[] {
  const enabled = `${at}:where(:not(:disabled,[data-disabled],[aria-disabled="true"]))`;
  const active = `${enabled}${MOVING}`, animated: string[] = [], out: string[] = [];
  const motion = box.motion!, grow = motionGrow(part, motion), pace = `${motionSeconds(motion)}s ease-in-out infinite alternate`, beat = `animation:dn-skin-tint ${pace}`;
  const cycle = `--dn-tint:${motion.color}`;
  const selected = STATE_SELECTORS.selected;
  const tab = part === 'tabs.item', button = part.startsWith('button.');
  // 横排的选项卡把选中项画成一块斜底板，随颜色一起放大缩小。竖排的选项卡与菜单项是圆角方块，只变色。
  const list = tab || part === 'nav.item', plate = tab && motion.plate && typeof states.selected?.fill === 'string' ? states.selected.fill : null;
  if (part === 'input') {
    animated.push(`${active}${STATE_OVERRIDES.input!.focus}{${cycle};outline:2px solid var(--ring);outline-offset:1px;animation:dn-skin-rim ${pace}}`);
    const { border, shape, image } = states.focus ?? box;
    if (border && !image) out.push(stillRule(`${enabled}[data-skin]${OWNERS.border}${STATE_OVERRIDES.input!.focus}`, `outline:none;${borderPaint({ ...border, color: motion.color }, shape).join(';')}`));
  } else {
    const hover = part === 'menu.item' ? STATE_OVERRIDES['menu.item']!.hover : HOVER;
    if (!list) {
      animated.push(`${active}{transition:scale .18s cubic-bezier(.2,1.65,.4,1)}`,
        `${active}${hover}{scale:${round(1 + grow * 0.003)} ${round(1 + grow / 100)};z-index:1}`,
        `${active}:active{scale:${round(1 - grow * 0.0045)} ${round(1 - grow * 0.0092)};transition-duration:.065s}`);
    }
    const lit = button ? hover : selected;
    const tint = `${active}:not([data-skin-own])${lit}:not(:active)`;
    const chosen = `${enabled}:not([data-skin-own])${selected}[data-skin]`;
    // 选中项的底色与焦点框默认的颜色接近，改用文字颜色，画在内侧。
    if (list) out.push(`${chosen}${KEYED}{outline:2px solid currentColor;outline-offset:-3px}`, `${chosen}>.text-muted-foreground{color:inherit;opacity:.75}`);
    if (plate) {
      const face = `${chosen}${ROW}`;
      out.push(...railRules(face, enabled, plate, states.hover?.fill));
      animated.push(`${tint}${ROW}::before{${cycle};--dn-grow:${round(1 + grow * 0.006)} ${round(1 + grow / 100)};animation:dn-skin-tab ${pace}}`,
        `${face}${MOVING}::before{transition:transform .18s cubic-bezier(.2,1.65,.4,1)}`,
        `${face}${MOVING}:hover::before{--dn-pop:${round(1 + grow * 0.0018)}}`,
        `${face}${MOVING}:active::before{--dn-pop:1;transition-duration:.065s}`);
    }
    if (tab) out.push(...columnRules(enabled, states.hover?.fill, !!motion.caps));
    // 不播放时停在 color。按下时另有底色的，仍显示按下的底色。
    if (typeof (button ? states.hover : states.selected)?.fill === 'string') {
      const rest = `${enabled}:not([data-skin-own])${lit}[data-skin]${states.pressed?.fill ? ':not(:active)' : ''}`;
      out.push(stillRule(`${rest}${plate ? COLUMN : ''}`, `background-color:${motion.color}`));
      if (plate) out.push(stillRule(`${rest}${ROW}`, `--dn-face:${motion.color}`));
    }
    animated.push(`${tint}${plate ? COLUMN : ''}{${cycle};${beat}}`);
    if (motion.kind === 'drive') {
      const arrow = dataUrl("<svg xmlns='http://www.w3.org/2000/svg' width='32' height='32' viewBox='0 0 32 32' preserveAspectRatio='none'><path d='M0 0H13L24 16 13 32H0L11 16Z' fill='white'/></svg>");
      const label = `${enabled}:not([data-skin-icon-only],[data-skin-own],:hover,:active)`;
      // 有对应英文的按钮由元件写入 --dn-words 等变量，其余显示箭头。
      out.push(`${label}::before{content:"";position:absolute;pointer-events:none;z-index:-1;inset:3px;border-radius:inherit;background:var(--dn-words,${arrow}) 0 50%/var(--dn-words-w,32px) var(--dn-words-h,100%) repeat-x;opacity:.17;mask:var(--dn-words-mask,linear-gradient(90deg,#000,#0004 40% 60%,#000))}`);
      const speed = motion.speed ? `--dn-words-v:${motion.speed};` : '';
      animated.push(`${label}${MOVING}::before{${speed}animation:dn-skin-drive var(--dn-words-t,${round(32 / (motion.speed ?? DRIVE_SPEED.arrows))}s) linear infinite}`);
    }
  }
  return [...out, `@media (prefers-reduced-motion:no-preference){${animated.join('')}}`];
}

/** 元件的动效。画在 ::before 或 ::after 上，不影响元件本身的排版。 */
function motionRules(part: SkinPart, box: SkinBox, states: Partial<Record<SkinState, SkinBox>>): string[] {
  const { motion } = box, { hover } = states;
  if (!motion) return [];
  const target = `[data-skin="${part}"]${PRIORITY}`, at = `%MODE%${target}`, moving = `${at}${MOVING}`;
  // 放在 base 层，元件自己的定位方式仍然有效。原生输入框没有 ::before 与 ::after；为它们设定位置会盖住写在前面的搜索图标。
  const out = [`@layer base{%MODE%[data-skin="${part}"]${part === 'input' ? ':where(:not(input,textarea))' : ''}{position:relative;isolation:isolate}}`];
  const layer = 'content:"";position:absolute;inset:0;border-radius:inherit;pointer-events:none', seconds = motionSeconds(motion);
  if (motion.kind === 'pop' || motion.kind === 'drive') return [...out, ...popRules(part, box, at, states)];
  if (motion.kind === 'halo') {
    // 外圈用 outline 绘制，不会撑开可以滚动的容器。
    out.push(`${at}::after{${layer};border-radius:inherit;outline:3px solid var(--dn-rest,var(--ring));outline-offset:2px;opacity:0;transition:opacity .16s}`, `${at}>svg{stroke-width:3.4}`,
      `${at}:active:where(:not(:disabled))::after{opacity:1;transition-duration:.08s}`,
      `@media (prefers-reduced-motion:no-preference){${moving}:active::after{--dn-tint:${motion.color};animation:dn-skin-rim ${seconds}s ease-in-out infinite alternate}}`,
      stillRule(`${at}:active`, `--dn-rest:${motion.color}`));
  } else if (motion.kind === 'wipe') {
    const fill = hover?.fill;
    if (!fill) return [];
    const paint = typeof fill === 'string' ? `${fill},${fill}` : `${fill.angle}deg,${fill.from},${fill.to}`;
    out.push(`${at}::before{${layer};z-index:-1;background:linear-gradient(${paint}) 0 0/0% 100% no-repeat;transition:background-size ${seconds}s cubic-bezier(.2,.7,.2,1)}`,
      // 底色由 ::before 展开，元件自己的底色在悬停期间不变；按下时恢复正常。
      `${moving}${UNSELECTED}{transition:background-color 0s 9999s,color .2s}`, `${moving}${UNSELECTED}::before{background-size:100% 100%}`,
      `${moving}:active{transition:none}`, `${moving}:active::before{opacity:0}`);
  } else {
    out.push(`${at}::before{${layer};z-index:-1;box-shadow:0 0 16px 1px ${motion.color};opacity:0;transition:opacity ${motion.kind === 'glow' ? seconds : 0.25}s}`,
      motion.kind === 'glow' ? `${moving}${HOVER}::before{opacity:1}` : `${moving}::before{animation:dn-skin-pulse ${seconds}s ease-in-out infinite alternate}`);
    if (motion.kind === 'pulse') out.push('@keyframes dn-skin-pulse{from{opacity:.15}to{opacity:1}}');
  }
  return out;
}

/** 进度条里的箭头条纹，一段的长度为粗细的 1.5 倍，叠在进度条自己的底色上。只平移图层，不重新绘制。 */
function marchRules(thickness: number | null | undefined, motion: SkinMotion): string[] {
  const at = `%MODE%[data-skin="progress.bar"]${PRIORITY}`, period = Math.max(12, Math.round((thickness ?? 8) * 1.5));
  const stripe = dataUrl(`<svg xmlns='http://www.w3.org/2000/svg' width='42' height='28' viewBox='0 0 42 28' preserveAspectRatio='none'><path d='M0 0H21Q32 5 32 14T21 28H0Q11 23 11 14T0 0Z' ${paint('fill', motion.color)}/></svg>`);
  return ['@layer base{%MODE%[data-skin="progress.bar"]{position:relative}}',
    `${at}{overflow:hidden}`,
    `${at}::after{content:"";position:absolute;inset:0 0 0 -${period}px;background:${stripe} 0 0/${period}px 100% repeat-x}`,
    `@media (prefers-reduced-motion:no-preference){${at}${MOVING}::after{animation:dn-skin-march ${motionSeconds(motion)}s linear infinite}}`,
    `@keyframes dn-skin-march{to{transform:translateX(${period}px)}}`];
}

const SIGNS = ['new', 'alert'] as const;
/** “有新版本”与感叹号标记。图形由 skin-sign.tsx 绘制，这里是颜色与定时的跳动。 */
function signRules(part: 'sign.new' | 'sign.alert', { fill, border, motion }: SkinBox): string[] {
  const at = `%MODE%[data-skin="${part}"]${PRIORITY}`, color = typeof fill === 'string' ? fill : fill?.from ?? 'currentColor';
  const out = [`${at}{--dn-sign:${color};--dn-sign-line:${border?.color ?? '#0000'};--dn-sign-width:${border?.width ?? 0}px${motion?.next ? `;--dn-flash:${motion.color};--dn-flash-next:${motion.next}` : ''}}`];
  if (motion) out.push(`@media (prefers-reduced-motion:no-preference){${part === 'sign.new'
    ? `${at}${MOVING} path{animation:dn-skin-hop ${motionSeconds(motion)}s linear infinite;animation-delay:calc(var(--i)*50ms)}${at}${MOVING} g:last-child>path{animation-name:dn-skin-hop,dn-skin-flash}`
    : `${at}${MOVING} g{animation:dn-skin-squash ${motionSeconds(motion)}s linear infinite}${at}${MOVING} g>g{animation-name:dn-skin-widen}`}}`);
  if (motion) out.push(...(part === 'sign.new' ? ['@keyframes dn-skin-hop{0%,38%,100%{transform:none}8%{transform:scaleY(.6)}12%{transform:scaleY(1.24)}19%{transform:scaleY(1.17)}26%{transform:scaleY(.9)}32%{transform:scaleY(1.04)}}',
    '@keyframes dn-skin-flash{0%,11%,38%,100%{color:var(--dn-sign)}18%{color:var(--dn-flash)}25%{color:#FFF}31%{color:var(--dn-flash-next)}}']
    : ['@keyframes dn-skin-squash{0%,40%,100%{transform:none}6%{transform:scaleY(.92)}13%,16%{transform:scaleY(.66)}20%{transform:scale(.87,1.04)}22%{transform:scale(.8,1.15)}25%{transform:scale(.87,1.04)}29%{transform:scaleY(.81)}35.5%{transform:scale(.96,1.05)}}',
      // 三角压扁时，感叹号的一竖变宽，不随外形一起变细。
      '@keyframes dn-skin-widen{0%,20%,25%,35%,100%{transform:none}6%{transform:scaleX(1.35)}13%,16%{transform:scaleX(2.2)}29%{transform:scaleX(1.9)}}']));
  return out;
}

/** 切换页面的过场，由 skin-sweep.tsx 按 in、out 两段播放。时间都以全长的比例计算。箭头形的斜边宽度为高度的 13%，斜边为 26%。向右扫时整层左右翻转。 */
function sweepRules(effect: ReturnType<typeof sweepOf>): string[] {
  if (!effect) return [];
  const { color, next, last, edge, stripes, angle, band } = effect;
  // 斜线与底色同宽，颜色取自较深的底色。
  const face = (tone: string) => (stripes ? `repeating-linear-gradient(${angle}deg,${tone} 0 ${round(stripes / 2 - 0.4)}px,${mix(tone, `#000000${tone.slice(7)}`, 0.28)} ${round(stripes / 2)}px ${round(stripes - 0.4)}px,${tone} ${stripes}px)` : tone);
  const lean = { arrow: 13, slant: 26, straight: 0 }[edge], clip = edge === 'arrow' ? 'polygon(var(--l) 0,100% 0,calc(100% - var(--l)) 50%,100% 100%,var(--l) 100%,0 50%)' : edge === 'slant' ? 'polygon(var(--l) 0,100% 0,calc(100% - var(--l)) 100%,0 100%)' : 'none';
  const at = `%MODE%[data-skin-sweep]${PRIORITY}`, time = (share: number) => `calc(${share}*${effect.seconds}s)`, on = (stage: string, i: number) => `${at.replace('sweep]', `sweep="${stage}"]`)}>i:nth-of-type(${i})`;
  const ease = 'cubic-bezier(.4,0,.25,1)';
  return ['[data-skin-stage]{position:relative}',
    `${at}{position:absolute;inset:0;z-index:30;overflow:hidden;pointer-events:none;container-type:size${effect.to === 'right' ? ';scale:-1 1' : ''}}`,
    `${at}>i{--l:${lean}cqh;position:absolute;inset:0 calc(-1*var(--l));clip-path:${clip};will-change:transform}`,
    `${at}>i:nth-of-type(1){background:${face(color)}}${at}>i:nth-of-type(2){background:${face(next)}}${at}>i:nth-of-type(3){background:${face(last)};transform:translateX(100%)}`,
    `${on('in', 1)}{animation:dn-sweep-in ${time(0.22)} ${ease} ${time(0.05)} both}`,
    `${on('in', 2)}{transform:translateX(80%);animation:dn-sweep-in ${time(0.14)} ${ease} ${time(0.14)} both}`,
    `${on('out', 1)}{animation:dn-sweep-gone 1ms linear ${time(0.2)} both}`,
    `${on('out', 2)}{animation:dn-sweep-next ${time(0.12)} ${ease} both,dn-sweep-gone 1ms linear ${time(0.2)} both}`,
    `${on('out', 3)}{transform:none;animation:dn-sweep-in ${time(0.15)} ${ease} ${time(0.04)} both,dn-sweep-out ${time(0.24)} ${ease} ${time(0.2)} forwards}`,
    `${at}>b{position:absolute;inset:0;margin:auto 0;height:clamp(30px,4.6cqh,52px);background:${band} 50% 50%/auto no-repeat;${effect.to === 'right' ? 'scale:-1 1;' : ''}${effect.name ? '' : 'display:none;'}animation:dn-sweep-open ${time(0.08)} ease-out both}`,
    `${at.replace('sweep]', 'sweep="out"]')}>b{animation:dn-sweep-close ${time(0.2)} ease-in ${time(0.48)} both}`,
    '@keyframes dn-sweep-in{from{transform:translateX(100%)}}',
    '@keyframes dn-sweep-next{from{transform:translateX(80%)}}',
    '@keyframes dn-sweep-out{from{transform:none}to{transform:translateX(-100%)}}',
    '@keyframes dn-sweep-gone{to{visibility:hidden}}',
    '@keyframes dn-sweep-open{from{transform:scaleY(0);background-size:0 0}to{background-size:auto}}',
    '@keyframes dn-sweep-close{40%{transform:none;background-size:0 0}to{transform:scaleY(0);background-size:0 0}}'];
}

/** 对话框内容区的底由 dialog-panel.tsx 按标题与按钮的位置摆放；标题与内容之间留出底的边缘。 */
const DIALOG_BODY = `[data-dialog-panel]>[data-dialog-header]{gap:26px}[data-dialog-panel] [data-dialog-header]:not(:has([data-dialog-description])){margin-bottom:12px}[data-dialog-panel] [data-dialog-footer]{margin-top:8px}`;

/** 进度条前端的动效：末尾留出一道空隙，最前面的一小段缓慢变暗再亮起。只更改透明度，不重新绘制。 */
const TIP = { width: 4, gap: 3 };
function tipRules(bar: SkinBox, thickness: number | null | undefined): string[] {
  const at = `%MODE%[data-skin="progress.bar"]${PRIORITY}`;
  // 胶囊形的进度条末端是一个圆点，空隙两侧都是圆头。
  const ball = bar.shape?.style === 'pill' && thickness ? thickness : 0, width = ball || TIP.width, rest = width + TIP.gap;
  const dot = `radial-gradient(closest-side,#000 calc(100% - .5px),#0000)`;
  const mask = ball ? `${dot} 100% 0/${ball}px 100% no-repeat,${dot} calc(100% - ${rest}px) 0/${ball}px 100% no-repeat,linear-gradient(#000,#000) 0 0/calc(100% - ${rest + ball / 2}px) 100% no-repeat`
    : `linear-gradient(90deg,#000 calc(100% - ${rest}px),#0000 0 calc(100% - ${width}px),#000 0)`;
  return ['@layer base{%MODE%[data-skin="progress.bar"]{position:relative}}',
    `${at}{mask:${mask}}`,
    `${at}${MOVING}::after{content:"";position:absolute;inset:0 0 0 auto;width:${width + 1}px;background:var(--card);opacity:0;animation:dn-skin-tip ${motionSeconds(bar.motion!)}s ease-in-out infinite alternate}`,
    '@keyframes dn-skin-tip{0%,20%{opacity:0}100%{opacity:.8}}'];
}

/** 图块横向、纵向重复一次的距离；不能无缝移动的底纹返回 null。 */
function driftPeriod(texture: SkinBox['texture']): [x: number, y: number] | null {
  if (!texture || texture.kind === 'image' || texture.kind === 'halftone') return null;
  if (texture.kind === 'shape') return shapeTile(texture);
  const period = texture.kind === 'stripes' || texture.kind === 'hatch' ? round(texture.size * Math.SQRT2) : texture.kind === 'checker' ? texture.size * 2 : texture.size;
  return [period, period];
}
const drifts = (box: SkinBox): boolean => !!box.effects?.some(({ kind }) => kind === 'drift') && !!driftPeriod(box.texture);
/** 可以播放的动态背景；没有可以移动的底纹时，drift 不起作用。 */
const playable = (box: SkinBox | undefined): BackdropEffect[] =>
  box?.effects?.filter((effect): effect is BackdropEffect => effect.kind !== 'sweep' && (effect.kind !== 'drift' || drifts(box))) ?? [];
const DIRECTIONS: Record<(typeof DRIFTS)[number], [number, number]> = { left: [-1, 0], right: [1, 0], up: [0, -1], down: [0, 1], tl: [-1, -1], tr: [1, -1], bl: [-1, 1], br: [1, 1] };

/** 动态背景。底纹与大字只移动图层，不重新绘制；粒子与骰子由 backdrop.ts 画在画布上。 */
function effectRules(part: (typeof BACKDROPS)[number], box: SkinBox, assetUrl: (path: string) => string): string[] {
  const host = `%MODE%[data-skin-backdrop="${part}"]${PRIORITY}`, at = `${host}>`;
  const marks = (box.marks ?? []).flatMap((mark) => markLayers(mark, null));
  const over = marks.length ? [`${host}::after{content:"";position:absolute;inset:0;${backgrounds(marks).join(';')}}`] : [];
  const move = (kind: string, inset: string, layers: Layer[], x: number, y: number, seconds: number) => [
    `${at}[data-effect="${kind}"]{position:absolute;inset:${inset};${backgrounds(layers).join(';')};will-change:transform;animation:dn-skin-${kind}-${part} ${round(seconds)}s linear infinite}`,
    `@keyframes dn-skin-${kind}-${part}{to{transform:translate(${x}px,${y}px)}}`];
  return [...over, ...playable(box).flatMap((effect) => {
    if (effect.kind === 'bands') {
      // 每组一层，只平移合成层。旋转前留出覆盖四角的余量。各组的宽度不同，上下位置会慢慢错开。
      // 旋转后四角露出的距离。
      const spare = Math.ceil(Math.sin((Math.abs(effect.angle) * Math.PI) / 180) * 50 + 0.5);
      const { height, groups } = bandTiles(effect), bands = `${at}[data-effect="bands"]`;
      return [
        `${bands}{position:absolute;inset:${-spare}vw ${-spare}vh;transform:rotate(${-effect.angle}deg);overflow:hidden}`,
        `${bands}>i{position:absolute;animation:dn-bands linear infinite${effect.to === 'right' ? ' reverse' : ''}}`,
        ...groups.map(({ url, period }, i) => `${bands}>i${i ? '+i' : ''}{--dn-run:${-period}px;inset:0 ${-period}px 0 0;background:${url} 0 0/${period}px ${height}px repeat;animation-duration:${round(period / effect.speed)}s}`),
        '@keyframes dn-bands{to{transform:translateX(var(--dn-run))}}',
        `html[${MOTION_OFF}] ${bands.replace('%MODE%', '')}>i{animation-play-state:paused!important}`,
        `@media (prefers-reduced-motion:reduce){${bands}>i{animation:none}}`,
      ];
    }
    if (effect.kind === 'marquee') {
      const [layer, period] = marqueeLayer(effect), right = effect.to === 'right';
      return move('marquee', right ? `0 0 0 ${-period}px` : `0 ${-period}px 0 0`, [layer], right ? period : -period, 0, period / effect.speed);
    }
    if (effect.kind !== 'drift') return [`${at}[data-effect="${effect.kind}"]{color:${effect.color}}`];
    const period = driftPeriod(box.texture);
    if (!box.texture || !period) return [];
    const [x, y] = DIRECTIONS[effect.to], [across, down] = period;
    const inset = [y > 0 ? -down : 0, x < 0 ? -across : 0, y < 0 ? -down : 0, x > 0 ? -across : 0].map((side) => `${side}px`).join(' ');
    return move('drift', inset, textureLayers(box.texture, assetUrl), x * across, y * down, (x ? across : down) / effect.speed);
  })];
}

function rules(part: SkinPart, state: SkinState | null, box: SkinBox, assetUrl: (path: string) => string, mode: SkinMode): string[] {
  const suffix = state ? STATE_OVERRIDES[part]?.[state] ?? STATE_SELECTORS[state] : '';
  const surface = SELECTORS[part] ?? [`[data-skin="${part}"]`];
  const groups = declarations(part, box, assetUrl, mode);
  return (Object.keys(OWNERS) as (keyof typeof OWNERS)[]).map((group) => {
    const list = groups[group];
    if (!list.length) return '';
    // 表头单元格各自带有文字颜色与字重，直接设在单元格上。
    const targets = part === 'table.header' && (group === 'text' || group === 'all') ? surface.map((target) => `${target} th`)
      : part === 'page' && group === 'bg' && playable(box).length ? ['[data-skin-backdrop="page"]'] : surface;
    return `${targets.map((target) => `%MODE%${target}${PRIORITY}${part === 'toast' && group !== 'all' ? PLAIN_TOAST : OWNERS[group]}${suffix}`).join(',')}{${list.join(';')}}`;
  });
}

function backgrounds(layers: readonly Layer[]): string[] {
  const column = (i: number, none: string) => layers.map((layer) => layer[i]).join(',') || none;
  return [`background-image:${column(0, 'none')}`, `background-position:${column(1, '0 0')}`, `background-size:${column(2, 'auto')}`,
    `background-repeat:${column(3, 'repeat')}`, 'background-origin:border-box'];
}

/** 单色外框。胶囊形直接使用元件自己的外框，其余沿外形画成图片，粗细不影响排版。 */
function borderPaint({ color, width }: NonNullable<SkinBox['border']>, shape: SkinBox['shape']): string[] {
  if (!shape || shape.style === 'pill') return ['border-image:none', `border-color:${color}`];
  if (shape.plate) return ['border-color:transparent', `border-image:${plateBorder(shape.plate, color, width)}`];
  const edge = Math.ceil(Math.max(...shape.corners, 2) + width);
  return ['border-color:transparent', `border-image:${outline(shape.corners, shape.style === 'cut', width, color, edge)} ${edge} / ${edge}px stretch`];
}

function declarations(part: SkinPart, box: SkinBox, assetUrl: (path: string) => string, mode: SkinMode): Record<keyof typeof OWNERS, string[]> {
  const bg: string[] = [], text: string[] = [], border: string[] = [], all: string[] = [];
  const { fill, shape, marks, texture, image } = box;

  // 从上到下：角标与色条、底纹、渐变；纯色放在 background-color。
  const layers: Layer[] = (marks ?? []).flatMap((mark, i) => markLayers(mark, part === 'login' ? null : pageNameVariable(mode, i)));
  if (texture && !drifts(box)) layers.push(...textureLayers(texture, assetUrl));
  if (fill && typeof fill !== 'string') layers.push([`linear-gradient(${fill.angle}deg,${fill.from},${fill.to})`, '0 0', '100% 100%', 'no-repeat']);
  // 状态可能去掉平时的渐变、底纹或色条，因此没有图层时也要写明。
  if (layers.length || marks === null || texture === null || fill !== undefined) bg.push(...backgrounds(layers));
  if (fill !== undefined) bg.push(`background-color:${typeof fill === 'string' ? fill : 'transparent'}`);

  if (box.text) {
    text.push(`color:${box.text}`);
    if (part === 'sidebar' || part === 'topbar') text.push(`--skin-bar-text:${box.text}`);
    if (part === 'nav.item' || part === 'nav.destructive') text.push(`--skin-nav-text:${box.text}`);
  }

  if (image) border.push(...imageBorder(image, assetUrl));
  else if (box.border) border.push(...borderPaint(box.border, shape));
  else if (box.border === null) border.push('border-image:none', 'border-color:transparent');

  if (shape) {
    // 设置页的选项卡在宽屏上竖向排列，圆角过大时会变成椭圆。
    if (shape.style === 'pill') all.push(`border-radius:${part === 'tabs' ? '24px' : '9999px'}`, 'clip-path:none');
    else if (shape.style === 'round') all.push(`border-radius:${shape.corners.map((c) => `${c}px`).join(' ')}`, 'clip-path:none');
    else {
      all.push('border-radius:0', `clip-path:${shape.plate ? `var(${plateName(shape.plate)})` : polygon(shape.corners)}`);
      // 切角会裁掉外圈的焦点框，改在元件内侧绘制。
      if (FOCUSABLE.has(part)) all.push('--tw-ring-shadow:0 0 #0000', '--tw-ring-offset-shadow:0 0 #0000');
    }
  }
  // 切角会连同阴影一起裁掉，App 也不为切角绘制阴影。
  // 胶囊的弧度取决于实际高度，使用内侧阴影画轮廓，不改变布局或压缩标签。
  const pillEdge = shape?.style === 'pill' && box.border && !image &&
    (box.motion?.kind === 'drive' || box.motion?.kind === 'pop' || part === 'switch.thumb' || part === 'tabs' && box.shadow === null)
    ? `inset 0 0 0 ${box.border.width}px ${box.border.color}` : '';
  if ((box.shadow !== undefined || pillEdge) && !clipped(shape)) {
    const value = box.shadow ? `${box.shadow.x}px ${box.shadow.y}px ${box.shadow.blur}px ${box.shadow.color}` : '0 0 #0000';
    if (pillEdge) border.push(`--dn-edge:${pillEdge},`);
    all.push(`--tw-shadow:${value}`, `box-shadow:var(--tw-ring-offset-shadow,0 0 #0000),var(--tw-ring-shadow,0 0 #0000),${pillEdge ? 'var(--dn-edge,)' : ''}var(--tw-shadow)`);
  }
  if (box.blur !== undefined) bg.push(`backdrop-filter:${box.blur ? `blur(${box.blur}px)` : 'none'}`);
  if (box.thickness) all.push(`height:${box.thickness}px`);
  if (box.pad) all.push(`padding:${box.pad.map((side) => `${side}px`).join(' ')}`);
  if (box.accent) text.push(`--skin-nav-accent:${box.accent}`);
  else if (part === 'brand' && box.text) text.push('--skin-nav-accent:currentColor');
  if (box.iconColor) all.push(`--skin-logo-tint:${box.iconColor}`);
  if (box.iconSize) all.push(`--skin-logo-size:${box.iconSize}px`);
  if (box.font && (part === 'brand' || part === 'breadcrumb')) all.push('font-synthesis:weight style');
  if (box.font?.size) all.push(`font-size:${box.font.size}px`, 'line-height:1.2');
  if (typeof box.font?.face === 'string') {
    const families = { system: 'system-ui,sans-serif', sans: 'Inter,sans-serif', serif: 'Georgia,serif', mono: 'ui-monospace,monospace' };
    all.push(`font-family:${families[box.font.face]}`);
  }
  if (box.font?.weight) all.push(`font-weight:${box.font.weight}`);
  if (box.font?.spacing !== undefined) all.push(`letter-spacing:${box.font.spacing}em`);
  if (box.font?.upper !== undefined) all.push(`text-transform:${box.font.upper ? 'uppercase' : 'none'}`);
  if (box.font?.italic !== undefined) all.push(`font-style:${box.font.italic ? 'italic' : 'normal'}`);
  return { bg, text, border, all };
}

/** 主题图标是深浅两张图片；皮肤里改用文字颜色绘制，任何底色上都看得清。 */
const ICONS = `[data-skin-icon]${PRIORITY}{background:currentColor;mask:var(--skin-icon) center/contain no-repeat}[data-skin-icon]>img${PRIORITY}{display:none}`;

/** 关闭按钮原本有一半在提示框外，切角会把它裁掉，移到框内。 */
const TOAST_CLOSE = `[data-sonner-toast][data-styled="true"] [data-close-button]${PRIORITY}{left:auto;right:8px;top:8px;transform:none}`;

/**
 * 登录卡片的外框，由 login-card.tsx 绘制结构。上下机壳比卡片宽，卡片从两端开口的正中伸出来，盖在机壳前面。
 * 图案放在左上角，超出卡片的部分裁掉；宽屏上标题与表单排在图案右侧，窄屏上只有标题在右侧，图案按比例缩小。
 * App 的 skin_frame.dart 使用相同的尺寸。
 */
const REEL = { over: 14, top: 78, bottom: 52, lap: 22, slot: 22, pad: [54, 48, 50], narrow: 560, small: 0.55, tight: [44, 20, 40] } as const;
function frameRules(skin: Skin, mode: SkinMode, assetUrl: (path: string) => string): string[] {
  const frame = skin.parts['login.card']?.[mode].normal.frame;
  if (!frame) return [];
  const at = `%MODE%[data-login-frame]${PRIORITY}`, cap = `${at}>[data-login-cap]`, top = `${at}>[data-login-cap="top"]`, bottom = `${at}>[data-login-cap="bottom"]`, card = `${at}>[data-skin="login.card"]`;
  const { color, size, x, y } = frame, dark = (ratio: number) => mix(color, '#000000FF', ratio), edge = dark(0.86), font = skin.parts['page.title']?.[mode].normal.font;
  const shell = `linear-gradient(${mix(color, '#FFFFFFFF', 0.1)},${color} 42%,${dark(0.42)})`;
  const hole = (y: number, tone: string) => `radial-gradient(circle at 4.5px ${y}px,${tone} 2px,#0000 2.7px) 0 0/9px 9px`;
  // 图案露出的右缘与下缘；图片四周通常留有空白。
  const right = Math.max(0, x + size * 0.86 + 8), low = Math.max(0, y + size * 0.9), art = (scale: number) => `left:${round(x * scale)}px;top:${round(y * scale)}px;width:${round(size * scale)}px;height:${round(size * scale)}px`;
  const [above, side, below] = REEL.pad, [tightAbove, tightSide, tightBelow] = REEL.tight;
  const arrow = dataUrl("<svg xmlns='http://www.w3.org/2000/svg' width='20' height='9'><path d='M1 0H19Q20.500 .8 19 2L11.500 8Q10 9 8.500 8L1 2Q-.5 .8 1 0Z' fill='#fff'/></svg>");
  const reel = frame.kind === 'reel' ? [`${cap}{position:relative;margin-inline:-${REEL.over}px;border:2px solid ${edge};border-radius:12px;background:${shell};box-shadow:inset 0 1px #FFFFFF26,0 8px 18px #00000080}`,
    `${top}{height:${REEL.top}px;margin-bottom:-${REEL.lap}px}${bottom}{height:${REEL.bottom}px;margin-top:-${REEL.lap}px}`,
    `${cap}::before{content:"";position:absolute;inset:auto 6px 9px;height:${REEL.slot}px;border-radius:${REEL.slot / 2}px;background:#000;box-shadow:0 1px #FFFFFF1F}${bottom}::before{inset:9px 6px auto}`,
    `${cap}::after{content:"";position:absolute;right:-10px;top:16px;width:8px;height:34px;border:2px solid ${edge};border-left:0;border-radius:0 5px 5px 0;background:${shell}}${bottom}::after{top:8px;height:28px}`,
    `${cap}>i{position:absolute;top:13px;left:24px;width:45px;height:27px;background:${hole(4, '#000')},${hole(5, '#FFFFFF2E')}}${cap}>i+i{left:auto;right:24px}${frame.vents ? '' : `${cap}>i{display:none}`}`,
    `${cap}>svg{position:absolute;left:50%;top:13px;height:26px;max-width:56%;translate:-50%;overflow:visible;fill:${dark(0.7)};filter:drop-shadow(0 1px #FFFFFF2E)}`,
    `${card}::after{content:"";position:absolute;inset:0;pointer-events:none;background:${frame.arrow ? `${arrow} 50% calc(100% - 9px) no-repeat,` : ''}linear-gradient(#000C,#0000 20px),linear-gradient(0deg,#000C,#0000 20px)}`,
  ] : [`${cap}{display:none}`];
  return [`${at}{position:relative;width:100%;max-width:${frame.width}px;container-type:inline-size}`, ...reel,
    `${card}{position:relative;z-index:1;width:100%;max-width:none;overflow:hidden;display:flow-root;padding:${above}px ${side}px ${below}px}`,
    `${card}>[data-login-art]{position:absolute;${art(1)};${frame.src ? `background:${assetUrl(frame.src)} 50%/contain no-repeat;rotate:${frame.rotate}deg` : 'display:none'};pointer-events:none}`,
    `${card}>:is([data-login-title],[data-login-body]){position:relative;margin-left:${frame.src ? `min(${round(Math.max(0, right - side))}px,100% - 280px)` : 0}}`,
    `${card}>[data-login-title]{margin-bottom:26px}${card} h1{font-size:42px;line-height:1.12;font-weight:${font?.weight ?? 700};font-style:${font?.italic ? 'italic' : 'normal'}}`,
    `@container (max-width:${REEL.narrow - 1}px){${cap}{margin-inline:-6px}${cap}::after{right:-7px;width:5px}${card}{padding:${tightAbove}px ${tightSide}px ${tightBelow}px}${card}>[data-login-art]{${art(REEL.small)}}${card} h1{font-size:30px}`
    + `${card}>[data-login-title]{display:flex;flex-direction:column;justify-content:center;margin-bottom:20px;${frame.src ? `min-height:${round(Math.max(0, low * REEL.small - tightAbove))}px;margin-left:min(${round(Math.max(0, right * REEL.small - tightSide))}px,50%)` : ''}}${card}>[data-login-body]{margin-left:0}}`];
}

/** 登录页有自己的背景时不显示默认的光晕；宽屏上卡片可以靠左或靠右。 */
function loginRules(skin: Skin): string {
  const login = skin.parts.login?.light.normal ?? skin.parts.login?.dark.normal;
  if (!login) return '';
  const place = login.place === 'left' ? 'flex-start' : login.place === 'right' ? 'flex-end' : null;
  return `[data-skin="login"]>.login-orb${PRIORITY}{display:none}`
    // 窄而矮的窗口放不下页码组合，避免压住页脚。
    + '@media (max-width:959px) and (max-height:759px){[data-skin="login"]{--skin-login-index:0 0}}'
    + (place ? `@media (min-width:960px){[data-skin="login"]${PRIORITY}{align-items:${place};padding-inline:max(4rem,12vw)}}` : '');
}

/** 滚动条的滑块。它是浏览器绘制的，只能更改颜色、圆角与粗细；不支持这种写法的浏览器只更改颜色。 */
function scrollbarRules({ normal, states }: NonNullable<Skin['parts'][SkinPart]>[SkinMode]): string[] {
  const thumb = '%MODE%::-webkit-scrollbar-thumb', rule = (selector: string, list: string[]) => (list.length ? `${selector}{${list.join(';')}}` : '');
  const color = ({ fill }: SkinBox) => (fill === undefined ? '' : fill === null ? 'transparent' : typeof fill === 'string' ? fill : fill.from);
  const look = (box: SkinBox) => [...(color(box) ? [`background-color:${color(box)}`] : []),
    ...(box.shape ? [`border-radius:${box.shape.style === 'pill' ? 999 : clipped(box.shape) ? 0 : box.shape.corners[0]}px`] : [])];
  return [rule('%MODE%::-webkit-scrollbar', normal.thickness ? [`width:${normal.thickness}px`, `height:${normal.thickness}px`] : []),
    rule(thumb, look(normal)), rule(`${thumb}:hover`, states.hover ? look(states.hover) : []),
    color(normal) ? `@supports not selector(::-webkit-scrollbar){%MODE%body{scrollbar-color:${color(normal)} transparent}}` : ''];
}

const SQUARE = 8, GAP = 4, SQUARES = 5;
/** 在直线上来回移动的标记：细线、平直的色带，或描边的胶囊。 */
const TRACKS = {
  line: { width: 168, height: 3, mark: 28 },
  bar: { width: 168, height: 6, mark: 34 },
  pill: { width: 150, height: 14, mark: 34 },
} as const;
const BRACKET = { arm: 10, line: 2, open: 7, mark: 12, pad: [18, 26] } as const;
/** 逐个字母升起的载入文字；没有文字时改用圆环。 */
const risingLabel = (skin: Skin, mode: SkinMode) => {
  const box = skin.parts.loading?.[mode].normal;
  return box?.spinner === 'rise' && box.label?.text ? box.label : undefined;
};
/** 每个字母间隔、升起、停留、退场与下一轮之前的秒数。App 的 skin_widgets.dart 使用相同的数值。 */
const RISE = { gap: 0.07, enter: 0.34, hold: 0.4, leave: 0.26, rest: 0.12 } as const;
/** 字母由 skin-loader.tsx 绘制，每次显示都从第一个字母开始。全部升起后仍未载入完成，就从第一个字母起向上退场。 */
function riseRules(at: string, look: SkinLabel, ink: string): string[] {
  const { height, paths } = loaderLetters(look), slide = round(height * (look.italic ? 0.18 : 0)), last = (paths.length - 1) * RISE.gap;
  const leaving = last + RISE.enter + RISE.hold, whole = leaving + last + RISE.leave + RISE.rest, share = (seconds: number) => `${round((seconds / whole) * 100)}%`;
  return [`${at}>*{display:none}`, `${at}>[data-loader]{display:block;overflow:hidden;color:var(--primary)}`,
    `@media (prefers-reduced-motion:no-preference){${at} path{animation:dn-skin-rise ${round(whole)}s linear calc(var(--i)*${RISE.gap}s) infinite backwards}`
    + `${at}${MOVING}>[data-loader]{--dn-tint:${ink};animation:dn-skin-ink .85s ease-in-out infinite alternate}}`,
    '@keyframes dn-skin-ink{to{color:var(--dn-tint)}}',
    `@keyframes dn-skin-rise{0%{transform:translate(${-slide}px,${height}px);animation-timing-function:cubic-bezier(.2,.8,.3,1)}${share(RISE.enter)},${share(leaving)}{transform:none;animation-timing-function:cubic-bezier(.6,0,.9,.5)}${share(leaving + RISE.leave)},100%{transform:translate(${slide}px,${-height}px)}}`];
}

/** 整页载入的动画与文字。元件平时不参与排版，启用后才成为一列。 */
function loadingRules(skin: Skin, mode: SkinMode): string[] {
  const loading = skin.parts.loading?.[mode].normal;
  if (!loading) return [];
  const at = `%MODE%[data-skin="loading"]${PRIORITY}`, step = SQUARE + GAP;
  const out = [`${at}{display:inline-flex;flex-direction:column;align-items:center;gap:16px}`], rising = risingLabel(skin, mode);
  if (rising) return [...out, ...riseRules(at, rising, loading.text ?? 'var(--primary)')];
  if (loading.spinner === 'blocks') out.push(`${at}>*{display:none}`,
    `${at}::before{content:"";width:${step * SQUARES - GAP}px;height:${SQUARE}px;background:linear-gradient(currentColor,currentColor) 0 0/${SQUARE}px 100% no-repeat,`
    + `color-mix(in srgb,currentColor 25%,transparent);mask:repeating-linear-gradient(90deg,#000 0 ${SQUARE}px,transparent ${SQUARE}px ${step}px);animation:dn-skin-blocks 1s steps(${SQUARES}) infinite}`,
    `@keyframes dn-skin-blocks{to{background-position:${step * SQUARES}px 0,0 0}}`);
  else if (loading.spinner === 'diamond') out.push(`${at}>*{display:none}`,
    `${at}::before{content:"";width:18px;height:18px;margin:4px;border:2px solid currentColor;transform:rotate(45deg);animation:dn-skin-diamond 1.6s cubic-bezier(.7,0,.3,1) infinite}`,
    '@keyframes dn-skin-diamond{to{transform:rotate(225deg)}}');
  else if (loading.spinner === 'line' || loading.spinner === 'bar' || loading.spinner === 'pill') {
    const kind = loading.spinner, { width, height, mark } = TRACKS[kind], ease = 'cubic-bezier(.65,0,.35,1) infinite alternate';
    const faint = `color-mix(in srgb,currentColor ${kind === 'bar' ? 14 : 30}%,transparent)`, fill = 'linear-gradient(var(--primary),var(--primary))';
    // 文字在线的左上方；胶囊左右对称，文字居中。
    out.push(kind === 'pill' ? `${at}{flex-direction:column-reverse;gap:14px;width:${width}px}` : `${at}{flex-direction:column-reverse;align-items:flex-start;gap:12px;width:${width}px}`, `${at}>*{display:none}`);
    // 字母图片四周留有描边的空隙，向左移动后与线的起点对齐。
    if (kind !== 'pill') out.push(`${at}::after{margin-left:-2px}`,
      `${at}::before{content:"";width:100%;height:${height}px;background:${fill} 0 0/${mark}px 100% no-repeat,linear-gradient(${faint},${faint}) 0 50%/100% ${kind === 'line' ? '1px' : '100%'} no-repeat;animation:dn-skin-line 1.7s ${ease}}`,
      '@keyframes dn-skin-line{to{background-position:100% 0,0 50%}}');
    else {
      // 描边 2 像素，标记与描边之间留 2 像素。
      const size = height - 8, cap = (x: string) => `radial-gradient(circle at ${x} 50%,var(--primary) ${size / 2 - 0.5}px,#0000 ${size / 2}px)`;
      out.push(`${at}::before{content:"";box-sizing:border-box;width:100%;height:${height}px;padding:2px;border:2px solid currentColor;border-radius:99px;`
        + `background:${cap(`${size / 2}px`)} 0 0/${mark}px 100% no-repeat content-box,${cap(`calc(100% - ${size / 2}px)`)} 0 0/${mark}px 100% no-repeat content-box,${fill} ${size / 2}px 0/${mark - size}px 100% no-repeat content-box;`
        + `background-origin:content-box;animation:dn-skin-pill 1.7s ${ease}}`,
        `@keyframes dn-skin-pill{to{background-position:100% 0,100% 0,calc(100% - ${size / 2}px) 0}}`);
    }
  } else if (loading.spinner === 'bracket') {
    // 左上与右下的角括号围住文字，缓慢地张开与收拢；右上是主色的短标记。
    const { arm, line, open, mark, pad: [y, x] } = BRACKET, ink = 'linear-gradient(currentColor,currentColor)', far = `calc(100% - ${open}px)`;
    const places = (near: string, end: string) => `${near} ${near},${near} ${near},${end} ${end},${end} ${end},${end} ${near}`;
    out.push(`${at}{position:relative;padding:${y}px ${x}px}`, `${at}>*{display:none}`,
      `${at}::before{content:"";position:absolute;inset:0;background:${[`${arm}px ${line}px`, `${line}px ${arm}px`, `${arm}px ${line}px`, `${line}px ${arm}px`].map((size) => `${ink} 0 0/${size} no-repeat`).join(',')},linear-gradient(var(--primary),var(--primary)) 0 0/${mark}px ${mark / 4}px no-repeat;`
        + `background-position:${places(`${open}px`, far)};animation:dn-skin-bracket 1.4s ease-in-out infinite alternate}`,
      `@keyframes dn-skin-bracket{to{background-position:${places('0px', '100%')}}}`);
  } else if (typeof loading.spinner === 'object') out.push(...spinRules(at, loading.spinner));
  else out.push(`${at}>*{color:inherit;border-top-color:currentColor}`);
  if (loading.label?.text) {
    const [image, , size] = textLayer({ ...loading.label, kind: 'text', at: 'tl', x: 0, y: 0, rotate: 0, color: '#000000FF' }, loading.label.text), [width, height] = size.split(' ');
    // 文字用字母轮廓绘制，不受系统字体影响；颜色与动画相同。
    out.push(`${at}::after{content:"";width:${width};height:${height};background:currentColor;mask:${image} 0 0/100% 100% no-repeat}`);
  }
  return [...out, `@media (prefers-reduced-motion:reduce){${at}::before{animation:none}}`];
}

/** 自带图形的载入动画。App 的 skin_widgets.dart 使用相同的幅度。 */
const SPINS: Record<SkinSpinner['move'], [frames: string, timing: string]> = {
  spin: ['to{transform:rotate(360deg)}', 'linear infinite'],
  swing: ['from{transform:rotate(-18deg)}to{transform:rotate(18deg)}', 'ease-in-out infinite alternate'],
  beat: ['from{transform:scale(.82)}to{transform:scale(1.06)}', 'ease-in-out infinite alternate'],
  bounce: ['from{transform:translateY(12%) scale(1.08,.9)}to{transform:translateY(-22%)}', 'cubic-bezier(.3,.6,.4,1) infinite alternate'],
  flip: ['to{transform:perspective(400px) rotateY(360deg)}', 'linear infinite'],
};
function spinRules(at: string, { figure, size, move, seconds }: SkinSpinner): string[] {
  const [frames, timing] = SPINS[move], width = round((figure.width * size) / 1000);
  return [`${at}>*{display:none}`,
    `${at}::before{content:"";width:${width}px;height:${size}px;background:currentColor;mask:${shapeMask(figure)} 50%/100% 100% no-repeat;transform-origin:50% ${move === 'bounce' ? '100%' : '50%'};animation:dn-skin-turn ${seconds}s ${timing}}`,
    `@keyframes dn-skin-turn{${frames}}`];
}

const FOCUSABLE = new Set<SkinPart>(['nav.item', 'nav.destructive', 'button.primary', 'button.secondary', 'button.outline', 'button.ghost', 'button.destructive',
  'input', 'switch', 'checkbox', 'tabs.item']);

/** 切角零件的焦点框：画在内侧，跟随文字颜色，任何底色上都看得见。 */
function focusRules(skin: Skin): string {
  const cut = [...FOCUSABLE].filter((part) => clipped(skin.parts[part]?.light.normal.shape));
  if (!cut.length) return '';
  return `${cut.map((part) => `[data-skin="${part}"]${PRIORITY}${KEYED}`).join(',')}{outline:2px solid currentColor;outline-offset:-4px}`;
}

/* ── 几何 ────────────────────────────────────────────────── */

/** 同一个外形在各个状态里只写一次轮廓，其余引用变量。名称由内容决定。 */
function plateName({ figure, height, slice }: SkinPlate): string {
  let hash = 0;
  for (const char of `${figure.path} ${figure.width} ${height} ${slice}`) hash = (Math.imul(hash, 31) + char.charCodeAt(0)) | 0;
  return `--skin-plate-${(hash >>> 0).toString(36)}`;
}
function plateRules(skin: Skin): string {
  const plates = new Map<string, SkinPlate>();
  for (const part of SKIN_PART_NAMES) for (const mode of SKIN_MODES) {
    const entry = skin.parts[part]?.[mode];
    if (entry) for (const { shape } of [entry.normal, ...Object.values(entry.states)]) if (shape?.plate) plates.set(plateName(shape.plate), shape.plate);
  }
  return plates.size ? `:root{${[...plates].map(([name, plate]) => `${name}:${platePolygon(plate)}`).join(';')}}` : '';
}

function polygon([tl, tr, br, bl]: SkinShape['corners']): string {
  return `polygon(${[`${tl}px 0`, `calc(100% - ${tr}px) 0`, `100% ${tr}px`, `100% calc(100% - ${br}px)`, `calc(100% - ${br}px) 100%`,
    `${bl}px 100%`, `0 calc(100% - ${bl}px)`, `0 ${tl}px`].join(',')})`;
}

/** 九宫格描边：四角按原尺寸绘制，四边拉伸；只画线，不遮挡底色与底纹。 */
function outline(corners: SkinShape['corners'], cut: boolean, width: number, color: string, edge: number): string {
  const size = edge * 3, inset = width / 2, far = size - inset;
  // 直边内缩 inset 时，45 度斜边与直边的交点要多移动 inset × (√2 − 1)。
  const [tl, tr, br, bl] = corners.map((corner) => round(!corner ? 0 : cut ? corner + inset * (Math.SQRT2 - 1) - inset : Math.max(0, corner - inset)));
  const turn = (radius: number, x: number, y: number) => (!radius ? '' : cut ? `L${x} ${y}` : `A${radius} ${radius} 0 0 1 ${x} ${y}`);
  const path = `M${inset + tl} ${inset}L${far - tr} ${inset}${turn(tr, far, inset + tr)}L${far} ${far - br}${turn(br, far - br, far)}`
    + `L${inset + bl} ${far}${turn(bl, inset, far - bl)}L${inset} ${inset + tl}${turn(tl, inset + tl, inset)}Z`;
  return dataUrl(`<svg xmlns='http://www.w3.org/2000/svg' width='${size}' height='${size}'><path d='${path}' fill='none' ${paint('stroke', color)} stroke-width='${width}'/></svg>`);
}

function imageBorder(image: SkinImage, assetUrl: (path: string) => string): string[] {
  const width = image.slice.map((edge) => `${round(edge / image.scale)}px`).join(' ');
  return ['border-color:transparent', `border-image:${assetUrl(image.src)} ${image.slice.join(' ')} fill / ${width} stretch`];
}

const STRIPE = 4;
/** [pageName] 是保存页面名称图片的变量；登录页的名称固定，为 null。 */
function markLayers(mark: SkinMark, pageName: string | null): Layer[] {
  if (mark.kind === 'text' && mark.text !== PAGE_NAME) return [textLayer(mark, mark.text)];
  if (mark.kind === 'text' || mark.kind === 'index') {
    const draw = (name: string) => (mark.kind === 'text' ? textLayer(mark, name) : indexLayer(mark, name));
    const [image, position, size] = draw(LOGIN_NAME);
    if (!pageName) {
      const fit = `min(${size.split(' ')[0]},${PAGE_NAME_SPAN}%) auto`;
      return [[image, position, mark.kind === 'index' ? `var(--skin-login-index,${fit})` : fit, 'no-repeat']];
    }
    // 位置只取决于字高，可以事先算好；图片与宽度由页首元件提供。
    return [[`var(${pageName},none)`, position, `var(${pageName}-size,0 0)`, 'no-repeat']];
  }
  if (mark.kind === 'dots') return [dotsLayer(mark)];
  if (mark.kind === 'shape') return [shapeLayer(mark)];
  if (mark.kind === 'bracket') return [bracketLayer(mark)];
  if (mark.kind === 'corner') {
    const toward: Record<Corner, string> = { tl: 'to top left', tr: 'to top right', br: 'to bottom right', bl: 'to bottom left' };
    const at: Record<Corner, string> = { tl: '0 0', tr: '100% 0', br: '100% 100%', bl: '0 100%' };
    return [[`linear-gradient(${toward[mark.at]},transparent 50%,${mark.color} 50%)`, at[mark.at], `${mark.size}px ${mark.size}px`, 'no-repeat']];
  }
  const vertical = mark.side === 'left' || mark.side === 'right';
  const along = { start: '0', center: '50%', end: '100%' }[mark.align];
  const layer = (image: string, thickness: number, offset = 0): Layer => {
    const across = mark.side === 'left' || mark.side === 'top' ? `${offset}px` : offset ? `calc(100% - ${offset}px)` : '100%';
    return [image, vertical ? `${across} ${along}` : `${along} ${across}`, vertical ? `${thickness}px ${mark.length}%` : `${mark.length}% ${thickness}px`, 'no-repeat'];
  };
  if (mark.pattern === 'stripes') return [layer(`repeating-linear-gradient(135deg,${mark.color} 0 ${STRIPE}px,transparent ${STRIPE}px ${STRIPE * 2}px)`, mark.size)];
  if (mark.pattern === 'checker') {
    // 两行方格，靠边缘的一行在先；另一行错开一格。
    const cell = round(mark.size / 2), direction = vertical ? '180deg' : '90deg';
    const row = (first: string, second: string) => `repeating-linear-gradient(${direction},${first} 0 ${cell}px,${second} ${cell}px ${cell * 2}px)`;
    return [layer(row(mark.color, 'transparent'), cell), layer(row('transparent', mark.color), cell, cell)];
  }
  return [layer(`linear-gradient(${mark.color},${mark.color})`, mark.size)];
}

function textureLayers(texture: NonNullable<SkinBox['texture']>, assetUrl: (path: string) => string): Layer[] {
  if (texture.kind === 'image') {
    const url = assetUrl(texture.src);
    if (texture.fit === 'cover') return [[url, '50% 50%', 'cover', 'no-repeat']];
    return [[texture.scale === 1 ? url : `image-set(${url} ${texture.scale}x)`, '0 0', 'auto', 'repeat']];
  }
  if (texture.kind === 'shape') return [shapeTexture(texture)];
  const { color, size } = texture, cell = `${size}px ${size}px`;
  switch (texture.kind) {
    case 'contour': return [contourLayer(color, size)];
    // 与 stripes 方向相反，线与间隔各占一半。
    case 'hatch': return [[`repeating-linear-gradient(45deg,${color} 0 ${round(size * 0.52)}px,transparent ${round(size * 0.52 + 0.4)}px ${round(size - 0.4)}px,${color} ${size}px)`, '0 0', 'auto', 'repeat']];
    case 'cross': return [crossLayer(color, size)];
    case 'lattice': return [latticeLayer(color, size)];
    case 'halftone': return [halftoneLayer(color, size, texture.side)];
    case 'checker': return [[`repeating-conic-gradient(${color} 0 25%,transparent 0 50%)`, '0 0', `${size * 2}px ${size * 2}px`, 'repeat']];
    case 'dots': return [[`radial-gradient(circle at center,${color} 1px,transparent 1.5px)`, '0 0', cell, 'repeat']];
    case 'grid': return ['', '90deg,'].map((angle) => [`linear-gradient(${angle}${color} 1px,transparent 1px)`, '0 0', cell, 'repeat']);
    default: return [[`repeating-linear-gradient(135deg,${color} 0 1px,transparent 1px ${size}px)`, '0 0', 'auto', 'repeat']];
  }
}
