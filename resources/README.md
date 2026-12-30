# Icon, logo and banners

The windows-kill icon is a prompt and a stop square on a red key. It was drawn for this project: `build.py` holds its measurements, fitted to whole pixels at each size, and writes the files here.

| File | Use |
|---|---|
| `app-icon.ico` | the icon CMake builds into `windows-kill.exe` and the helpers: 16, 20, 24, 32, 40, 48, 64 and 256 px, the same for light and dark themes |
| `icon.svg`, `icon.png` (256 px) | the icon; the Chocolatey package shows the PNG |
| `icon-navy.svg`, `icon-white.svg`, and `-16` for 16 px | the icon in one color, for light and dark backgrounds |
| `logo-light.svg`, `logo-dark.svg`, `logo.png` | icon and name, for light and dark backgrounds; the PNG is the light one |
| `logo-navy.svg`, `logo-white.svg` | the logo in one color |
| `header-light.svg`, `header-dark.svg` | the header of the main README |
| `social-preview.png` (1280×640) | the repository's social preview, uploaded by hand in the GitHub settings |

Colors: red `#C62828`, navy `#172B4D`, near-white `#F5F8FC`, dark background `#0F1C33`.

## Font

The name and the taglines are set in [Rubik](https://github.com/googlefonts/rubik), Copyright 2015 The Rubik Project Authors, under the [SIL Open Font License 1.1](https://openfontlicense.org). They are stored as paths, so no font file is here or needed.

## Rebuild

With [uv](https://docs.astral.sh/uv/) and a network connection (the script downloads Rubik from a pinned commit):

```
uv run resources/build.py
```

It writes every SVG and PNG, but not `app-icon.ico`. That one was rendered in Chrome and checked with Windows' own icon functions, and the script's renderer smooths the corners slightly differently. After any change to how the icon looks (its measurements, colors or drawing code), `uv run resources/build.py ico` writes a new one: check it on Windows.
