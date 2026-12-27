import type { UIEvent } from 'react';

/** 页面向下滚动后，在顶栏所在的容器写入 data-scrolled，供皮肤的 topbar 使用。 */
export function markScrolled({ currentTarget }: UIEvent<HTMLElement>): void {
  currentTarget.closest('[data-skin-stage]')?.toggleAttribute('data-scrolled', currentTarget.scrollTop > 4);
}
