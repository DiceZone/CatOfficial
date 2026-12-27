import { assetName, drawableText, PAGE_CHARS, readAssets, type SkinAssets, type SkinFigure, type SkinGlyphs, subset } from './assets';
import { contrast, flatten, isHex, parseHex, toHex } from './color';
import {
  COLOR_FALLBACKS, type Corner, DEFAULT_COLORS, DICE, DRIVE_SPEED, MAX_MARKS, MOTION_SECONDS, DRIFTS, effectsOf, FACES, FRAMES, grows, HOP_NEXT, motionColor, motionGrow, motionsOf, NAMED_PARTS, NAV_FACES, NAV_SIZES, PAGE_NAME, PARTICLES, PLACES, SKIN_COLOR_KEYS, SKIN_FORMAT, SKIN_GROUPS, SKIN_INHERITS, SKIN_MODES, SKIN_PART_NAMES, SKIN_PARTS, SKIN_STATES,
  SPIN_MOVES, SPIN_SECONDS, SPINNERS, type Spot, SPOTS, SWEEP_EDGES, TEXT_CHARS, TEXTURE_SIZES, type Side, type Skin, type SkinBox, type SkinColorKey, type SkinEffect, type SkinFace, type SkinFrame, type SkinIssue, type SkinMark, type SkinMode, type SkinMotion, type SkinPalette, type SkinPart,
  type SkinPattern, type SkinProperty, type SkinState, type SkinTexture,
} from './spec';

/**
 * 读取一份 skin.json。
 *
 * - error：整份皮肤不能使用。
 * - warning：忽略有问题的那一项，其余照常使用。新版本才有的零件也按此处理，
 *   旧面板因此可以打开新皮肤。
 *
 * 所有值都经过白名单检查后重新生成，不会把作者写的原文带进样式表。
 */
export function parseSkin(input: unknown): { skin: Skin | null; issues: SkinIssue[] } {
  const issues: SkinIssue[] = [];
  const report = (level: SkinIssue['level'], path: string, code: string, detail?: string) => {
    issues.push(detail === undefined ? { level, path, code } : { level, path, code, detail });
  };
  const fail = () => ({ skin: null, issues });

  if (!isObject(input)) { report('error', '', 'not_object'); return fail(); }
  if (input.format !== SKIN_FORMAT) { report('error', 'format', 'format', String(input.format)); return fail(); }
  const id = typeof input.id === 'string' && /^[a-z0-9][a-z0-9-]{1,47}$/.test(input.id) ? input.id : '';
  if (!id) report('error', 'id', 'id');
  const name = localized(input.name);
  if (!Object.keys(name).length) report('error', 'name', 'name');

  const source = isObject(input.colors) ? input.colors : {};
  const modes = SKIN_MODES.filter((mode) => isObject(source[mode]));
  if (!modes.length) report('error', 'colors', 'colors');
  if (issues.length) return fail();

  const colors = {} as Record<SkinMode, SkinPalette>;
  for (const mode of SKIN_MODES) {
    // 只提供一种明暗时，另一种沿用它：面板会固定在该模式。
    const from = modes.includes(mode) ? mode : modes[0];
    colors[mode] = palette(source[from] as Record<string, unknown>, from, mode === from ? report : () => {});
  }

  const assets = readAssets(input, (path, code) => report('warning', path, code));
  const rawParts = isObject(input.parts) ? input.parts : {};
  for (const key of Object.keys(rawParts)) {
    if (!(key in SKIN_PARTS) && !SKIN_GROUPS.includes(key)) report('warning', `parts.${key}`, 'unknown_part');
  }

  const parts: Skin['parts'] = {};
  for (const part of SKIN_PART_NAMES) {
    const group = part.includes('.') ? part.slice(0, part.indexOf('.')) : '';
    const parent = SKIN_INHERITS[part];
    const layers = [SKIN_GROUPS.includes(group) ? rawParts[group] : undefined, parent && rawParts[parent], rawParts[part]].filter(isObject);
    if (!layers.length) continue;
    // 继承来的内容有问题时，指出它原本所在的零件。
    const at = (layer: Raw) => `parts.${parent && layer !== rawParts[part] ? parent : part}`;
    const { allows, states: allowed }: { allows: readonly SkinProperty[]; states: readonly SkinState[] } = SKIN_PARTS[part];
    const perMode = {} as NonNullable<Skin['parts'][SkinPart]>;
    for (const mode of SKIN_MODES) {
      const context: Context = { part, mode: modes.includes(mode) ? mode : modes[0], palette: colors[mode], allows, assets,
        report: mode === modes[0] ? (level, path, code, detail) => report(level, path, code, detail) : () => {} };
      let normal: SkinBox = {};
      const states: Partial<Record<SkinState, SkinBox>> = {};
      for (const layer of layers) normal = merge(normal, box(layer, at(layer), context));
      // 动效属于整个元件，不按状态分别设置。
      const inState = { ...context, allows: context.allows.filter((key) => key !== 'motion') };
      for (const state of allowed) {
        const overrides = layers.map((layer) => (isObject(layer.states) ? layer.states[state] : undefined)).filter(isObject);
        if (!overrides.length) continue;
        let result = normal;
        for (const override of overrides) result = merge(result, box(override, `parts.${part}.states.${state}`, inState));
        states[state] = result;
      }
      for (const layer of layers) {
        if (!isObject(layer.states)) continue;
        for (const state of Object.keys(layer.states)) {
          if (!(SKIN_STATES as readonly string[]).includes(state) || (layer === rawParts[part] && !allowed.includes(state as SkinState)))
            context.report('warning', `parts.${part}.states.${state}`, 'unknown_state');
        }
      }
      perMode[mode] = { normal, states };
    }
    parts[part] = perMode;
  }

  const skin: Skin = {
    format: SKIN_FORMAT, id, name, version: text(input.version, 32), author: text(input.author, 64),
    description: localized(input.description, 300), modes, colors, parts,
  };
  for (const mode of modes) checkContrast(skin, mode, report);
  // 同一处问题在继承它的每个零件上都会出现一次，只保留第一条。
  const seen = new Set<string>();
  return { skin, issues: issues.filter((issue) => {
    const key = `${issue.level}|${issue.path}|${issue.code}`;
    return seen.has(key) ? false : !!seen.add(key);
  }) };
}

