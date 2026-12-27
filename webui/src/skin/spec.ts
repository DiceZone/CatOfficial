/**
 * 皮肤规范（格式 1）。完整说明见 skins/SPEC.md。
 *
 * 皮肤只有数据，没有代码：WebUI 与 App 各自读取同一份 skin.json 并绘制。
 * 改动这里的零件、状态或默认值时，App 的 lib/skin 必须同步，
 * skins/vectors.json 会在两边的测试中核对解析结果是否一致。
 */

import type { SkinFigure, SkinGlyphs } from './assets';

export const SKIN_FORMAT = 1;

export type SkinMode = 'light' | 'dark';
export const SKIN_MODES: readonly SkinMode[] = ['light', 'dark'];

/** 皮肤未给出的颜色使用面板默认值。 */
export const DEFAULT_COLORS = {
  light: {
    background: '#F6F7F9', foreground: '#252A37', card: '#FFFFFF', cardForeground: '#252A37',
    popover: '#FFFFFF', popoverForeground: '#252A37', primary: '#3A3DEE', primaryForeground: '#F8FAFC',
    secondary: '#F0F2F4', secondaryForeground: '#252A37', muted: '#F0F2F4', mutedForeground: '#6B7280',
    accent: '#EEEFF2', accentForeground: '#252A37', destructive: '#EF4444', destructiveForeground: '#F8FAFC',
    border: '#DFE2E7', input: '#D1D4DC', ring: '#3A3DEE',
    sidebar: '#FFFFFF', success: '#22C55E', warning: '#F59E0B', info: '#3B82F6',
  },
  dark: {
    background: '#13151B', foreground: '#EBECEF', card: '#1A1D23', cardForeground: '#EBECEF',
    popover: '#1E2229', popoverForeground: '#EBECEF', primary: '#5659F0', primaryForeground: '#0F172A',
    secondary: '#272B34', secondaryForeground: '#EBECEF', muted: '#272B34', mutedForeground: '#9DA3AF',
    accent: '#2C303A', accentForeground: '#EBECEF', destructive: '#7F1D1D', destructiveForeground: '#F8FAFC',
    border: '#31353F', input: '#3E4451', ring: '#5659F0',
    sidebar: '#1A1D23', success: '#22C55E', warning: '#F59E0B', info: '#3B82F6',
  },
} as const satisfies Record<SkinMode, Record<string, string>>;

/**
 * 未填写时沿用另一个颜色，排在后面的可以引用前面的。primaryText 是强调文字与图标的颜色；
 * load 三项是占用率的进度条与折线，依次为低于 70%、低于 90%、90% 以上；chart 三项是其余折线。
 */
export const COLOR_FALLBACKS = {
  primaryText: 'primary', loadLow: 'success', loadMedium: 'warning', loadHigh: 'destructive',
  chart1: 'primaryText', chart2: 'info', chart3: 'warning',
} as const;
export type SkinColorKey = keyof (typeof DEFAULT_COLORS)['light'] | keyof typeof COLOR_FALLBACKS;
export const SKIN_COLOR_KEYS: readonly SkinColorKey[] = [...Object.keys(DEFAULT_COLORS.light), ...Object.keys(COLOR_FALLBACKS)] as SkinColorKey[];
export type SkinPalette = Record<SkinColorKey, string>;

export type SkinState = 'hover' | 'selected' | 'pressed' | 'focus' | 'disabled' | 'scrolled';
/** 由低到高：同时处于多个状态时，以排在后面的为准。 */
export const SKIN_STATES: readonly SkinState[] = ['hover', 'selected', 'pressed', 'focus', 'disabled', 'scrolled'];

/** 零件可以更改的内容。 */
export type SkinProperty = 'fill' | 'text' | 'border' | 'shape' | 'image' | 'texture' | 'marks' | 'shadow' | 'font' | 'pad'
  | 'accent' | 'iconSize' | 'iconColor' | 'place' | 'thickness' | 'spinner' | 'label' | 'effects' | 'motion' | 'blur' | 'frame' | 'symbol';
