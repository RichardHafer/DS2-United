@echo off
setlocal
call "%~dp0..\tools\vcvars32.cmd"
if %errorlevel% neq 0 exit /b 1
pushd "%~dp0..\"
if not exist build mkdir build
cl /nologo /EHsc /std:c++17 /W4 /WX /Febuild\coop_emotes_tests.exe /Fobuild\coop_emotes_tests.obj tests\coop_emotes_tests.cpp
if %errorlevel% neq 0 (
    popd
    exit /b 1
)
cl /nologo /EHsc /std:c++17 /W4 /WX /Febuild\coop_emote_audio_tests.exe /Fobuild\coop_emote_audio_tests.obj tests\coop_emote_audio_tests.cpp
if %errorlevel% neq 0 (
    popd
    exit /b 1
)
cl /nologo /EHsc /std:c++17 /W4 /WX /Febuild\coop_emote_formation_tests.exe /Fobuild\coop_emote_formation_tests.obj tests\coop_emote_formation_tests.cpp
if %errorlevel% neq 0 (
    popd
    exit /b 1
)
build\coop_emotes_tests.exe
set result=%errorlevel%
build\coop_emote_formation_tests.exe
if %errorlevel% neq 0 set result=%errorlevel%
build\coop_emote_audio_tests.exe
if %errorlevel% neq 0 set result=%errorlevel%
popd
exit /b %result%
