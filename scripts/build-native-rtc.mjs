import { createHash } from 'node:crypto';
import { spawnSync } from 'node:child_process';
import { copyFileSync, createWriteStream, existsSync, mkdirSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import path from 'node:path';
import { Readable } from 'node:stream';
import { pipeline } from 'node:stream/promises';

const root = path.resolve(import.meta.dirname, '..');
const cacheRoot = path.join(root, '.cache');
const releaseDir = path.join(root, 'release');
const buildDir = path.join(root, 'desktop', 'cpp', 'build');

const headersOnly = process.argv.includes('--headers-only');
const copyDlls = process.argv.includes('--copy');
const forceDownload = process.argv.includes('--force');
const providerArg = process.argv.find(a => a.startsWith('--provider='))?.slice('--provider='.length) || '';

export const SDK_SPECS = {
  volc: {
    key: 'volc',
    folder: 'volc-native',
    extractSubdir: 'volc-native-sdk',
    archiveName: 'volc-native-sdk.zip',
    version: '3.60.107',
    sdkVersion: '3.60.107.2100',
    url: 'https://portal.volccdn.com/obj/volcfe/cloud-universal-doc/upload_ea0375d4e0a1dba99e6c4adc082da1b3.zip',
    sha256: '3c90a7cb0e57a4e6b1f5eda3fa8dbfdb190635360a149cb739098713623463d7',
    sentinels: [
      'VolcEngineRTC_Windows_3.60.107.2100/VolcEngineRTC/include/bytertc_engine.h',
      'VolcEngineRTC_Windows_3.60.107.2100/VolcEngineRTC/lib/x64/VolcEngineRTC.lib',
    ],
    headerPatterns: [
      'VolcEngineRTC_Windows_3.60.107.2100/VolcEngineRTC/include/*',
      'VolcEngineRTC_Windows_3.60.107.2100/VolcEngineRTC/lib/x64/VolcEngineRTC.lib',
    ],
    dllDir: 'VolcEngineRTC_Windows_3.60.107.2100/VolcEngineRTC/bin/x64',
    dlls: ['VolcEngineRTC.dll', 'RTCFFmpeg.dll', 'openh264-4.dll', 'libEGL.dll', 'libGLESv2.dll', 'pthreadVC2.dll'],
  },
  agora: {
    key: 'agora',
    folder: 'agora-native',
    extractSubdir: 'agora-native-sdk',
    archiveName: 'agora-native-sdk.zip',
    version: '4.6.2.70',
    sdkVersion: '4.6.2.70',
    url: 'https://download.agora.io/sdk/release/Agora_Native_SDK_for_Windows_rel.v4.6.2.70_31618_FULL_20260211_1724_1009714.zip',
    sha256: '1fea98acb1172a04ac6f75abba27453d1fb24b84143fda6b05701252d9c9678f',
    sentinels: [
      'Agora_Native_SDK_for_Windows_FULL/sdk/high_level_api/include/IAgoraRtcEngine.h',
      'Agora_Native_SDK_for_Windows_FULL/sdk/x86_64/agora_rtc_sdk.dll.lib',
    ],
    headerPatterns: [
      'Agora_Native_SDK_for_Windows_FULL/sdk/high_level_api/include/*',
      'Agora_Native_SDK_for_Windows_FULL/sdk/x86_64/agora_rtc_sdk.dll.lib',
    ],
    dllDir: 'Agora_Native_SDK_for_Windows_FULL/sdk/x86_64',
    dlls: [
      'agora_rtc_sdk.dll',
      'libaosl.dll',
      'libagora-ffmpeg.dll',
      'libagora-soundtouch.dll',
      'libagora-fdkaac.dll',
      'video_dec.dll',
      'video_enc.dll',
      'libagora_video_encoder_extension.dll',
      'libagora-wgc.dll',
      'libagora_screen_capture_extension.dll',
    ],
  },
  zego: {
    key: 'zego',
    folder: 'zego-native',
    extractSubdir: 'zego-native-sdk',
    archiveName: 'zego-native-sdk.zip',
    version: '3.25.0.50976',
    sdkVersion: '3.25.0.50976',
    url: 'https://artifact-node.zego.cloud/generic/rtc/public/native/ZegoExpressVideo/win/ZegoExpressVideo-win-shared-cpp.zip?version=3.25.0.50976',
    sha256: '36f6e28383ff5bba5df54dae7deee90194eeed4e7cdcdbdadcf629f209a7cd04',
    sentinels: [
      'release/Library/x64/include/ZegoExpressSDK.h',
      'release/Library/x64/ZegoExpressEngine.lib',
    ],
    headerPatterns: [
      'release/Library/x64/include/*',
      'release/Library/x64/ZegoExpressEngine.lib',
    ],
    dllDir: 'release/Library/x64',
    dlls: ['ZegoExpressEngine.dll'],
  },
};

function run(command, args) {
  const result = spawnSync(command, args, { cwd: root, stdio: 'inherit', shell: false });
  if (result.error) throw result.error;
  if (result.status !== 0) throw new Error(`${command} exited with status ${result.status}`);
}

async function sha256File(filePath) {
  const hash = createHash('sha256');
  const { createReadStream } = await import('node:fs');
  for await (const chunk of createReadStream(filePath)) hash.update(chunk);
  return hash.digest('hex').toLowerCase();
}

async function downloadWithVerify(url, destPath, expectedSha256) {
  if (existsSync(destPath)) {
    const actual = await sha256File(destPath);
    if (actual === expectedSha256) return;
    console.log(`校验不匹配，重新下载：${path.basename(destPath)}`);
    rmSync(destPath, { force: true });
  }
  mkdirSync(path.dirname(destPath), { recursive: true });
  const tmpPath = `${destPath}.tmp`;
  rmSync(tmpPath, { force: true });
  console.log(`正在下载官方 SDK：${url}`);
  const response = await fetch(url, { redirect: 'follow' });
  if (!response.ok || !response.body) {
    throw new Error(`下载失败 HTTP ${response.status}: ${url}`);
  }
  await pipeline(Readable.fromWeb(response.body), createWriteStream(tmpPath));
  const actual = await sha256File(tmpPath);
  if (actual !== expectedSha256) {
    rmSync(tmpPath, { force: true });
    throw new Error(`SHA-256 校验失败：期望 ${expectedSha256}，实际 ${actual}`);
  }
  renameSync(tmpPath, destPath);
}

function extractArchive(archivePath, extractDir, patterns) {
  mkdirSync(extractDir, { recursive: true });
  const tarArgs = ['-xf', archivePath, '-C', extractDir, ...patterns];
  const res = spawnSync('tar.exe', tarArgs, { cwd: root, stdio: 'inherit', shell: false });
  if (res.status === 0) return;
  if (patterns.length === 0) {
    run('powershell.exe', [
      '-NoProfile',
      '-NonInteractive',
      '-Command',
      `Expand-Archive -LiteralPath '${archivePath.replaceAll("'", "''")}' -DestinationPath '${extractDir.replaceAll("'", "''")}' -Force`,
    ]);
    return;
  }
  throw new Error(`tar.exe 解压失败（exit ${res.status ?? 'unknown'}）: ${archivePath}`);
}

async function prepareSdk(spec) {
  const sdkCacheDir = path.join(cacheRoot, spec.folder);
  const extractDir = path.join(sdkCacheDir, spec.extractSubdir);
  const archivePath = path.join(sdkCacheDir, spec.archiveName);

  const readyHeaders = spec.sentinels.every(rel => existsSync(path.join(extractDir, rel)));
  const readyDlls = !copyDlls || spec.dlls.every(name => existsSync(path.join(extractDir, spec.dllDir, name)));

  if (!readyHeaders || !readyDlls || forceDownload) {
    await downloadWithVerify(spec.url, archivePath, spec.sha256);
    const patterns = headersOnly && !copyDlls ? spec.headerPatterns : [];
    console.log(`正在解压 ${spec.key} SDK (${headersOnly && !copyDlls ? 'headers-only' : 'full'})…`);
    extractArchive(archivePath, extractDir, patterns);
  }

  for (const rel of spec.sentinels) {
    const full = path.join(extractDir, rel);
    if (!existsSync(full)) throw new Error(`缺少 SDK 构建文件：${full}`);
  }

  if (copyDlls) {
    const outDirs = [path.join(buildDir, `native-${spec.key}`), path.join(releaseDir, `native-${spec.key}`)];
    for (const dir of outDirs) {
      mkdirSync(dir, { recursive: true });
      for (const name of spec.dlls) {
        const src = path.join(extractDir, spec.dllDir, name);
        if (!existsSync(src)) throw new Error(`缺少原生 DLL：${src}`);
        copyFileSync(src, path.join(dir, name));
      }
      writeFileSync(path.join(dir, 'version.json'), JSON.stringify({
        provider: spec.key,
        version: spec.version,
        sdk: spec.sdkVersion,
      }, null, 2) + '\n');
    }
    console.log(`已复制 ${spec.key} 运行时 (${spec.dlls.length} DLLs) -> release/native-${spec.key}`);
  }
}

async function main() {
  const keys = providerArg
    ? providerArg.split(',').map(s => s.trim()).filter(Boolean)
    : Object.keys(SDK_SPECS);
  for (const key of keys) {
    const spec = SDK_SPECS[key];
    if (!spec) throw new Error(`未知 SDK provider: ${key}`);
    await prepareSdk(spec);
  }
  console.log('原生 SDK 准备完成。');
}

const isEntry = import.meta.url === `file:///${path.resolve(process.argv[1] || '').replaceAll('\\', '/')}`;
if (isEntry) {
  await main();
}
