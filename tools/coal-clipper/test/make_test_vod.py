"""Build a synthetic ~3 minute 'stream VOD' with known hype moments.

Video: animated 'gameplay' (cellular automaton) with a webcam box top-right.
Audio: espeak-ng narration at normal volume, 4 loud hype moments, background noise.
Writes test_vod.mp4 and ground_truth.json next to this script.
"""
import json
import os
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
DUR = 185

# (start_seconds, text, loud)
LINES = [
    (3, "Alright chat, welcome back to the stream. Today we are finally trying the hard mode.", False),
    (14, "Let me just check my loadout real quick. Okay this looks fine.", False),
    (24, "So the plan is to go left, grab the shield, and then push the tower.", False),
    (35, "Oh my god no way! Did you see that? That was insane! Clip that!", True),
    (46, "Okay okay, calm down. That was lucky. Let's keep going.", False),
    (58, "I think the next part has a lot of enemies, so I'm going to play it safe.", False),
    (70, "Chat is saying I should use the bow. Maybe. We'll see.", False),
    (82, "Ha ha ha ha ha! He fell off the map! Ha ha ha, that is so bad!", True),
    (94, "Anyway, thank you for the follow, appreciate you.", False),
    (106, "Hmm, I'm low on health. I need to find a potion somewhere around here.", False),
    (117, "There it is. Okay. Healing up now.", False),
    (128, "Let's go! Let's go! Triple kill! Are you kidding me right now!", True),
    (140, "That might be the best round I've ever played on this game.", False),
    (151, "Alright, final boss coming up. Everybody lock in.", False),
    (160, "No no no no! Watch out! Behind you! Oh my god we actually did it!", True),
    (172, "Okay that's going to be it for today. Thanks for hanging out chat.", False),
]


def write_chat(path):
    """Synthetic Twitch-style chat: normal chatter plus reaction bursts that land a few
    seconds after each moment (chat lags the stream)."""
    import random
    rng = random.Random(7)
    users = [f"viewer{i}" for i in range(60)]
    filler = ["hi", "what game is this", "nice", "gg", "how long have you been live", "first time here",
              "use the bow", "W stream", "hello from texas", "is this hard mode?", "sub hype", "o7"]
    msgs = []
    t = 0.0
    while t < DUR:
        t += rng.expovariate(0.45)
        msgs.append((t, rng.choice(users), rng.choice(filler)))
    bursts = {
        35: ["OMG", "NO WAY", "CLIP IT", "PogChamp", "omg omg", "WHAT", "clip that!!", "holy", "insane"],
        82: ["LMAO", "KEKW", "lmaooo", "LUL LUL", "hahaha", "OMEGALUL", "dead 😂", "lol he fell", "LMFAO"],
        128: ["LETS GOOO", "Pog", "W", "triple kill!!", "insane", "POGGERS", "GOAT", "omg"],
        160: ["OMG", "GG", "LETS GO", "W W W", "PogChamp", "clip it", "HOLY", "WE DID IT"],
        100: ["OMG LEGENDARY", "YO LOOK", "did he not see that", "LEGENDARY DROP", "WTF", "omg omg",
              "LMAO HE MISSED IT", "clip it", "NO WAY", "bro look at the screen", "KEKW"],
    }
    for t0, lines in bursts.items():
        for _ in range(rng.randint(16, 24)):
            msgs.append((t0 + 3 + rng.uniform(0, 7), rng.choice(users), rng.choice(lines)))
    for k in range(12):  # one spammer, should not count as a moment
        msgs.append((64 + k * 0.6, "spammer99", "lol"))
    msgs.sort()
    with open(path, "w") as f:
        json.dump({"messages": [{"t": round(t, 2), "user": u, "text": x} for t, u, x in msgs if t < DUR]},
                  f, indent=1)


def run(cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def main():
    work = os.path.join(HERE, "parts")
    os.makedirs(work, exist_ok=True)

    inputs, filters, labels = [], [], []
    for i, (t, text, loud) in enumerate(LINES):
        wav = os.path.join(work, f"line{i:02d}.wav")
        speed = "190" if loud else "155"
        pitch = "75" if loud else "45"
        run(["espeak-ng", "-v", "en-us+m3", "-s", speed, "-p", pitch, "-a", "200", "-w", wav, text])
        inputs += ["-i", wav]
        gain = 3.2 if loud else 0.55
        filters.append(f"[{i}:a]aresample=48000,volume={gain},adelay={t * 1000}|{t * 1000}[a{i}]")
        labels.append(f"[a{i}]")

    n = len(LINES)
    # background 'game' noise
    filters.append(f"anoisesrc=d={DUR}:c=brown:a=0.02:r=48000[bg]")
    labels.append("[bg]")
    filters.append(f"{''.join(labels)}amix=inputs={n + 1}:normalize=0,atrim=0:{DUR}[aout]")

    audio = os.path.join(work, "audio.wav")
    run(["ffmpeg", "-y", *inputs, "-filter_complex", ";".join(filters), "-map", "[aout]", "-ac", "2", audio])

    video_filter = (
        f"life=s=480x270:mold=10:r=30:ratio=0.12:death_color=#140e0b:life_color=#ff8a3d,"
        f"scale=1920:1080:flags=neighbor,format=yuv420p[game];"
        f"testsrc2=s=420x236:r=30,format=yuv420p[cam];"
        f"[game][cam]overlay=x=1460:y=40,"
        f"drawbox=x=1456:y=36:w=428:h=244:color=white@0.9:t=4,"
        f"drawtext=fontfile=/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf:"
        f"text='WEBCAM':x=1470:y=290:fontsize=28:fontcolor=white,"
        # A silent on-screen moment the streamer doesn't react to (chat does)
        f"drawbox=x=0:y=0:w=iw:h=ih:color=#FFB020@0.85:t=fill:enable='between(t,100,100.5)',"
        f"drawbox=x=560:y=380:w=800:h=320:color=#FFB020@0.9:t=fill:enable='between(t,100,104)',"
        f"drawtext=fontfile=/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf:"
        f"text='LEGENDARY DROP':x=(w-text_w)/2:y=500:fontsize=96:fontcolor=#1a0f08:enable='between(t,100,104)'[v]"
    )
    out = os.path.join(HERE, "test_vod.mp4")
    run(["ffmpeg", "-y", "-f", "lavfi", "-i", "nullsrc", "-i", audio, "-filter_complex",
         f"{video_filter.replace('[game];', '[game];', 1)}", "-map", "[v]", "-map", "1:a", "-t", str(DUR),
         "-c:v", "libx264", "-preset", "veryfast", "-crf", "26", "-c:a", "aac", "-b:a", "128k", out])

    write_chat(os.path.join(HERE, "chat_log.json"))

    truth = {
        "chat_only_moments": [{"t": 100, "text": "LEGENDARY DROP on screen, streamer doesn't react"}],
        "spam_fake": {"t": 64, "note": "one user spams lol; should be ignored"},
        "hype_moments": [{"t": t, "text": text} for t, text, loud in LINES if loud],
        "webcam_rect": {"x": 1460, "y": 40, "w": 420, "h": 236},
        "canvas": {"w": 1920, "h": 1080},
    }
    with open(os.path.join(HERE, "ground_truth.json"), "w") as f:
        json.dump(truth, f, indent=2)
    print("wrote", out)


if __name__ == "__main__":
    main()
