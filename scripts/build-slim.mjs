import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const args = process.argv.slice(2);
const skipBuild = args.includes('--skip-build');
const outArg = args.find(arg => arg.startsWith('--out='));
const output = path.resolve(root, outArg ? outArg.slice(6) : path.join('release', 'piik-slim.tar.gz'));

const isServerTest = file => {
  const rel = path.relative(path.join(root, 'server'), file);
  const first = rel.split(path.sep)[0];
  return first === 'tests' || /\.test\.js$/i.test(file);
};

function run(cmd, cmdArgs, options = {}) {
  const result = spawnSync(cmd, cmdArgs, { cwd: root, stdio: 'inherit', ...options });
  if (result.error) throw result.error;
  if (result.status !== 0) process.exit(result.status ?? 1);
}

function listJsFiles(dir) {
  const files = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (isServerTest(full)) continue;
    if (entry.isDirectory()) files.push(...listJsFiles(full));
    else if (entry.name.endsWith('.js') || entry.name.endsWith('.mjs')) files.push(full);
  }
  return files;
}

function packageName(specifier) {
  if (!specifier || specifier.startsWith('.') || specifier.startsWith('node:') || specifier.startsWith('/')) return '';
  if (specifier.startsWith('@')) return specifier.split('/').slice(0, 2).join('/');
  return specifier.split('/')[0];
}

// 从服务端源码自动识别运行时外部依赖，避免漏打包或混入前端 SDK / 开发依赖
function detectServerDeps(serverDir, devDeps) {
  const deps = new Set();
  const patterns = [
    /\bfrom\s+['"]([^'"]+)['"]/g,
    /\bimport\s+['"]([^'"]+)['"]/g,
    /\bimport\s*\(\s*['"]([^'"]+)['"]\s*\)/g,
  ];
  for (const file of listJsFiles(serverDir)) {
    const source = fs.readFileSync(file, 'utf8');
    for (const pattern of patterns) {
      for (const match of source.matchAll(pattern)) {
        const pkg = packageName(match[1]);
        if (pkg && !devDeps.has(pkg)) deps.add(pkg);
      }
    }
  }
  return [...deps].sort();
}

function resolvePackageDir(pkg, fromDir) {
  let current = fromDir;
  while (true) {
    const candidate = path.join(current, 'node_modules', pkg);
    if (fs.existsSync(path.join(candidate, 'package.json'))) return candidate;
    if (current === root) return '';
    const parent = path.dirname(current);
    if (parent === current) return '';
    current = parent;
  }
}

function collectDeps(roots) {
  const topLevel = new Map();
  const visited = new Set();
  const visit = (pkg, fromDir) => {
    const dir = resolvePackageDir(pkg, fromDir);
    if (!dir) {
      console.warn(`警告：未找到依赖包 ${pkg}`);
      return;
    }
    const real = path.resolve(dir);
    if (visited.has(real)) return;
    visited.add(real);
    // 只有顶层 node_modules/<pkg> 需要单独复制；嵌套目录会随父包一起复制
    if (real === path.join(root, 'node_modules', pkg)) topLevel.set(pkg, real);
    const meta = JSON.parse(fs.readFileSync(path.join(real, 'package.json'), 'utf8'));
    for (const dep of Object.keys(meta.dependencies || {})) visit(dep, real);
  };
  for (const pkg of roots) visit(pkg, root);
  return topLevel;
}

function dirStats(dir) {
  let bytes = 0;
  const nativeFiles = [];
  const walk = current => {
    for (const entry of fs.readdirSync(current, { withFileTypes: true })) {
      const full = path.join(current, entry.name);
      if (entry.isDirectory()) walk(full);
      else {
        bytes += fs.statSync(full).size;
        if (/\.(node|dll|so|exe|dylib)$/i.test(entry.name)) nativeFiles.push(path.relative(dir, full));
      }
    }
  };
  walk(dir);
  return { bytes, nativeFiles };
}