/** 有独立外框的元件。 */
const BOX = ['fill', 'text', 'border', 'shape', 'image', 'texture', 'marks', 'shadow', 'font'] as const;
/** 占满一条边或一整行的区域，外形由布局决定；border 只改分隔线颜色。 */
const FLAT = ['fill', 'text', 'border', 'texture', 'marks', 'font'] as const;
/** 页首：页面标题与说明所在的区域，不含右侧按钮。 */
const HEADER = ['fill', 'border', 'shape', 'image', 'texture', 'marks', 'pad'] as const;
/** 标题可以加内距，给色条留出位置。 */
const TITLE = ['fill', 'text', 'shape', 'texture', 'marks', 'font', 'pad'] as const;
const BUTTON = ['hover', 'pressed', 'focus', 'disabled'] as const;
/** 可以带有动效的元件。 */
const ACTIVE = [...BOX, 'motion'] as const;
/** 登录页的背景。启用后不再显示面板默认的光晕。 */
const LOGIN = ['fill', 'texture', 'marks', 'place', 'effects'] as const;

/** 标记：fill 为字母或三角的颜色，border 为描边，label 为“有新版本”显示的文字，symbol 为代替文字或三角的自带图形。 */
const SIGN = ['fill', 'border', 'motion', 'symbol'] as const;

interface PartSpec { allows: readonly SkinProperty[]; states: readonly SkinState[] }

/**
 * 零件清单。`button` 与 `badge` 是分组：`button.primary` 未填写的内容取自 `button`。
 */
export const SKIN_PARTS = {
  page: { allows: [...FLAT, 'effects'], states: [] },
  sidebar: { allows: FLAT, states: [] },
  // scrolled：页面向下滚动后。App 的页面没有顶栏，只使用平时的样子。
  topbar: { allows: [...FLAT, 'blur'], states: ['scrolled'] },
  brand: { allows: ['iconColor', 'iconSize', 'text', 'accent', 'font'], states: [] },
  breadcrumb: { allows: ['text', 'accent', 'font'], states: [] },
  'nav.item': { allows: ACTIVE, states: ['hover', 'selected', 'pressed', 'focus'] },
  'nav.destructive': { allows: ACTIVE, states: ['hover', 'selected', 'pressed', 'focus'] },
  'page.header': { allows: HEADER, states: [] },
  'page.title': { allows: TITLE, states: [] },
  'section.title': { allows: TITLE, states: [] },
  card: { allows: BOX, states: [] },
  row: { allows: FLAT, states: ['hover', 'pressed'] },
  'button.primary': { allows: ACTIVE, states: BUTTON },
  'button.secondary': { allows: ACTIVE, states: BUTTON },
  'button.outline': { allows: ACTIVE, states: BUTTON },
  'button.ghost': { allows: ACTIVE, states: BUTTON },
  'button.destructive': { allows: ACTIVE, states: BUTTON },
  // 上一页、下一页这类只有左右箭头的按钮。
  'button.step': { allows: ACTIVE, states: BUTTON },
  input: { allows: ACTIVE, states: ['hover', 'focus', 'disabled'] },
  switch: { allows: BOX, states: ['selected', 'focus', 'disabled'] },
  'switch.thumb': { allows: BOX, states: ['selected', 'disabled'] },
  checkbox: { allows: BOX, states: ['hover', 'selected', 'focus', 'disabled'] },
  tabs: { allows: BOX, states: [] },
  'tabs.item': { allows: ACTIVE, states: ['hover', 'selected', 'focus', 'disabled'] },
  'badge.neutral': { allows: BOX, states: [] },
  'badge.primary': { allows: BOX, states: [] },
  'badge.success': { allows: BOX, states: [] },
  'badge.warning': { allows: BOX, states: [] },
  'badge.danger': { allows: BOX, states: [] },
  'badge.info': { allows: BOX, states: [] },
  dialog: { allows: [...BOX, 'effects'], states: [] },
  // 标题以下、按钮以上的主要内容区。
  'dialog.body': { allows: BOX, states: [] },
  // 弹窗打开时盖住其余内容的一层。
  overlay: { allows: ['fill', 'texture', 'blur'], states: [] },
  menu: { allows: BOX, states: [] },
  'menu.item': { allows: ACTIVE, states: ['hover', 'selected', 'disabled'] },
  tooltip: { allows: BOX, states: [] },
  toast: { allows: BOX, states: [] },
  progress: { allows: [...BOX, 'thickness'], states: [] },
  'progress.bar': { allows: ACTIVE, states: [] },
  scrollbar: { allows: ['fill', 'shape', 'thickness'], states: ['hover'] },
  loading: { allows: ['text', 'spinner', 'label'], states: [] },
  login: { allows: LOGIN, states: [] },
  'login.card': { allows: [...BOX, 'frame'], states: [] },
  // “有新版本”与“需要留意”的标记。没有填写时使用面板默认的图标。
  'sign.new': { allows: [...SIGN, 'label'], states: [] },
  'sign.alert': { allows: SIGN, states: [] },
  'table.header': { allows: FLAT, states: [] },
  'table.row': { allows: FLAT, states: ['hover', 'selected'] },
} as const satisfies Record<string, PartSpec>;

