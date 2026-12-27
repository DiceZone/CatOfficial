import type { ReactNode } from 'react';
import { Brand } from '@/components/layout/brand';
import { Card, CardContent, CardDescription, CardHeader, CardTitle } from '@/components/ui/card';
import { SkinBackdrop } from '@/components/skin/skin-backdrop';
import { useSkinExtra } from '@/skin/extras';
import { useMotionToggle } from '@/skin/motion';
import { useDraw } from '@/skin/use-draw';

/** 登录与设置密码页。皮肤为卡片设置了外框时，标题移到图案右侧，外框的样式见 compile.ts 的 frameRules。 */
export function LoginFrame({ title, description, children }: { title: string; description?: string; children: ReactNode }) {
  const motion = useMotionToggle();
  return (
    <div data-skin="login" className="relative flex min-h-dvh flex-col items-center justify-center overflow-hidden bg-background p-4">
      <SkinBackdrop part="login" />
      <LoginCard title={title} description={description}>{children}</LoginCard>
      {motion && <button type="button" onClick={motion.toggle} className="relative mt-6 text-xs text-muted-foreground hover:text-foreground">{motion.label}</button>}
    </div>
  );
}

function LoginCard({ title, description, children }: { title: string; description?: string; children: ReactNode }) {
  const frame = useSkinExtra((extras) => extras.frame), draw = useDraw(!!frame?.text);
  if (!frame) return (
    <Card data-skin="login.card" className="relative w-full max-w-sm">
      <CardHeader>
        <div className="mb-2"><Brand /></div>
        <CardTitle>{title}</CardTitle>
        {description && <CardDescription>{description}</CardDescription>}
      </CardHeader>
      <CardContent>{children}</CardContent>
    </Card>
  );
  const stamp = frame.text && draw ? draw.stamp(frame.text, frame.face) : null;
  return <div data-login-frame>
    <div data-login-cap="top" aria-hidden="true"><i /><i />{stamp && <svg className="overflow-visible" viewBox={`0 0 ${stamp.width} 100`}><path d={stamp.path} /></svg>}</div>
    <div data-skin="login.card" className="relative w-full max-w-sm rounded-xl border bg-card p-8 shadow-lg">
      <span data-login-art aria-hidden="true" />
      <div data-login-title><h1 className="tracking-tight">{title}</h1><p className="mt-1 text-sm font-medium text-muted-foreground">CatOfficial</p></div>
      <div data-login-body>{description && <p className="mb-4 text-sm text-muted-foreground">{description}</p>}{children}</div>
    </div>
    <div data-login-cap="bottom" aria-hidden="true" />
  </div>;
}
