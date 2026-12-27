import { DICE, type SkinEffect } from './spec';

type Effect<K extends SkinEffect['kind']> = Extract<SkinEffect, { kind: K }>;
type Draw = (context: CanvasRenderingContext2D, width: number, height: number, seconds: number) => void;
type Point = [x: number, y: number, z: number];
interface Particle { x: number; y: number; angle: number; depth: number }

/** 画面上最多的粒子数；连线需要两两比较，因此更少。App 的 skin_effects.dart 使用相同的数值。 */
const MOST = 200, MOST_LINKED = 90;
/** 两个粒子的距离小于这个数值时连线。 */
const LINK = 130;

/** 在画布上播放动态背景，返回停止的方法。停止特效后骰子保持不动，漂浮的粒子不显示。 */
export function startBackdrop(canvas: HTMLCanvasElement, effect: Effect<'particles' | 'figure'>, still: boolean): () => void {
  if (effect.kind === 'figure') return animate(canvas, 40, still, figure(effect, still));
  return still ? () => {} : animate(canvas, 32, false, particles(effect));
}

/** 每隔 interval 毫秒重绘一次；still 时只在尺寸或明暗模式改变后重绘。网页在后台时浏览器会自行暂停。 */
function animate(canvas: HTMLCanvasElement, interval: number, still: boolean, draw: Draw): () => void {
  const context = canvas.getContext('2d'), page = canvas.ownerDocument, view = page.defaultView ?? window;
  if (!context) return () => {};
  let width = 0, height = 0, last = 0, frame = 0, drawn = 0;
  const paint = (seconds: number) => {
    // 颜色写在样式里，更换皮肤后随之更新。
    if (drawn++ % 30 === 0) context.fillStyle = context.strokeStyle = view.getComputedStyle(canvas).color;
    context.clearRect(0, 0, width, height);
    draw(context, width, height, seconds);
  };
  const restart = () => { drawn = 0; if (still) paint(0); };
  const resize = () => {
    const ratio = Math.min(view.devicePixelRatio || 1, 1.5);
    width = canvas.clientWidth; height = canvas.clientHeight;
    canvas.width = Math.round(width * ratio); canvas.height = Math.round(height * ratio);
    context.setTransform(ratio, 0, 0, ratio, 0, 0);
    restart();
  };
  const tick = (now: number) => {
    frame = view.requestAnimationFrame(tick);
    if (now - last < interval) return;
    const seconds = Math.min(0.1, (now - last) / 1000);
    last = now;
    paint(seconds);
  };
  const size = new ResizeObserver(resize), mode = new MutationObserver(restart);
  size.observe(canvas);
  mode.observe(page.documentElement, { attributes: true, attributeFilter: ['class'] });
  resize();
  if (!still) frame = view.requestAnimationFrame(tick);
  return () => { view.cancelAnimationFrame(frame); size.disconnect(); mode.disconnect(); context.clearRect(0, 0, width, height); };
}

const PHI = (1 + Math.sqrt(5)) / 2;
const signs = (x: number, y: number, z: number): Point[] => [1, -1].flatMap((a) => [1, -1].flatMap((b) => [1, -1].map((c): Point => [x * a, y * b, z * c])));
const turns = ([x, y, z]: Point): Point[] => [[x, y, z], [y, z, x], [z, x, y]];
/** 各种骰子每一面的朝向，与中心到各面的距离。距离已调整到大小相近。App 的 skin_effects.dart 使用相同的数值。 */
const FACES: Record<string, [distance: number, faces: Point[]]> = {
  d4: [0.4, [[1, 1, 1], [1, -1, -1], [-1, 1, -1], [-1, -1, 1]]],
  d6: [0.57, [[1, 0, 0], [-1, 0, 0], [0, 1, 0], [0, -1, 0], [0, 0, 1], [0, 0, -1]]],
  d8: [0.57, signs(1, 1, 1)],
  d10: [0.64, Array.from({ length: 10 }, (_, i): Point => [Math.cos((i * Math.PI) / 5), i % 2 ? -0.9 : 0.9, Math.sin((i * Math.PI) / 5)])],
  d12: [0.79, signs(0, 1, PHI).filter((_, i) => i < 4).flatMap(turns)],
  d20: [0.79, [...signs(1, 1, 1), ...signs(0, 1 / PHI, PHI).filter((_, i) => i < 4).flatMap(turns)]],
};
/** 聚拢与散开所需的秒数。 */
const GATHER = 1.8, SCATTER = 1.3;
/** 光线的方向；画面的下方为正。 */
const LIGHT: Point = [-0.46, -0.68, 0.57];
const ease = (value: number) => { const at = Math.min(1, Math.max(0, value)); return at * at * (3 - 2 * at); };

