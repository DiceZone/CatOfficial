import React from 'react';
import { useTranslation } from 'react-i18next';
import { useQuery, useQueryClient } from '@tanstack/react-query';
import * as DialogPrimitive from '@radix-ui/react-dialog';
import { Activity, Bot, Boxes, FolderOpen, Images, Info, Languages, Link2, LogOut, Menu, MessageSquareReply, MessageSquareText, MessagesSquare, Moon, PlugZap, RotateCw, ScrollText, SlidersHorizontal, SquareTerminal, Sun, X } from 'lucide-react';
import { toast } from 'sonner';
import { Button } from '@/components/ui/button';
import { Select, SelectContent, SelectItem, SelectTrigger, SelectValue } from '@/components/ui/select';
import { cn } from '@/lib/utils';
import { api } from '@/lib/api';
import { LANGUAGES, setLanguage } from '@/i18n';
import { Brand } from './brand';
import { formatVersion } from '@/pages/about-page';
import { NavText } from '@/components/skin/nav-text';
import { SkinBackdrop } from '@/components/skin/skin-backdrop';
import { SkinSign } from '@/components/skin/skin-sign';
import { SkinSweep } from '@/components/skin/skin-sweep';
import { useTheme } from '@/lib/theme';
import { useActiveSkin } from '@/skin/active';
import { useSkinExtra } from '@/skin/extras';
import { useMotionToggle } from '@/skin/motion';
import { markScrolled } from '@/skin/scrolled';
import { revealPage } from '@/skin/sweep';

type Icon = React.ComponentType<{ className?: string }>;
type Section = 'run' | 'manage' | 'system';
interface NavItem { path: string; labelKey: string; icon: Icon; section: Section; feature?: 'files' | 'terminal' | 'programs' }

const NAV: NavItem[] = [
  { path: '/', labelKey: 'nav.dashboard', icon: Activity, section: 'run' },
  { path: '/chat', labelKey: 'nav.chat', icon: MessagesSquare, section: 'run' },
  { path: '/messages', labelKey: 'nav.messages', icon: MessageSquareText, section: 'run' },
  { path: '/logs', labelKey: 'nav.logs', icon: ScrollText, section: 'run' },
  { path: '/bots', labelKey: 'nav.bots', icon: Bot, section: 'manage' },
  { path: '/connections', labelKey: 'nav.connections', icon: PlugZap, section: 'manage' },
  { path: '/replies', labelKey: 'nav.replies', icon: MessageSquareReply, section: 'manage' },
  { path: '/materials', labelKey: 'nav.materials', icon: Images, section: 'manage' },
  { path: '/bindings', labelKey: 'nav.bindings', icon: Link2, section: 'manage' },
  { path: '/files', labelKey: 'nav.files', icon: FolderOpen, section: 'system', feature: 'files' },
  { path: '/terminal', labelKey: 'nav.terminal', icon: SquareTerminal, section: 'system', feature: 'terminal' },
  { path: '/programs', labelKey: 'nav.programs', icon: Boxes, section: 'system', feature: 'programs' },
  { path: '/settings', labelKey: 'nav.settings', icon: SlidersHorizontal, section: 'system' },
  { path: '/about', labelKey: 'nav.about', icon: Info, section: 'system' },
];
const SECTIONS: Section[] = ['run', 'manage', 'system'];

interface LayoutProps { children: React.ReactNode; currentPath: string; onNavigate: (path: string) => void }

