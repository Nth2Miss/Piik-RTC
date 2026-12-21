import { readFileSync, writeFileSync } from 'node:fs';
import path from 'node:path';

export function releaseNotes(manifest) {
  const sha = /^[0-9a-f]{64}$/i;
  if (typeof manifest?.version !== 'string' || !manifest.version) throw new Error('Desktop version manifest is missing version');
  if (typeof manifest?.exe !== 'string' || !manifest.exe) throw new Error('Desktop version manifest is missing exe filename');
  if (!Number.isFinite(manifest?.exeSize) || manifest.exeSize <= 0 || !sha.test(String(manifest?.exeSha256 || ''))) {
    throw new Error('Desktop version manifest is missing executable integrity metadata');
  }
  const hasNative = Boolean(manifest?.native);
  if (hasNative) {
    const n = manifest.native;
    if (typeof n?.version !== 'string' || !n.version || typeof n?.file !== 'string' || !n.file || !Number.isFinite(n?.size) || n.size <= 0 || !sha.test(String(n?.sha256 || ''))) {
      throw new Error('Desktop version manifest has invalid native component metadata');
    }
  }
  const mb = size => `${(size / 1024 / 1024).toFixed(2)} MB`;
  const lines = [
    `## Piik-RTC 桌面端 v${manifest.version}`,
    '',
    `- 主程序：\`${manifest.exe}\`（${mb(manifest.exeSize)}，SHA-256 \`${manifest.exeSha256}\`）`,
    '- 运行方式：单文件 C++ 原生客户端，支持应用内一键下载校验更新；火山引擎、声网 Agora、即构 ZEGO 原生组件按需从官方 CDN 自动下载校验。',
  ];
  if (hasNative) {
    lines.push(`- 火山原生组件：\`${manifest.native.file}\`（v${manifest.native.version}，${mb(manifest.native.size)}，SHA-256 \`${manifest.native.sha256}\`）`);
  }
  lines.push('', `<!-- piik-version ${JSON.stringify(manifest)} -->`);
  return lines.join('\n');
}

const isEntry = import.meta.url === `file:///${path.resolve(process.argv[1] || '').replaceAll('\\', '/')}`;
if (isEntry) {
  const root = path.resolve(import.meta.dirname, '..');
  const manifest = JSON.parse(readFileSync(path.join(root, 'release', 'version.json'), 'utf8'));
  writeFileSync(path.join(root, 'release', 'release-notes.md'), releaseNotes(manifest) + '\n');
}