type Raw = Record<string, unknown>;
type Report = (level: SkinIssue['level'], path: string, code: string, detail?: string) => void;
interface Context { part: string; mode: SkinMode; palette: SkinPalette; allows: readonly SkinProperty[]; assets: SkinAssets; report: Report }

const isObject = (value: unknown): value is Raw => !!value && typeof value === 'object' && !Array.isArray(value);
const text = (value: unknown, max: number): string => (typeof value === 'string' ? value.trim().slice(0, max) : '');

function localized(value: unknown, max = 40): Record<string, string> {
  if (typeof value === 'string') return text(value, max) ? { 'zh-Hans': text(value, max) } : {};
  if (!isObject(value)) return {};
  return Object.fromEntries(Object.entries(value)
    .filter(([lang]) => ['zh-Hans', 'zh-Hant', 'en', 'ja'].includes(lang))
    .map(([lang, item]) => [lang, text(item, max)]).filter(([, item]) => item));
}

function palette(raw: Raw, mode: SkinMode, report: Report): SkinPalette {
  const result = {} as SkinPalette;
  for (const key of SKIN_COLOR_KEYS) {
    const value = raw[key];
    if (value !== undefined && !isHex(value)) report('warning', `colors.${mode}.${key}`, 'color');
    const fallback = key in COLOR_FALLBACKS ? result[COLOR_FALLBACKS[key as keyof typeof COLOR_FALLBACKS]] : DEFAULT_COLORS[mode][key as keyof (typeof DEFAULT_COLORS)['light']];
    result[key] = toHex(parseHex(isHex(value) ? value : fallback));
  }
  for (const key of Object.keys(raw)) {
    if (!(SKIN_COLOR_KEYS as readonly string[]).includes(key)) report('warning', `colors.${mode}.${key}`, 'unknown_color');
  }
  return result;
}

