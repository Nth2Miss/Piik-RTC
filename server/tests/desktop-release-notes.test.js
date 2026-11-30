import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { releaseNotes } from '../../scripts/desktop-release-notes.mjs';

const manifest = {
  version: '1.2.3',
  exe: 'Piik-RTC-v1.2.3.exe',
  exeSize: 456,
  exeSha256: 'b'.repeat(64),
  native: { version: '1.2.3', sdk: '3.60', file: 'native-volc-v1.2.3.zip', size: 123, sha256: 'a'.repeat(64), url: 'https://example.com/native.zip' },
};

test('Release 说明包含完整版本清单，并保留特殊字符', () => {
  const input = { ...manifest, description: '示例 --> 完成' };
  const notes = releaseNotes(JSON.stringify(input));
  assert.ok(notes.startsWith('<!-- piik-version\n'));
  assert.ok(notes.endsWith('\n-->\n'));
  assert.deepEqual(JSON.parse(notes.slice('<!-- piik-version\n'.length, -'\n-->\n'.length)), input);
  assert.equal(notes.indexOf('-->'), notes.length - 4);
});

test('发布说明拒绝缺失或无效的原生组件信息', () => {
  for (const native of [undefined, {}, { ...manifest.native, size: 0 }, { ...manifest.native, sha256: 'invalid' }]) {
    assert.throws(() => releaseNotes(JSON.stringify({ ...manifest, native })), /原生组件/);
  }
  for (const executable of [{ exeSize: 0 }, { exeSha256: 'invalid' }]) {
    assert.throws(() => releaseNotes(JSON.stringify({ ...manifest, ...executable })), /版本清单/);
  }
});

test('重新发布时保留原有说明，并更新版本信息', async () => {
  const workflow = readFileSync(new URL('../../.github/workflows/desktop.yml', import.meta.url), 'utf8');
  const script = workflow.match(/          script: \|\r?\n([\s\S]*?)\r?\n      - name: Publish GitHub Release/)?.[1]
    .split(/\r?\n/).map(line => line.replace(/^ {12}/, '')).join('\n');
  assert.ok(script);
  const execute = new (Object.getPrototypeOf(async function () {}).constructor)('require', 'github', 'context', 'process', 'core', script);
  const metadata = releaseNotes(JSON.stringify(manifest));

  async function prepare(existing, errorStatus) {
    let written;
    const outputs = {};
    const fs = { readFileSync: () => metadata, writeFileSync: (_path, text) => { written = text; } };
    const github = { rest: { repos: { getReleaseByTag: async () => {
      if (errorStatus) throw Object.assign(new Error('GitHub error'), { status: errorStatus });
      return { data: { body: existing } };
    } } } };
    await execute(() => fs, github, { repo: { owner: 'owner', repo: 'repo' } },
      { env: { PIIK_RELEASE_TAG: 'v1.2.3' } }, { setOutput: (name, value) => { outputs[name] = value; } });
    return { written, outputs };
  }

  const previous = '<!-- piik-version\n{"version":"old"}\n-->\n\n## 手写更新说明\n保留内容';
  const updated = await prepare(previous);
  assert.equal(updated.outputs.generate, 'false');
  assert.equal(updated.written, metadata.trimEnd() + '\n\n## 手写更新说明\n保留内容\n');
  const created = await prepare('', 404);
  assert.equal(created.outputs.generate, 'true');
  assert.equal(created.written, undefined);
  await assert.rejects(prepare('', 403), /GitHub error/);
});
