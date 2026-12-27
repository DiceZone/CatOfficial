import { create } from 'zustand';
import { useActiveSkin } from './active';
import { prefersStill, useStill } from './motion';
import { pageName } from './page-name';

/**
 * 切换页面的过场。路由在离开确认之后等待 coverPage，盖住旧页面才切换；
 * 新页面就位后由 revealPage 扫出。皮肤没有过场或特效已停止时直接切换。
 */
export interface Sweep { id: number; name: string; stage: 'in' | 'out' }
export const useSweep = create<{ sweep: Sweep | null }>()(() => ({ sweep: null }));

/** 各段占全长的比例，与 compile.ts 的 sweepRules 对应。 */
export const COVER = 0.28, HOLD = 0.06, REVEAL = 0.7;
/** 切换没有完成时，最多盖住的时间。 */
const LONGEST = 1500;

let id = 0, timer: number | undefined, covering: Promise<void> | null = null;
const after = (ms: number, run: () => void) => { window.clearTimeout(timer); timer = window.setTimeout(run, ms); };

export function coverPage(path: string): Promise<void> {
  const seconds = useActiveSkin.getState().skin?.sweep;
  if (!seconds || useStill.getState().still || prefersStill() || document.hidden) return Promise.resolve();
  const name = pageName(path), { sweep } = useSweep.getState();
  // 盖住期间又选了另一页，只更换名称。
  if (sweep?.stage === 'in' && covering) { useSweep.setState({ sweep: { ...sweep, name } }); return covering; }
  useSweep.setState({ sweep: { id: ++id, name, stage: 'in' } });
  covering = new Promise((resolve) => { after(seconds * COVER * 1000, () => { after(LONGEST, revealPage); resolve(); }); });
  return covering;
}

export function revealPage(): void {
  const { sweep } = useSweep.getState(), seconds = useActiveSkin.getState().skin?.sweep ?? 0;
  if (sweep?.stage !== 'in') return;
  after(seconds * HOLD * 1000, () => {
    covering = null;
    useSweep.setState({ sweep: { ...sweep, name: useSweep.getState().sweep?.name ?? sweep.name, stage: 'out' } });
    after(seconds * REVEAL * 1000, () => useSweep.setState({ sweep: null }));
  });
}