export type SkinPart = keyof typeof SKIN_PARTS;
export const SKIN_PART_NAMES = Object.keys(SKIN_PARTS) as SkinPart[];
/** 分组：只用来被同名零件继承，自身不对应界面元素。 */
export const SKIN_GROUPS: readonly string[] = ['button', 'badge'];
/** 未填写的内容取自另一个零件。 */
export const SKIN_INHERITS: Partial<Record<SkinPart, SkinPart>> = { 'login.card': 'card', 'button.step': 'button.outline' };

export type Side = 'left' | 'right' | 'top' | 'bottom';
export type Corner = 'tl' | 'tr' | 'br' | 'bl';

export interface SkinGradient { from: string; to: string; angle: number }
export interface SkinBorder { color: string; width: number }
export interface SkinShape {
  /** custom 使用自带图形的轮廓，见 plate。 */
  style: 'round' | 'cut' | 'pill' | 'custom'; corners: [number, number, number, number]; plate?: SkinPlate;
}
/** 自带图形作为元件外形：height 为图形原本的高度，slice 依次为上、右、下、左不拉伸的部分，单位都是像素。 */
export interface SkinPlate { figure: SkinFigure; height: number; slice: [number, number, number, number] }
/** 外形由裁切形成：阴影、外圈的焦点框与发光会一起被裁掉。 */
export const clipped = (shape: SkinShape | undefined): boolean => shape?.style === 'cut' || shape?.style === 'custom';
export interface SkinImage { src: string; slice: [number, number, number, number]; scale: number }
export type SkinPattern = 'dots' | 'grid' | 'lattice' | 'stripes' | 'hatch' | 'cross' | 'checker' | 'contour' | 'halftone';
/** 各种底纹的 [最小, 最大, 默认] 大小。 */
export const TEXTURE_SIZES: Record<SkinPattern, readonly [number, number, number]> = {
  dots: [3, 64, 12], grid: [3, 240, 12], lattice: [40, 320, 160], stripes: [3, 64, 12], hatch: [3, 64, 5], cross: [8, 240, 32], checker: [3, 64, 12],
  contour: [200, 1200, 640], halftone: [4, 24, 8],
};
/** 半调网点由边缘向内逐行缩小的行数。 */
export const HALFTONE_ROWS = 14;
export type SkinTexture =
  | { kind: Exclude<SkinPattern, 'halftone'>; color: string; size: number }
  | { kind: 'halftone'; color: string; size: number; side: 'top' | 'bottom' }
  /** 重复排列的自带图形：size 为高度，gap 为间隔，stagger 时单双行错开半格。 */
  | { kind: 'shape'; figure: SkinFigure; color: string; size: number; gap: number; rotate: number; stagger: boolean }
  /** cover 铺满整个零件，只显示一张；tile 平铺。 */
  | { kind: 'image'; src: string; scale: number; fit: 'tile' | 'cover' };
