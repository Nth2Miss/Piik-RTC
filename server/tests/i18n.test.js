import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { generateFiles, validateCatalogs } from '../../scripts/gen-i18n.mjs';
import { formatMessage, t, tForLang } from '../../src/i18n.ts';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const zh = JSON.parse(fs.readFileSync(path.join(root, 'locales', 'zh.json'), 'utf8'));
const en = JSON.parse(fs.readFileSync(path.join(root, 'locales', 'en.json'), 'utf8'));

function walk(dir, exts, out = []) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      if (entry.name !== 'vendor' && entry.name !== 'build') walk(full, exts, out);
    } else if (exts.some(ext => full.endsWith(ext))) {
      out.push(full);
    }
  }
  return out;
}

test('locales/zh.json 与 locales/en.json 的键名和占位符完全一致', () => {
  validateCatalogs(zh, en);
  for (const [key, value] of Object.entries(zh)) {
    assert.ok(typeof value === 'string', `Missing string in zh for ${key}`);
    assert.ok(typeof en[key] === 'string', `Missing string in en for ${key}`);
  }
});

test('生成的 TS 与 C++ 词典文件与 locales/*.json 保持同步', () => {
  const status = generateFiles({ checkOnly: true });
  assert.equal(status.inSync, true, 'Run `npm run i18n:gen` to sync generated locale files.');
});

test('Web 与桌面端源码中引用的所有 i18n key 均存在于词典中且无残留 tr()', () => {
  const files = [
    ...walk(path.join(root, 'src'), ['.ts', '.tsx']),
    ...walk(path.join(root, 'desktop', 'cpp', 'src'), ['.hpp', '.cpp']),
  ];
  const keyRe = /(?<![a-zA-Z0-9_.:])(?:piik::)?t\(\s*['"]([a-zA-Z0-9_.]+)['"]/g;
  const legacyTrRe = /\btr\(/;
  const missingKeys = [];
  const legacyHits = [];
  const skipFiles = new Set(['i18n.ts', 'use-tr.ts', 'locales.generated.ts', 'i18n_catalog.hpp', 'models.hpp']);

  for (const file of files) {
    if (skipFiles.has(path.basename(file))) continue;
    const text = fs.readFileSync(file, 'utf8');
    if (legacyTrRe.test(text)) legacyHits.push(path.relative(root, file));
    let m;
    while ((m = keyRe.exec(text))) {
      const key = m[1];
      if (!Object.hasOwn(zh, key) || !Object.hasOwn(en, key)) {
        missingKeys.push(`${path.relative(root, file)} -> ${key}`);
      }
    }
  }

  assert.deepEqual(legacyHits, [], `Found leftover tr() calls in: ${legacyHits.join(', ')}`);
  assert.deepEqual(missingKeys, [], `Missing catalog keys: ${missingKeys.join(', ')}`);
});

test('t(key, params) 正确格式化中英文和数字占位符，Node 环境默认中文', () => {
  assert.equal(tForLang('zh', 'room.statsLine', { online: 3, sharing: 2 }), '3 人在线 · 2 路共享');
  assert.equal(tForLang('en', 'room.statsLine', { online: 3, sharing: 2 }), '3 online · 2 sharing');
  assert.equal(tForLang('en', 'updater.downloadingWithSpeed', { percent: 0, speed: '1.2 MB/s' }), 'Downloading 0% · 1.2 MB/s');
  assert.equal(formatMessage('Hello {a} {b}', { a: '{b}', b: 'world' }), 'Hello {b} world');
  assert.equal(t('common.ready'), '准备就绪');
});
