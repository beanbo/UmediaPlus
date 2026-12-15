@echo off
setlocal
set "prepareDir=%LOCALAPPDATA%\UmediaPlus-Gateway\prepare"
py -3.13 -m venv "%prepareDir%" || exit /b 1
"%prepareDir%\Scripts\python.exe" -m pip install --only-binary=:all: av==18.1.0 numpy shazamio==0.9.0 || exit /b 1
"%prepareDir%\Scripts\python.exe" -c "import av, shazamio; print(av.codec.Codec('libx264', 'w').name, 'shazamio ok')" || exit /b 1
echo Ready. Restart the gateway window to enable episode preparation and song recognition.
pause
