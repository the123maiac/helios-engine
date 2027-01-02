#!/usr/bin/env node
'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

function findPython() {
  for (const cmd of ['python3', 'python']) {
    const res = spawnSync(cmd, ['--version'], { stdio: 'ignore' });
    if (!res.error && res.status === 0) return cmd;
  }
  return null;
}

function resolveMcpPath() {
  const candidates = [
    path.join(__dirname, '..', 'vendor', 'tools', 'helios_mcp.py'),
    path.join(__dirname, '..', '..', '..', 'tools', 'helios_mcp.py')
  ];
  for (const p of candidates) {
    if (fs.existsSync(p)) return p;
  }
  return null;
}

const mcpPath = resolveMcpPath();
if (!mcpPath) {
  console.error('Could not locate helios_mcp.py.');
  process.exit(1);
}
const python = findPython();
if (!python) {
  console.error('Python 3.10+ is required to run Helios MCP server.');
  process.exit(1);
}

const result = spawnSync(python, [mcpPath, ...process.argv.slice(2)], { stdio: 'inherit' });
if (result.error) {
  console.error(result.error.message);
  process.exit(1);
}
process.exit(result.status ?? 1);
