import type { ReactNode } from 'react';
import { SkinLoader } from '@/components/skin/skin-loader';

/** 整页或整块内容的载入图标。皮肤有自己的载入动画时代替 [children]；按钮里的转圈不使用。 */
export function LoadingMark({ children }: { children: ReactNode }) {
  return <span role="status" data-skin="loading" className="contents"><SkinLoader />{children}</span>;
}