export const FACES = ['bold', 'mono', 'line'] as const;
/** 随面板附带的字形，或皮肤自带的字体。 */
export type SkinFace = (typeof FACES)[number] | SkinGlyphs;
export interface SkinTextMark {
  kind: 'text'; text: string; at: Corner; size: number; color: string;
  /** bold 为粗体，mono 为等宽字体，line 为细线字母。 */
  face: SkinFace;
  /** 描边粗细；0 为实心，细线字母则使用默认粗细。 */
  outline: number;
  /** 字母宽度的倍率。 */
  stretch: number;
  spacing: number; italic: boolean; rotate: 0 | 90 | -90;
  /** 与所在角的距离。 */
  x: number; y: number;
}
/** 页码与页面名称的组合：大号页码截去下方约三分之一，名称紧接在切口下方，右侧是“// 01 / 38”与小字。 */
export interface SkinIndexMark {
  kind: 'index'; at: Corner; size: number;
  /** 页码的颜色；其余文字使用 ink。 */
  color: string; ink: string;
  label: string; x: number; y: number;
  /** 自带的字体，没有时为粗体；“// 01 / 38”一直是细线字母。 */
  face?: SkinGlyphs;
}
/** 自带图形可以放的位置：四角、四边的中间与正中。 */
export const SPOTS = ['tl', 'top', 'tr', 'left', 'center', 'right', 'bl', 'bottom', 'br'] as const;
export type Spot = (typeof SPOTS)[number];
export interface SkinShapeMark {
  kind: 'shape'; figure: SkinFigure; at: Spot;
  /** 图形的高度，宽度按比例。 */
  size: number; color: string;
  /** 描边粗细；0 为填满，线条图形则使用原本的粗细。 */
  outline: number; rotate: number;
  /** 与所在边的距离；居中时为偏移。 */
  x: number; y: number;
}
export type SkinMark =
  | { kind: 'bar'; side: Side; align: 'start' | 'center' | 'end'; size: number; length: number; pattern: 'solid' | 'stripes' | 'checker'; color: string }
  | { kind: 'corner'; at: Corner; size: number; color: string }
  | { kind: 'bracket'; at: Corner; size: number; width: number; inset: number; color: string }
  /** 从所在角向内逐渐变淡的点阵，rows 为排数。 */
  | { kind: 'dots'; at: Corner; size: number; rows: number; color: string }
  | SkinTextMark | SkinIndexMark | SkinShapeMark;
