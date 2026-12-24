@echo off
setlocal

for /f %%I in ('powershell -NoProfile -Command "Get-Date -Format yyyy.MM.dd"') do set "TAG=v%%I"

cmake --preset release
if errorlevel 1 exit /b 1

rem Annotated tag: `git push --follow-tags` only pushes annotated tags.
rem A lightweight tag is silently skipped, so CI and the release job never run.
git tag -a %TAG% -m "Release %TAG%"
if errorlevel 1 exit /b 1

git push --follow-tags
if errorlevel 1 exit /b 1