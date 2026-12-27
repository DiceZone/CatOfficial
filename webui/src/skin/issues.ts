/** 检查结果对应的文案键。 */
export const issueKey = (code: string): string => `issue_${code.startsWith('unknown_') ? 'unknown' : code === 'not_object' ? 'value' : code}`;
/** 连接多个完整句子：英文之间留空格，中文与日文之间不留。 */
export const joinSentences = (parts: string[]): string => parts.join(' ').replace(/。 /g, '。');