export const MAX_MARKS = 8;
/** 装饰文字里代表当前页面英文名称的写法。 */
export const PAGE_NAME = '{page}';
/** 可以使用页面名称与页码的零件。 */
export const NAMED_PARTS: readonly string[] = ['page.header', 'login'];
/** 登录页的名称，页码固定为 00。 */
export const LOGIN_NAME = 'LOGIN';
/** 页面的英文名称，按导航顺序排列；页码就是所在的位置。最后几个只有 App 使用。 */
export const SKIN_PAGES: readonly string[] = [
  'OVERVIEW', 'STATISTICS', 'PLAYGROUND', 'CONNECTIONS', 'REPLIES', 'TEMPLATES', 'COMMANDS', 'HELP', 'MODULES', 'RULES', 'DECKS', 'FILES',
  'GROUPS', 'PLAYERS', 'RECORDS', 'PERMISSIONS', 'MODELS', 'AI CHAT', 'NPC', 'POLISH', 'TRANSLATE', 'KNOWLEDGE', 'SCHEDULES', 'SETTINGS',
  'WEBUI', 'SKIN', 'NOTICES', 'CLOUD', 'MCP', 'PERFORMANCE', 'FEEDBACK', 'BACKUP', 'ROADMAP', 'ABOUT', 'EXTENSIONS', 'DATA', 'CONTROL', 'LOGS',
];
/** 元件的动效：wipe 悬停时底色从左侧展开，glow 悬停时发光，pulse 持续的呼吸光。 */
export const MOTIONS = ['wipe', 'glow', 'pulse', 'pop'] as const;
const BUTTON_MOTIONS = [...MOTIONS, 'drive'] as const;
/** 前后翻页按钮的动效：halo 按下时外圈亮起。 */
export const STEP_MOTIONS = [...BUTTON_MOTIONS, 'halo'] as const;
/** 进度条的动效：tip 前端留出一小段，缓慢明暗变化；march 深浅相间的箭头条纹向右推进。 */
export const BAR_MOTIONS = ['tip', 'march'] as const;
/** 标记的动效：hop 定时压扁再弹起。 */
export const SIGN_MOTIONS = ['hop'] as const;
/** 零件可以使用的动效。 */
export const motionsOf = (part: string): readonly string[] => {
  if (part === 'progress.bar') return BAR_MOTIONS;
  if (part === 'input' || part === 'menu.item') return ['pop'];
  if (part.startsWith('sign.')) return SIGN_MOTIONS;
  if (part === 'button.step') return STEP_MOTIONS;
  return part === 'button' || part.startsWith('button.') ? BUTTON_MOTIONS : MOTIONS;
};
export interface SkinMotion {
  kind: (typeof STEP_MOTIONS)[number] | (typeof BAR_MOTIONS)[number] | (typeof SIGN_MOTIONS)[number]; color: string;
  /** 一轮的秒数；没有填写时使用 MOTION_SECONDS。 */
  seconds?: number;
  /** drive：底纹是否显示按钮文字对应的英文，以及每秒移动的像素数。 */
  words?: boolean; speed?: number;
  /** 选项卡的 pop：横排的选中项是否画成斜边底板，竖排的两端是否有带三角的横条。 */
  plate?: boolean; caps?: boolean;
  /** 按钮与横排选项卡放大的百分比；没有填写时使用 MOTION_GROW。 */
  grow?: number;
  /** “有新版本”的标记依次闪过的第二种颜色，color 为第一种。 */
  next?: string;
  /** drive：英文使用的自带字体。 */
  face?: SkinGlyphs;
}
/** 各种动效一轮的秒数。来回变化的动效以单程计算。 */
export const MOTION_SECONDS: Record<SkinMotion['kind'], number> = { wipe: 0.28, glow: 0.25, pulse: 1.8, pop: 0.85, drive: 0.85, halo: 0.85, tip: 1.6, march: 0.83, hop: 1.5 };
export const MOTION_GROW = { button: 6.5, tab: 10 } as const;
/** 可以设置放大幅度的元件。 */
export const grows = (part: string): boolean => part.startsWith('button') || part === 'tabs.item';
export const motionGrow = (part: string, motion: SkinMotion): number => motion.grow ?? MOTION_GROW[part === 'tabs.item' ? 'tab' : 'button'];
/** 动效没有填写颜色时使用的颜色。 */
export const motionColor = (kind: SkinMotion['kind']): string => ({ march: '#0000003D', hop: '#FFBE5C' } as Partial<Record<SkinMotion['kind'], string>>)[kind] ?? '$primary';
export const HOP_NEXT = '#F7C6F2';
export const motionSeconds = (motion: SkinMotion): number => motion.seconds ?? MOTION_SECONDS[motion.kind];
/** 底纹每秒移动的像素数：英文与箭头。 */
export const DRIVE_SPEED = { words: 15, arrows: 37.6 } as const;
/** 停止特效时，网页根元素带有这个标记。 */
export const MOTION_OFF = 'data-skin-still';
export const DRIFTS = ['left', 'right', 'up', 'down', 'tl', 'tr', 'bl', 'br'] as const;
export const PARTICLES = ['rise', 'fall', 'float', 'link'] as const;
/** 粒子骰子的形状；all 依次变换。 */
export const DICE = ['all', 'd20', 'd12', 'd10', 'd8', 'd6', 'd4'] as const;
/** 页面、登录页和弹窗的动态背景。 */
export type SkinEffect =
  /** 底纹向一个方向匀速移动，speed 为每秒像素数。图片与渐变网点不移动。 */
  | { kind: 'drift'; to: (typeof DRIFTS)[number]; speed: number }
  /** count 为每百万平方像素的粒子数。shape 为自带图形时，图形的高度是 size 的两倍。 */
  | { kind: 'particles'; style: (typeof PARTICLES)[number]; shape: 'dot' | 'square' | SkinFigure; color: string; size: number; count: number; speed: number }
  /** 横向缓慢移动的一行大字；size 为字高，y 为垂直位置的百分比，超出 0–100 时会被裁掉一部分。停止特效后保持不动。 */
  | { kind: 'marquee'; text: string; color: string; size: number; stretch: number; y: number; to: 'left' | 'right'; speed: number; face?: SkinGlyphs }
  /**
   * 斜排的大字、短句与图形，成组移动；size 为最大一行的字高，angle 为倾斜的度数，lines 依次替换默认的短句，
   * figures 为 false 时不穿插图形，shapes 为代替默认图形的自带图形。
   */
  | { kind: 'bands'; text: string; color: string; size: number; speed: number; angle: number; to: 'left' | 'right'; figures: boolean; lines?: string[];
    shapes?: SkinFigure[]; face?: SkinGlyphs }
  /**
   * 切换页面时的过场，只用于页面：三层色块依次扫过，横带显示新页面的英文名称。
   * color、next、last 依次为三层的颜色；stripes 为斜线的间隔，0 为没有斜线，angle 为斜线的角度；
   * band 与 ink 为横带与文字的颜色；seconds 为全长。
   */
  | { kind: 'sweep'; color: string; next: string; last: string; seconds: number; to: 'left' | 'right'; edge: (typeof SWEEP_EDGES)[number]; stripes: number; angle: number;
    name: boolean; band: string; ink: string; face?: SkinGlyphs }
  /** 由粒子聚成、缓慢旋转的骰子；size 为直径，x 与 y 为中心位置的百分比，seconds 为旋转一圈所需的时间。停止特效后保持不动。 */
  | { kind: 'figure'; shape: (typeof DICE)[number]; color: string; size: number; x: number; y: number; seconds: number };