export function Layout({ children, currentPath, onNavigate }: LayoutProps) {
  const { t } = useTranslation();
  const [menuOpen, setMenuOpen] = React.useState(false);
  const go = (path: string) => { onNavigate(path); setMenuOpen(false); };
  const backdrop = useActiveSkin((state) => !!state.skin?.effects?.page), motion = useMotionToggle();
  // 新页面已经就位，过场可以扫出。
  React.useEffect(revealPage, [currentPath]);

  // 启动参数关掉的功能（--disable-files 等）不出现在菜单里
  const features = useQuery({ queryKey: ['session'], queryFn: api.session }).data?.features;
  const navList = (mobile: boolean) => SECTIONS.map((section) => (
    <div key={section}>
      <p className="v2-section-label">{t(`nav.section_${section}`)}</p>
      <div className="space-y-0.5">
        {NAV.filter((item) => item.section === section && (!item.feature || features?.[item.feature] !== false)).map((item) => (
          <button key={item.path} data-skin="nav.item" onClick={() => go(item.path)} aria-current={item.path === currentPath ? 'page' : undefined}
            className={cn('v2-nav-item flex w-full items-center gap-3 px-3 py-2 text-left text-muted-foreground transition-colors hover:bg-accent hover:text-accent-foreground focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-inset focus-visible:ring-ring',
              mobile ? 'text-sm' : 'text-[13px]')}>
            <item.icon className="h-[18px] w-[18px] shrink-0" />
            <span className="truncate">{t(item.labelKey)}</span>
          </button>
        ))}
      </div>
    </div>
  ));

  return (
    <div className="v2-shell flex h-dvh overflow-hidden bg-background">
      <aside data-skin="sidebar" className="relative z-40 hidden h-full w-[232px] shrink-0 flex-col border-r bg-card lg:flex">
        <div className="flex h-16 shrink-0 items-center px-4"><Brand nav /></div>
        <nav aria-label={t('header.menu')} className="min-h-0 flex-1 overflow-y-auto px-3 pb-3">{navList(false)}</nav>
      </aside>
      <DialogPrimitive.Root open={menuOpen} onOpenChange={setMenuOpen}>
        <DialogPrimitive.Portal>
          <DialogPrimitive.Overlay className="fixed inset-0 z-40 bg-black/45" />
          <DialogPrimitive.Content aria-describedby={undefined} data-skin="sidebar" className="v2-mobile-menu fixed inset-0 z-50 flex h-dvh w-full flex-col bg-card outline-none">
            <div className="flex shrink-0 items-center justify-between border-b px-5 py-3">
              <DialogPrimitive.Title><Brand nav /></DialogPrimitive.Title>
              <DialogPrimitive.Close asChild><Button variant="ghost" size="icon" aria-label={t('common.close')}><X className="h-5 w-5" /></Button></DialogPrimitive.Close>
            </div>
            <nav className="min-h-0 flex-1 overflow-y-auto px-4 pb-6">{navList(true)}</nav>
            {motion && <div className="shrink-0 border-t p-3"><Button variant="ghost" size="sm" onClick={motion.toggle}><motion.icon className="mr-2 h-4 w-4" />{motion.label}</Button></div>}
          </DialogPrimitive.Content>
        </DialogPrimitive.Portal>
      </DialogPrimitive.Root>
      <div data-skin-stage className="flex flex-1 flex-col overflow-hidden">
        <Header currentPath={currentPath} onMenu={() => setMenuOpen(true)} />
        {/* 皮肤可以让这一块从顶栏下方经过，此时 --topbar-under 为顶栏的高度 */}
        <div className={cn('flex min-h-0 flex-1 flex-col', backdrop && 'relative isolate')}>
          {backdrop && <SkinBackdrop part="page" />}
          <RestartBanner />
          <main data-skin="page" onScroll={markScrolled}
            className="v2-main flex-1 overflow-y-auto overflow-x-hidden p-4 pt-[calc(1rem+var(--topbar-under))] sm:p-6 sm:pt-[calc(1.5rem+var(--topbar-under))] xl:p-9 xl:pt-[calc(2.25rem+var(--topbar-under))]">
            {/* 与 DN 的 v2 工作区相同：页面根元素上残留的 v1 宽度限制（max-w-2xl 之类）一律不生效 */}
            <div className="v2-workspace space-y-6 [&>*]:max-w-none">{children}</div>
          </main>
        </div>
        <SkinSweep />
      </div>
    </div>
  );
}

/// 配置改动后提示重启。重启期间轮询会话，恢复后刷新页面数据。
function RestartBanner() {
  const { t } = useTranslation();
  const client = useQueryClient();
  const { data } = useQuery({ queryKey: ['status'], queryFn: api.status, refetchInterval: 5000 });
  const [running, setRunning] = React.useState(false);
  if (!data?.pending_restart && !running) return null;
  const restart = async () => {
    setRunning(true);
    try {
      await api.restart();
      for (let i = 0; i < 40; i++) {
        await new Promise((r) => setTimeout(r, 1000));
        try { await api.status(); break; } catch { /* 还没起来 */ }
      }
      await client.invalidateQueries();
      toast.success(t('restart.done'));
    } catch (e) {
      toast.error(t('common.failed', { error: e instanceof Error ? e.message : String(e) }));
    } finally {
      setRunning(false);
    }
  };
  return (
    <div className="mt-[var(--topbar-under)] flex shrink-0 flex-wrap items-center justify-between gap-3 border-b border-amber-500/30 bg-amber-500/10 px-4 py-2 text-sm sm:px-6 [&+main]:[--topbar-under:0px]">
      <span>{t('restart.pending')}</span>
      <Button size="sm" variant="outline" disabled={running} onClick={restart}>
        <RotateCw className={cn('mr-2 h-4 w-4', running && 'animate-spin')} />{t(running ? 'restart.running' : 'restart.now')}
      </Button>
    </div>
  );
}

