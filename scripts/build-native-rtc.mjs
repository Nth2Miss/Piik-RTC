import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { copyFileSync, existsSync, mkdirSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from 'node:fs';
import path from 'node:path';
import { quotePowerShell, windowsArchiveCommand } from './windows-archive.mjs';

const root = path.resolve(import.meta.dirname, '..');
const componentVersion = '3.60.107';
const version = '3.60.107.2100';
const download = 'https://portal.volccdn.com/obj/volcfe/cloud-universal-doc/upload_ea0375d4e0a1dba99e6c4adc082da1b3.zip';
const sha256 = '3c90a7cb0e57a4e6b1f5eda3fa8dbfdb190635360a149cb739098713623463d7';
const cache = path.join(root, '.cache', 'volc-native');
const archive = path.join(cache, 'volc-native-sdk.zip');
const extracted = path.join(cache, 'volc-native-sdk');
const sdk = path.join(extracted, `VolcEngineRTC_Windows_${version}`, 'VolcEngineRTC');

function run(command, args) {
  const result = spawnSync(command, args, { cwd: root, stdio: 'inherit', windowsHide: true });
  if (result.error) throw result.error;
  if (result.status !== 0) throw new Error(`${command} 执行失败（${result.status}）。`);
}

if (process.platform !== 'win32') throw new Error('火山原生 SDK 需要 Windows 环境。');
const archiveSha = () => createHash('sha256').update(readFileSync(archive)).digest('hex');
mkdirSync(cache, { recursive: true });
if (existsSync(archive) && archiveSha() !== sha256) rmSync(archive, { force: true });
if (!existsSync(archive)) run('curl.exe', ['--fail', '--location', '--max-time', '180', download, '--output', archive]);
if (archiveSha() !== sha256) throw new Error('火山 SDK 压缩包摘要不匹配，请删除缓存包后重新下载。');

const sdkHeader = path.join(sdk, 'include', 'bytertc_engine.h');
if (!existsSync(sdkHeader)) {
  run('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', windowsArchiveCommand(`Expand-Archive -LiteralPath ${quotePowerShell(archive)} -DestinationPath ${quotePowerShell(extracted)} -Force`)]);
}
if (!existsSync(sdkHeader)) throw new Error('火山 SDK 解压后缺少头文件：' + sdkHeader);

// Official modular package: only the Windows libraries required for screen
// sharing, audio and H.264 are shipped beside PiikNative.exe / release/.
const destinations = [path.join(root, 'desktop', 'cpp', 'build', 'native-volc'), path.join(root, 'release', 'native-volc')];
const runtime = path.join(sdk, 'bin', 'x64');
const required = new Set(['VolcEngineRTC.dll', 'libEGL.dll', 'libGLESv2.dll', 'openh264-4.dll', 'pthreadVC2.dll', 'RTCFFmpeg.dll']);
const dlls = readdirSync(runtime).filter(name => name.endsWith('.dll') && required.has(name));

for (const destination of destinations) {
  rmSync(destination, { recursive: true, force: true });
  mkdirSync(destination, { recursive: true });
  for (const name of dlls) copyFileSync(path.join(runtime, name), path.join(destination, name));
  writeFileSync(path.join(destination, 'version.json'), JSON.stringify({ provider: 'volc', version: componentVersion, sdk: version, archiveSha256: sha256 }) + '\n');
}

const bytes = dlls.reduce((sum, name) => sum + statSync(path.join(runtime, name)).size, 0);
const componentZip = path.join(root, 'release', `native-volc-v${componentVersion}.zip`);
const componentMeta = path.join(root, 'release', `native-volc-v${componentVersion}.json`);
rmSync(componentZip, { force: true });
run('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', windowsArchiveCommand(`Compress-Archive -Path ${quotePowerShell(path.join(root, 'release', 'native-volc', '*'))} -DestinationPath ${quotePowerShell(componentZip)} -Force`)]);
const componentSha = createHash('sha256').update(readFileSync(componentZip)).digest('hex');
const metadata = { version: componentVersion, sdk: version, file: path.basename(componentZip), size: statSync(componentZip).size, sha256: componentSha };
writeFileSync(componentMeta, JSON.stringify(metadata) + '\n');
console.log(`火山原生运行库 ${version}：${(bytes / 1024 / 1024).toFixed(1)} MiB。`);
console.log(`火山原生组件包：${componentZip}（${(metadata.size / 1024 / 1024).toFixed(1)} MiB）`);
