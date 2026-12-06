@echo off
setlocal
call "%~dp0..\tools\vcvars32.cmd"
if %errorlevel% neq 0 exit /b 1
set "OUT=%~1"
if not defined OUT set "OUT=%~dp0..\build"
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /EHsc /std:c++17 /W4 /Fe"%OUT%\coop_master_relay_runtime_tests.exe" /Fo"%OUT%\coop_master_relay_runtime_tests.obj" "%~dp0..\tests\coop_master_relay_runtime_tests.cpp"
if %errorlevel% neq 0 exit /b 1
"%OUT%\coop_master_relay_runtime_tests.exe"
exit /b %errorlevel%
