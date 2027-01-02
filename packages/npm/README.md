# @the123maiac/helios-engine

Zero-dependency CLI, MCP server launcher, and Windows release downloader for **Helios Engine**.

## Install from GitHub Packages

Configure npm for `@the123maiac`:

```bash
npm config set @the123maiac:registry https://npm.pkg.github.com
```

Authenticate with a GitHub token that has `read:packages` scope (in `~/.npmrc`), then install:

```bash
npm install -g @the123maiac/helios-engine
```

## Usage

```bash
# Run Helios CLI (forwards to helios_cli.py)
helios-engine doctor --pretty
helios-engine scene lint path/to/scene.json

# Download the latest prebuilt Windows x64 editor + runtime archive
helios-engine download ./helios-win64

# Start the stdio MCP server for AI coding agents
helios-mcp
```

## Requirements

- **Node.js 18+**
- **Python 3.10+** (stdlib only; needed for `helios-engine` CLI commands and `helios-mcp`)
