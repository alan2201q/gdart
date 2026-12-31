<p align="center"><img src="logo.png" width="140" alt="gdART!"></p>

# Pixel Importer Plus

A Geometry Dash mod that turns an **image, GIF or video** into pixel art in the editor, using as few objects as it can.

- Images, animated GIFs, MP4 and WebM
- One **Detail** slider, with a live preview and object count
- Background removal for characters and logos
- One color channel for the whole picture
- Resize the art after placing it

Curious how it gets the object count so low? Read [HOW-IT-WORKS.md](HOW-IT-WORKS.md).

## Install

You need Windows, Geometry Dash 2.2091 and [Geode](https://geode-sdk.org) 6.1.0 or newer.

1. Download the `.geode` file from this repository's **Releases**.
2. In the game, open Geode's mod list, choose to add a mod from a file, and pick it.
3. Restart the game.

Then open a level in the editor, pause, and press the **gdART!** button on the right under Help.

## Is this a virus?

No, and you don't have to take my word for it:

- **Read it.** All the mod's own code is in [`src`](src).
- **Let GitHub build it.** The **Actions** tab shows GitHub building the mod from this exact code. Open the latest run and download `Pixel Importer Plus` to use that build.
- **Build it yourself.** See below.

What the mod does on your PC: it opens the file you pick, places objects in your level, and remembers where you left the Detail slider. Its code never goes online.

## Build it yourself

1. Install the [Geode CLI, SDK and a C++ compiler](https://docs.geode-sdk.org/getting-started/).
2. Run `geode build` in this folder.

| Folder | What's in it |
|---|---|
| `src/Converter.cpp` | Turns pictures into as few rectangles as possible |
| `src/Load.cpp`, `src/Video.cpp` | Read images, GIFs and videos |
| `src/Place.cpp` | Puts the objects and triggers in the level |
| `src/ImportPopup.cpp`, `src/ResizeBar.cpp`, `src/Logo.cpp` | The windows and the logo |
| `test` | Runs the converter without the game (`-DPIXTEST=ON`) |
| `third_party/libvpx` | Google's WebM decoder, version 1.17.0 |

## Good to know

- Photos and real camera footage cost far more objects than logos and characters.
- Save a copy of your level before importing something big.
- Geometry Dash's own rules still apply to anything you upload.
- This mod was written with a lot of help from AI.

## License

[MIT](LICENSE). libvpx and the other libraries have their own licenses, listed in [licenses.txt](licenses.txt).

Not affiliated with RobTop Games or Geode.