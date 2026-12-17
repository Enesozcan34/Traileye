@echo off
rem TrailEye sunucusunu bu klasorden baslatir ve tarayicida http://localhost:8000 acar.
cd /d "%~dp0"
set PY=python
where py >nul 2>&1 && set PY=py
rem open the browser ~2 s later, once the server is listening
start "" /b cmd /c "ping -n 3 127.0.0.1 >nul & start "" http://localhost:8000"
%PY% server.py
pause
