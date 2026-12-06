@echo off
setlocal
call "%~dp0..\tools\vcvars32.cmd"
if %errorlevel% neq 0 exit /b 1
pushd "%~dp0..\"
if not exist build mkdir build
cl /nologo /EHsc /std:c++17 /W4 /Febuild\coop_master_tests.exe /Fobuild\coop_master_tests.obj tests\coop_master_tests.cpp
if %errorlevel% neq 0 exit /b 1
build\coop_master_tests.exe
if %errorlevel% neq 0 exit /b 1
cl /nologo /EHsc /std:c++17 /W4 /Febuild\coop_master_runtime_tests.exe /Fobuild\coop_master_runtime_tests.obj tests\coop_master_runtime_tests.cpp
if %errorlevel% neq 0 exit /b 1
build\coop_master_runtime_tests.exe
set result=%errorlevel%
popd
exit /b %result%
