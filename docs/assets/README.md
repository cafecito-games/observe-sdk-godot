# Brand assets

The mark is a one-eyed Godot-shaped shell caught mid-fault: the glitch slice, the
magenta crack, and the red `!` beacon are the SDK's job — the moment something
breaks — and the amber eye is the Observe mascot looking straight at it.

## Files

| File | Use |
| --- | --- |
| `logo.svg` | Primary mark, 256×256, self-contained dark tile. Works on light and dark. |
| `logo-512.png`, `logo-1024.png` | Raster mark for places that reject SVG. |
| `logo-mono.svg` | Single-ink mark. Inherits `currentColor` when inlined. |
| `wordmark-on-light.svg` | Horizontal lockup for light backgrounds. |
| `wordmark-on-dark.svg`, `wordmark-on-dark.png` | Horizontal lockup for dark backgrounds. |
| `wordmark-mono.svg` | Single-ink lockup. Inherits `currentColor` when inlined. |
| `favicon.svg` | Reduced mark: no scanlines, packets, antenna, or crack. Use below 64px. |
| `favicon-16.png`, `favicon-32.png`, `favicon-48.png`, `favicon.ico` | Browser favicons. |
| `apple-touch-icon.png` | 180×180 iOS home-screen icon. |
| `../../addons/observe/icons/observe.svg` | Godot editor class icon, authored at 16×16. |

Use `favicon.svg` rather than `logo.svg` anywhere the mark renders below 64px.
The full mark's scanlines, drifting event packets, and `!` antenna turn to noise
at that size.

## Palette

Inherited from the [Observe server](https://github.com/cafecito-games/observe)
dark-first palette, extended with the two glitch inks.

| Token | Hex | Role |
| --- | --- | --- |
| Obsidian | `#0A0B0D` | Backdrop, single-ink mark |
| Shell | `#241A38` | Head fill |
| Amber | `#EBB049` | The eye, primary accent |
| Amber light | `#FFD277` | Eye highlight |
| Teal | `#9AECE0` | Outline, grin, ear tabs |
| Telemetry blue | `#5B8CFF` | Event packets |
| Glitch magenta | `#FF2D9B` | Fault crack, slice offset |
| Glitch cyan | `#00E5FF` | Chromatic fringe |
| Alert red | `#FF5C6E` | Antenna beacon |

## Typography

The wordmark is set in [Space Grotesk](https://github.com/floriankarsten/space-grotesk)
(SIL Open Font License 1.1) and converted to outlines, so the lockups render
identically without the font installed. Set new brand text in Space Grotesk
Bold; set supporting text in Space Grotesk Medium with generous tracking.

## Regenerating rasters

The SVGs are the source of truth. Rasters are produced with `rsvg-convert` and
`magick`:

```bash
cd docs/assets
rsvg-convert -w 512 -h 512 logo.svg -o logo-512.png
rsvg-convert -w 1024 -h 1024 logo.svg -o logo-1024.png
rsvg-convert -w 180 -h 180 favicon.svg -o apple-touch-icon.png
for size in 16 32 48; do
    rsvg-convert -w "${size}" -h "${size}" favicon.svg -o "favicon-${size}.png"
done
magick favicon-16.png favicon-32.png favicon-48.png favicon.ico
rsvg-convert -w 1344 -h 552 wordmark-on-dark.svg -o wordmark-on-dark.png
```
