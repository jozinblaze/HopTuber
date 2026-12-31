# HopTuber

An OBS plugin for PNGTubers. Add the source, pick a model, done. It talks, blinks and hops with your mic, and nothing else has to be running.

**Needs:** Windows and OBS 33 or newer.

## Install

1. Download `HopTuber.zip` from [Releases](../../releases) and close OBS.
2. Paste `C:\ProgramData\obs-studio\plugins` into File Explorer's address bar. If it doesn't exist, make the `plugins` folder.
3. Put the `hoptuber` folder in there, so you have `plugins\hoptuber\hoptuber.dll`.
4. Open OBS and add a **HopTuber** source.
5. Next to **Model**, pick a `.pngtuber` file.

To remove it, close OBS and delete that `hoptuber` folder.

## Settings

| | |
|---|---|
| Model | your `.pngtuber` file |
| Mic | finds your mic by itself, or pick one |
| Talk at | louder than this opens the mouth, same numbers as the OBS mixer |
| Yell at | louder than this shows the yelling picture, only there if the model has one |
| Mouth stays open | how long it stays open after a sound |
| Bounce / Breathing | how much it moves, 0 is off |
| Go darker when I'm quiet | fades darker after a second of quiet, and back when you talk |

## Make your own model

Open `model-maker.html` in your browser and drop in your PNGs, all the same size:

- eyes open, mouth closed
- eyes open, mouth open
- eyes closed, mouth closed
- eyes closed, mouth open
- yelling (optional), shows when you get loud

If the file names have things like `EyesOpen_MouthClosed` or `Yelling` in them, it sorts them for you. Nothing gets uploaded.

A model file only holds pictures and settings, never code.

## Something's wrong?

- **No HopTuber in the source list:** check that `hoptuber.dll` is right inside `plugins\hoptuber`, not one folder deeper.
- **Mouth never opens:** pick your mic by name and turn Talk at down.
- **Mouth never closes:** turn Talk at up.
- **Anything else:** open an issue with your OBS log (Help > Log Files > View Current Log).

## Build it

On Ubuntu 24.04:

```
sudo apt install g++-mingw-w64-x86-64 libobs-dev
bash build-windows.sh
```

## License

GPL v2 or later, see `LICENSE`. PNG loading is [stb_image](https://github.com/nothings/stb), which is public domain. Models aren't part of this and belong to whoever made them.

Made by [jozinblaze](https://ko-fi.com/jozinblaze)
