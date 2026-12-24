@echo off
setlocal

rem Build first: never tag or push a broken build
cmake --preset release
if errorlevel 1 exit /b 1

rem The tag points at HEAD, so uncommitted changes would not be part of the release
for /f %%I in ('git status --porcelain') do (
    echo Error: working tree has uncommitted changes. Commit them before publishing.
    exit /b 1
)

rem Tag name matches the app version format, for example v2026.12.24-c8ad898.
rem The commit hash makes the tag unique, so publishing several times a day works.
for /f %%I in ('powershell -NoProfile -Command "Get-Date -Format yyyy.MM.dd"') do set "DATE=%%I"
rem The caret escapes '=': cmd's for /f truncates its command at a bare '='
for /f %%I in ('git rev-parse --short^=7 HEAD') do set "HASH=%%I"
if not defined DATE exit /b 1
if not defined HASH exit /b 1
set "TAG=v%DATE%-%HASH%"

rem Annotated tag: required for `git push --follow-tags` to push it
git tag -a %TAG% -m "Release %TAG%"
if errorlevel 1 exit /b 1

rem Pushing a v* tag triggers the CI build and Publish Release workflow on GitHub
git push --follow-tags
if errorlevel 1 exit /b 1