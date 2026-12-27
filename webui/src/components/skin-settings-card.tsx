// 界面皮肤：选用、导入、导出与删除。照 Dice!Next 的同名卡片，皮肤格式相同；没有编辑器。

import { useCallback, useEffect, useRef, useState } from 'react';
import { useTranslation } from 'react-i18next';
import { Check, Download, MoreHorizontal, SwatchBook, Trash2, Upload } from 'lucide-react';
import { toast } from 'sonner';
import { Button } from '@/components/ui/button';
import { Card, CardContent, CardDescription, CardHeader, CardTitle } from '@/components/ui/card';
import { DropdownMenu, DropdownMenuContent, DropdownMenuItem, DropdownMenuTrigger } from '@/components/ui/dropdown-menu';
import { FeatureHelp } from '@/components/ui/feature-help';
import { useStyledDialog } from '@/components/styled-dialog';
import { compileById, lockedMode, useActiveSkin } from '@/skin/active';
import { issueKey, joinSentences } from '@/skin/issues';
import { prefersStill, useMotionToggle } from '@/skin/motion';
import { DEFAULT_COLORS, type Skin, type SkinMode, type SkinPalette } from '@/skin/spec';

/** 读取与编译皮肤的代码较大，打开设置页时才载入。 */
const loadTools = async () => {
  const [builtin, library, pack] = await Promise.all([import('@/skin/builtin'), import('@/skin/library'), import('@/skin/pack')]);
  return { ...builtin, ...library, ...pack };
};
type Tools = Awaited<ReturnType<typeof loadTools>>;
type Saved = { id: string; skin: Skin };

function saveFile(blob: Blob, name: string) {
  const url = URL.createObjectURL(blob), link = document.createElement('a');
  link.href = url;
  link.download = name;
  document.body.appendChild(link);
  link.click();
  link.remove();
  window.setTimeout(() => URL.revokeObjectURL(url), 1500);
}

/** 皮肤配色与外框的缩略图。始终使用皮肤自己的颜色，不受当前皮肤影响。 */
function SkinThumbnail({ skin, mode, className }: { skin: Skin | null; mode: SkinMode; className: string }) {
  const colors: Pick<SkinPalette, keyof (typeof DEFAULT_COLORS)['light'] | 'primaryText'> = skin?.colors[mode] ?? { ...DEFAULT_COLORS[mode], primary: mode === 'light' ? '#0284C5' : '#3ABDF8', primaryText: '' };
  const cut = skin?.parts.card?.[mode].normal.shape?.style === 'cut';
  const corner = cut ? { clipPath: 'polygon(0 0,calc(100% - 8px) 0,100% 8px,100% 100%,0 100%)' }
    : { borderRadius: Math.min(6, skin?.parts.card?.[mode].normal.shape?.corners[0] ?? 6) };
  const line = (color: string, width: string) => <span className="block h-1" style={{ background: color, width }} />;
  return <span aria-hidden="true" className={`h-16 w-full ${className}`} style={{ background: colors.background }}>
    <span className="flex w-1/4 flex-col gap-1.5 p-2" style={{ background: colors.sidebar }}>
      {line(colors.primary, '100%')}{line(colors.border, '100%')}{line(colors.border, '70%')}
    </span>
    <span className="flex min-w-0 flex-1 p-2">
      <span className="flex w-full flex-col justify-between p-2" style={{ background: colors.card, ...corner }}>
        {line(colors.foreground, '55%')}
        <span className="flex items-end justify-between">{line(colors.mutedForeground, '35%')}<span className="block h-2.5 w-7" style={{ background: colors.primary }} /></span>
      </span>
    </span>
  </span>;
}

