@echo off
setlocal
call "%~dp0..\tools\vcvars32.cmd"
if errorlevel 1 exit /b 1
pushd "%~dp0..\"
if not exist build mkdir build
cl /nologo /EHsc /std:c++17 /W4 /Febuild\coop_relay_tests.exe /Fobuild\coop_relay_tests.obj tests\coop_relay_tests.cpp
if errorlevel 1 exit /b 1
build\coop_relay_tests.exe
if errorlevel 1 exit /b 1
cl /nologo /EHsc /std:c++17 /W4 /Febuild\coop_relay_peer.exe /Fobuild\coop_relay_peer.obj tests\coop_relay_peer.cpp
if errorlevel 1 exit /b 1
python -B tools\transport_relay\test_native_interop.py --exe build\coop_relay_peer.exe
set result=%errorlevel%
popd
exit /b %result%
