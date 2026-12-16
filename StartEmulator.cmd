@echo off
cd /d "%~dp0"
python -B Emulator\app.py
if errorlevel 1 pause
