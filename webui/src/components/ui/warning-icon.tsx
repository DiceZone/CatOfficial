import { AlertTriangle } from 'lucide-react';
import { SkinSign } from '@/components/skin/skin-sign';

/** 需要留意的提示图标，颜色由所在的提示框决定。 */
export const WarningIcon = ({ className }: { className?: string }) =>
  <SkinSign kind="alert" className={className}><AlertTriangle className={className} aria-hidden="true" /></SkinSign>;
