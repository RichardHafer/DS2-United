@echo off
setlocal
call "%~dp0..\tools\vcvars32.cmd"
if errorlevel 1 exit /b 1
pushd "%~dp0..\"
set "testout=E:\DS1_Work\united_versus_listener_validation_2026-12-02"
if not exist "%testout%" mkdir "%testout%"
python -B tools\extract_objonce_test_core.py "%testout%\objonce_core.inc"
if errorlevel 1 exit /b 1
cl /nologo /EHsc /std:c++17 /W4 /I"src" /I"%testout%" /Fe"%testout%\objonce_tests.exe" /Fo"%testout%\objonce_tests.obj" tests\coop_versus_objonce_runtime_tests.cpp
if errorlevel 1 exit /b 1
"%testout%\objonce_tests.exe"
set result=%errorlevel%
popd
exit /b %result%
