import type { NavFont } from '@/skin/active';

/** Only draw glyphs supplied by the skin. Missing characters retain the UI font. */
export function NavText({ text, font }: { text: string; font?: NavFont }) {
  if (!font) return text;
  return [...(font.upper ? text.toUpperCase() : text)].map((char, index) => {
    const glyph = font.glyphs[char];
    if (!glyph?.[0] || !glyph[1]) return char;
    return <svg key={index} aria-hidden="true" viewBox={`0 0 ${glyph[0]} 1000`} fill="currentColor"
      className="inline-block overflow-visible align-baseline" height="0.72em" width={`${glyph[0] * 0.00072}em`}
      style={{ marginInlineEnd: `${font.spacing ?? 0}em`, transform: font.italic ? 'skewX(-10deg)' : undefined }}>
      <path d={glyph[1]} />
    </svg>;
  });
}
