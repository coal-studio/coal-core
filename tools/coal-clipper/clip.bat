@echo off
REM Usage: clip.bat video.mp4 [extra options]
REM Makes vertical shorts with Whisper large-v3 on the GPU and per-speaker caption colors.
setlocal
cd /d "%~dp0"
call .venv\Scripts\activate.bat
set OUT=%~dpn1_clips
python coal_clipper.py auto "%~1" --outdir "%OUT%" --model whisperx:large-v3 --layout gameplay_only --captions bold %2 %3 %4 %5 %6 %7 %8 %9
echo Clips are in %OUT%
