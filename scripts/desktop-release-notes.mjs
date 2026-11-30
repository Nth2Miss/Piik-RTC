import { readFileSync, writeFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';

export function releaseNotes(text) {
  const manifest = JSON.parse(text);
  const native = manifest?.native;
  if (typeof manifest?.version !== 'string' || !manifest.version || typeof manifest.exe !== 'string' || !manifest.exe ||
      !Number.isSafeInteger(manifest.exeSize) || manifest.exeSize <= 0 || !/^[a-fA-F0-9]{64}$/.test(manifest.exeSha256 || '') ||
      typeof native?.version !== 'string' || !native.version || typeof native.file !== 'string' || !native.file ||
      !Number.isSafeInteger(native.size) || native.size <= 0 || !/^[a-fA-F0-9]{64}$/.test(native.sha256 || '')) {
    throw new Error('桌面版本清单缺少版本或原生组件信息。');
  }
  const json = JSON.stringify(manifest).replaceAll('-->', '--\\u003e');
  return `<!-- piik-version\n${json}\n-->\n`;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const input = process.argv[2] || 'release/version.json';
  const output = process.argv[3] || 'release/release-notes.md';
  writeFileSync(output, releaseNotes(readFileSync(input, 'utf8')));
  console.log(`Release 版本说明：${output}`);
}
