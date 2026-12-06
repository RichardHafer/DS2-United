@echo off
setlocal
call "%~dp0..\tools\vcvars32.cmd"
if %errorlevel% neq 0 exit /b 1
pushd "%~dp0..\"
if not exist build mkdir build
cl /nologo /EHsc /std:c++17 /W4 /WX /Febuild\coop_scoreboard_tests.exe /Fobuild\coop_scoreboard_tests.obj tests\coop_scoreboard_tests.cpp
if %errorlevel% neq 0 (
    popd
    exit /b 1
)
build\coop_scoreboard_tests.exe
set result=%errorlevel%
popd
exit /b %result%