/** 过场色块两侧的形状：箭头形、斜边、直边。 */
export const SWEEP_EDGES = ['arrow', 'slant', 'straight'] as const;
/** 画在背景里的特效。 */
export type BackdropEffect = Exclude<SkinEffect, { kind: 'sweep' }>;
export const EFFECT_KINDS = ['drift', 'particles', 'marquee', 'bands', 'figure', 'sweep'] as const;
/** 零件可以使用的动态背景；过场只用于页面。 */
export const effectsOf = (part: string): readonly string[] => EFFECT_KINDS.filter((kind) => kind !== 'sweep' || part === 'page');
/** 载入动画：圆环、方块、旋转的方框、细线上移动的标记；rise 只有文字，逐个字母升起再退场。 */
export const SPINNERS = ['ring', 'blocks', 'diamond', 'line', 'bar', 'pill', 'bracket', 'rise'] as const;
/** 自带图形作为载入动画：spin 旋转，swing 左右摆动，beat 放大缩小，bounce 上下跳动，flip 左右翻转。 */
export const SPIN_MOVES = ['spin', 'swing', 'beat', 'bounce', 'flip'] as const;
/** 各种动作一轮的秒数；来回变化的以单程计算。 */
export const SPIN_SECONDS: Record<(typeof SPIN_MOVES)[number], number> = { spin: 1.6, swing: 0.7, beat: 0.7, bounce: 0.45, flip: 1.6 };
export interface SkinSpinner { kind: 'shape'; figure: SkinFigure; size: number; move: (typeof SPIN_MOVES)[number]; seconds: number }
export type Spinner = (typeof SPINNERS)[number] | SkinSpinner;
/** 载入动画下方的文字，用字母轮廓绘制。 */
export type SkinLabel = Pick<SkinTextMark, 'text' | 'face' | 'size' | 'outline' | 'stretch' | 'spacing' | 'italic'>;
/** “有新版本”没有另外指定文字时的样子；大小由所在位置决定，不使用 size。 */
export const SIGN_LABEL: SkinLabel = { text: 'NEW!', face: 'bold', size: 9, outline: 0, stretch: 1, spacing: 0, italic: true };
/**
 * 登录卡片的外框，宽屏上加宽到 width。reel：上下各有一个机壳，卡片从两端的开口之间展开；wide：只有加宽的卡片。
 * text 为压在上方机壳上的文字；src 为左上角的图案，超出卡片的部分不显示；vents 为网孔，arrow 为下端的箭头。
 */
