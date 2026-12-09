@echo off
rem ---------------------------------------------------------------
rem 找一个能用的 Python：先看同目录 python\python.exe（绿色版），
rem 再看 py 启动器、PATH 里的 python，最后翻常见安装目录。
rem 本程序只用标准库，不需要 pip 安装任何依赖。
rem ---------------------------------------------------------------
cd /d "%~dp0"

set "PYEXE="
if exist "%~dp0python\python.exe" set "PYEXE=%~dp0python\python.exe"
if not defined PYEXE (
  where py.exe >nul 2>nul && set "PYEXE=py.exe"
)
if not defined PYEXE (
  where python.exe >nul 2>nul && set "PYEXE=python.exe"
)
if not defined PYEXE (
  for /d %%D in ("%LOCALAPPDATA%\Programs\Python\Python3*") do if exist "%%~D\python.exe" set "PYEXE=%%~D\python.exe"
)
if not defined PYEXE (
  for /d %%D in ("C:\Python3*") do if exist "%%~D\python.exe" set "PYEXE=%%~D\python.exe"
)

if not defined PYEXE (
  echo.
  echo [错误] 这台电脑上没有找到 Python。
  echo.
  echo 本程序只需要 Python 本体，不需要安装任何 pip 依赖。
  echo 两种装法任选一种：
  echo.
  echo   1^) 官网安装包 https://www.python.org/downloads/windows/
  echo      下载 Python 3.12 的 Windows installer，安装时勾选
  echo      "Add python.exe to PATH"，装完重新打开这个脚本。
  echo.
  echo   2^) 绿色版：下载同一页的 Windows embeddable package 64-bit，
  echo      解压后把 python.exe 等文件放到本目录的 python 子目录，
  echo      也就是 ...\qqbot\python\python.exe，然后重新打开这个脚本。
  echo.
  pause
  exit /b 1
)

echo ==========================================
echo  FvmTrack QQ bot (HUB)
echo  Python: %PYEXE%
echo ==========================================
"%PYEXE%" main.py

echo.
echo qqbot exited.
pause