function deployGuide({ version, rootDeps }) {
  return `# Piik-RTC 精简包部署说明（v${version}）

本包已包含运行所需的全部文件，**无需运行 \`npm install\`**：

- \`dist/\`：已构建的前端静态文件
- \`server/\`：Node.js 服务端源码（不含测试）
- \`node_modules/\`：仅含服务端运行时依赖（${rootDeps.join(', ')}）
- \`package.json\`：最小元信息

> 本包**不包含** \`.env\` 和 \`data/\`，后续更新时直接覆盖解压不会丢失配置和数据库。
> 屏幕共享功能要求 \`localhost\` 或 **HTTPS**，公网使用请务必配合反向代理。

---

## 一、通用步骤（解压与配置）

\`\`\`sh
# 1. 创建目录并解压（假设包已上传到 /tmp/piik-slim.tar.gz）
mkdir -p /opt/piik/data
tar -xzf /tmp/piik-slim.tar.gz -C /opt/piik
rm -f /tmp/piik-slim.tar.gz

# 2. 首次部署时创建 .env（至少填一家服务商凭据）
cat <<'EOF' > /opt/piik/.env
PORT=3000
PUBLIC_ORIGIN=https://你的域名
# VOLC_RTC_APP_ID=你的AppID
# VOLC_RTC_APP_KEY=你的AppKey
# AGORA_APP_ID=
# AGORA_APP_CERTIFICATE=
# ZEGO_APP_ID=
# ZEGO_SERVER_SECRET=
EOF
chmod 600 /opt/piik/.env

# 3. 前台试跑验证（看到启动日志后 Ctrl+C 结束）
cd /opt/piik
NODE_OPTIONS=--max-old-space-size=192 node server/index.js --production
\`\`\`

---

## 二、Alpine Linux（OpenRC）

### 1. 安装 Node.js 24（如未安装）

\`\`\`sh
apk add --no-cache nodejs
node -v
node -e "import('node:sqlite').then(() => console.log('sqlite ok'))"
\`\`\`

> 若默认源不是 Node 24（如旧版 Alpine），可尝试 \`apk add --no-cache nodejs-current\`。

### 2. 配置 OpenRC 开机自启

\`\`\`sh
cat <<'EOF' > /etc/init.d/piik-rtc
#!/sbin/openrc-run

name="piik-rtc"
description="Piik-RTC Server"
directory="/opt/piik"
command="/usr/bin/node"
command_args="server/index.js --production"
command_background="yes"
pidfile="/run/piik-rtc.pid"
output_log="/dev/null"
error_log="/tmp/piik-rtc-err.log"

depend() {
    need net
}

start_pre() {
    export NODE_ENV=production
    export NODE_OPTIONS="--max-old-space-size=192"
}
EOF

chmod +x /etc/init.d/piik-rtc
rc-update add piik-rtc default
rc-service piik-rtc start
rc-service piik-rtc status
\`\`\`

- 小磁盘机器默认将普通日志丢弃到 \`/dev/null\`、错误日志放到 \`/tmp/\`；排查问题时可临时改回文件路径。
- 常用命令：\`rc-service piik-rtc restart\` / \`stop\` / \`status\`，查看错误日志：\`cat /tmp/piik-rtc-err.log\`。

---

## 三、常规 Linux（Ubuntu / Debian / CentOS 等，systemd）

### 1. 确认 Node.js 24+

\`\`\`sh
which node && node -v
node -e "import('node:sqlite').then(() => console.log('sqlite ok'))"
\`\`\`

若版本低于 24，请先通过 NodeSource 或官方预编译包安装 Node.js 24+。

### 2. 创建运行用户（可选，推荐）

\`\`\`sh
useradd -r -s /sbin/nologin piik-rtc || true
chown -R piik-rtc:piik-rtc /opt/piik/data
chown root:piik-rtc /opt/piik/.env && chmod 640 /opt/piik/.env
\`\`\`

### 3. 配置 systemd 开机自启

\`\`\`sh
NODE_BIN=$(which node)
cat <<EOF > /etc/systemd/system/piik-rtc.service
[Unit]
Description=Piik-RTC Server
After=network.target

[Service]
Type=simple
WorkingDirectory=/opt/piik
Environment=NODE_ENV=production
Environment=NODE_OPTIONS=--max-old-space-size=192
ExecStart=\${NODE_BIN} server/index.js --production
Restart=on-failure
User=piik-rtc
Group=piik-rtc
NoNewPrivileges=true
PrivateTmp=true

[Install]
WantedBy=multi-user.target
EOF

systemctl daemon-reload
systemctl enable --now piik-rtc
systemctl status piik-rtc
\`\`\`

- 不想创建独立用户时，删掉 \`User=\` 和 \`Group=\` 两行即可。
- 常用命令：\`systemctl restart piik-rtc\` / \`stop piik-rtc\`，查看日志：\`journalctl -u piik-rtc -f\`。

---

## 四、反向代理（HTTPS + WebSocket）

### Caddy（推荐，原生支持 WebSocket）

\`\`\`caddyfile
screen.example.com {
    reverse_proxy 127.0.0.1:3000
}
\`\`\`

### Nginx

反向代理到 \`http://127.0.0.1:3000\`，并确保 \`/ws\` 转发 \`Upgrade\` 与 \`Connection "upgrade"\` 请求头（\`proxy_read_timeout 3600s;\`）。

---

## 五、后续更新与验证

\`\`\`sh
# 解压覆盖（不会影响 .env 和 data/）
tar -xzf /tmp/piik-slim.tar.gz -C /opt/piik && rm -f /tmp/piik-slim.tar.gz

# Alpine 重启
rc-service piik-rtc restart

# 常规 Linux 重启
systemctl restart piik-rtc

# 健康检查
wget -qO- http://127.0.0.1:3000/api/config && echo
\`\`\`
`;
}