export const FRAMES = ['reel', 'wide'] as const;
export interface SkinFrame {
  kind: (typeof FRAMES)[number]; color: string; text: string; width: number; vents: boolean; arrow: boolean;
  src?: string; size: number; x: number; y: number; rotate: number;
  /** text 使用的自带字体。 */
  face?: SkinGlyphs;
}
export const PLACES = ['left', 'center', 'right'] as const;
/** 装饰文字可以使用的字符；其余字符会被去掉。 */
export const TEXT_CHARS = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#%&()+-./:<>?[]_|'*= ";
export interface SkinShadow { color: string; x: number; y: number; blur: number }
export const NAV_FACES = ['system', 'sans', 'serif', 'mono'] as const;
export const NAV_SIZES = { brand: [12, 28, 18], breadcrumb: [10, 22, 12], icon: [16, 40, 28] } as const;
export interface SkinFont { face?: (typeof NAV_FACES)[number] | SkinGlyphs; size?: number; weight?: number; spacing?: number; upper?: boolean; italic?: boolean }

/** 一个零件在某个明暗模式、某个状态下的完整外观；颜色都已换算为 #RRGGBBAA。 */
export interface SkinBox {
  fill?: string | SkinGradient | null;
  text?: string;
  /** Logo 的感叹号或面包屑的分隔符。 */
  accent?: string;
  iconColor?: string;
  iconSize?: number;
  border?: SkinBorder | null;
  shape?: SkinShape;
  image?: SkinImage | null;
  texture?: SkinTexture | null;
  marks?: SkinMark[] | null;
  shadow?: SkinShadow | null;
  font?: SkinFont;
  pad?: [number, number, number, number];
  /** 登录卡片在宽屏上的位置。 */
  place?: (typeof PLACES)[number];
  /** 进度条的粗细。 */
  thickness?: number;
  /** 载入动画的样式，与整页载入时显示的文字。 */
  spinner?: Spinner;
  label?: SkinLabel;
  /** 动态背景，每种最多一个。 */
  effects?: SkinEffect[] | null;
  motion?: SkinMotion | null;
  /** 顶栏或遮罩下方内容的模糊程度，底色半透明时可见。 */
  blur?: number;
  /** 登录卡片的外框。 */
  frame?: SkinFrame | null;
  /** 代替标记默认样子的自带图形。 */
  symbol?: SkinFigure;
}

export interface Skin {
  format: number;
  id: string;
  name: Record<string, string>;
  version: string;
  author: string;
  description: Record<string, string>;
  /** 只提供一种时，皮肤固定使用该明暗模式。 */
  modes: SkinMode[];
  colors: Record<SkinMode, SkinPalette>;
  parts: Partial<Record<SkinPart, Record<SkinMode, { normal: SkinBox; states: Partial<Record<SkinState, SkinBox>> }>>>;
}

export interface SkinIssue { level: 'error' | 'warning'; path: string; code: string; detail?: string }
