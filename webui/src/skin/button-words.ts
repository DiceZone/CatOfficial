import { type CSSProperties, Children, isValidElement, type ReactNode, useEffect, useState } from 'react';
import { useSkinExtra } from './extras';

type Words = typeof import('./words');
let loaded: Words | null = null;

const textOf = (node: ReactNode): string => Children.toArray(node).map((child) =>
  (typeof child === 'string' || typeof child === 'number' ? String(child) : isValidElement<{ children?: ReactNode }>(child) ? textOf(child.props.children) : '')).join('');

/** 皮肤的主按钮带有流动的英文时，返回写在按钮上的变量；通用文字与没有对应英文的按钮不返回任何内容。 */
export function useButtonWords(primary: boolean, children: ReactNode): CSSProperties | undefined {
  const own = useSkinExtra((extras) => extras.words), wanted = !!own && primary;
  const [words, setWords] = useState(() => loaded);
  useEffect(() => {
    if (!wanted || words) return;
    let current = true;
    void import('./words').then((module) => { loaded = module; if (current) setWords(module); });
    return () => { current = false; };
  }, [wanted, words]);
  return wanted && words ? words.wordsStyle(textOf(children).trim(), own === true ? undefined : own) : undefined;
}