/** "#RRGGBB"、"#RRGGBBAA"、"$token"、"$token/60"，或 { light, dark }。 */
function color(value: unknown, path: string, context: Context): string | undefined {
  const picked = isObject(value) ? value[context.mode] : value;
  if (isHex(picked)) return toHex(parseHex(picked));
  const match = typeof picked === 'string' ? /^\$([a-zA-Z]+)(?:\/(\d{1,3}))?$/.exec(picked) : null;
  const base = match && (SKIN_COLOR_KEYS as readonly string[]).includes(match[1]) ? context.palette[match[1] as SkinColorKey] : undefined;
  if (!match || !base || Number(match[2] ?? 100) > 100) { context.report('warning', path, 'color'); return undefined; }
  const [r, g, b, a] = parseHex(base);
  return toHex([r, g, b, (a * Number(match[2] ?? 100)) / 100]);
}

function number(value: unknown, min: number, max: number, fallback: number): number {
  return typeof value === 'number' && Number.isFinite(value) ? Math.min(max, Math.max(min, value)) : fallback;
}

const SIDES: readonly Side[] = ['left', 'right', 'top', 'bottom'];
const CORNERS: readonly Corner[] = ['tl', 'tr', 'br', 'bl'];
const imagePath = (value: unknown): value is string =>
  typeof value === 'string' && /^images\/[A-Za-z0-9][A-Za-z0-9._-]{0,79}\.(?:png|webp|jpe?g)$/.test(value) && !value.includes('..');

