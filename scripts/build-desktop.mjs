import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import path from 'node:path';
import { quotePowerShell, windowsArchiveCommand } from './windows-archive.mjs';

const root = path.resolve(import.meta.dirname, '..');
const cppSource = path.join(root, 'desktop', 'cpp');
const cppBuild = path.join(cppSource, 'build');
const builtExe = path.join(cppBuild, 'PiikNative.exe');
const release = path.join(root, 'release');
const componentVersion = '3.60.107';
const sdkVersion = '3.60.107.2100';
const sdkHeader = path.join(root, '.cache', 'volc-native', 'volc-native-sdk', `VolcEngineRTC_Windows_${sdkVersion}`, 'VolcEngineRTC', 'include', 'bytertc_engine.h');

function run(command, args, extraEnv = {}) {
  const result = spawnSync(command, args, {
    cwd: root,
    stdio: 'inherit',
    env: { ...process.env, ...extraEnv },
  });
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

if (process.platform !== 'win32') {
  console.error('C++ 原生桌面端构建需要 Windows 和 Visual Studio C++ Build Tools。');
  process.exit(1);
}

if (!existsSync(sdkHeader) || process.argv.includes('--native-rtc')) {
  run(process.execPath, [path.join(root, 'scripts', 'build-native-rtc.mjs')]);
}

const vswhere = path.join(process.env['ProgramFiles(x86)'] || 'C:\\Program Files (x86)', 'Microsoft Visual Studio', 'Installer', 'vswhere.exe');
const found = spawnSync(vswhere, ['-latest', '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-find', 'VC\\Auxiliary\\Build\\vcvars64.bat'], { encoding: 'utf8', windowsHide: true });
const vcvars = found.stdout?.trim().split(/\r?\n/)[0];
if (!vcvars || !existsSync(vcvars)) {
  console.error('未找到 Visual Studio 2022 x64 C++ 编译工具。');
  process.exit(1);
}

const vsRoot = path.resolve(path.dirname(vcvars), '..', '..', '..');
const vsCmakeDir = path.join(vsRoot, 'Common7', 'IDE', 'CommonExtensions', 'Microsoft', 'CMake');
const pyDir = path.join(process.env.LOCALAPPDATA || '', 'Programs', 'Python');
const extraBins = [
  path.join(vsCmakeDir, 'CMake', 'bin'),
  path.join(vsCmakeDir, 'Ninja'),
  path.join(process.env['ProgramFiles'] || 'C:\\Program Files', 'CMake', 'bin'),
  path.join(pyDir, 'Python312', 'Scripts'),
  path.join(pyDir, 'Python311', 'Scripts'),
].filter(p => p && existsSync(p));
const buildEnv = extraBins.length ? { PATH: `${extraBins.join(';')};${process.env.PATH || ''}` } : {};

const cmakeArgs = [
  `-S "${cppSource}"`,
  `-B "${cppBuild}"`,
  '-G Ninja',
  '-DCMAKE_BUILD_TYPE=Release',
  `-DPIIK_DEFAULT_SERVER_URL="${embeddedServer}"`,
  `-DPIIK_APP_VERSION_OVERRIDE="${versionOverride}"`,
].join(' ');

mkdirSync(cppBuild, { recursive: true });
const batchPath = path.join(cppBuild, 'run-build.cmd');
writeFileSync(batchPath, [
  '@echo off',
  `call "${vcvars}" >nul`,
  'if errorlevel 1 exit /b %errorlevel%',
  `cmake ${cmakeArgs}`,
  'if errorlevel 1 exit /b %errorlevel%',
  `cmake --build "${cppBuild}" --parallel`,
  'exit /b %errorlevel%',
].join('\r\n') + '\r\n');

run('cmd.exe', ['/d', '/c', batchPath], buildEnv);

if (!existsSync(builtExe)) {
  console.error('桌面端没有生成：' + builtExe);
  process.exit(1);
}

console.log(`桌面端版本：${packageVersion || '未知'}`);
if (embeddedServer) console.log(`内嵌服务端：${embeddedServer}`);

mkdirSync(release, { recursive: true });
const target = path.join(release, packageVersion ? `Piik-RTC-v${packageVersion}.exe` : 'Piik-RTC.exe');
const executable = readFileSync(builtExe);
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
console.log(`原生桌面端：${target}（${(statSync(target).size / 1024 / 1024).toFixed(2)} MB）`);
console.log(`版本清单：${manifest}`);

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
if (process.argv.includes('--native-test-bundle') && existsSync(path.join(release, 'native-volc'))) {
  const archive = path.join(release, `Piik-RTC-native-v${packageVersion}.zip`);
  run('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', windowsArchiveCommand(`Compress-Archive -LiteralPath ${quotePowerShell(target)},${quotePowerShell(path.join(release, 'native-volc'))} -DestinationPath ${quotePowerShell(archive)} -Force`)]);
  console.log(`原生测试压缩包：${archive}（${(statSync(archive).size / 1024 / 1024).toFixed(2)} MB）`);
}
