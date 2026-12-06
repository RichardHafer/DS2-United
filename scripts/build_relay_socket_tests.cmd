@echo off
setlocal
call "%~dp0..\tools\vcvars32.cmd"
if errorlevel 1 exit /b 1
set "OUT=%~1"
if not defined OUT set "OUT=%~dp0..\build"
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /EHsc /std:c++17 /W4 /Fe"%OUT%\coop_relay_socket_tests.exe" /Fo"%OUT%\coop_relay_socket_tests.obj" "%~dp0..\tests\coop_relay_socket_tests.cpp"
if errorlevel 1 exit /b 1
"%OUT%\coop_relay_socket_tests.exe"
exit /b %errorlevel%
