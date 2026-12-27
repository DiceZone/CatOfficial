import type { SkinPart } from './spec';

interface SkinAttributes { 'data-skin'?: SkinPart; 'data-skin-own'?: string }

/** 与默认外观相同的中性颜色不算另外指定，交给皮肤决定。 */
const OWN: [string, RegExp][] = [
  ['bg', /^bg-(?!card$|background$|popover$|clip-|origin-|blend-)/],
  ['text', /^(?:hover:|focus:)?text-(?!foreground$|card-foreground$|popover-foreground$|xs$|sm$|base$|lg$|\d?xl$|left$|center$|right$|start$|end$|wrap$|nowrap$|balance$|pretty$|ellipsis$|clip$|\[\d)/],
  ['border', /^border-(?!input$|border$|\d$|[xytrblse]$|[xytrblse]-|solid$|collapse$|separate$)/],
];

/**
 * 标记元件对应的皮肤零件。页面用 className 另外指定的底色、文字色或边框
 * （例如表示危险的红字、上传区的虚线框）会保留，不被皮肤盖掉。
 */
export function skinPart(part: SkinPart | undefined, className?: string): SkinAttributes {
  if (!part) return {};
  if (!className) return { 'data-skin': part };
  const names = className.split(/\s+/);
  const own = OWN.filter(([, pattern]) => names.some((name) => pattern.test(name))).map(([group]) => group);
  return own.length ? { 'data-skin': part, 'data-skin-own': own.join(' ') } : { 'data-skin': part };
}
