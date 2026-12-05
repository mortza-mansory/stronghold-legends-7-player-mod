@echo off
setlocal
cd /d "%~dp0"
echo Injecting shl6.dll into StrongholdLegends.exe ...
inject.exe %*
echo.
echo If it says "injection OK", switch back to the game.
echo For 7 players select qw_7, leave only yourself in the lobby, press F1,
echo choose 7 players, click "Fill lobby now", close the popup, then Start.
echo Log file: %~dp0shl6.log
pause
