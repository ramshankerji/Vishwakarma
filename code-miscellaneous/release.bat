@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0GenerateRelease.ps1" %*
exit /b %ERRORLEVEL%
