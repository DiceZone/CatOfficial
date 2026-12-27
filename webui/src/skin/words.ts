import i18n from 'i18next';
import type { CSSProperties } from 'react';
import { WORDS_HEIGHT, wordsLayer } from './draw';
import { drawableText, type SkinGlyphs } from './assets';
import { DRIVE_SPEED } from './spec';

/** 主按钮底纹里的英文最多的字数。 */
const LONGEST = 24;

function* texts(value: unknown, key = ''): Generator<[key: string, text: string]> {
  if (typeof value === 'string') yield [key, value];
  else if (value && typeof value === 'object') for (const [name, item] of Object.entries(value)) yield* texts(item, key ? `${key}.${name}` : name);
}

const tables = new Map<string, Map<string, string | null>>();
/** 当前语言的文字对应的英文；common 里的通用文字没有对应，沿用箭头。 */
function table(language: string): Map<string, string | null> {
  const known = tables.get(language);
  if (known) return known;
  const english = new Map(texts(i18n.getResourceBundle('en', 'translation'))), found = new Map<string, string | null>();
  for (const [key, text] of texts(i18n.getResourceBundle(language, 'translation'))) {
    if (key.startsWith('common.')) found.set(text, null);
    else if (!found.has(text)) found.set(text, english.get(key) ?? null);
  }
  tables.set(language, found);
  return found;
}

/** 去掉括号里的补充说明，过长时在词尾截断。 */
export function buttonWords(label: string, language = i18n.resolvedLanguage ?? i18n.language): string {
  const text = drawableText((table(language).get(label) ?? '').replace(/\s*[(（].*$/, '')).replace(/[.:!?]+$/, '');
  return text.length <= LONGEST ? text : text.slice(0, text.lastIndexOf(' ', LONGEST)).trim();
}

/** 附带的粗体，与各套自带字体各自保存画好的结果。 */
const styles = new Map<string, CSSProperties>(), own = new WeakMap<SkinGlyphs, Map<string, CSSProperties>>();
export function wordsStyle(label: string, face?: SkinGlyphs): CSSProperties | undefined {
  const words = buttonWords(label);
  if (!words) return undefined;
  const drawn = face ? own.get(face) ?? new Map<string, CSSProperties>() : styles;
  if (face) own.set(face, drawn);
  let style = drawn.get(words);
  if (!style) {
    const [url, period] = wordsLayer(words, face);
    style = { '--dn-words': url, '--dn-words-w': `${period}px`, '--dn-words-h': `${WORDS_HEIGHT}px`, '--dn-words-t': `calc(${period}s/var(--dn-words-v,${DRIVE_SPEED.words}))`, '--dn-words-mask': 'none' } as CSSProperties;
    drawn.set(words, style);
  }
  return style;
}
