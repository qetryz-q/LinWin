@echo off
if not exist dist mkdir dist
cl /nologo /O2 /MT /std:c++17 /EHsc /W3 /DUNICODE /D_UNICODE src\main.cpp /Fe:dist\LinWin.exe /link /SUBSYSTEM:WINDOWS user32.lib dwmapi.lib shell32.lib gdi32.lib
if %errorlevel% equ 0 (
    echo Built: dist\LinWin.exe
) else (
    echo Build failed! Run from "x64 Native Tools Command Prompt for VS".
)
