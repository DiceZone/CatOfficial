// 从 Dice-Next-WebUI 复制界面皮肤：两边共用的代码、内置皮肤与装饰图形。
// 皮肤规范与说明见 https://github.com/DiceZone/Dice-Next-WebUI/blob/main/skins/SPEC.md
//
//   npm run skin:sync -- <Dice-Next-WebUI 的目录>   更新副本
//   npm run skin:check                              核对副本没有被直接修改，构建前会自动运行
//
// 共用的文件只在 Dice-Next-WebUI 修改。CatOfficial 自己的部分是 src/skin/product.ts、
// src/components/skin 里没有列在下面的文件、OWN_IMAGES，以及 skins/<皮肤>/catofficial.json。

import { createHash } from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = fileURLToPath(new URL('..', import.meta.url));
const RECORD = 'skins/source.json';
const CODE = [
  ...['active', 'assets', 'backdrop', 'builtin', 'button-words', 'color', 'compile', 'draw', 'extra', 'extras', 'issues', 'library', 'motion', 'pack',
    'page-name', 'parse', 'part', 'plate', 'pointer', 'scrolled', 'spec', 'sweep', 'use-draw', 'words', 'zip'].map((name) => `src/skin/${name}.ts`),
  ...['dialog-panel', 'nav-text', 'skin-backdrop', 'skin-loader', 'skin-sign', 'skin-sweep'].map((name) => `src/components/skin/${name}.tsx`),
  'skins/shapes.json',
];
/** 内置皮肤里属于 Dice!Next 的装饰文字。 */
const WORDS = [['DICE!NEXT', 'CATOFFICIAL'], ['ROLL THE DICE / TELL THE STORY', 'OFFICIAL BOT / ONEBOT 11']];
/** 使用 CatOfficial 自己的图案，不复制。 */
const OWN_IMAGES = new Set(['skins/street/images/logo-spray.webp']);

/**
 * 内置皮肤换成 CatOfficial 的内容：替换装饰文字；有 catofficial.json 时，再加上其中的图形，
 * 并给斜排字带（bands）换上其中的短句与图形。
 */
function rebrand(name, text) {
  const manifest = JSON.parse(WORDS.reduce((all, [from, to]) => all.replaceAll(from, to), text)), own = join(ROOT, `skins/${name}/catofficial.json`);
  if (existsSync(own)) {
    const { shapes, bands } = JSON.parse(readFileSync(own, 'utf8'));
    manifest.shapes = { ...manifest.shapes, ...shapes };
    for (const part of Object.values(manifest.parts)) for (const effect of part.effects ?? []) if (effect.kind === 'bands') Object.assign(effect, bands);
  }
  return Buffer.from(`${JSON.stringify(manifest, null, 2)}\n`);
}

const isText = (path) => /\.(?:tsx?|json)$/.test(path);
const read = (path) => (isText(path) ? Buffer.from(readFileSync(path, 'utf8').replace(/\r\n/g, '\n')) : readFileSync(path));
const digest = (bytes) => createHash('sha256').update(bytes).digest('hex');
const fail = (text) => { console.error(text); process.exit(1); };

function check() {
  const { files } = JSON.parse(readFileSync(join(ROOT, RECORD), 'utf8'));
  const wrong = Object.entries(files).filter(([path, hash]) => !existsSync(join(ROOT, path)) || digest(read(join(ROOT, path))) !== hash).map(([path]) => path);
  const missing = CODE.filter((path) => !(path in files));
  if (wrong.length || missing.length) fail(`以下皮肤文件与 Dice-Next-WebUI 的版本不一致。请在 Dice-Next-WebUI 修改后运行 npm run skin:sync：\n${[...wrong, ...missing].map((path) => `  webui/${path}`).join('\n')}`);
  console.log(`皮肤文件核对完成，共 ${Object.keys(files).length} 个。`);
}

function sync(source) {
  if (!existsSync(join(source, 'skins/SPEC.md'))) fail(`${source} 不是 Dice-Next-WebUI 的目录。`);
  const git = (...args) => execFileSync('git', ['-C', source, ...args], { encoding: 'utf8' }).trim();
  const skins = readdirSync(join(source, 'skins'), { withFileTypes: true }).filter((entry) => entry.isDirectory()).map(({ name }) => name).sort();
  const images = skins.flatMap((name) => {
    const folder = `skins/${name}/images`;
    return existsSync(join(source, folder)) ? readdirSync(join(source, folder)).map((file) => `${folder}/${file}`) : [];
  }).filter((path) => !OWN_IMAGES.has(path));
  const files = {};
  for (const path of [...CODE, ...skins.map((name) => `skins/${name}/skin.json`), ...images]) {
    const skin = /^skins\/([^/]+)\/skin\.json$/.exec(path)?.[1], bytes = skin ? rebrand(skin, read(join(source, path)).toString('utf8')) : read(join(source, path));
    mkdirSync(dirname(join(ROOT, path)), { recursive: true });
    writeFileSync(join(ROOT, path), bytes);
    files[path] = digest(bytes);
  }
  // 上一次复制、这一次已经不存在的文件。
  if (existsSync(join(ROOT, RECORD)))
    for (const path of Object.keys(JSON.parse(readFileSync(join(ROOT, RECORD), 'utf8')).files)) if (!(path in files)) rmSync(join(ROOT, path), { force: true });
  const changed = git('status', '--porcelain', '--', 'src/skin', 'src/components/skin', 'skins');
  writeFileSync(join(ROOT, RECORD), `${JSON.stringify({ repository: 'https://github.com/DiceZone/Dice-Next-WebUI', commit: git('rev-parse', 'HEAD'), files }, null, 2)}\n`);
  console.log(`已复制 ${Object.keys(files).length} 个文件。`);
  if (changed) console.warn('注意：来源目录有尚未提交的皮肤改动，记录的 commit 不包含这些改动。提交后请再运行一次。');
}

const [target] = process.argv.slice(2);
if (target === '--check') check();
else if (target) sync(target);
else fail('用法：npm run skin:sync -- <Dice-Next-WebUI 的目录>');
