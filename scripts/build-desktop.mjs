import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { gzipSync } from 'node:zlib';
import path from 'node:path';
import { quotePowerShell, windowsArchiveCommand } from './windows-archive.mjs';

const root = path.resolve(import.meta.dirname, '..');
const helperProject = path.join(root, 'desktop', 'native', 'PiikAudio', 'PiikAudio.csproj');
const helperOutput = path.join(root, 'desktop', 'bin');
const helperExe = path.join(helperOutput, 'PiikAudio.exe');
const hostProject = path.join(root, 'desktop', 'PiikRTC', 'PiikRTC.csproj');
const hostExe = path.join(root, 'desktop', 'PiikRTC', 'bin', 'Release', 'net48', 'Piik.exe');
const resource = path.join(root, 'desktop', 'PiikRTC', 'Resources', 'PiikAudio.exe.gz');
const release = path.join(root, 'release');

function run(command, args) {
  const result = spawnSync(command, args, { cwd: root, stdio: 'inherit' });
  if (result.error) {
    console.error('无法运行 ' + command + '：' + result.error.message);
    process.exit(1);
  }
  if (result.status !== 0) process.exit(result.status ?? 1);
}

function option(names) {
  const args = process.argv.slice(2);
  for (let index = 0; index < args.length; index += 1) {
    const argument = args[index];
    for (const name of names) {
      if (argument === '--' + name) {
        const next = args[index + 1];
        return next && !next.startsWith('--') ? next : '';
      }
      if (argument.startsWith('--' + name + '=')) return argument.slice(name.length + 3);
    }
  }
  return '';
}

// 测试升级流程时用 --version=1.0.0 覆盖版本号，不动 package.json。
const versionOverride = option(['version']);
if (versionOverride && !/^\d+\.\d+\.\d+$/.test(versionOverride)) {
  console.error('版本号格式不正确：' + versionOverride);
  process.exit(1);
}
const packageVersion = versionOverride || JSON.parse(readFileSync(path.join(root, 'package.json'), 'utf8')).version;
// The native runtime is versioned independently; only its own changes bump it.
const componentVersionFile = path.join(root, 'desktop', 'native', 'PiikVolc', 'component-version.txt');
const componentVersion = existsSync(componentVersionFile)
  ? readFileSync(componentVersionFile, 'utf8').trim()
  : packageVersion;

function parseServer(value) {
  const text = String(value || '').trim();
  if (!text) return '';
  let url;
  try { url = new URL(text); } catch { throw new Error('服务器地址格式不正确：' + text); }
  if (url.protocol !== 'https:' && url.protocol !== 'http:') throw new Error('服务器地址必须以 https:// 或 http:// 开头。');
  if (url.protocol === 'http:' && !['localhost', '127.0.0.1', '[::1]', '::1'].includes(url.hostname)) {
    throw new Error('除 localhost / 127.0.0.1 外，请使用 HTTPS 服务器地址。');
  }
  return url.origin;
}

let embeddedServer = '';
try {
  embeddedServer = parseServer(
    option(['server', 'server-url', 's']) || process.env.PIIK_DEFAULT_SERVER_URL || ''
  );
} catch (error) {
  console.error(error.message);
  process.exit(1);
}

if (!embeddedServer && process.env.npm_lifecycle_event === 'desktop:build:embed') {
  console.error('请通过 --server=https://... 或 PIIK_DEFAULT_SERVER_URL 指定要内嵌的服务器地址。');
  process.exit(1);
}

const cachedAudio = process.env.PIIK_SKIP_AUDIO_BUILD === '1' && existsSync(helperExe) && existsSync(resource);
if (cachedAudio) {
  console.log('音频组件：使用缓存');
} else {
  rmSync(helperOutput, { recursive: true, force: true });
  mkdirSync(helperOutput, { recursive: true });
  run('dotnet', [
    'publish', helperProject,
    '-c', 'Release',
    '-r', 'win-x64',
    '--self-contained', 'true',
    '-p:PublishSingleFile=true',
    '-p:PublishTrimmed=true',
    '-p:TrimMode=partial',
    '-p:DebugType=None',
    '-p:DebugSymbols=false',
    '-o', helperOutput,
  ]);
  if (!existsSync(helperExe)) {
    console.error('音频组件没有生成：' + helperExe);
    process.exit(1);
  }

  const raw = readFileSync(helperExe);
  const compressed = gzipSync(raw, { level: 9 });
  writeFileSync(resource, compressed);
  console.log(`音频组件：${(raw.length / 1024 / 1024).toFixed(1)} MB -> 压缩 ${(compressed.length / 1024 / 1024).toFixed(1)} MB`);
}

run('dotnet', ['build', hostProject, '-c', 'Release', '-v', 'minimal',
  ...(packageVersion ? ['-p:Version=' + packageVersion] : []),
  ...(embeddedServer ? ['-p:PiikDefaultServerUrl=' + embeddedServer] : [])]);
if (!existsSync(hostExe)) {
  console.error('桌面端没有生成：' + hostExe);
  process.exit(1);
}

console.log(`桌面端版本：${packageVersion || '未知'}`);
if (embeddedServer) console.log(`内嵌服务端：${embeddedServer}`);

mkdirSync(release, { recursive: true });
const target = path.join(release, packageVersion ? `Piik-RTC-v${packageVersion}.exe` : 'Piik-RTC.exe');
const executable = readFileSync(hostExe);
writeFileSync(target, executable);
const manifest = path.join(release, 'version.json');
const writeManifest = native => writeFileSync(manifest, JSON.stringify({
  version: packageVersion,
  exe: path.basename(target),
  exeSize: executable.length,
  exeSha256: createHash('sha256').update(executable).digest('hex'),
  ...(native ? { native } : {}),
}) + '\n');
writeManifest();
console.log(`单文件桌面端：${target}（${(statSync(target).size / 1024 / 1024).toFixed(2)} MB）`);
console.log(`版本清单：${manifest}`);
if (process.argv.includes('--native-rtc')) {
  run(process.execPath, [path.join(root, 'scripts', 'build-native-rtc.mjs')]);
  const generated = path.join(release, `native-volc-v${componentVersion}.json`);
  if (!existsSync(generated)) {
    console.error('原生组件包清单没有生成：' + generated);
    process.exit(1);
  }
}
const nativeMeta = path.join(release, `native-volc-v${componentVersion}.json`);
const nativeZip = path.join(release, `native-volc-v${componentVersion}.zip`);
if (existsSync(nativeMeta) && existsSync(nativeZip)) {
  const native = JSON.parse(readFileSync(nativeMeta, 'utf8'));
  writeManifest({
    version: native.version,
    sdk: native.sdk,
    file: native.file,
    size: native.size,
    sha256: native.sha256,
    url: `https://github.com/Nth2Miss/Piik-RTC/releases/download/v${packageVersion}/${native.file}`,
  });
}
if (process.argv.includes('--native-test-bundle') && process.argv.includes('--native-rtc')) {
  const archive = path.join(release, `Piik-RTC-native-v${packageVersion}.zip`);
  run('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', windowsArchiveCommand(`Compress-Archive -LiteralPath ${quotePowerShell(target)},${quotePowerShell(path.join(release, 'native-volc'))} -DestinationPath ${quotePowerShell(archive)} -Force`)]);
  console.log(`原生测试压缩包：${archive}（${(statSync(archive).size / 1024 / 1024).toFixed(2)} MB）`);
}