export function SkinSettingsCard() {
  const { t, i18n } = useTranslation();
  const dialogs = useStyledDialog();
  const { skin: active, set } = useActiveSkin();
  const motion = useMotionToggle();
  const [tools, setTools] = useState<Tools | null>(null);
  const [saved, setSaved] = useState<Saved[]>([]);
  const [busy, setBusy] = useState(false);
  const file = useRef<HTMLInputElement>(null);
  const reload = useCallback(async (from: Tools) => {
    // 浏览器不允许使用存储时，只显示内置皮肤。
    const list = await from.listSkins().catch(() => []);
    setSaved(list.flatMap((item) => { const { skin } = from.checkSource(item); return skin ? [{ id: item.id, skin }] : []; }));
  }, []);
  useEffect(() => { void loadTools().then(async (loaded) => { setTools(loaded); await reload(loaded); }); }, [reload]);
  const text = (value: Record<string, string>) => value[i18n.resolvedLanguage || i18n.language] ?? value['zh-Hans'] ?? Object.values(value)[0] ?? '';
  const credits = (skin: Skin) => [skin.author && t('skin.by', { author: skin.author }), skin.version && t('skin.version', { version: skin.version })].filter(Boolean).join(' · ');
  const choices: { id: string; skin: Skin | null; name: string; description: string; mine?: boolean }[] = [
    { id: '', skin: null, name: t('skin.default'), description: t('skin.default_desc') },
    ...(tools?.builtinSkins ?? []).map((skin) => ({ id: skin.id, skin, name: text(skin.name), description: text(skin.description) })),
    ...saved.map(({ id, skin }) => ({ id: `user:${id}`, skin, name: text(skin.name), description: text(skin.description) || credits(skin) || t('skin.saved'), mine: true })),
  ];
  const locked = lockedMode(active);
  const failed = (error: unknown) => {
    const problem = tools && error instanceof tools.PackError ? error : null;
    const detail = problem && (joinSentences(problem.issues.filter(({ level }) => level === 'error').map(({ code }) => t(`skin.${issueKey(code)}`))) || problem.detail);
    toast.error(t('common.failed', { error: problem ? t(`skin.pack_${problem.problem}`, { detail }) : t('skin.storage_fail') }));
  };
  const use = async (id: string) => { try { set(id ? await compileById(id) : null); } catch (error) { failed(error); } };

  const importPack = async (chosen: File | undefined) => {
    if (file.current) file.current.value = '';
    if (!chosen || !tools) return;
    setBusy(true);
    try {
      const { source, skin, issues } = await tools.openPack(chosen);
      const existing = saved.find(({ id }) => id === skin.id);
      const lines = [credits(skin), text(skin.description), existing && t('skin.import_replace', { name: text(existing.skin.name) }),
        issues.length > 0 && t('skin.import_issues', { count: issues.length }), source.css.trim() && t('skin.import_css')].filter(Boolean);
      if (!await dialogs.confirm({ title: t('skin.import_title', { name: text(skin.name) }), description: lines.join('\n\n') || undefined, confirmText: t('skin.import_use') })) return;
      await tools.saveSkin(skin.id, source);
      await reload(tools);
      await use(tools.USER_PREFIX + skin.id);
    } catch (error) { failed(error); }
    finally { setBusy(false); }
  };
  const exportPack = async (id: string, skin: Skin) => {
    if (!tools) return;
    try {
      const source = id.startsWith(tools.USER_PREFIX) ? await tools.loadSkin(skin.id) : await tools.builtinSource(id);
      if (source) saveFile(tools.buildPack(source), tools.packName(skin));
    } catch (error) { failed(error); }
  };
  const remove = async (id: string, skin: Skin) => {
    if (!tools || !await dialogs.confirm({ title: t('skin.delete_title', { name: text(skin.name) }), description: t('skin.delete_desc'), confirmText: t('common.delete'), destructive: true })) return;
    try {
      await tools.removeSkin(skin.id);
      if (active?.id === id) set(null);
      await reload(tools);
    } catch (error) { failed(error); }
  };

  return <Card>
    <CardHeader>
      <CardTitle className="flex items-center gap-2"><SwatchBook className="h-4 w-4" />{t('skin.title')}
        <FeatureHelp title={t('skin.title')} description={<><p>{t('skin.help')}</p><p>{t('skin.make')}</p><p>{t('skin.recover')}</p></>} />
      </CardTitle>
      <CardDescription>{t('skin.desc')}</CardDescription>
    </CardHeader>
    <CardContent className="space-y-3">
      <div role="radiogroup" aria-label={t('skin.title')} className="grid gap-3 sm:grid-cols-2 xl:grid-cols-3">
        {choices.map(({ id, skin, name, description, mine }) => {
          const selected = (active?.id ?? '') === id;
          return <div key={id} className="relative min-w-0"><button type="button" role="radio" aria-checked={selected}
            className={`flex h-full w-full min-w-0 flex-col overflow-hidden rounded-lg border text-left focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring ${selected ? 'border-primary ring-1 ring-primary' : 'hover:border-muted-foreground/50'}`}
            onClick={() => void use(id)}>
            <SkinThumbnail skin={skin} mode={skin?.modes[0] ?? 'light'} className="flex dark:hidden" />
            <SkinThumbnail skin={skin} mode={skin?.modes[skin.modes.length - 1] ?? 'dark'} className="hidden dark:flex" />
            <span className="block w-full border-t p-3">
              <span className={`flex items-center gap-2 text-sm font-medium ${skin ? 'pr-9' : ''}`}><span className="truncate">{name}</span>
                {selected && <Check aria-hidden="true" className="h-4 w-4 shrink-0 text-primary" />}</span>
              <span className="mt-1 block text-xs leading-relaxed text-muted-foreground">{description}</span>
            </span>
          </button>
          {skin && <DropdownMenu>
            <DropdownMenuTrigger asChild><Button type="button" variant="ghost" size="icon" className="absolute right-1.5 top-[4.625rem] h-8 w-8" aria-label={`${name} · ${t('common.more')}`}><MoreHorizontal className="h-4 w-4" /></Button></DropdownMenuTrigger>
            <DropdownMenuContent align="end">
              <DropdownMenuItem onSelect={() => void exportPack(id, skin)}><Download className="mr-2 h-4 w-4" />{t('skin.export')}</DropdownMenuItem>
              {mine && <DropdownMenuItem className="text-destructive focus:text-destructive" onSelect={() => void remove(id, skin)}><Trash2 className="mr-2 h-4 w-4" />{t('common.delete')}</DropdownMenuItem>}
            </DropdownMenuContent>
          </DropdownMenu>}</div>;
        })}
      </div>
      {locked && <p className="text-xs text-muted-foreground">{t(`skin.only_${locked}`)}</p>}
      {active?.motion && prefersStill() && <p className="text-xs text-muted-foreground">{t('skin.motion_reduced')}</p>}
      <div className="flex flex-wrap gap-2">
        <input ref={file} type="file" accept=".zip,.json,application/zip,application/json" className="hidden" onChange={(event) => void importPack(event.target.files?.[0])} />
        <Button type="button" variant="outline" size="sm" disabled={busy || !tools} onClick={() => file.current?.click()}><Upload className="mr-1.5 h-4 w-4" />{t('skin.import')}</Button>
        {motion && <Button type="button" variant="outline" size="sm" onClick={motion.toggle}><motion.icon className="mr-1.5 h-4 w-4" />{motion.label}</Button>}
      </div>
    </CardContent>
  </Card>;
}
