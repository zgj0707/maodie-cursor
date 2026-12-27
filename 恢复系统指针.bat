@echo off
"%~dp0MaodieCursor.exe" --restore
if errorlevel 1 (
    echo 恢复系统指针失败，可以按 Win+R 输入 main.cpl 手动重新应用指针方案。
    pause
)
