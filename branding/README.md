# App logos: DisplayXR Media Player + DisplayXR Camera

Candidate logos for the two sibling apps, in three directions (A, B, C), for review.
Nothing here replaces a shipped asset yet. The Media Player's current `icon.png` is a
film still and has to go. Media Player Pro's icon (`displayxr-demo-mediaplayer`,
`scripts/make_pro_logo.py`) stays as it is, and these designs are drawn to sit beside it.

Review: `candidates/overview.png` puts all three directions next to the shipped Pro icon.
`candidates/sheet_{A,B,C}.png` shows each direction at 512, 192, 96 and 48 px, on a dark and
a light launcher, in circle and squircle masks. The same sheets show the 3D icon (left|right),
a red-cyan anaglyph of it, and the measured disparities.

## Design system

Every icon is a full-bleed square. The launcher or OS applies the tile shape, so all
siblings get the same tile. Light comes from the top: each backdrop has a gradient that is
lighter at the top or a top glow, and anything in front casts a soft shadow downwards.

At most three layers, back to front:

| layer    | depth                    | disparity at 512 px | role |
|----------|--------------------------|---------------------|------|
| backdrop | behind the screen plane  | -3 px               | the tile colour |
| frame    | on the screen plane      | 0                   | A: viewfinder corners, B: dark glass screen, C: the glyph's echo |
| glyph    | in front of the screen   | +6 px               | play (player), lens (camera) |

Positive means in front. The disparity is crossed: the left view shifts right and the right
view shifts left. These are Pro's values: the total range is 9 px of 512 (1.8 %), which is
comfortable. They scale with the output size. `check_depth()` measures each layer's real shift
between the two rendered views. It fails the run if the order is wrong, if any layer passes
2 % of the width, or if the glyph has any coverage outside the central 66 % circle (the
Android safe zone). The sheets print what it measured.

Palette (sRGB):

| token | value | used for |
|---|---|---|
| navy backdrop | `#181E2E` -> `#080A12`, glow `#12182C` | A (= Pro) |
| graphite backdrop | `#2C2E38` -> `#101116` | C |
| ink | `#ECF0F8` | A frame (= Pro) |
| glass | `#0E111C` | B screen, lens interiors |
| **Player accent** | coral `#FF8A5C` -> rose `#EE3670` | glyph (A, C), tile (B) |
| **Camera accent** | gold `#FFD65C` -> amber `#FF8820` | glyph (A, C), tile (B) |
| Pro accent (shipped) | cyan `#40D6FF` -> violet `#965CFF` | reference |

The three accents sit far apart on the colour wheel (warm red, warm yellow, cool blue), so
the family reads as related without any two being confused. Glyphs: Player uses a rounded
play triangle. Camera uses a lens: a thick barrel ring, graded dark glass and a curved
catch-light. The catch-light is deliberately not a dot, because a dot turns the lens into an
eye. No text, and no structural line under about 4 % of the tile (about 2 px at 48). The
lens catch-light and C's knock-out gap are thinner, but they are details that can fade at
48 px without the icon losing its shape.

### Directions

- **A, Viewfinder.** Pro's navy tile and white viewfinder corners. The glyph floats in front
  in the app accent. This is the closest kin to Pro: Player A is Pro without the colour bars,
  in coral.
- **B, Floating screen.** The tile is the accent colour. A dark glass screen, offset up-left,
  sits on the plane, and a white glyph breaks out over its lower-right corner. This is the
  boldest at 48 px and the easiest to pick out on a crowded launcher.
- **C, Stereo echo.** A graphite tile. The glyph is in front, and a deeper copy of it, its
  echo, sits on the plane up-left of it, like the second view of a stereo pair. The camera
  gets the two overlapping lens rings from the brief. The echo is offset up-left rather than
  sideways so that it never reads as "skip" or "fast-forward".

## Regenerate

```bash
python3 branding/make_logos.py candidates          # -> branding/candidates/ (about 15 s)
```

This needs Pillow 10 or later and numpy. On this Mac the miniforge python has both
(`/opt/homebrew/Caskroom/miniforge/base/bin/python3`).

## Export a chosen logo to the real asset set

```bash
python3 branding/make_logos.py export <A|B|C> <player|camera> [--out DIR]
```

This writes only under `--out`. The default is `branding/export/<dir>_<app>/`, which is
gitignored. The output is laid out like the app repos, so it can be copied over:

```
displayxr/icon.png            512x512 2D icon
displayxr/icon_sbs.png        1024x512 3D icon (left|right)
displayxr/icon.ico            16..256 px
android/src/main/res/
  mipmap-{m,h,xh,xxh,xxxh}dpi/ic_launcher.webp         48..192 px legacy square
  mipmap-{...}/ic_launcher_round.webp                  legacy round (circle-masked)
  drawable-{...}/ic_launcher_background.webp           108..432 px, backdrop layer
  drawable-{...}/ic_launcher_foreground.webp           108..432 px, frame + glyph, transparent
  drawable-{...}/ic_launcher_monochrome.webp           themed-icon (Android 13+) silhouette
  mipmap-anydpi-v26/ic_launcher{,_round}.xml           adaptive icon incl. <monochrome>
```

The adaptive layers are drawn natively at each density, not scaled down. They use a 108 dp
canvas whose central 72 dp is the 512 px tile, so launchers see exactly the 2D icon, and the
backdrop bleeds out to the edges. In the monochrome layer the glyph stays at full alpha and
the frame drops to a fraction (A 100 %, B 35 %, C 45 %). The frame is cut by the glyph's
footprint, so the two stay separate shapes when the launcher tints them.

To adopt a logo in the Media Player, copy the export into `displayxr-demo-mediaplayer` in its
own PR. The adaptive XML there currently points the background at
`@color/ic_launcher_background`. The export moves it to `@drawable/ic_launcher_background`
and adds `<monochrome>`, so remove the colour resource or leave it unused. The Camera repo
has no Android skeleton yet, and its first one should take this export.
