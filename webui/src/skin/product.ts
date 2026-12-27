/**
 * 皮肤里属于 CatOfficial 的部分。本目录的其余文件由 Dice!Next WebUI 与 CatOfficial 共用，
 * 由 scripts/sync-skin.mjs 从 Dice-Next-WebUI 复制，请不要直接修改。
 */

/** 浏览器里的存储名称：启用中的皮肤、是否停止特效、导入的皮肤。index.html 使用相同的名称。 */
export const STORAGE = { skin: 'catofficial.skin', still: 'catofficial.skin-still', library: 'catofficial-skins' } as const;

/**
 * 各页在页首与过场使用的英文名称，与界面语言无关。
 * 字母请从 Dice-Next-WebUI 的 SKIN_PAGES 已经用到的里面选（没有 J、Q、Z），皮肤自带的字体才能完整显示。
 */
export const PAGE_NAMES: Record<string, string> = {
  '/': 'OVERVIEW', '/chat': 'CHAT', '/messages': 'MESSAGES', '/logs': 'LOGS',
  '/bots': 'BOTS', '/connections': 'CONNECTIONS', '/replies': 'REPLIES', '/materials': 'MATERIALS', '/bindings': 'BINDINGS',
  '/files': 'FILES', '/terminal': 'TERMINAL', '/programs': 'PROGRAMS', '/settings': 'SETTINGS', '/about': 'ABOUT',
};

/** 有页码的页面，按导航顺序排列；页码就是所在的位置。 */
export const PAGES: readonly string[] = Object.values(PAGE_NAMES);
