#!/usr/bin/env node
'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

const REPO = 'the123maiac/helios-engine';

function findPython() {
  for (const cmd of ['python3', 'python']) {
    const res = spawnSync(cmd, ['--version'], { stdio: 'ignore' });
    if (!res.error && res.status === 0) return cmd;
  }
  return null;
}

function resolveCliPath() {
  const candidates = [
    path.join(__dirname, '..', 'vendor', 'tools', 'helios_cli.py'),
    path.join(__dirname, '..', '..', '..', 'tools', 'helios_cli.py')
  ];
  for (const p of candidates) {
    if (fs.existsSync(p)) return p;
  }
  return null;
}

async function downloadLatestRelease(outDirArg) {
  const outDir = path.resolve(outDirArg || process.cwd());
  fs.mkdirSync(outDir, { recursive: true });

  const headers = { 'User-Agent': 'helios-engine-npm/3.3.0', Accept: 'application/vnd.github+json' };
  const token = process.env.GH_TOKEN || process.env.GITHUB_TOKEN;
  if (token) headers.Authorization = `Bearer ${token}`;

  const apiUrl = `https://api.github.com/repos/${REPO}/releases/latest`;
  const metaRes = await fetch(apiUrl, { headers });
  if (!metaRes.ok) {
    throw new Error(`Failed to fetch latest release metadata (${metaRes.status} ${metaRes.statusText})`);
  }
  const release = await metaRes.json();
  const assets = Array.isArray(release.assets) ? release.assets : [];
  const winZip = assets.find((a) => /^HeliosEngine-.*-win64\.zip$/i.test(a.name || ''));
  if (!winZip) {
    throw new Error(`No HeliosEngine-*-win64.zip asset found in release ${release.tag_name || 'latest'}`);
  }

  console.log(`Downloading ${winZip.name} (${release.tag_name})...`);
  const dlRes = await fetch(winZip.browser_download_url, { headers: { 'User-Agent': 'helios-engine-npm/3.3.0' } });
  if (!dlRes.ok) {
    throw new Error(`Download failed (${dlRes.status} ${dlRes.statusText})`);
  }
  const buf = Buffer.from(await dlRes.arrayBuffer());
  const outPath = path.join(outDir, winZip.name);
  fs.writeFileSync(outPath, buf);
  console.log(`Saved ${outPath} (${(buf.length / (1024 * 1024)).toFixed(2)} MB)`);
}

async function main() {
  const args = process.argv.slice(2);
  if (args[0] === 'download') {
    await downloadLatestRelease(args[1]);
    return;
  }

  const cliPath = resolveCliPath();
  if (!cliPath) {
    console.error('Could not locate helios_cli.py.');
    process.exit(1);
  }
  const python = findPython();
  if (!python) {
    console.error('Python 3.10+ is required to run Helios CLI.');
    process.exit(1);
  }
  const result = spawnSync(python, [cliPath, ...args], { stdio: 'inherit' });
  if (result.error) {
    console.error(result.error.message);
    process.exit(1);
  }
  process.exit(result.status ?? 1);
}

main().catch((err) => {
  console.error(err.message || err);
  process.exit(1);
});
