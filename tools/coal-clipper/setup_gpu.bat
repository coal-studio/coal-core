@echo off
REM Coal clipper: GPU setup for Windows (NVIDIA, including RTX 50-series)
REM Needs: Python 3.11 (python.org, tick "Add to PATH"), a recent NVIDIA driver,
REM and ffmpeg (run: winget install Gyan.FFmpeg).
setlocal
cd /d "%~dp0"

where ffmpeg >nul 2>nul || (echo ffmpeg not found. Run: winget install Gyan.FFmpeg  then open a new window. & exit /b 1)

if not exist .venv (
  py -3.11 -m venv .venv || (echo Python 3.11 not found. Install it from python.org. & exit /b 1)
)
call .venv\Scripts\activate.bat
python -m pip install --upgrade pip

REM PyTorch built for CUDA 12.8 (required for RTX 50-series), then WhisperX
pip install torch torchaudio --index-url https://download.pytorch.org/whl/cu128 || exit /b 1
pip install whisperx sherpa-onnx numpy || exit /b 1

REM Speaker colors: voice models from the sherpa-onnx GitHub releases
if not exist models\speakers mkdir models\speakers
if not exist models\speakers\segmentation.onnx (
  curl -L -o seg.tar.bz2 https://github.com/k2-fsa/sherpa-onnx/releases/download/speaker-segmentation-models/sherpa-onnx-pyannote-segmentation-3-0.tar.bz2
  tar xjf seg.tar.bz2
  copy sherpa-onnx-pyannote-segmentation-3-0\model.onnx models\speakers\segmentation.onnx
  rmdir /s /q sherpa-onnx-pyannote-segmentation-3-0 & del seg.tar.bz2
)
if not exist models\speakers\embedding.onnx (
  curl -L -o models\speakers\embedding.onnx https://github.com/k2-fsa/sherpa-onnx/releases/download/speaker-recongition-models/nemo_en_titanet_small.onnx
)

echo.
echo Checking the GPU...
python -c "import torch; ok=torch.cuda.is_available(); print('GPU:', torch.cuda.get_device_name(0) if ok else 'NOT FOUND'); print('CUDA build:', torch.version.cuda); print('Supported:', torch.cuda.get_arch_list())"
echo.
echo If GPU says NOT FOUND, or sm_120 is missing from Supported, PyTorch got replaced by a
echo CPU build. Fix with:
echo   pip install --force-reinstall torch torchaudio --index-url https://download.pytorch.org/whl/cu128
echo.
echo Done. Try:  clip.bat "C:\path\to\video.mp4"
