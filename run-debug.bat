@echo off
rem 直接调用 exe（不走 ShellExecute），可绕开"Open File - Security Warning"
cd /d "%~dp0build-ninja\Debug"
TinyEngine.exe
if errorlevel 1 pause
