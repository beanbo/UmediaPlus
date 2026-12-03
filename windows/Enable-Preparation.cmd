@echo off
setlocal
set "prepareDir=%LOCALAPPDATA%\UmediaPlus-Gateway\prepare"
py -3.13 -m venv "%prepareDir%" || exit /b 1
"%prepareDir%\Scripts\python.exe" -m pip install --only-binary=:all: av==18.1.0 || exit /b 1
"%prepareDir%\Scripts\python.exe" -c "import av; print(av.codec.Codec('libx264', 'w').name)" || exit /b 1
echo Ready. Restart the gateway window to enable episode preparation.
pause