function box(source: Raw, path: string, context: Context): SkinBox {
  const { report } = context;
  const result: SkinBox = {};
  const bad = (key: string, code = 'value') => report('warning', `${path}.${key}`, code);
  const raw: Raw = {};
  for (const key of Object.keys(source)) {
    if ((context.allows as readonly string[]).includes(key)) raw[key] = source[key];
    else if (key !== 'states') bad(key, 'unknown_property');
  }

  if (raw.fill === null) result.fill = null;
  else if (isObject(raw.fill) && 'from' in raw.fill) {
    const from = color(raw.fill.from, `${path}.fill.from`, context), to = color(raw.fill.to, `${path}.fill.to`, context);
    if (from && to) result.fill = { from, to, angle: number(raw.fill.angle, 0, 360, 180) };
  } else if (raw.fill !== undefined) result.fill = color(raw.fill, `${path}.fill`, context);

  for (const key of ['text', 'accent', 'iconColor'] as const) {
    if (raw[key] !== undefined) result[key] = color(raw[key], `${path}.${key}`, context);
  }
  if (raw.iconSize !== undefined) {
    if (typeof raw.iconSize === 'number') result.iconSize = number(raw.iconSize, ...NAV_SIZES.icon);
    else bad('iconSize');
  }

  if (raw.border === null) result.border = null;
  else if (isObject(raw.border)) {
    const value = color(raw.border.color ?? '$border', `${path}.border.color`, context);
    if (value) result.border = { color: value, width: number(raw.border.width, 0.5, 4, 1) };
  } else if (raw.border !== undefined) bad('border');

  if (isObject(raw.shape)) {
    const { style, size } = raw.shape;
    if (style === 'round' || style === 'cut' || style === 'pill') {
      const corners = (Array.isArray(size) && size.length === 4 ? size : [size, size, size, size])
        .map((item) => number(item, 0, 32, 0)) as [number, number, number, number];
      result.shape = { style, corners };
    } else if (style === 'custom') {
      const found = figure(raw.shape.shape, `${path}.shape.shape`, context), sides = Array.isArray(raw.shape.slice) && raw.shape.slice.length === 4 ? raw.shape.slice : [12, 12, 12, 12];
      if (found) result.shape = { style, corners: [0, 0, 0, 0], plate: { figure: found, height: number(raw.shape.height, 8, 400, 40), slice: sides.map((side) => number(side, 0, 200, 12)) as [number, number, number, number] } };
    } else bad('shape');
  } else if (raw.shape !== undefined) bad('shape');

  if (raw.image === null) result.image = null;
  else if (isObject(raw.image)) {
    const { src, slice, scale } = raw.image;
    if (imagePath(src) && Array.isArray(slice) && slice.length === 4 && slice.every((edge) => typeof edge === 'number' && edge >= 0 && edge <= 512))
      result.image = { src, slice: slice as [number, number, number, number], scale: number(scale, 1, 4, 1) };
    else bad('image');
  } else if (raw.image !== undefined) bad('image');

  if (raw.texture === null) result.texture = null;
  else if (isObject(raw.texture)) {
    const parsed = texture(raw.texture, `${path}.texture`, context);
    if (parsed) result.texture = parsed; else if (raw.texture.kind !== 'shape') bad('texture');
  } else if (raw.texture !== undefined) bad('texture');

  if (raw.marks === null) result.marks = null;
  else if (Array.isArray(raw.marks)) {
    result.marks = raw.marks.slice(0, MAX_MARKS).map((item, i) => mark(item, `${path}.marks.${i}`, context)).filter((item): item is SkinMark => !!item);
    if (raw.marks.length > MAX_MARKS) bad('marks', 'too_many');
  } else if (raw.marks !== undefined) bad('marks');

  if (raw.shadow === null) result.shadow = null;
  else if (isObject(raw.shadow)) {
    const value = color(raw.shadow.color, `${path}.shadow.color`, context);
    if (value) result.shadow = { color: value, x: number(raw.shadow.x, -16, 16, 0), y: number(raw.shadow.y, -16, 16, 0), blur: number(raw.shadow.blur, 0, 48, 0) };
  } else if (raw.shadow !== undefined) bad('shadow');

  if (isObject(raw.font)) {
    const font: NonNullable<SkinBox['font']> = {};
    if (context.part === 'brand' || context.part === 'breadcrumb') {
      const { size, face } = raw.font;
      const [min, max, fallback] = NAV_SIZES[context.part];
      if (typeof size === 'number') font.size = number(size, min, max, fallback);
      else if (size !== undefined) bad('font.size');
      if (assetName(face)) {
        const own = ownFace(face, `${path}.font`, context);
        if (own) font.face = context.part === 'brand' ? subset(own, 'Dice!NextDICE!NEXT') as SkinGlyphs : own;
      } else if (face !== undefined) {
        const family = NAV_FACES.find((name) => name === face);
        if (family) font.face = family; else bad('font.face');
      }
    }
    if (raw.font.weight !== undefined) font.weight = Math.round(number(raw.font.weight, 400, 800, 500) / 100) * 100;
    if (raw.font.spacing !== undefined) font.spacing = number(raw.font.spacing, 0, 0.2, 0);
    if (raw.font.upper !== undefined) font.upper = raw.font.upper === true;
    if (raw.font.italic !== undefined) font.italic = raw.font.italic === true;
    result.font = font;
  } else if (raw.font !== undefined) bad('font');

  const choice = <T extends string>(key: 'place' | 'spinner', options: readonly T[]): T | undefined => {
    if (raw[key] === undefined || options.includes(raw[key] as T)) return raw[key] as T | undefined;
    bad(key);
    return undefined;
  };
  result.place = choice('place', PLACES);
  if (isObject(raw.spinner) && raw.spinner.kind === 'shape') {
    const found = figure(raw.spinner.shape, `${path}.spinner.shape`, context), move = pick(raw.spinner.move, SPIN_MOVES, 'spin');
    if (found) result.spinner = { kind: 'shape', figure: found, size: number(raw.spinner.size, 12, 240, 48), move, seconds: number(raw.spinner.seconds, 0.2, 6, SPIN_SECONDS[move]) };
  } else result.spinner = choice('spinner', SPINNERS);
  if (raw.symbol !== undefined) result.symbol = figure(raw.symbol, `${path}.symbol`, context);
  if (raw.thickness !== undefined) result.thickness = number(raw.thickness, 1, 16, 4);
  if (raw.blur !== undefined) result.blur = number(raw.blur, 0, 32, 12);
  if (raw.label !== undefined) {
    // “有新版本”的标记很小，字数较少，默认为粗体、不加字间距。
    const sign = context.part === 'sign.new', from = isObject(raw.label) ? raw.label : { text: raw.label };
    const look = face(from.face, sign ? (['bold', 'mono'] as const) : FACES, sign ? 'bold' : 'line', `${path}.label`, context), content = label(from.text, look, sign ? 8 : 24);
    result.label = { text: content, face: subset(look, content), size: number(from.size, 6, 32, 9),
      outline: sign ? 0 : number(from.outline, 0, 2, 0), stretch: number(from.stretch, 0.5, 1.6, 1), spacing: number(from.spacing, 0, 1, sign ? 0 : 0.32), italic: from.italic === true };
  }

  if (raw.frame === null) result.frame = null;
  else if (raw.frame !== undefined) {
    const from = isObject(raw.frame) && (FRAMES as readonly unknown[]).includes(raw.frame.kind) ? raw.frame : null, value = from && color(from.color ?? '#262626', `${path}.frame.color`, context);
    if (from && value) {
      const own = ownFace(from.face, `${path}.frame`, context), content = label(from.text, own);
      result.frame = { kind: from.kind as SkinFrame['kind'], color: value, text: content, width: number(from.width, 480, 960, 704), vents: from.vents !== false, arrow: from.arrow !== false,
        size: number(from.size, 120, 800, 420), x: number(from.x, -400, 400, -96), y: number(from.y, -400, 400, -104), rotate: number(from.rotate, -45, 45, 0) };
      if (imagePath(from.src)) result.frame.src = from.src; else if (from.src !== undefined) bad('frame.src');
      if (own) result.frame.face = subset(own, content) as SkinGlyphs;
    } else bad('frame');
  }

  if (raw.motion === null) result.motion = null;
  else if (raw.motion !== undefined) {
    const motion = isObject(raw.motion) && motionsOf(context.part).includes(raw.motion.kind as string) ? raw.motion : null;
    const value = motion && color(motion.color ?? motionColor(motion.kind as SkinMotion['kind']), `${path}.motion.color`, context);
    if (motion && value) {
      result.motion = { kind: motion.kind as SkinMotion['kind'], color: value };
      if (motion.seconds !== undefined) result.motion.seconds = number(motion.seconds, 0.2, 6, MOTION_SECONDS[result.motion.kind]);
      if (motion.kind === 'drive') {
        result.motion.words = motion.words !== false;
        const own = ownFace(motion.face, `${path}.motion`, context);
        if (own) result.motion.face = subset(own, TEXT_CHARS) as SkinGlyphs;
        if (motion.speed !== undefined) result.motion.speed = number(motion.speed, 4, 120, DRIVE_SPEED.words);
      }
      if (motion.grow !== undefined && (motion.kind === 'pop' || motion.kind === 'drive') && grows(context.part)) result.motion.grow = number(motion.grow, 0, 15, motionGrow(context.part, result.motion));
      if (context.part === 'sign.new') result.motion.next = color(motion.next ?? HOP_NEXT, `${path}.motion.next`, context) ?? `${HOP_NEXT}FF`;
      if (motion.kind === 'pop' && context.part === 'tabs.item') Object.assign(result.motion, { plate: motion.plate !== false, caps: motion.caps !== false });
    } else bad('motion');
  }

  if (raw.effects === null) result.effects = null;
  else if (Array.isArray(raw.effects)) {
    const kinds = new Set<unknown>();
    result.effects = raw.effects.flatMap((item, i) => {
      const parsed = effect(item, `${path}.effects.${i}`, context);
      if (!parsed || kinds.has(parsed.kind)) { report('warning', `${path}.effects.${i}`, 'value'); return []; }
      kinds.add(parsed.kind);
      return [parsed];
    });
  } else if (raw.effects !== undefined) bad('effects');

  if (raw.pad !== undefined) {
    const sides = Array.isArray(raw.pad) && raw.pad.length === 4 ? raw.pad : [raw.pad, raw.pad, raw.pad, raw.pad];
    result.pad = sides.map((side) => number(side, 0, 24, 0)) as [number, number, number, number];
  }

  for (const key of Object.keys(result) as (keyof SkinBox)[]) if (result[key] === undefined) delete result[key];
  return result;
}

