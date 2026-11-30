import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { quotePowerShell, windowsArchiveCommand } from '../../scripts/windows-archive.mjs';

test('PowerShell 路径中单引号会转义', () => {
  assert.equal(quotePowerShell("C:\\test's folder\\sdk.zip"), "'C:\\test''s folder\\sdk.zip'");
});

test('Windows 压缩与解压忽略不兼容的模块路径，失败时返回非零状态', { skip: process.platform !== 'win32' }, () => {
  const tempRoot = path.resolve(os.tmpdir());
  const dir = mkdtempSync(path.join(tempRoot, "piik archive's "));
  assert.equal(path.dirname(path.resolve(dir)), tempRoot);
  try {
    const moduleRoot = path.join(dir, 'modules');
    const moduleDir = path.join(moduleRoot, 'Microsoft.PowerShell.Archive');
    mkdirSync(moduleDir, { recursive: true });
    writeFileSync(path.join(moduleDir, 'Microsoft.PowerShell.Archive.psm1'), [
      "function Compress-Archive { throw 'poisoned archive module' }",
      "function Expand-Archive { throw 'poisoned archive module' }",
      'Export-ModuleMember -Function Compress-Archive, Expand-Archive',
    ].join('\n'));

    const env = { ...process.env, PSModulePath: moduleRoot + path.delimiter + (process.env.PSModulePath || '') };
    const run = command => spawnSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', command], {
      cwd: dir, env, encoding: 'utf8', windowsHide: true,
    });
    const source = path.join(dir, 'source');
    const archive = path.join(dir, "component's package.zip");
    const extracted = path.join(dir, 'extracted');
    mkdirSync(source);
    writeFileSync(path.join(source, 'sample.txt'), 'archive test');
    const compress = `Compress-Archive -Path ${quotePowerShell(path.join(source, '*'))} -DestinationPath ${quotePowerShell(archive)} -Force`;

    const poisoned = run("$ErrorActionPreference = 'Stop'; " + compress);
    assert.notEqual(poisoned.status, 0, '测试环境没有加载伪造的压缩模块');

    const packed = run(windowsArchiveCommand(compress));
    assert.equal(packed.status, 0, packed.stderr);
    assert.ok(existsSync(archive));
    const expand = `Expand-Archive -LiteralPath ${quotePowerShell(archive)} -DestinationPath ${quotePowerShell(extracted)} -Force`;
    const unpacked = run(windowsArchiveCommand(expand));
    assert.equal(unpacked.status, 0, unpacked.stderr);
    assert.equal(readFileSync(path.join(extracted, 'sample.txt'), 'utf8'), 'archive test');
    writeFileSync(path.join(extracted, 'sample.txt'), 'old data');
    assert.equal(run(windowsArchiveCommand(expand)).status, 0);
    assert.equal(readFileSync(path.join(extracted, 'sample.txt'), 'utf8'), 'archive test');

    const executable = path.join(dir, 'Piik.exe');
    const bundle = path.join(dir, 'offline.zip');
    const bundleDir = path.join(dir, 'offline');
    writeFileSync(executable, 'test executable');
    const bundleCommand = `Compress-Archive -LiteralPath ${quotePowerShell(executable)},${quotePowerShell(source)} -DestinationPath ${quotePowerShell(bundle)} -Force`;
    const bundled = run(windowsArchiveCommand(bundleCommand));
    assert.equal(bundled.status, 0, bundled.stderr);
    const unpackedBundle = run(windowsArchiveCommand(`Expand-Archive -LiteralPath ${quotePowerShell(bundle)} -DestinationPath ${quotePowerShell(bundleDir)} -Force`));
    assert.equal(unpackedBundle.status, 0, unpackedBundle.stderr);
    assert.equal(readFileSync(path.join(bundleDir, 'Piik.exe'), 'utf8'), 'test executable');
    assert.equal(readFileSync(path.join(bundleDir, 'source', 'sample.txt'), 'utf8'), 'archive test');

    const invalid = path.join(dir, 'invalid.zip');
    writeFileSync(invalid, 'not a zip');
    const failed = run(windowsArchiveCommand(`Expand-Archive -LiteralPath ${quotePowerShell(invalid)} -DestinationPath ${quotePowerShell(path.join(dir, 'invalid'))} -Force`));
    assert.notEqual(failed.status, 0, '解压错误必须使构建失败');
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});
