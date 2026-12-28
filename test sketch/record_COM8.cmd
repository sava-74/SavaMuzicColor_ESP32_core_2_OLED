@echo off
python -X utf8 "%~dp0record_fft.py" --port COM8
if errorlevel 1 pause