/** 引用的自带图形；没有这个图形时给出提示。 */
function figure(value: unknown, path: string, context: Context): SkinFigure | undefined {
  const name = assetName(value), found = context.assets.shapes.get(name);
  if (!found) context.report('warning', path, name ? 'missing_shape' : 'value', name || undefined);
  return found;
}
/** 自带的字体；没有指定，或指定的是附带的字形时返回 undefined。 */
function ownFace(value: unknown, path: string, context: Context): SkinGlyphs | undefined {
  const name = assetName(value), found = context.assets.fonts.get(name);
  if (name && !found) context.report('warning', `${path}.face`, 'missing_font', name);
  return found;
}
const face = <T extends string>(value: unknown, options: readonly T[], fallback: T, path: string, context: Context): T | SkinGlyphs => ownFace(value, path, context) ?? pick(value, options, fallback);
function texture(raw: Raw, path: string, context: Context): SkinTexture | undefined {
  if (raw.kind === 'shape') {
    const found = figure(raw.shape, `${path}.shape`, context), value = color(raw.color ?? '$foreground/8', `${path}.color`, context);
    return found && value ? { kind: 'shape', figure: found, color: value, size: number(raw.size, 6, 400, 32), gap: number(raw.gap, 0, 400, 16), rotate: number(raw.rotate, -180, 180, 0), stagger: raw.stagger !== false } : undefined;
  }
  if (raw.kind === 'image') return imagePath(raw.src) ? { kind: 'image', src: raw.src, scale: number(raw.scale, 1, 4, 1), fit: raw.fit === 'cover' ? 'cover' : 'tile' } : undefined;
  if (typeof raw.kind !== 'string' || !Object.keys(TEXTURE_SIZES).includes(raw.kind)) return undefined;
  const kind = raw.kind as SkinPattern;
  const value = color(raw.color ?? '$foreground/8', `${path}.color`, context);
  if (!value) return undefined;
  const size = number(raw.size, ...TEXTURE_SIZES[kind]);
  return kind === 'halftone' ? { kind, color: value, size, side: raw.side === 'top' ? 'top' : 'bottom' } : { kind, color: value, size };
}

