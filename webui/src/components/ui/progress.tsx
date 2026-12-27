import { cn } from '@/lib/utils';
import { skinPart } from '@/skin/part';

/** 进度条，[value] 为百分比。[className] 指定粗细，[barClassName] 指定进度的颜色。 */
export function Progress({ value, className, barClassName = 'bg-primary' }: { value: number; className?: string; barClassName?: string }) {
  const own = barClassName !== 'bg-primary';
  return (
    <div data-skin="progress" className={cn('h-2 w-full overflow-hidden rounded-full bg-muted', className)}>
      <div {...(own ? { 'data-skin': 'progress.bar', 'data-skin-own': 'bg text' } : skinPart('progress.bar'))}
        className={cn('h-full rounded-full transition-all', barClassName)} style={{ width: `${Math.min(100, Math.max(0, value))}%` }} />
    </div>
  );
}
