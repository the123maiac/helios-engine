@echo off
setlocal
cd /d "%~dp0"
echo [Helios] Auto-detecting and configuring AI agents:
echo   OpenCode, Codex, Antigravity, Claude Code, Muse Code, Grok Code,
echo   Gemini CLI, Cursor, Windsurf, VS Code Copilot, Roo/Cline, Hermes
echo.
powershell -ExecutionPolicy Bypass -File "%~dp0scripts\install_agents.ps1" -Force %*
if errorlevel 1 (
    echo.
    echo [Helios] Setup encountered an error. Make sure Python 3.10+ is installed.
    pause
    exit /b 1
)
echo.
echo [Helios] Next steps:
echo   - Open this folder in ANY supported agent (project configs are auto-discovered!).
echo   - To auto-wire global configs across all detected agents, run:
echo       Setup_AI_Agents.bat -AutoWire
echo   - Verify anytime: python tools\helios_cli.py doctor --pretty
echo.
if "%~1"=="" pause