function effect(raw: unknown, path: string, context: Context): SkinEffect | undefined {
  if (!isObject(raw) || !effectsOf(context.part).includes(raw.kind as string)) return undefined;
  if (raw.kind === 'drift') return { kind: 'drift', to: pick(raw.to, DRIFTS, 'left'), speed: number(raw.speed, 2, 60, 8) };
  const value = color(raw.color ?? '$primary/40', `${path}.color`, context);
  if (!value) return undefined;
  const glyphs = ownFace(raw.face, path, context), own = (text: string) => (glyphs ? { face: subset(glyphs, text) as SkinGlyphs } : {});
  if (raw.kind === 'figure') return { kind: 'figure', shape: pick(raw.shape, DICE, 'all'), color: value, size: number(raw.size, 120, 900, 480),
    x: number(raw.x, 0, 100, 50), y: number(raw.y, 0, 100, 50), seconds: number(raw.seconds, 8, 90, 24) };
  if (raw.kind === 'sweep') {
    const next = color(raw.next ?? '$primary', `${path}.next`, context), last = color(raw.last ?? '$background', `${path}.last`, context);
    const band = color(raw.band ?? '#000000', `${path}.band`, context), ink = color(raw.ink ?? '#FFFFFF', `${path}.ink`, context);
    return next && last && band && ink ? { kind: 'sweep', color: value, next, last, seconds: number(raw.seconds, 0.4, 2, 0.8), to: raw.to === 'right' ? 'right' : 'left',
      edge: pick(raw.edge, SWEEP_EDGES, 'arrow'), stripes: number(raw.stripes, 0, 40, 0), angle: number(raw.angle, 0, 180, 40), name: raw.name !== false, band, ink, ...own(PAGE_CHARS) } : undefined;
  }
  if (raw.kind === 'bands') {
    const text = label(raw.text ?? 'DICE!NEXT', glyphs);
    const lines = (Array.isArray(raw.lines) ? raw.lines : []).slice(0, 8).map((line) => (typeof line === 'string' ? bandLine(line, glyphs) : '')).filter(Boolean);
    const shapes = (Array.isArray(raw.shapes) ? raw.shapes : []).slice(0, 12).map((item, i) => figure(item, `${path}.shapes.${i}`, context)).filter((item): item is SkinFigure => !!item);
    return text ? { kind: 'bands', text, color: value, size: number(raw.size, 48, 640, 120), speed: number(raw.speed, 2, 60, 14), angle: number(raw.angle, -45, 45, 14),
      to: raw.to === 'right' ? 'right' : 'left', figures: raw.figures !== false, ...(lines.length ? { lines } : {}), ...(shapes.length ? { shapes } : {}), ...own(`${text}${lines.join('')}${TEXT_CHARS}`) } : undefined;
  }
  if (raw.kind === 'marquee') {
    const text = label(raw.text ?? 'DICE!NEXT', glyphs);
    return text ? { kind: 'marquee', text, color: value, size: number(raw.size, 60, 640, 220), stretch: number(raw.stretch, 0.5, 1.6, 1),
      y: number(raw.y, -50, 150, 100), to: raw.to === 'right' ? 'right' : 'left', speed: number(raw.speed, 2, 60, 14), ...own(text) } : undefined;
  }
  const custom = assetName(raw.shape) ? figure(raw.shape, `${path}.shape`, context) : undefined;
  return { kind: 'particles', style: pick(raw.style, PARTICLES, 'float'), shape: custom ?? (raw.shape === 'square' ? 'square' : 'dot'), color: value,
    size: number(raw.size, 1, 40, 2), count: Math.round(number(raw.count, 5, 150, 40)), speed: number(raw.speed, 2, 120, 16) };
}
const pick = <T extends string>(value: unknown, options: readonly T[], fallback: T): T => (options.includes(value as T) ? (value as T) : fallback);