function formatMB(bytes) {
  return `${(bytes / 1024 / 1024).toFixed(2)} MB`;
}

if (!skipBuild) {
  console.log('正在构建前端 dist/ ...');
  run(process.platform === 'win32' ? 'npm.cmd' : 'npm', ['run', 'build'], {
    shell: process.platform === 'win32',
  });
}

const distDir = path.join(root, 'dist');
if (!fs.existsSync(path.join(distDir, 'index.html'))) {
  throw new Error('缺少 dist/index.html，请先运行 npm run build 或去掉 --skip-build。');
}

const serverDir = path.join(root, 'server');
const pkg = JSON.parse(fs.readFileSync(path.join(root, 'package.json'), 'utf8'));
const rootDeps = detectServerDeps(serverDir, new Set(Object.keys(pkg.devDependencies || {})));
const depDirs = collectDeps(rootDeps);

const stage = fs.mkdtempSync(path.join(os.tmpdir(), 'piik-slim-'));
try {
  fs.mkdirSync(path.join(stage, 'node_modules'), { recursive: true });
  fs.cpSync(distDir, path.join(stage, 'dist'), { recursive: true });
  fs.cpSync(serverDir, path.join(stage, 'server'), {
    recursive: true,
    filter: src => !isServerTest(src),
  });
  fs.writeFileSync(
    path.join(stage, 'package.json'),
    JSON.stringify({ name: pkg.name, version: pkg.version, type: pkg.type, private: true }, null, 2) + '\n'
  );
  fs.writeFileSync(path.join(stage, 'DEPLOY.md'), deployGuide({ version: pkg.version, rootDeps }));
  for (const [name, src] of depDirs) {
    fs.cpSync(src, path.join(stage, 'node_modules', name), { recursive: true });
  }

  const { bytes: stageBytes, nativeFiles } = dirStats(stage);
  if (nativeFiles.length) {
    console.warn('警告：检测到原生二进制文件，跨平台部署（如 Windows -> Alpine）可能不兼容：');
    for (const file of nativeFiles) console.warn(`  - ${file}`);
  }

  fs.mkdirSync(path.dirname(output), { recursive: true });
  if (fs.existsSync(output)) fs.rmSync(output, { force: true });
  run('tar', ['-czf', output, '-C', stage, '.']);

  const archiveBytes = fs.statSync(output).size;
  console.log(`\n打包完成：${path.relative(root, output)}`);
  console.log(`- 版本：${pkg.version}`);
  console.log(`- 服务端直连依赖：${rootDeps.join(', ')}`);
  console.log(`- 精简依赖包总数：${depDirs.size}`);
  console.log(`- 解压后体积：${formatMB(stageBytes)}`);
  console.log(`- 压缩包体积：${formatMB(archiveBytes)}`);
  console.log('\n上传与更新（Alpine /opt/piik）：');
  console.log(`  scp ${path.relative(root, output)} root@服务器IP:/tmp/piik-slim.tar.gz`);
  console.log('  tar -xzf /tmp/piik-slim.tar.gz -C /opt/piik && rm -f /tmp/piik-slim.tar.gz && rc-service piik-rtc restart');
} finally {
  fs.rmSync(stage, { recursive: true, force: true });
}
