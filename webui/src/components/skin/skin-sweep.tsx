import { useActiveSkin } from '@/skin/active';
import type { SkinGlyphs } from '@/skin/assets';
import { type Sweep, useSweep } from '@/skin/sweep';
import { useDraw } from '@/skin/use-draw';

/** 过场的画面，盖住所在的区域。样式见 compile.ts 的 sweepRules。 */
export function SweepLayer({ sweep, ink, face }: { sweep: Sweep; ink?: string; face?: SkinGlyphs }) {
  const draw = useDraw(true);
  return <div key={sweep.id} aria-hidden="true" data-skin-sweep={sweep.stage}><i /><i /><i /><b style={draw ? { backgroundImage: draw.sweepName(sweep.name, ink, face)[0] } : undefined} /></div>;
}

/** 切换页面的过场，盖住顶栏与页面内容。 */
export function SkinSweep() {
  const skin = useActiveSkin((state) => state.skin), sweep = useSweep((state) => state.sweep);
  // 提前载入绘制文字的部分，第一次切换时就能显示名称。
  useDraw(!!skin?.sweep);
  return skin?.sweep && sweep ? <SweepLayer sweep={sweep} ink={skin.sweepInk} face={skin.sweepFace} /> : null;
}
