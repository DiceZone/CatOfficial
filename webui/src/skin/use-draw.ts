import { useEffect, useState } from 'react';

type Draw = typeof import('./draw');
let loaded: Draw | null = null;

/** 图形与字母的绘制方法。只有皮肤需要时才载入。 */
export function useDraw(wanted: boolean): Draw | null {
  const [draw, setDraw] = useState<Draw | null>(() => loaded);
  useEffect(() => {
    if (!wanted || draw) return;
    let current = true;
    void import('./draw').then((module) => { loaded = module; if (current) setDraw(module); });
    return () => { current = false; };
  }, [wanted, draw]);
  return wanted ? draw : null;
}
