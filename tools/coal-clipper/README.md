# coal-clipper

Coal's AI clip engine. Finds the best moments in a stream recording and turns
them into vertical shorts (1080x1920) with a layout and burned-in captions.

## What it looks at

| Signal | How |
|---|---|
| Streamer's voice | loudness spikes vs. a rolling baseline |
| What was said | local Whisper transcript (hype phrases, laughter) |
| Chat | bursts of LMAO / KEKW / OMG / "clip it" from many **different** people (one spammer can't fake it). Chat lag is accounted for. |
| The video | when chat goes off but the streamer didn't react, it checks the video for a big on-screen change before keeping the clip |

Streamer moments that chat ignored lose points. In the cloud version the
"look at the video" step becomes a vision model that describes what happened.

## Best quality on your own PC (NVIDIA GPU)

1. Install Python 3.11 (python.org, tick "Add to PATH") and ffmpeg (`winget install Gyan.FFmpeg`).
2. Double-click `setup_gpu.bat`. It installs PyTorch for CUDA 12.8 (needed for RTX 50-series),
   WhisperX and the speaker models, then checks the GPU.
3. `clip.bat "C:\path\to\video.mp4"` writes the shorts next to the video.

This uses Whisper large-v3 with word alignment. `--model whisperx:large-v3-turbo` is faster
with nearly the same accuracy. Whisper downloads itself from Hugging Face on first run.

## Use

```
python coal_clipper.py auto VOD.mp4 --outdir clips --chat chat.json \
    --cam X,Y,W,H --layout webcam_top --captions bold --model path/to/whisper
```

* `--layout webcam_top | gameplay_only | webcam_corner`
* `--cam` webcam rectangle in the source (Coal will pass this from the scene)
* `--captions bold | clean | off`, `--caption-pos top | middle | bottom`
* `--chat` Coal JSON `{"messages":[{"t","user","text"}]}`, TwitchDownloader JSON, or `HH:MM:SS user: msg` lines

Needs Python 3.10+, numpy, ffmpeg and `sherpa-onnx`. Use the
`sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8` model from the sherpa-onnx
releases: it gives every word its own timestamp, so captions match the speech.
Whisper models also work, but word timing is estimated.

`test/make_test_vod.py` builds a synthetic test stream with known moments,
a chat log and a moment only chat notices.