function mark(raw: unknown, path: string, context: Context): SkinMark | undefined {
  const value = isObject(raw) ? color(raw.color ?? '$primary', `${path}.color`, context) : undefined;
  if (isObject(raw) && value && raw.kind === 'corner' && CORNERS.includes(raw.at as Corner))
    return { kind: 'corner', at: raw.at as Corner, size: number(raw.size, 2, 32, 8), color: value };
  if (isObject(raw) && value && raw.kind === 'bar' && SIDES.includes(raw.side as Side))
    return { kind: 'bar', side: raw.side as Side, align: raw.align === 'start' || raw.align === 'end' ? raw.align : 'center',
      size: number(raw.size, 1, 16, 3), length: number(raw.length, 5, 100, 100), pattern: raw.pattern === 'stripes' || raw.pattern === 'checker' ? raw.pattern : 'solid', color: value };
  if (isObject(raw) && value && raw.kind === 'bracket' && CORNERS.includes(raw.at as Corner))
    return { kind: 'bracket', at: raw.at as Corner, size: number(raw.size, 4, 48, 12), width: number(raw.width, 1, 6, 2), inset: number(raw.inset, 0, 24, 0), color: value };
  if (isObject(raw) && value && raw.kind === 'dots' && CORNERS.includes(raw.at as Corner))
    return { kind: 'dots', at: raw.at as Corner, size: number(raw.size, 4, 24, 8), rows: Math.round(number(raw.rows, 6, 60, 28)), color: value };
  if (isObject(raw) && value && raw.kind === 'index' && CORNERS.includes(raw.at as Corner) && NAMED_PARTS.includes(context.part)) {
    const ink = color(raw.ink ?? '$foreground', `${path}.ink`, context);
    const own = ownFace(raw.face, path, context), content = label(raw.label, own);
    if (ink) return { kind: 'index', at: raw.at as Corner, size: number(raw.size, 24, 200, 72), color: value, ink, label: content,
      x: number(raw.x, -64, 64, 0), y: number(raw.y, -64, 64, 0), ...(own ? { face: subset(own, PAGE_CHARS + content) as SkinGlyphs } : {}) };
  }
  if (isObject(raw) && value && raw.kind === 'shape' && SPOTS.includes(raw.at as Spot)) {
    const found = figure(raw.shape, `${path}.shape`, context);
    return found && { kind: 'shape', figure: found, at: raw.at as Spot, size: number(raw.size, 4, 800, 32), color: value, outline: number(raw.outline, 0, 12, 0), rotate: number(raw.rotate, -180, 180, 0),
      x: number(raw.x, -400, 400, 0), y: number(raw.y, -400, 400, 0) };
  }
  if (isObject(raw) && value && raw.kind === 'text' && CORNERS.includes(raw.at as Corner)) {
    const look: SkinFace = face(raw.face, FACES, 'bold', path, context), content = markText(raw.text, context.part, look);
    if (content) return { kind: 'text', text: content, at: raw.at as Corner, size: number(raw.size, 6, 160, 24), color: value, face: subset(look, content === PAGE_NAME ? PAGE_CHARS : content),
      outline: number(raw.outline, 0, 4, 0), stretch: number(raw.stretch, 0.5, 1.6, 1), spacing: number(raw.spacing, 0, 1, 0), italic: raw.italic === true,
      rotate: raw.rotate === 90 || raw.rotate === -90 ? raw.rotate : 0, x: number(raw.x, -64, 64, 0), y: number(raw.y, -64, 64, 0) };
  }
  context.report('warning', path, 'value');
  return undefined;
}

