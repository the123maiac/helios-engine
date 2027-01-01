@echo off
setlocal
cd /d "%~dp0"
echo [Helios] Setting up AI agent configs (OpenCode, Claude Code, Antigravity, Cursor, Codex, Hermes, Muse)...
powershell -ExecutionPolicy Bypass -File "%~dp0scripts\install_agents.ps1" -Force %*
if errorlevel 1 (
    echo.
    echo [Helios] Setup encountered an error. Make sure Python 3.10+ is installed.
    pause
    exit /b 1
)
echo.
echo [Helios] Next steps:
echo   - Open this folder directly in OpenCode, Claude Code, Cursor, or Antigravity (auto-discovered).
echo   - To register globally from any folder, run: Setup_AI_Agents.bat -InstallGlobal
echo   - Verify: python tools\helios_cli.py doctor --pretty
echo.
if "%~1"=="" pause