/** 由整齐的方点画出的旋转骰子，变换形状时散开再聚拢。App 的 skin_effects.dart 使用相同的算法。 */
function figure({ shape, size, x: left, y: top, seconds }: Effect<'figure'>, still: boolean): Draw {
  const order = shape === 'all' ? DICE.slice(1) : [shape], hold = shape === 'all' ? Math.max(6, seconds / 2) : Number.POSITIVE_INFINITY;
  let time = 0;
  return (context, width, height, elapsed) => {
    time += elapsed;
    // 窄屏上内容占满宽度，骰子缩小并移到上方中央。
    const narrow = width < 960, wide = narrow ? Math.min(size, width * 0.6, height * 0.3) : Math.min(size, height * 0.92), gap = Math.max(4, wide / 92), reach = Math.ceil(wide / 2 / gap);
    const [cx, cy] = narrow ? [width / 2, wide * 0.56] : [(width * left) / 100, (height * top) / 100], local = time % hold;
    const [distance, faces] = FACES[order[Math.floor(time / hold) % order.length]];
    const apart = still ? 0 : local < GATHER ? 1 - local / GATHER : Math.max(0, (local - hold + SCATTER) / SCATTER);
    // 绕竖轴旋转，同时缓慢俯仰。
    const angle = 0.5 + (time / seconds) * Math.PI * 2, tilt = 0.42 + 0.18 * Math.sin(angle * 0.5);
    const [sa, ca, st, ct] = [Math.sin(angle), Math.cos(angle), Math.sin(tilt), Math.cos(tilt)];
    const front: number[][] = [], back: number[][] = [];
    for (const [a, b, c] of faces) {
      const length = Math.hypot(a, b, c), depth = c * ca - a * sa;
      const x = (a * ca + c * sa) / length, y = (b * ct - depth * st) / length, z = (depth * ct + b * st) / length || 0.001;
      (z > 0 ? front : back).push([x, y, z, Math.max(0, x * LIGHT[0] + y * LIGHT[1] + z * LIGHT[2])]);
    }
    context.beginPath();
    for (let row = -reach; row <= reach; row++) for (let column = -reach; column <= reach; column++) {
      const u = column / reach, v = row / reach;
      if (u * u + v * v > 1.44) continue;
      let near = Infinity, second = Infinity, light = 0, far = -Infinity;
      for (const [x, y, z, bright] of front) {
        const at = (distance - x * u - y * v) / z;
        if (at < near) { second = near; near = at; light = bright; } else if (at < second) second = at;
      }
      for (const [x, y, z] of back) far = Math.max(far, (distance - x * u - y * v) / z);
      if (near <= far) continue;
      // 棱线与轮廓最亮，其余按面的朝向决定大小。
      const edge = Math.min(second - near, (near - far) * 0.6) < 0.05, noise = Math.abs(Math.sin(column * 127.1 + row * 311.7) * 43758.5453) % 1;
      let level = edge ? 0.86 : 0.14 + 0.5 * light * light;
      level *= 0.86 + 0.14 * Math.sin(time * 2.4 + noise * 40);
      let x = cx + column * gap, y = cy + row * gap;
      if (apart > 0) {
        const away = ease(apart * 1.6 - noise * 0.6), turn = noise * 97;
        x += (u * 0.5 + Math.cos(turn) * 0.75) * wide * away; y += (v * 0.5 + Math.sin(turn) * 0.55) * wide * away;
        level *= 1 - 0.75 * away;
      }
      const side = gap * level;
      if (side >= 0.5) context.rect(x - side / 2, y - side / 2, side, side);
    }
    context.fill();
  };
}

function particles({ style, shape, size, count, speed }: Effect<'particles'>): Draw {
  const items: Particle[] = [], figure = typeof shape === 'object' ? shape : null, outline = figure && new Path2D(figure.path);
  const wrap = (value: number, limit: number) => (value < -size ? limit + size : value > limit + size ? -size : value);
  const move = (item: Particle, width: number, height: number, seconds: number) => {
    const step = speed * item.depth * seconds;
    if (style === 'rise' || style === 'fall') {
      item.angle += seconds;
      item.x = wrap(item.x + Math.sin(item.angle) * step * 0.4, width);
      item.y = wrap(item.y + (style === 'rise' ? -step : step), height);
    } else {
      item.x = wrap(item.x + Math.cos(item.angle) * step, width);
      item.y = wrap(item.y + Math.sin(item.angle) * step, height);
    }
  };
  return (context, width, height, seconds) => {
    const wanted = Math.min(style === 'link' ? MOST_LINKED : MOST, Math.round((width * height * count) / 1e6));
    while (items.length < wanted) items.push({ x: Math.random() * width, y: Math.random() * height, angle: Math.random() * Math.PI * 2, depth: 0.4 + Math.random() * 0.6 });
    items.length = wanted;
    for (const item of items) move(item, width, height, seconds);
    if (style === 'link') {
      context.lineWidth = 1;
      for (let i = 0; i < items.length; i++) for (let j = i + 1; j < items.length; j++) {
        const distance = Math.hypot(items[i].x - items[j].x, items[i].y - items[j].y);
        if (distance >= LINK) continue;
        context.globalAlpha = (1 - distance / LINK) * 0.5;
        context.beginPath(); context.moveTo(items[i].x, items[i].y); context.lineTo(items[j].x, items[j].y); context.stroke();
      }
    }
    for (const { x, y, angle, depth } of items) {
      const side = size * depth;
      // 上浮的粒子在接近顶部时淡出，飘落的在接近底部时淡出。
      const fade = style === 'rise' ? y / height : style === 'fall' ? 1 - y / height : 1;
      context.globalAlpha = depth * Math.min(1, Math.max(0, fade * 2));
      if (figure && outline) {
        // 上升与落下时左右摇摆，漂浮时朝着移动的方向。
        const scale = (side * 2) / 1000;
        context.save();
        context.translate(x, y);
        context.rotate(style === 'rise' || style === 'fall' ? Math.sin(angle) * 0.6 : angle);
        context.scale(scale, scale);
        context.translate(-figure.width / 2, -500);
        if (figure.line) { context.lineWidth = figure.line; context.lineCap = context.lineJoin = 'round'; context.stroke(outline); } else context.fill(outline);
        context.restore();
      } else if (shape === 'square') context.fillRect(x - side, y - side, side * 2, side * 2);
      else { context.beginPath(); context.arc(x, y, side, 0, Math.PI * 2); context.fill(); }
    }
  };
}