const label = (value: unknown, look?: SkinFace, most = 24): string => (typeof value === 'string' ? drawableText(value, look, most) : '');

/** 字带里的短句；用 | 分成最多三行。 */
const bandLine = (value: string, look?: SkinGlyphs): string => value.split('|').slice(0, 3).map((line) => drawableText(line, look, 80)).filter(Boolean).join('|');

function markText(value: unknown, part: string, look: SkinFace): string {
  if (value === PAGE_NAME) return NAMED_PARTS.includes(part) ? PAGE_NAME : '';
  return typeof value === 'string' ? drawableText(value, look, 48) : '';
}

/** 后者整项覆盖前者；只有 font 逐项合并。 */
export function merge(base: SkinBox, over: SkinBox): SkinBox {
  const result: SkinBox = { ...base, ...over };
  if (base.font && over.font) result.font = { ...base.font, ...over.font };
  return result;
}

function checkContrast(skin: Skin, mode: SkinMode, report: Report): void {
  const c = skin.colors[mode];
  const pairs: [SkinColorKey, SkinColorKey, number][] = [
    ['foreground', 'background', 4.5], ['cardForeground', 'card', 4.5], ['popoverForeground', 'popover', 4.5],
    ['foreground', 'sidebar', 4.5], ['primaryForeground', 'primary', 4.5], ['primaryText', 'card', 4.5],
    ['mutedForeground', 'card', 4.5], ['mutedForeground', 'background', 4.5], ['destructiveForeground', 'destructive', 3],
  ];
  for (const [front, back, least] of pairs) {
    // 侧栏指定了独立文字色时，下面按零件的实际文字色和底色检查。
    if (back === 'sidebar' && skin.parts.sidebar?.[mode].normal.text) continue;
    const ratio = contrast(flatten(c[front], flatten(c[back], c.background)), flatten(c[back], c.background));
    if (ratio < least) report('warning', `colors.${mode}.${front}`, 'contrast', `${back} ${ratio.toFixed(1)}`);
  }
  const surfaces: Partial<Record<SkinPart, SkinColorKey>> = { page: 'background', loading: 'background', 'page.header': 'background', 'page.title': 'background', topbar: 'card',
    sidebar: 'sidebar', brand: 'sidebar', 'nav.item': 'sidebar', 'nav.destructive': 'sidebar', dialog: 'card',
    menu: 'popover', 'menu.item': 'popover', tooltip: 'popover' };
  for (const part of SKIN_PART_NAMES) {
    const entry = skin.parts[part]?.[mode];
    if (!entry) continue;
    const parent = SKIN_INHERITS[part];
    if (parent && JSON.stringify(skin.parts[parent]?.[mode]) === JSON.stringify(entry)) continue;
    const base = c[surfaces[part] ?? 'card'];
    // 选项与菜单项放在各自的底上。
    const holder = part === 'tabs.item' ? 'tabs' : part === 'menu.item' ? 'menu' : part === 'brand' ? 'sidebar' : part === 'breadcrumb' ? 'topbar' : null;
    const held = holder && skin.parts[holder]?.[mode].normal.fill;
    const under = typeof held === 'string' ? flatten(held, base) : base;
    for (const [state, item] of [['', entry.normal], ...Object.entries(entry.states)] as [string, SkinBox][]) {
      if (!item.text || item.image || state === 'disabled') continue;
      const fills = !item.fill ? [under] : typeof item.fill === 'string' ? [item.fill] : [item.fill.from, item.fill.to];
      const ratio = Math.min(...fills.map((fill) => contrast(flatten(item.text as string, flatten(fill, under)), flatten(fill, under))));
      if (ratio < 4.5) report('warning', `parts.${part}${state && `.states.${state}`}.${mode}`, 'contrast', ratio.toFixed(1));
    }
  }
}