/// 与 Dice!Next 相同：顶栏显示当前版本，有新版本时带「NEW」标记，点击打开「关于」页的在线更新。
function VersionButton() {
  const { t } = useTranslation();
  const { data } = useQuery({ queryKey: ['update'], queryFn: api.updateStatus, refetchInterval: 60_000 });
  if (!data) return null;
  const label = t(data.updateAvailable ? 'layout.new_version' : 'nav.about');
  return (
    <button type="button" onClick={() => { window.location.hash = '/about'; }} title={label} aria-label={`${formatVersion(data.current)} · ${label}`}
      className="relative hidden items-center gap-1.5 rounded-md px-2 py-1 font-mono text-xs text-[color:var(--skin-bar-text,var(--muted-foreground))] transition-colors hover:bg-accent hover:text-foreground sm:inline-flex">
      {formatVersion(data.current)}
      {data.updateAvailable && <SkinSign kind="new" className="-top-2.5"><img src="./new.svg" alt="" className="h-3 w-7 shrink-0" /></SkinSign>}
    </button>
  );
}

function Header({ currentPath, onMenu }: { currentPath: string; onMenu: () => void }) {
  const { t, i18n } = useTranslation();
  const client = useQueryClient();
  const { dark, locked, toggle } = useTheme(), motion = useMotionToggle(), font = useSkinExtra((extras) => extras.breadcrumbFont);
  const current = NAV.find((item) => item.path === currentPath), title = current ? t(current.labelKey) : '';
  // 启用中的皮肤只提供一种深浅色时不能切换，点按时说明原因。
  const themeLabel = t(locked ? `skin.only_${locked}` : 'header.theme');
  const logout = async () => {
    try { await api.logout(); } finally { client.setQueryData(['session'], { authenticated: false }); }
  };
  return (
    <header data-skin="topbar" className="z-20 flex h-16 shrink-0 items-center gap-2 border-b bg-card px-4 sm:px-6">
      <Button variant="ghost" size="icon" className="lg:hidden" aria-label={t('header.menu')} onClick={onMenu}><Menu className="h-5 w-5" /></Button>
      <div className="lg:hidden"><Brand nav compact /></div>
      <span data-skin="breadcrumb" role={font ? 'img' : undefined} aria-label={font ? title : undefined}
        className="min-w-0 flex-1 truncate text-sm font-medium text-[color:var(--skin-bar-text,var(--muted-foreground))]"><NavText text={title} font={font} /></span>
      <VersionButton />
      <Select value={i18n.language} onValueChange={setLanguage}>
        <SelectTrigger data-skin="button.ghost" data-skin-own={undefined} className="h-9 w-auto gap-2 border-0 bg-transparent px-2 shadow-none" aria-label={t('header.language')}>
          <Languages className="h-4 w-4" /><span className="hidden sm:inline"><SelectValue /></span>
        </SelectTrigger>
        <SelectContent>{LANGUAGES.map((l) => <SelectItem key={l.code} value={l.code}>{l.label}</SelectItem>)}</SelectContent>
      </Select>
      {motion && <Button variant="ghost" size="icon" className="hidden sm:inline-flex" aria-label={motion.label} title={motion.label} onClick={motion.toggle}><motion.icon className="h-[18px] w-[18px]" /></Button>}
      <Button variant="ghost" size="icon" className={locked ? 'opacity-50' : undefined} aria-disabled={!!locked || undefined} aria-label={t('header.theme')} title={themeLabel}
        onClick={() => { if (locked) toast(themeLabel); else toggle(); }}>
        {dark ? <Sun className="h-[18px] w-[18px]" /> : <Moon className="h-[18px] w-[18px]" />}
      </Button>
      <Button variant="ghost" size="icon" aria-label={t('header.logout')} title={t('header.logout')} onClick={logout}><LogOut className="h-[18px] w-[18px]" /></Button>
    </header>
  );
}
