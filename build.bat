@echo off
rem Build with the MSYS2 UCRT64 compiler (needs the gcc and sqlite3 packages).
setlocal
cd /d "%~dp0"
where gcc >nul 2>nul || set "PATH=C:\msys64\ucrt64\bin;%PATH%"
gcc -std=c11 -O2 -Wall -Wextra -Wpedantic -static -o schemascope.exe src\main.c src\schema.c src\sql.c src\show.c src\diff.c src\lint.c src\migrate.c src\check.c src\apply.c src\fill.c src\export.c src\json.c src\rename.c src\run.c src\util.c -lsqlite3 -lshell32
if errorlevel 1 exit /b 1
echo Built schemascope.exe
