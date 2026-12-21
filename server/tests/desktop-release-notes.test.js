import test from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import path from 'node:path';
import { releaseNotes } from '../../scripts/desktop-release-notes.mjs';

const validManifest = {
  version: '1.2.8',
  exe: 'Piik-RTC-v1.2.8.exe',
  exeSize: 1048576,
  exeSha256: 'b'.repeat(64),
};

test('desktop release notes include version manifest without requiring bundled native zip', () => {
  const notes = releaseNotes(validManifest);
  assert.match(notes, /Piik-RTC-v1\.2\.8\.exe/);
  assert.match(notes, new RegExp(validManifest.exeSha256));
  assert.ok(notes.includes(`<!-- piik-version ${JSON.stringify(validManifest)} -->`));
});

test('desktop release notes also format optional native metadata when present', () => {
  const withNative = {
    ...validManifest,
    native: { version: '3.60.107', sdk: '3.60.107.2100', file: 'native-volc-v3.60.107.zip', size: 123, sha256: 'a'.repeat(64), url: 'https://example.com/native.zip' },
  };
  const notes = releaseNotes(withNative);
  assert.match(notes, /native-volc-v3\.60\.107\.zip/);
  assert.ok(notes.includes(`<!-- piik-version ${JSON.stringify(withNative)} -->`));
});

test('desktop release notes reject incomplete manifests', () => {
  assert.throws(() => releaseNotes({ version: '1.2.8' }), /exe filename/);
  assert.throws(() => releaseNotes({ ...validManifest, exeSha256: 'not-a-hash' }), /integrity metadata/);
  assert.throws(() => releaseNotes({ ...validManifest, native: { version: '1.0' } }), /invalid native/);
});

test('desktop-release-notes.mjs exports ESM cleanly', () => {
  const scriptPath = path.resolve(import.meta.dirname, '..', '..', 'scripts', 'desktop-release-notes.mjs');
  const out = execFileSync(process.execPath, ['--input-type=module', '-e', `import { releaseNotes } from ${JSON.stringify(`file:///${scriptPath.replaceAll('\\', '/')}`)}; console.log(typeof releaseNotes);`], { encoding: 'utf8' });
  assert.equal(out.trim(), 'function');
});
