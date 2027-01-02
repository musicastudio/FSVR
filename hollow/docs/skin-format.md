# Hollow skin format (version 1)

> This copy travels with FSVR's `hollow/`, which is Hollow's `framework/` folder. The web editor (`editor/`) and the skin tools (`tools/`) it mentions live in the Hollow project beside this repository.

A skin is a folder. The runtime (`framework/src/core`) and the web editor (`editor/`) both read and write exactly this format, so this file is the contract between them. Anything not described here does not exist.

```
skin/
  skin.json            name, root view, image metadata
  params.json          host parameters (array)
  views/<view>.json    one file per view
  images/<group>/<name>.png
  art/<group>/<name>.json   an image drawn from a description instead of a PNG, with materials, lights and shared parts beside it (see Drawn elements), optional
  fonts/<font>.png     glyph strips, or the TrueType files skin.json "fonts" names
  scales/<s>/<group>/<name>.png   the art rendered for another of the skin's "scales", optional
  scales/<s>/fonts/<font>.png     a glyph strip drawn for another scale, optional
  data/<name>.json     tables custom kinds read (waveforms, presets), optional
```

An image is an 8-bit RGBA PNG with straight (not premultiplied) alpha, or is drawn, each state or frame when it is first shown (see Drawn elements). Names are lowercase `snake_case`; image names are paths relative to `images/` or `art/` without the extension (`knobs/rotary_large`), font names are file names in `fonts/` without the extension (`caption_grey`). Coordinates are integer pixels at scale 1, origin top-left, y down. Colours are CSS-style hex strings `#rrggbb` or `#rrggbbaa`.

## skin.json

```json
{
  "format": 1,
  "name": "My Synth",
  "root": "main",
  "images": {
    "knobs/rotary_large": { "tiles": 128 },
    "switches/led_toggle": { "tiles": 4, "axis": "x" },
    "panels/group_box":    { "slice": [17, 4, 4, 69] }
  }
}
```

- `root`: the view the editor window shows; its size is the window size at scale 1.
- `vars` (optional): variables visible to every view (see Variables), e.g. `{ "part": "p1" }`. Buttons change them with a `set` action.
- `density` (default 1): the skin's pixels per unit of the runtime's own geometry. Everything the skin states (rects, pads, slices, fonts, artwork) is in the skin's own pixels; `density` scales what the runtime supplies itself: the drawings of the custom kinds (the FM matrix wires, envelope and key scaling editors, pad handles, the piano's key-art offsets, scope line widths), menu and tooltip chrome (borders, shadows, check marks, arrows, the tooltip's offset), the defaults of pixel fields (menu `rowHeight`, `separatorHeight` and `pad`, tooltip `pad`, scroll `width`, morph `handle`, envelope `handleOffset`, key scaling `scaleRect`), and drag rates, which stay per design pixel so a denser skin drags at the same speed on screen. Built-in sizes round half away from zero and lines are `round(density)` px wide.
- `scales` (optional): the window scales the skin is drawn at, each at its own resolution (see Scale), e.g. `[0.5, 0.75, 1, 1.5, 2]`.
- `fonts` (optional): the TrueType fonts by name (see Fonts), and any font's text entry colours.
- `colours` (optional): a palette, `{ "op1": "#406bb3ff", "op1_line": "#6e9eeeff", ... }`. Any string `"@op1"` in a view is that colour, and `"@op1/40"` the same with alpha `40` (two hex digits) in place of its own, so one palette serves a fill, a curve and its translucent area. A reference holding a `{var}` is resolved where it is drawn, once the var has a value: `"@op{op}"` in a custom kind's colour field follows the operator a view shows. The `matrix_wires` box and the `fseq` track colours also take `{n}`, the box's or the track's number (1..8): `"@op{n}"`. With a `"lit"` colour in it, a plot and the fields it sets point at each other: while the pointer is on a dot of an `eq`, `taps`, `sweep`, `drive` or `decay` plot, or holds one, every `number` field bound to a param that dot sets is outlined in it; while the pointer is on a `number` or `dial`, the dot that sets its param has its halo, as it has when held. A `sweep`, `drive` or `decay` plot counts the pointer as on its dot anywhere over it, since a press there takes it.
- `fades` (default true): false switches every image's `fade` off, and the states change at once.
- `images`: metadata only for images that need it. An image without an entry is one tile, no slicing.
  - `tiles` (default 1): the image is a strip of equal tiles (animation or state frames).
  - `axis` (default `"y"`): `"y"` = tiles stacked top to bottom, `"x"` = side by side. Tile `i` of `n` in a `w x h` image is `(0, i*h/n, w, h/n)` for `"y"` and `(i*w/n, 0, w/n, h)` for `"x"`. A requested tile index is clamped to `0..n-1`.
  - `slice` `[top, right, bottom, left]`: nine-slice bands in pixels. When an image with `slice` is drawn into a rect of a different size than its tile, the four corners are copied 1:1, and the edges and the centre are filled by repeating their band from its top-left (tiled, not scaled). On an axis whose two bands are both 0 the whole tile is the band: a larger rect starts it again from its first row or column, and a smaller one cuts off its end, so give an image bands on every axis on which it is drawn at another size. Where a widget and the tile of its `fill` are the same size at 1x and come out a pixel apart at another scale, by rounding alone, both ends stay whole: the middle row or column is drawn twice or left out. A picture with a mark on it (an arrow, a lamp) needs bands on that axis, with the whole mark inside one of them; otherwise rounding can take a row out of the mark. Without `slice` an image is always drawn 1:1 at the rect's top-left and clipped to the rect.
  - `passes` (default 1): how many times the image is composited, for art meant to be blended more than once.
  - `fade`, `[there, back]` in ms: where a plate, a button or a piano key goes from the image's first tile to its second, it is shown on its way, both mixed, instead of changing at once; `"fade": [40, 80]` goes down quickly and comes back more slowly. Let go halfway it turns round from there; only a piano key played by a note that comes in goes to the end first. At either end it is the tile as it is. Each time is 0 to 2000, and with 0 that way changes at once. Under Fading states is what can use it.
  - `surface` (default true): false keeps the skin's `surface` off this image.
- `steppers` (optional): `{ "width": 9, "plates": { "<plate image>": ["<down image>", "<up image>"], ... } }`. Every `number` drawn on one of these plates (its `fill` image) and taking input gets a down button at its left end and an up button at its right, each `width` px wide, the images centred in them: two tiles, at rest and held. A press steps the value once, and again every 100 ms after 400 ms held: one step of a stepped param, a hundredth of a continuous one, within the widget's `range` when it has one. The text keeps clear of them. A number with `"stepper": false` has none, nor does one too narrow for both.
- `surface` (optional): a texture laid over the light, grey pixels of the skin's artwork and colour fills: every widget and view fill, dial, meter and slider image, and scrollbar part. Text, menus, tooltips and the custom kinds' own drawings are never touched. `{ "image": "surfaces/ice_metal", "lightness": [0.70, 0.86], "chroma": [0.06, 0.14], "strength": 1 }`:
  - The texture is tiled from the window's top-left in window pixels, so a texture as large as the root view lies across the whole window without a seam, whatever image a pixel comes from.
  - A pixel of lightness `l` (0..255, `(77 r + 150 g + 29 b) >> 8`) becomes the texture's colour at its window point times `l / 255`, so white turns into the texture and a bevel's shading stays.
  - How much of that it takes is `weight[l] * chroma[max - min] >> 8`. `lightness` is where the weight starts and where it is full, and `chroma` is where it starts to fade for colourful pixels and where it is gone, both smoothstepped over 0..1. `strength` scales the whole.
  - A reflecting surface, chrome, adds `"normals": "<image>"` and `"relief": [art, sheet]`. The texture is then an environment the surface mirrors, and a pixel looks it up where its slope points instead of where it is:
    - its image's own slope times `art` pixels, where a full slope is 127. The runtime works that slope out once per image and tile, as the Sobel gradient of lightness times opacity, lighter below reading as tilted up; colour fills have none.
    - plus the sheet's slope from `normals` (R and G around 128, in window pixels) times `sheet` pixels.
    - So flat panels mirror the environment continuously, bevels bend the reflection sharply, and dents in the sheet ripple it.
  - A see-through display (a grid drawn over the page) would still show the surface behind it, so give each display screen a plain plate with `"surface": false` behind it and turn the surface off on the display itself.

Compositing uses an integer blend: images and glyphs `(s*a + d*(255-a)) >> 8`, colour fills `(s*a + d*(256-a)) >> 8`, per channel, writing the source alpha.

## params.json

```json
[
  { "id": "arp.enabled", "name": "Arp On", "min": 0, "max": 1, "default": 0, "steps": 1, "labels": ["Off", "On"] },
  { "id": "arp.tempo", "name": "Arp Tempo", "min": 20, "max": 300, "default": 120, "unit": "bpm", "format": "%3.0f" }
]
```

- `id` (required, unique): dotted lowercase path. Widgets bind to it. The host sees `hostId = fnv1a32(id) & 0x7fffffff`, so reordering the file never breaks saved sessions. Formats that only know indices (VST2) use array order, so append new params at the end.
- `name` (required): shown in the host.
- `min`, `max`, `default`: plain values, defaults 0, 1, `min`.
- `steps`: 0 = continuous; `n` = `n + 1` discrete values from `min` to `max`.
- `labels`: optional text per discrete value. A list shorter than the values names the first ones, and the rest show as numbers.
- `skip`: `[lo, hi]`, a range of values a param never takes: a value strictly between snaps to the nearer end, and a number's stepper steps across to the far one.
- `taper`: `"linear"` (default) or `"log"`. With `"log"` (both `min` and `max` > 0) the normalized value `n` maps to `min * (max / min) ^ n`, for frequency and time sweeps. Widgets and hosts move in normalized steps, so a log param sweeps evenly per octave.
- `unit`, `format` (printf, one `%` conversion for a double): optional, for display. `format` covers the number only; hosts get the unit after it (`"200 ms"`), or as a separate label where the format has one (VST2). A widget's own `format` may add text of its own (`"%.0f ms"`) for the GUI. Default format `%.2f`, or the label, or an integer for stepped params.

## views/&lt;view&gt;.json

```json
{
  "size": [823, 357],
  "fill": { "image": "backgrounds/arp" },
  "widgets": [ ... ]
}
```

The view's name is its file name. `fill` paints the background (see Fill). Widgets draw in ascending `layer` (0..7, default 3), and in file order within a layer; hit testing runs the other way (topmost first).

### Common widget fields

| Field | Meaning |
|---|---|
| `type` | one of the types below (required) |
| `name` | unique within the view, `snake_case` (required) |
| `rect` | `[x, y, w, h]` in the view (required) |
| `layer` | 0..7, default 3 |
| `hidden` | start invisible (default false) |
| `surface` | false keeps the skin's `surface` off everything this widget draws, embedded views included (default true) |
| `disabled` | draws the disabled tile, ignores input (default false) |
| `onIf` | buttons: a condition (see Conditions) that draws the button lit while it holds, in place of what its action would say; a tab that stands for several pages. Plates: draws the fill's tile 1 and the text's `onFont` while it holds (an icon over a button that lights with it) |
| `param` | parameter id this widget shows and edits; may contain `{var}` placeholders (see Variables) |
| `tip` | tooltip text (optional); its `{data:key|default}` and `{var}` are filled in as a caption's are |

A widget with no `param` keeps a local value (starting at `value`, default 0), so a skin works before any parameter exists.

### Fill

`{ "colour": "#b0b0b0ff" }` fills the rect. `{ "image": "panels/group_box" }` draws the image, with the tile chosen by the widget (buttons: state tile, others: tile 0, or `"tile": n` to force one). A missing `fill` draws nothing.

`"tint": "#406bb3ff"` beside an image colours it: each channel is multiplied by the tint's over the mean lightness of the image's tile 0, so that tile takes the tint's colour where it is as light as on average, its shading and other tiles lighter and darker in proportion (a grey button becomes a coloured one whose lit and hover tiles still read as such). Alpha is the art's. A palette tint may name a `{var}` (`"@op{op}"`), and a `number`'s may name `{value}`, the text the box shows, so a box that picks an operator takes that operator's colour (`"@op{value}"`); both resolve where the widget is drawn.

### Text

```json
"text": { "text": "Rate", "font": "caption_grey", "align": "center", "valign": "middle" }
```

`align` is `left` (default), `center` or `right`; `valign` is `top` (default), `middle` or `bottom`. The literal two characters `\n` in `text` break the line. Text is laid out inside the widget rect shrunk by `pad` `[left, top, right, bottom]` (default 0s).

`"wrap": true` breaks the text into lines at its spaces where the next word would run past the rect (a longer word keeps a line of its own), drawn as a multi-line text is; the rect's bottom still clips it. `"onFont": "<font>"` is the font a button or dropdown draws its text in while it draws lit (any value tile above the first: a radio button's choice, a toggle that is on, a navigation button on its page), so a lit tile darker than the rest can carry white text. A plate uses it while its `onIf` holds.

`"markdown": true` reads a textbox's text as markdown and lays it out wrapped to the rect: a heading (`#` to `######`) in the font `"markdown": {"heading": "<font>"}` names, `**bold**` and `__bold__` in its `"bold"` font (either the text's own when not named), `*italic*` and `_italic_` as plain text (a `*` or `_` inside a word stays), a bullet (`-`, `*` or `+`) as a dot with its lines set in under it, a link as its text, a picture left out, `` `code` `` and a fenced block as they are, a line break as a line break and a blank line as half a line's gap. With `"scroll"` the box scrolls what that lays out. Text drawn in a TrueType font shows Windows-1252's characters past Latin-1 (`•`, `–`, `—`, `‘ ’ “ ”`, `…`, `€`) from its cells 0x80 to 0x9F; any other code point past 255 draws as `?`.

### Types

| Type | Draws | Input | Fields |
|---|---|---|---|
| `plate` | `fill`, then `text` | none | `fill`, `text`, `pad` |
| `button` | `fill.image` tile for the current state (below), then `text` | click | `fill`, `text`, `pad`, `toggle`, `hoverTiles`, `pressedTiles`, `disabledTile`, `press`, `pressOffset`, `action` |
| `dropdown` | as `button` | click opens a native menu; choosing an item sets the value | button fields plus `items`, `captionFromItem` |
| `dial` | `fill`, then tile `round(norm * (tiles-1))` of `image` | drag, double-click resets, wheel | `image`, `fill`, `drag`, `vertical`, `sensitivity`, `fine`, `margin`, `range`, `steps`, `default` |
| `number` | `fill`, then the formatted value as `text` | vertical drag, double-click resets | `fill`, `text` (font and alignment; its `text` is ignored), `pad`, `format`, `range`, `sensitivity` |
| `textbox` | `fill`, then `text` (multi-line if `multiline`), then the cross if `clear` | when `editable` with a `key`: typing | `fill`, `text`, `pad`, `multiline`, `key`, `editable`, `editOn`, `commit`, `clear` |
| `meter` | tile `round(norm * (tiles-1))` of `image`; with no `image`, its `fill` and a bar in `colour`, up from the bottom (`"vertical": false`: from the left) | none | `image`, `range`, `key`, `colour` |
| `plot` | `fill`, then a trace in `line` colour (a flat line when idle) | none | `fill`, `line`, `line2`, `source` |
| `veil` | `fill` | swallows clicks | `fill` |
| `list` | `fill`, `header` text, empty rows | none in version 1 | `fill`, `header`, `rowHeight`, `row` (text style) |
| `tree` | `fill` | none in version 1 | `fill`, `row` |
| `embed` | another view at `rect` (clipped) | forwarded | `view`, `vars` |
| `custom` | `fill` plus a kind-specific overlay | kind-specific | `kind`, `fill`, `params` |

Button state tile: the strip is laid out as groups `[normal][pressed, if pressedTiles][hover, if hoverTiles]` followed by one disabled tile if `disabledTile`. Each group holds `states = (tiles - disabledTile) / (1 + hoverTiles + pressedTiles)` tiles, one per value (so a toggle's groups hold 2). The tile drawn is `min(value, states - 1) + states * group`, where `group` is 1 while pressed (if `pressedTiles`), else `1 + pressedTiles` while hovered (if `hoverTiles`), else 0; or the last tile when disabled and `disabledTile`. The pressed tile shows while the button is held, even if the pointer leaves it. `pressOffset` applies only while pressed with `pressedTiles`.

**Fading states.** An image's `fade` counts in three places:

- a `plate`, between its tile without and with its `onIf` (or its `midi_in` or `modified` source);
- a `button`, between tile 0 and tile 1 of its strip: off and on for a toggle, at rest and held for a button of one value with `pressedTiles`;
- a `piano` with `keyImages`, each key by itself. A note that comes in always takes its key to the second tile before it comes back, however short it is; a key clicked with the mouse turns round from where it is when it's let go.

It changes at once, as without `fade`:

- to any tile after the second, such as a toggle's held, hover and disabled tiles. They count as the first here: a toggle let go from its held tile fades from off to on;
- where the `fill` names a fixed `tile`, and in every other widget, a `dropdown` too;
- when the tile it goes to has not been drawn yet (Drawn elements). The background drawing usually has it ready.

Only the image fades. A caption, its colour and `pressOffset` change at once. Both tiles are mixed as they stand on what lies beneath them, so see-through ones work too.

`toggle`: each act flips the value between 0 and 1, or steps to the next value (wrapping) for a param with more than two values. A button without `toggle` just acts (runs its `action`, and a bound param briefly reads 1 for `momentary`/`repeat`).

`press` says when a button acts: `"down"` (default: acts and toggles on mouse down), `"momentary"` (acts on down and again on release, value returns to 0 on release), `"repeat"` (like momentary and repeats every 100 ms while held after a 400 ms delay), `"up"` (standard push button: acts once on release inside). `pressOffset` `[dx, dy]` shifts the text while pressed.

`action` (buttons only, optional; runs when the button acts):
- `{ "goto": "page_arp", "stack": "pages", "vars": { "op": "b" } }`: set the embed named `stack` (searched from the root view down) to show view `goto` with those `vars`. A button with `goto` draws as on (value 1) while that embed shows that view and every var the button lists has that value (vars it does not list are ignored), and off otherwise, so navigation buttons light up by themselves. `"set": { "op": "3" }` beside it sets skin-wide vars first, as a `set` action would, and the button is on only while they hold those values too: one button that picks something every view shares and opens its page.
- `{ "set": { "timbre": "br" } }`: set skin-wide `vars`. The button draws as on while every listed var has that value.
- `{ "toggle": "about_box" }`: flip `hidden` on the widget with that name (searched in the same view first, then from the root).
- `{ "url": "https://example.com" }`: open in the browser.
- `{ "standalone": "settings" }`: open the standalone app's own audio and MIDI settings window, or with skin.json `"standalone": { "settings": "<view>" }` that view as a modal, filled from the app's setup (see Modals); where that view already shows in a page or as the modal, it opens the app's window, which has the driver's own control panel where the platform has one (an ASIO driver's, on Windows). A menu item with it is listed only in the standalone, so a File menu can carry it in every format. `{ "standalone": "close" }` closes the standalone without asking.
- `{ "modal": "<view>", "data": { "<key>": "<text>" } }`: store the text data first (keys and texts may use `{var}`), then show that view as the modal; `"modal": ""` closes it. See Modals.
- `{ "scale": "menu" }`: open the window scale menu under the widget: the skin's `"scales"`, else 1x to 4x. A right-click on empty space opens nothing, so a skin that wants the scales offers them with this. `{ "scale": 1.5 }` sets that scale (the nearest the skin has) and draws the button as on while it is the window's scale, a radio button per scale. `{ "scale": "next" }` and `{ "scale": "prev" }` step to the next larger or smaller of those scales, wrapping round at either end, the action for zoom shortcuts.
- `{ "sequence": "insert", "prefix": "arp.step.", "index": "{step}", "count": 32 }` (or `"delete"`): treats params named `<prefix><n>.<leaf>` for n = 1..count as a step sequence. Insert moves steps index..count-1 one place up (the last is dropped) and resets step index to its defaults; delete moves steps index+1..count one place down and resets step count. `index` may use `{var}`.
- `{ "sequence": "reset" | "random", "prefix": "arp.step.", "leaf": "on", "count": 32 }`: sets `<prefix><n>.<leaf>` for n = 1..count to its default, or to random valid values (for a step sequencer's rows).
- `{ "presets": "<table>", "key": "env.{op}", "name": "<text key>", "save": true, "columns": 16 }`: a native menu of the preset slots of `data/<table>.json` (kept, once changed, in text data `presets.<table>`), `columns` items per column. Choosing a slot copies its content into text data `key` and its name into text data `name`; with `save` the menu also offers storing the current content and name into a slot.
- `{ "data": { "keyscale.z": "0 -60 0.5|127 67 0.5" } }`: store these strings as text data (keys and texts may use `{var}`), for buttons that restore a shape.
- `{ "midi_map": "remove" }` (or `"reset"`): for the context menu of a `midi_map` list, drop the selected row's assignment (a fixed row's CC goes back to its default), or drop them all and restore `learn.defaults`.
- `{ "file": "open" | "save", "key": "<text key>", "types": { "SysEx": "syx", "Audio": "wav;mp3" }, "title": "...", "name": "<a save's file name>" }`: a native open or save dialog (`name` may hold `{data:<key>|<default>}`, so a processor can start a save in a folder of its own: `"{data:library.dir|}Performance.syx"`); the chosen file's path (UTF-8) is stored as text data under `key` (with `{var}`s), for the product's processor to act on and clear. Cancelling changes nothing. An open with `"multiple": true` lets several files be picked, their paths one a line. A type of `*` is any file (`"All files": "*"`).
- `{ "value": 2 }`: set the bound param to this plain value, a radio button: it draws as on while the param holds that value. With a `goto`, `stack` and optional `vars` as well, it then shows that view there, so a chooser closes itself on a pick.
- `{ "step": 0.01 }`: add this amount to the bound param's plain value (clamped to its range). With `"wrap": true` a step past either bound goes to the other end instead. With `"press": "repeat"` it nudges while held. A `step` button's own tile does not follow the param.

`items` (dropdown): `[ { "label": "Sine", "value": 0 }, { "separator": true }, ... ]`. Choosing an item sets the value to its `value`. With `captionFromItem` the button text shows the chosen label.

`dial` with `"slider": true` draws tile 0 of `image` as a handle moved along the axis instead of picking a tile: vertical `y = top + (h - th) - trunc(norm * (h - th - 1))`, horizontal `x = left + trunc(norm * (w - tw - 1))` (`th`/`tw` = tile size).

`dial` fields: `drag` is `"linear"` (default, relative drag along the axis), `"absolute"` (handle follows the mouse along the axis, minus `margin` pixels at both ends) or `"rotary"` (angle around the centre). `vertical` (default true) picks the axis for linear/absolute. `sensitivity` (default 1.0) scales relative drags: a full range per 200 px at 1.0. `fine` (default 0.1) multiplies it while Shift is held. `range` `[min, max]`, `steps` and `default` apply only when there is no `param` (a bound widget uses the param's range). `"arc": "<colour>"` lights the knob's rim from 0, where the range holds it, else from the minimum, to the value; `arcSweep` (default 270) is the degrees the image's tiles turn through.

`meter` and `number`: `range` `[min, max]` as for dial; a `number` bound to a param keeps what a drag sets inside its `range` (for a readout of part of a wide param), and with `"clampShown": true` it also shows a value outside that range as the nearer end of it. A `number`'s `"valueText"` replaces the formatted value with text: `{ "table": "<data table>", "row": 3, "col": "<param id>", "first": 0 }` shows the table's cell `[row][col]`, where each of `row` and `col` is a fixed index, a param whose value is the index (`{var}`s allowed), or, left out, the widget's own value less `first`; an empty or missing cell shows the plain number. `{ "scale": 0.1, "format": "%.1f" }` shows the value times `scale` instead. Either takes `"alt": { "if": <condition>, "reciprocal": k | "multiply": k, "format": "%.1f" }`, another reading of the same number while the condition holds: `k / x` or `x * k` of the number it shows otherwise (a table cell read as a number, `4.0k` as 4000). Text typed into a `number` with a scaled `valueText` is in the unit shown, the alt reading undone and then the scale; with a table it picks the cell that reads the same, else the one nearest it by number (`-6`, `1200` or `1.2k`), and where no cell is a number it is the plain value. A param whose `labels` are all numbers (`1.0 kHz`) reads typed text the same way. `number` `format` defaults to the param's format. A `number`'s `sensitivity` is in value units per pixel of vertical drag (default: a full range per 200 px), and Shift applies `fine`.

A `plot`'s `line`, `line2` and `glow` are read where it is drawn, so they may name the palette with a `{var}` (`"@op{op}_line"`: the operator the view shows). `plot` field `"draw"`: `"trace"` (default), `"bars"`, `"bars_trace"` or `"centre_bars"`. A trace of a `key`'s values is drawn through them antialiased, `width` (default 1) times the skin's `density` wide, over a line four times as wide in `glow` if that colour is set. With `"key": "<text key>"` (`{var}`s allowed) the values are that text data's numbers, 0..1, up to 256 of them, separated by spaces, and the plot redraws when they change. With no data a trace lies along the bottom row of the rect and bars draw nothing. With `"source": "scope"` the data is what the processor last published with `State::setScope` (up to 256 values, 0..1 the full height): a trace reads the value under each column, bars put one bar per value, centred on its share of the width.

`custom` kinds in version 1: `"pad"` (a handle dragged in 2D; `params: [x, y]`), `"morph_pad"` (the same with a quartered grid), `"envelope"` (its colours are fields, for a skin with a dark display: `grid` the tempo grid lines, default `#c3c3c3ff`; `area` the fill under the curve, `#fbffffa5`; `curve` `#888888ff`; `handle` an unselected point's inside, `#fdfdfdff`; `dots` the loop's dotted segment, `#0c0c0cff`; `"keyscale"` takes the same), `"fx_chain"` and `"spectrum"` (draw `fill` only for now), `"piano"` (a keyboard of `count` keys starting at MIDI note `first`, white and black keys, the pressed key highlighted; without a `fill` it draws only the pressed-key highlight over the key art beneath it). Unknown kinds draw `fill` and ignore input, so a newer skin still opens in an older runtime.

Kinds for synths whose settings are plain params (FSVR's):
- `"stage_env"`: an envelope of stages, its levels and times params. `start` is the level at key on and `points` `[[time, level], ...]` the stages, each a param id (with `{vars}`) or a number; a point's time is how long the stage into it takes. `sustain` is the index of the point held until key off (a dashed marker and a plateau `gap` time units wide, default 25, follow it). `range` `[lo, hi]` spans the levels (default the first level param's range; a range across 0 draws the zero line and fills from it), and `minTime` (default 150) the least time shown across the width. Colours as the envelope's (`grid`, `area`, `curve`, `handle`, `dots`), and the curve styles below. Dragging a point moves its time sideways and its level up and down, Shift finer. With `model` naming a model the product registered (`registerStageModel`, `hollow.h`) the curve is the product's own envelope instead, on a time axis in seconds from key on: the model gets the widget's `inputs` (`{name: param id or number}`) and returns the levels from key on to the sustain point and from key off to the end, and where each of `points` is reached, which is where its handle goes. The key off falls where the longest curve has settled; `minSpan` (seconds, default 0.1) is the least time across the width, `text.font` labels the time grid in a band above the plot, `dbParam` names a param that, while off, shows a dB model as linear amplitude, and `overlay` (`{"var", "values", "param"}`) draws the same model faintly for each other value of the var while its param is on, in `overlayCurve` (default the curve's colour at alpha 60), each with the var at its own value: with `"@op{op}_line/80"` every other operator's envelope is in its own colour. Dragging with a model puts the held point where the pointer is: the level and the time become the values between the params' steps that land it there, found by bisection through the model, which draws the curve at those values, and the params get them rounded; on release the curve is drawn from the params again; a drag is one host gesture per param. A param whose value already lands the point there keeps it, so where several levels draw in one place (on the plot's floor) the level stays; a point taken to where a param's least or greatest value puts it, or past it, gets that value, so a level dragged onto the floor reaches the bottom of its range. The stage after the held point keeps its length: when the level changes it, that stage's time param is solved the same way to make up for it, and gets the whole value that comes nearest (the one it has, on a tie), so the points after the held one move only as far as it moves in time. While a point is held the plot shades where it can go, in `reach` (default the `curve` colour, faint): at each level the times its time param reaches; keeping the next stage's length never closes a level. The handle stops at the edge of it. Where two levels meet, the stage between them has no swing and no length, so there the held point is drawn up to one whole level beside the pointer, where the lengths can be kept, and its level param still gets the pointer's. Near it a line in `levelSteps` (default the `curve` colour, dimmed) runs through each whole value of its level param, across its times, and one in `timeSteps` (default amber) through each whole time, across its levels, so they cross where whole values put the point; a ring in `steps` (default the `handle` colour, dimmed) marks where it and the next point land with the rounded values, when that is not under its handle. `stepsParam` names a param that turns the lines and rings off at its minimum. The model returns vertices (`StageCurve`, `hollow.h`), so it can be cheap enough to ask many times a move. The plot is fitted to its curves, and again when its inputs resolve to other params. The wheel zooms about the pointer, no further out than the fit, Shift+wheel and a drag on empty plot pan, a double-click fits again, and the fitted width stays put while the curves still suit it. `syncParam` names a param that, while on, has the view's `stage_env` widgets naming it share one time axis: fitted to the longest of their curves, and zoomed and panned together. With a model the area fades from `area` at its far edge to `area2` at its base (default `area` at 15 % of its alpha). Without a registered model the widget draws as above.
- `"fseq"`: a formant sequence from `data/<table>.json` (`table`, default `fseqs`), the entry the param named by `fseq` picks: its eight tracks' formant frequencies over time (`layer` `"v"` voiced or `"u"` unvoiced), each segment as opaque as the frame is loud, in `line` (`{n}` in it: the track's number, so each can take its own colour); the pitch in `line2`; the params named by `loop` as dotted markers in `dots`. The height spans the frequencies the sequence's audible frames use. With `"key": "<text key>"` the entry is the text data under that key instead, one entry of the same shape as JSON, for a sequence the processor holds (FSVR's user Fseqs). `"position"` names a param holding the frame playback is at, drawn as a solid line in `cursor` (default `#e8b84bff`); the processor keeps it current.
- `"level_scale"`: a level key scaling curve across the keyboard, from the params named by `breakPoint` (semitones above `breakBase`, default 21), `leftDepth`, `rightDepth` (0..99), `leftCurve` and `rightCurve` (0 -lin, 1 -exp, 2 +exp, 3 +lin), in `line`, with the centre line in `grid` and the break point in `dots`. The shape is drawn, not a chip's table.
- `"matrix_wires"` with `algorithm` (a param id) draws a fixed algorithm's wires instead of amounts: the entry of `data/<table>.json` (`table`, default `algorithms`) at the param's value minus `first` (default 1), `{"mod": [[src, dst], ...], "fb": [src, dst], "out": [carriers]}` with operators 1..8. `number` in place of `algorithm` draws that algorithm always. The wires are unbroken, from each operator box to its destination's edge with an arrow and down into the output bus, so a skin's amount tags go over them in a higher layer. A thumbnail of one: `scale` (default 1) shrinks the whole drawing, `box` (a colour) draws the eight operator boxes itself, numbered in the widget's `text.font` when it has one, for where no operator art sits over the wires, and `boxSize` `[w, h]` sizes the boxes the wires meet (`{n}` in `box`: the box's number, `"@op{n}"` a colour each from the palette; `"wire"`, with `{n}` the same way, colours each operator's lines while it is on, which are otherwise light), in the drawing's units before `scale` (default `[16.67, 13.33]`, the visible box of FSVR's operator art at density 1.5).
- `"key_range"`: a note range on a small keyboard. `low` and `high` (params, MIDI notes), the keys `first` and `count` (default 0 and 128), colours `white`, `black`, `range` (white keys in the range), `rangeBlack`, `gap`, `arrow` (the shift's triangle and label) and `rail` (default `arrow` at 40%). Dragging a key moves the nearer end of the range to it, and on past the other end if the drag goes there: with `low` above `high` the range wraps, every key lit but those between the two (the FS1R's note limit). With `shift` (a param, semitones) a strip over the keys is its slider: a rail under the keys the shift's range reaches from `centre` (default 60, middle C), a tick under it at no shift, and a triangle over the key the centre moves to, labelled `+1`, `-12` and so on in the widget's `text.font` on the side it moved to, but never starting left of `labelLeft` (skin px from the widget's left, default 0: clear of a caption the skin puts there; past it, the label takes the other side). A press on the rail puts the triangle there, a drag slides it, and a double-click there clears the shift; presses on the strip beside the rail fall through to nothing.
- `"picture"`: the PNG file whose path is the text data under its `key`, fitted to the rect: `"fit": "cover"` (the default) fills it and crops the middle, `"contain"` shows it whole and centred. It is decoded and scaled once for its path and size. With no path, or a file that does not decode, a card: `"card": { "colour": "#3a4546ff", "text": "{data:<key>|}", "pad": 10 }` fills the rect with the colour (`#...`, `@name` or `{data:...}`) and draws the text centred and wrapped in the widget's `text` font. It takes no input.
- `"message_box"`: a status message floating over what is under it. The text data under its `key` in its `text.font`, in a box as wide as the text plus `padX` either side (default 12), standing in from the rect's left and bottom by the room its shadow takes (a widget clips what it draws to its rect): rounded by `radius` (default 4), an `edge` line round a `box` fill, over a soft shadow to its lower left. Nothing while the text is empty, and it takes no input, so a click reaches what is under it.
- `"rating"`: a row of stars on its param. The widget's `image` tile numbered by the param's value is drawn centred in its rect; a press lands on star 1 to `steps` (default 5) by where across the image it falls and sets the param to it; a double-click or a right-click sets 0.
- `"eq"`: a parametric EQ and filters over log frequency. `bands`, each `{ "label", "shape" ("lowShelf", "peak", "highShelf", or a filter, below), "colour", "freq", "gain", "q" }`, where each of the last three is a number (fixed) or `{ "param", "range": [min, max], "table", "row", "first" }` (the param's plain value read through that table's cell, `4.0k` as 4000) or `{ "param", "range", "offset", "scale" }` (`(plain + offset) * scale`), or `{ "param", "labels": true }` (the param's own label, `1.0 kHz` as 1000), or `{ "param", "range", "values": [a number per plain value] }`, which is only read (a Q that goes with a type); the range runs in the param's steps. `shape` may instead be `{ "param", "values": [a shape per plain value] }`, so a band follows a Shelving or Peaking choice. `db` (default 15) is the axis's top and bottom, or `[bottom, top]`, `hz` (`[20, 20000]`) its ends. `"scale": true` labels both axes in the text font, in margins of their own at the left and the bottom, with thinner lines at 2 and 5 of each decade. `"select": "<var>"` names a skin-wide var holding the chosen band's label, for number fields that show one band at a time: a press, the wheel or a double-click on a band sets it, the chosen dot is haloed, and a value that names no band is the first. Colours `grid`, `zero`, `curve`, `glow`, `area` (a wash between the curve and 0 dB, clear on the line), `ring` (around the dots, and behind the readout) and `handle` (a band without its own colour). A band's dot drags its frequency across and gain up and down, the wheel steps a peak's Q, and a peak whose `q` is a param has an upright bar each side of its dot, where its bell is half its gain (at the frequency times and over k, where k - 1/k = 1/Q), on its own curve: shown for the band under the pointer, held or chosen, a bar dragged across sets the Q that puts it nearest the pointer and a double-click puts its gain back to 0 dB, each on the band nearest the pointer; the text font draws the band under the pointer or held as its label, frequency, gain and Q. Each band is drawn as the usual analogue shape, or with `"model": "<name>"` as the model the product registered under that name has it (`registerEqModel`, `hollow.h`; it is asked by the param of a band's `gain`, or of a filter's `freq`), and the curve is their sum. The filters are `"lowpass"` and `"highpass"`, with `"order"` 1 (the default) or 2, and `"bandpass"`. One has no `gain`: its dot sits on its curve at the cutoff, across is the cutoff and up and down its Q where `q` is a param, as the wheel is. A cell that is no number (`thru`) is the filter open, flat with its dot at the axis's end; a double-click opens it where its range has such a cell, else sets its Q to 1. `"rate"` on the widget bends the filters near the top as a digital filter at that sample rate bends. `"apart": true` leaves a band out of the sum, for a filter that moves as it plays, its own curve drawn as strong. `select` passes filters by. `"reads"` lists params besides the bands' that a model's curve depends on: a change to one redraws the plot.
- `"taps"`: a delay's taps and repeats over time, a lane a channel. `lanes`, from the top, each `{ "label", "colour" }`; `taps`, each `{ "lane" (its number, from 0, or a list of them), "label", "time", "level" }`; `loops`, the feedback, each `{ "lane", "label", "time", "level", "repeats" }`, where `lane` holds the loop's own bar and `repeats` lists the lanes whose taps it repeats (all, without it; a tap takes two loops at most). A time (ms) or a level (1 is full height) is a number, a value as an `eq` band's, or a list of them, the times added and the levels multiplied. A value may also have `"power"`, which raises `(plain + offset) * scale` to it. A tap may have `"when": { "param", "values": [...] }` (it is there only at those plain values), `"handle": false` (nothing to drag), `"once": true` (no loop repeats it, as the dry sound) and, as a loop may, a `colour` of its own. A bar is as tall as its tap is loud, its repeats fainter in colour; one turned over by negative feedback hangs from the lane's top. A dot dragged across moves the last param of its `time`, up and down the last of its `level`, which the wheel steps; the text font draws the one under the pointer or held as its label, time and level. With `"db": 48` a bar's height is its level in dB, from 48 below at the lane's foot to full at its top, and the readout is in dB. `"model": { "name", "type", "reads" }` draws what the effect itself makes of a click in place of the bars worked out from `taps` and `loops`, once the product has registered that name (`registerClickModel`, `hollow.h`): a lane with `"out"` (0 left, 1 right) shows that output, each bar split into the colours of the lanes whose inputs it came from, with a key in the lane's colour beside its label; a dot stands at its tap's time on what is heard there, and the readout gives that level; a loop's own bar stays. `type` is a param passed to the model and `reads` lists the params that redraw the plot. `"fit": true` in it scales the loudest bar to the lane's height and draws every bar upright, for an effect that changes the sound as well as delaying it. With `"stands"` a tap's dot stands at what is heard and not at its `time`, for an effect whose sounds come at some distance from the times it is set to: `"first"` at the first sound from then on, `"other"` at the first that came in by the other lane's input, `"last"` at the last, which the model is asked for (a call with room for one value and no columns); a drag still moves the `time` param by as much, or for `"last"` in proportion. Its readout is the param's own value, in `"unit"` (ms without it). The axis holds two and a half times the longest time, `"ms"` (100) at least, and stays put during a drag, which moves a dot from where it was taken. `"valueText": { "alt": { "if", "reciprocal", "unit" } }` reads the times as `reciprocal / ms` in that unit while its `if` holds, as a number's does. Colours `grid`, `zero` (time 0) and `ring` as the `eq` kind's.
- `"sweep"`: what an effect's LFO does to the sound over time, a lane an output. `"model": { "name", "type", "reads" }` names a model the product registered (`registerSweepModel`, `hollow.h`), `type` and `reads` as a `taps` plot's; without it the lanes stay empty. `show` is what a lane's height stands for: `"delay"`, from 0 to what the delays need; `"tone"`, from `"hz": [low, high]` (40 to 16000); `"level"`, the loudness as a filled curve, the loudest moment full up; or `"touch"`, the tones as `"tone"`'s while a tone at `"at"` dB (-3) goes in for the first half of the axis and then stops, a line marking where. In all but `"level"` brightness is loudness, down to `"db"` (30) below the loudest. `lanes`, from the top, each `{ "label", "colour", "out" }`, `out` 0 left or 1 right; a colour says which input the sound came in by: the two parts of a level one on the other, elsewhere the two mixed. `freq` (in Hz) and `depth` are values as an `eq` band's, and one dot's, which stands where a cycle ends, as high as the depth. A press anywhere takes it, across for the frequency and up for the depth, and the wheel steps the depth. The axis holds two cycles or a little more and stays put during a drag; without a `freq` there is no dot and the axis is `"ms"` (1000) long; with `"seconds": true` one of a second or longer is labelled in s. A `"touch"` plot has `"release"` (in ms) and `"sense"` in their place, each with a `"label"`: its dot stands the release after the tone stops, as high as the sense, or where the tone stops without a release, and its axis is `"ms"` long or holds two and a half releases. The text font reads the dot's values near it or while it is held, else the time, the delay or tone, and the level under the pointer. `"valueText"` with an `"alt"` reads times another way, as a `taps` plot's. Colours `grid`, `zero`, `ring` and `handle`.
- `"drive"`: what a compressor, gate or distortion makes of a tone. `"model": { "name", "type", "reads" }` names a model the product registered (`registerDriveModel`, `hollow.h`), `type` and `reads` as a `taps` plot's. At the left is the level that comes out for each going in, both over `"db": [low, high]` (-60 to 0), with the line of no change. `"show"` is what stands at the right: `"wave"`, two periods of the tone as it goes in and as it comes out, each drawn full height, at the level under the pointer or else `"at"` (-12); or `"time"`, the gain on the same dB scale after the tone jumps to full level and after it stops, each half labelled with its length. `across` and `up` are params as an `eq` band's, with a `"label"` for the readout, and one dot's: it stands on the curve, at the level `across` reads as where that has `"db": true` (a threshold), else as far along as the param is of its range. A press anywhere takes it, across and up, and the wheel steps `across`. With `"time"`, `"attack"` and `"release"` are params read as ms (a `table` of times), each a dot on its half of the gain at that time: a press in a half takes its dot, across sets the time to the nearest the param can hold, and the wheel over the half steps it. That half's axis holds the time with a quarter more after it, and stays put while a dot is held. The text font reads the dot's values near it or while it is held, else the levels under the pointer. Colours `grid`, `zero` (no change, and the tone going in), `curve`, `wave` (the right plot's line), `ring` and `handle`.
- `"decay"`: how a reverb dies away, a line a tone: how much of it is still to come at each moment, from 0 dB at the start down to `"db"` (60) below. `"model": { "name", "type", "reads" }` names a model the product registered (`registerDecayModel`, `hollow.h`), `type` and `reads` as a `taps` plot's. `tones`, each `{ "hz", "label", "colour" }`, are the lines, named at the top right. `time` (in seconds) and `up` are params as an `eq` band's, with a `"label"` for the readout, and one dot's: it stands at the time, as high as `up` is of its range. A press anywhere takes it, across and up, and the wheel steps `time`. The axis holds the time and a little more and stays put during a drag; with `"seconds": true` one of a second or longer is labelled in s. The text font reads the dot's values near it or while it is held, else the time and each tone's level under the pointer. Colours `grid`, `zero` (the top), `ring` and `handle`.
- `"velocity"`: a velocity range and sense curve, velocity in across and out up. `low`, `high`, `depth` and `offset` (params); out is `depth * in / 64 + (offset - 64) * 2` clamped to 1..127, the FS1R's (and XG's) part velocity sense. Colours `grid` (the out = in diagonal), `area`, `curve`, `handle` and `off` (over the velocities outside the range). The curve's ends are handles: the low end's drags the range's low end across and the offset up and down, the high end's the high end and the depth. Either may pass the other: with `low` above `high` the range wraps, every velocity lit but those between the two, and the curve is drawn either side of that gap.
- These kinds redraw whenever a param their fields name changes, and a `taps`, `sweep`, `drive` or `decay` also when its model, which may take its time (`Answer::Late`, `hollow.h`), has the new picture; until then it shows the last. While something is dragged or a picture is late the window redraws what changed about 60 times a second, and at the tick's 30 otherwise. Their curves are antialiased, as wide as the skin's `density`.
- `stage_env` and `velocity` share a curve style: `width` (default 1, times the skin's `density`), `glow` (a colour for a line four times as wide under the curve, default none), `area2` (the fill's colour at the plot's bottom row, `area` being its colour at the top, so the fill fades; default `area`, flat) and `ring` (a ring around each handle, the screen's colour so the curve parts around it; default none). A handle is a dot in `handle`, haloed in it while dragged.

### Embeds, stacks and variables

An `embed` shows the view named `view` inside its rect, clipped. Any embed can be switched at runtime by a button `goto` whose `stack` names it, which is how pages work: the main view has an embed called `pages`, and each navigation button is a `goto` on it. Adding a page means adding a view file and a button.

`vars` is an object of strings. Inside the embedded view (and further embeds, which inherit and may override them) every `{name}` in a widget's `param` and `text.text` is replaced by the value. `{name:upper}` gives the value in upper case (for captions such as an operator letter). Lookup order: the nearest embed's `vars`, then outer embeds, then the skin-wide `vars` from `skin.json` (as changed by `set` actions). When a `set` action or a `goto` changes a var, every bound widget re-resolves its param and redraws. One operator view can then serve eight operators: `"param": "op.{op}.ratio"` with `vars: { "op": "1" }` .. `{ "op": "8" }`.

The runtime saves the current view and vars of every embed, the visibility of every widget toggled by an action, and the GUI scale in the plugin state, so a session reopens on the same page.

## Data, conditions, scrolling, menus and text

These fields extend the tables above. A runtime that predates them ignores them.

### Internal params and text data

- A param with `"host": false` is saved with the instance and bindable like any other, but hosts never see it (not listed, not automatable; VST2 indices count host params only). Use it for GUI-side state that must persist, such as sequencer steps, wheel positions or the selected envelope point.
- Text data in captions: a `plate`, `button` or `dropdown` caption (and a list cell) may hold `{data:<key>|<default>}`, filled with the text data under that key (`{var}`s allowed) or the default until there is some, redrawn as the data changes (a caption within the runtime's next tick).
- Text data: a `textbox` with `"key": "<key>"` (may contain `{var}`) shows and, when `editable`, edits the string stored under that key in the instance; `"text.text"` is the value shown until one is stored. `custom` kinds that keep shapes (envelopes) store them under their `key` the same way.

### Conditions

- `"showIf"` and `"enableIf"` on any widget: `"fx.reverb.on"` (true while that param is not at its minimum), or `{ "param": "<id>", "equals": 2 }`, `{ "param": "<id>", "notEquals": 0 }`, `{ "param": "<id>", "atLeast": 4 }`, `{ "param": "<id>", "atMost": 8 }` (plain values), `{ "var": "op", "equals": "pitch" }`. An `enableIf` on an `embed` disables everything inside it. `{ "stack": "pages", "view": "page_fseq" }` is true while that embed shows that view (with optional `"vars"` that must match too), for markers that follow the current page. A widget whose `showIf` is false is not drawn and not hit; one whose `enableIf` is false draws disabled and ignores input: with its `disabledTile` if it has one, else at the opacity `skin.json` `"disabled": { "opacity": 0.4 }` gives it over what lies under it (default 1, drawn as when enabled). Both re-evaluate whenever values or vars change. `{var}` placeholders work in the param id.

### Fitting

- An `embed` with `"fit": true` takes the size of the view it shows. At a scale where that view's `fill` image comes out one pixel higher or lower than the view, since each is rounded for itself, the embed takes the image's height, so that no row stays bare and none is cut off (not for an image with `slice`, which fills any height). A root view with `"fit": true` shrinks to the bounding box of its visible widgets, and the editor window resizes with it (through `Editor::Host::resize`), so hiding a keyboard strip makes the window shorter.

### Edit all

- `skin.json` `"editAll": { "param": "<internal param>", "var": "part", "values": ["p1", "p2", "p3", "p4"] }`: while that param is on, an edit to a widget whose param template contains `{part}` writes every one of those values' params, not just the current one, in the same gesture.

### Compound conditions and mirrored params

- Conditions combine: `{ "all": [ <condition>, ... ] }` and `{ "any": [ <condition>, ... ] }`, nestable, anywhere a condition is allowed; `{ "not": <condition> }` holds where its condition does not, so two widgets can share a place by one condition and its opposite.
- `"mirror": ["<param id>", ...]` on any bound widget: every edit also writes the same normalized value to those params (with `{var}` placeholders resolved), inside the same gesture.

### Number drag details

- `number` field `"sensitivityZones": [1, 0.1, 0.01, 0.001, 0.0001]`: the widget is split into that many equal columns left to right, and a drag started in column i moves `zones[i]` value units per pixel (Shift still applies `fine`). Without it `sensitivity` applies everywhere.
- `number` field `"drag": false`: the box does not drag (it may still be editable).

### Number zero text

- `number` field `"zeroText"`: the text shown instead of the formatted value while the value is exactly 0 (for example `""`, so only the artwork behind shows).

### Piano key art

- `piano` field `"keyImages": { "c": "<image>", "d": ..., "e": ..., "f": ..., "g": ..., "a": ..., "b": ..., "black": ..., "top": ..., "low": ... }`: each a two-tile image (normal, pressed). With it, a pressed key is drawn as tile 1 of its image at the key's place (the top C of the range uses `"top"`, and the first key, when it is white, `"low"`: an 88-key board's A0, with no black key beside it), instead of a highlight. With `keyImages` the piano draws every key from its image (tile 0, or tile 1 while pressed) at fixed positions, one octave per 130 px. With `fade` at a key's image the key moves between the two (Fading states).

### Flow and scrolling

- A view with `"flow": "column"` places its widgets top to bottom in file order: each visible widget keeps its `x` and its height, starts where the previous visible one ended (plus `"gap"`, default 0), and hidden widgets take no space. The first visible widget keeps the `y` of the first widget in the file, so a column can start below a heading. The view's height becomes the total.
- An `embed` with `"scroll": { "track": "<image>", "thumb": "<image>", "width": 12 }` scrolls vertically when its view is taller than the rect: the wheel scrolls it, and a scrollbar of that width is drawn at the rect's right edge (the track image stretched to the full height, the thumb sized in proportion and dragged). The scroll position is saved with the GUI state. With `"reveal": true` the first radio button inside it that is on (a `value` action whose param holds its value) is scrolled to the middle after any button's `goto`, `set` or `toggle`, so a chooser opens on the current choice.

### Text entry

- `number` with `"editable": true`: double-click opens an inline editor over the widget (same font, a caret in the text colour, the whole text selected). Enter or clicking elsewhere commits through the param's text parsing (labels, then the number; units are ignored), Escape cancels. Without `editable` a double-click resets to the default as before.
- `textbox` with `"editable": true` and a `key`: double-click edits the text in place, Enter commits (with `multiline`, Ctrl+Enter), Escape cancels.

### Status display

- A `textbox` or `plate` with `"status": true` shows the name and value (`"Name: value"`) of the param under the pointer or being edited, and falls back to its own text 1.5 s after the pointer leaves or the edit ends.

### Menus and tooltips

- `skin.json` may define `"menu": { "font": "<font>", "fill": "#...", "border": "#...", "hoverFill": "#...", "hoverFont": "<font>", "disabledFont": "<font>", "separator": "#...", "rowHeight": 16, "pad": [l, t, r, b], "check": "<image>", "arrow": "<image>" }`. With it, dropdown menus and the scale menu are drawn by the runtime in that style inside the editor window (placed below the widget, or above when it would not fit, and clipped to the window), keyboard navigable (arrows, Enter, Escape); the chosen item is checked. Without it the runtime uses native menus.
- `skin.json` may define `"tooltip": { "font": "<font>", "fill": "#...", "border": "#...", "pad": [l, t, r, b], "delay": 700 }`. A widget's `tip` then shows near the pointer after hovering still for `delay` ms, until the pointer moves off the widget or a button is pressed.

Further `menu` fields:
- `shadow` (colour): a 1 px drop shadow right and below. `hoverBand` (colour or null): after `hoverFill`, a band one text line tall across the inner width behind the hovered text. `separatorHeight` (default 3): a separator row's height, its 1 px line one pixel below its top.
- `place`: `"below"` (default) or `"over"` (the menu's top-left sits on the widget's top-left). Either way the menu slides to stay inside the window.
- `releaseGuard` (ms, default 0): a mouse-up this soon after opening is ignored; a later one over an item chooses it.
- `keys`: `"all"` (default: arrows, Enter, Escape) or `"escape"` (only Escape closes).
- `styles`: named partial overrides of these fields, e.g. `{ "plain": { "fill": "#fff0ffff", "hoverBand": null } }`. A widget picks one with `"menuStyle": "<name>"`, or `"menuStyle": "native"` for a native menu.
- On opening, the item for the current value is highlighted.
- Menu items may also carry: `"items": [...]` (a submenu, opening on hover to the right), `"disabled": true` (shown in the style's `disabledFont`, never highlighted or chosen: a heading), `"check": true` (a toggle item showing a check mark), `"short": "<text>"` (the caption shown by `captionFromItem` instead of the label), `"columnBreak": true` (starts a new column, native menus), `"icon": "<image>"` with `"tile": n` (skinned menus: that tile of the image, drawn where a check mark goes, the labels indented past it), `"key": "f2"` or `["delete", "backspace"]` (chords that choose it while its widget has the focus, below), and `"action": { ... }` (any button action, run when chosen instead of setting the value). A label may use `{data:key|default}`, as a caption may: the text data under key when the menu opens, else the default. A menu shows each item's chord at the right of its row: its own `key`, else that of a `keys` binding running the same action.
- `"menuAt": [x, y]` on a dropdown or a `presets` button: the menu opens with its top-left at that point of the view (for example on a neighbouring name field), instead of relative to the widget.
- Native menus check only `check` items (never the current value), and their column breaks draw no divider line.
- `"context": [items]` on any widget: right-click (on release) opens a menu of those items at the pointer, in the widget's `menuStyle` (default the named style `"plain"` if it exists). A label may use `{var}`, as any menu item's may, so a heading names what the widget shows ("Operator {op}").

### Keyboard shortcuts

- `skin.json` `"keys"`: an array of bindings, each a `"chord"` and any action a button can carry. `[{ "chord": "alt+f", "goto": "page_filter", "stack": "pages" }, { "chord": "shift+1", "set": { "part": "p1" } }, { "chord": "alt+u", "cycle": { "layer": ["v", "u"] } }]`.
- A chord is the modifiers `shift`, `ctrl` and `alt` in any order, then one key: a letter, a digit, or one of `left`, `right`, `up`, `down`, `home`, `end`, `pageup`, `pagedown`, `backspace`, `delete`, `enter`, `escape`, `tab`, `f1` to `f12`, `menu` (a PC keyboard's context menu key), `minus`, `equals`, `period`, `comma`, `space`. `plus` is a synonym for `equals`, the key that types `+` with Shift, and the keypad's minus, plus, decimal point and digits count as the main keys; so Ctrl and the plus key is both `ctrl+equals` and `ctrl+shift+equals`, and a skin binds both. `cmd` is a synonym for `ctrl`, `opt` and `option` for `alt`. A chord naming no key is dropped and the rest of the skin loads.
- **A binding's `"when"`** holds it to where it applies, a condition as a `showIf` gives one: `{ "chord": "space", "when": { "stack": "pages", "view": "page_library" }, "data": { "preview.request": "play" } }` sends its data on Space only while the library page shows. Elsewhere the key is not that binding's: the next binding with the chord may take it, and then the host, so a key a host has a use for (Space, its transport) is taken only where the skin has one.
- Letters and digits match the **physical** key, not the character it types, so `shift+1` works where that types `!` and `alt+f` works on macOS where Option+F types `ƒ`. On macOS `ctrl` is Command, the modifier the runtime already reports as ctrl.
- **A skin with bindings holds the keyboard while its window is up**, so its chords work without clicking the editor first. It consumes only what it has a use for and hands every other key on to the host, so a DAW keeps its own shortcuts. Text entry, an open menu and a modal come first and take **every** key, space included, until they are done, so a chord never fires while a name is being typed or a dialog is up. The focused control (The focus, below) takes only the named keys it has a use for; any other, and every key that types, still reaches the chords and the host. A skin with no `"keys"` behaves as the runtime always did, taking the keyboard only while something in the editor wants it.
- The `cycle` action sets one var to its next listed value, wrapping past the last; a value outside the list goes to the first. It is the action for a shortcut that flips between states no single button sets.
- **Tooltips name the shortcut themselves.** A widget whose action a binding also runs shows the chord after its `tip`, as "The filter (Alt+F)", and shows the chord alone when it has no `tip`, so no binding hides. `goto` matches on view, stack and vars, `set` on the vars it writes, and a `cycle` matches any `set` of one of its values, so every button that reaches a state also names the chord that reaches it. Chords read as ASCII on every platform (`Alt+F`, not `⌥F`), since a skin's fonts hold Latin-1 only.

### The focus

One control at a time has the keyboard and shows it with a ring, one line wide, inside its rect: `skin.json` `"focus": { "outline": "#rrggbbaa" }` is its colour (default a blue, `#3c78d8c0`). The ring is drawn with its control's layer, so a widget on a higher layer over it (a status box, a dialog) covers it, as menus and tooltips do. Its `"groups"` lists the images that draw a group box, for the focus action below.

- **What takes it.** A `list`, a `number` that takes input, a `dial` (not one with a `spring`), a `dropdown` with a `param` (one without is a menu button) and an editable `textbox`. A press on one focuses it, a press on empty space or Escape lets go, and a press on anything else, a button or a custom kind such as the piano, leaves the focus where it is. A `dial` hands the focus to the `number` of its view bound to the same param, so a knob and its value field are one stop and the ring is on the field, where a value is typed.
- **Tab and Shift+Tab** move to the next control and the one before, round the ends, in the order the view lists its widgets, an embed's where the embed stands. Tab moves on from a focused control, or from a field being typed into, which it commits; with nothing focused it stays the host's key. A modal's Tab starts at its first control with nothing focused and never leaves the modal.
- **A text box** Tab reaches has the focus and waits for its first key: one that types starts typing with the text selected, so it replaces it; an arrow, Home, End, Delete, Backspace or Enter starts typing and then does what it does in the text. A press on a text box that opens for typing focuses it too. Enter or Escape, which end the typing, let go.
- **A number or a dial.** Up and Right step it up by one of its param's steps (a hundredth of a continuous one), Down and Left down; ten steps with Shift, or by Page Up and Page Down. Home and End set the least and the greatest value (within a number's `range`), Delete and Backspace the default. Enter opens an editable number for typing, and so does a digit, minus or point, which replaces the value (Shift with a digit stays a chord).
- **A dropdown.** Up and Down set the choice above or below in its menu without opening it, Home and End the first and the last, Delete and Backspace the default, and Enter opens the menu, where the arrows and Enter choose unless the menu style's `keys` is `"escape"`.
- **A list.** Up, Down, Home, End, Page Up and Page Down move the selection among the rows shown, as a click on the row does (a chooser's row sets its params), and keep it in sight. In a `grid` Up and Down move a cell, on into the next column, Left and Right a column, and the Page keys a page of cells. In a list with `picked`, those keys with Shift pick the rows from where the range runs from to the row they reach, choosing none; Ctrl+A (Cmd+A on a Mac) picks every row shown, and Escape lets the picks go before it lets go of the list.
- **An item's `key`** chooses it, as a pick from the menu would, while the menu's widget has the focus: a list's on its selected row, a control with no menu of its own its group box's. The control's own keys come first, then the items', then the skin's bindings; an item's chord may hold Ctrl or Alt.
- **Shift+F10 and the menu key** open the focused control's right-click menu under it, a list's for its selected row (given to the menu's actions as a right-click on the row gives it, `contextRow`). A control with no `context` of its own opens the one of the group box it sits in (`focus.groups`), so a plate that boxes a group can carry the menu of what the group edits; a right-click on the box's empty area opens it too. With no menu to open, the key is the host's.
- **The `focus` action** moves the focus a group or a pane at a time, for a binding: `{ "chord": "alt+period", "focus": "nextGroup" }`, with `"prevGroup"`, `"nextPane"` and `"prevPane"`. It lands on the first control of the group or pane after the focused control's, or before it, round the ends, and with nothing focused on the first or the last. A control's group is the plate around its centre drawn with one of `focus.groups`' images, the smallest when boxes nest, or its view when no such box holds it. Its pane is the embed of the root view it is in. Both follow Tab's order, and inside a modal they stay in it.
- A chord with Ctrl or Alt is never the control's, so the skin's bindings and the host's keep working while a control has the focus.
- **How long it lasts.** The focus drops when its control is hidden or disabled, when its page goes and when the window loses the keyboard. It stays when an embed shows the same view again (the same control of another operator), and returns to its control when a modal over it closes.

### Dropped files

- `skin.json` `"drop"`: an array of rules, each `"types"`, extensions without the dot separated by `;` (any case), or `*` for any file, one with no extension and a folder, and `"key"`, a text data key. `[{ "types": "wav;aif", "key": "audio.import" }, { "types": "*", "key": "patch.import" }]`: rules are tried in order, so a `*` goes last.
- A file dragged onto the window from the system's file manager or a host's browser goes to the key of the first rule naming its extension (or `*`), as the path a `"file": "open"` action picks does, so the product sees a drop exactly as it sees that dialog's choice. Several files dragged at once reach each rule's key together, one path a line, as a `"multiple"` dialog gives them.
- On Windows and macOS the drag shows whether the window takes it (the copy cursor or the no-drop one); on Linux (XDND) the file names are only readable at the drop, so the window takes any file drag and one no rule names does nothing. In a plug-in host, a drag on Linux reaches the editor only when the host passes it on to its plug-in windows; the standalone always takes it.
- Nothing is taken while a modal is open, nor by a modal's own window. A skin with no `"drop"` registers for no drags at all.

### Number and text details

- `number` field `"reset"`: `"default"` (double-click resets to the default when not editable), `"zero"` (resets to 0 when the range holds 0, as a level from 0 to 99 does, else nothing) or `false` (nothing). `dial` takes the same field (default `"default"`).
- `dial` and `number` field `"wheel"`: the fraction of the range one wheel notch moves (0 disables the wheel; default 0.05 for dials, 0 for numbers). A stepped param accumulates the fraction and snaps to the nearest step. Shift multiplies it by `fine`.
- `textbox` field `"editOn": "click"` opens editing on a single click (default `"double"`).
- `textbox` field `"commit": "typing"` stores the text under its `key` at every keystroke, not when the entry ends (default `"enter"`), so whatever shows that key follows the typing. Enter and a click elsewhere still end the entry; Escape ends it and keeps what was typed, which was stored already.
- `textbox` field `"scroll"` (as for embeds and lists) scrolls its text: the lines it wraps to (`"wrap": true`) and breaks at (`\n`), beside a scrollbar of that width at the rect's right edge, shown when they are taller than the rect (`"always": true` to draw it anyway). The wheel scrolls it a line a notch (`"wheelRows"` lines), the thumb drags, a press on the track pages; another text starts from its top.
- `textbox` field `"empty"`: what the box shows while it holds no text and none is typed (`"{data:item.author.hint}"`, or plain text). It is never typed over nor stored.
- `textbox` field `"clear": true` draws a cross in the square at the box's right end, as wide as the box is tall, while there is text; a press on it empties the text, stores that and leaves the box open for typing. The text stays clear of the square, whatever the right padding. Draw the box wide enough for the cross; it takes the text's colour and has no artwork.
- Caret and selection colours per font: `skin.json` `"fonts": { "<font>": { "caret": "#...", "selection": "#..." } }`; the caret blinks every 600 ms.

### Runtime values

- `"source"` on a `textbox`, `plate` or `button` shows a value the runtime knows: `"cpu"` (the audio thread's load in percent, as a number through the widget's `format`, e.g. `"%3d%%"`), `"midi_in"` (tile 1 for 200 ms after any incoming MIDI), `"modified"` (tile 1 while the state differs from the last load or save), `"voices"` (the processor's voice count, if it reports one), `"scale"` (the window scale as text, `1x` to `4x`).
- `"source"` on a `meter`: `"level_l"` or `"level_r"`, the output's peak level on that channel as the format layer measures every block, shown -60 to 0 dB over the meter's range and falling about 54 dB a second.
- `"key"` on a `meter`: its level is that text data's number, 0..1, drawn as it is (a processor publishes `live.` data, so it is never saved). A meter with no `image` draws it as a bar in `"colour"`, a palette name with `{vars}` allowed (`"@op{op}"`).
- A `list` with `dataRows` redraws whenever the text data its rows come from changes, so a processor can fill a list after it is shown.
- Text data under a key that starts `live.` is a processor's display data (a plot's points): it is never saved with the instance, and setting it never marks the instance modified.
- A `matrix_op` box with a `text.font` draws its `letter` over its art, centred on its ink, so the art needs no number in it. With `"tint"` (a colour, as a fill's) the box is its art in that colour, and the selected one keeps it rather than taking the selected tile: a ring in `"ring"` (default `#e8f3efff`), a line width outside the art's opaque bounds, marks it. With `"key"` the text data's number, 0..1, lights the box from the bottom of its art up: the art again, in `"lit"` (default the tint half as bright again), under the ring and the letter.
- `list` field `"source": "midi_map"`: rows are the MIDI learn assignments (below).

### Modals

- The root view gets two widgets at load: a `veil` over the whole window and an `embed` above it, both last in layer 7 and hidden. The text data `hollow.modal` names the view the embed shows, centred, with the veil behind it; `""` or an unknown view hides both. A `modal` action sets it, and so can a processor, from any thread. A modal the window cannot hold with a margin of 16 around it (a fitted root shrunk to a bar) opens in a window of its own where the platform has one (`platformPopup`: Windows, a frameless window with a drop shadow, owned by the editor's top-level window and centred over the editor, never above its top), while the editor keeps its size under the veil; the modal's view draws its own title and close box, and closing that window (Alt+F4) closes the modal as Escape does. Its GUI is a second `Gui` of the modal's view with the editor's skin, scale and vars, which never writes the session's GUI state. Where the platform has no such window (macOS and Linux for now) the editor grows to hold the modal and shrinks back when it closes. A modal takes the keyboard, and Escape closes it. A new editor window starts with none, and the embed is not saved with the GUI state.
- A modal's view may name `"enter": "<button>"`, the button Enter presses (when it shows and takes input): with nothing focused, on a focused control that has no use for Enter, and after Enter ends typing into a one-line field, which it stores first. Escape closes the modal, from a focused control too, as its Cancel would; while a field is typed into, Escape abandons the typing first.
- And `"focus": "<widget>"`: the control that has the keyboard when the modal opens. A text box focused so waits for its first key, which replaces its text, so it reads the text no sooner than that.
- skin.json `"modal": { "veil": "#rrggbbaa" }`: the veil's colour (default `#00000080`).
- skin.json `"close": { "modal": "<view>", "if": <condition> }`: in the standalone (Windows), closing its window while the condition holds opens that modal instead. `{ "standalone": "close" }` then closes it without asking, as does a processor's text data `hollow.close` set to `"1"`.
- skin.json `"standalone": { "settings": "<view>" }`: the modal `{ "standalone": "settings" }` opens, or a view a page embeds: whenever that view comes into sight, as the modal or in an embed, the runtime reads the app's audio and MIDI setup (clap-wrapper's standalone extension, through `Editor::Host::devices`) into text data and params, and keeps them in step while it shows, reading again every second: for each of `api`, `output`, `input`, `rate` and `buffer`, the lines of `standalone.<list>.items` and the chosen line's index in the param `standalone.<list>` (a dropdown with `itemsData`), the input's first line `None`; `standalone.midi.items` lines are `name` then a tab and `1` for an open input or `0`. Setting a param changes that choice in the app, setting `standalone.midi` to 1 + a row flips that input, and everything is read again. The skin declares the params (`host: false`).
- skin.json `"standalone": { "icon": "<image>" }`: the app window's icon where the platform takes one from the skin. On Linux the standalone's top window gets it as `_NET_WM_ICON` (128 px is plenty), with WM_CLASS set to the product id either way, so a dock matches the window to the installer's menu entry and shows the icon without one.
- The skin var `standalone` is `"1"` in the standalone and `"0"` elsewhere, for widgets only the app has. The processor learns the same from text data `live.standalone`, `"1"` in the standalone, which the format layer sets before it creates the processor.

### Lists

- `list` field `"contextRow": "<text key>"`: a right-click on a row stores the row's index and its cells, tab-separated, under that key before the list's `context` menu opens; a right-click off the rows opens nothing. The row lights, in place of the list's selection, until its menu and any modal it opened close, and `{cell:n}` in a menu item's label is the row's n-th cell (from 1), so the menu names the row. A column's `"tileCell": true` draws its image's tile numbered by the cell (`"0"`, `"1"`), a lamp per row. A column's `"lookup": "<text key>"` makes its cell the number that key gives the row's first cell, on lines `first<TAB>number`, `"0"` for a row it does not name; the text filter does not search that cell. `"min": "<param>"` then leaves out the rows whose cell is under the param's value. `"click": "<text key>"` with `"steps": n` makes a press on the cell's image write `first<TAB>step<TAB>count` under that key, step 1 to n by where across the image it lands, instead of choosing the row, and the second press of a double-click step 0; count is new with every press, so the reader acts on a value it has not seen and never has to clear the key. The list repaints when a `lookup` key's data or a `min` param changes, and starts again from the top when a `min` does, or when the text under the list's `"view": "<text key>"` does, which names what the list shows. A rating column is a six-tile image of five stars with all three.
- `dropdown` field `"itemsData": "<text key>"`: its items are that text data's lines, valued 0, 1, 2 ... in order, for choices only the product knows. A line `-` is a separator and `#Text` a heading, neither of them counted; `Group>Label` puts the line in submenu `Group` (`A>B>Label` nests), and `Label<TAB>key=text` is a command that, chosen, stores `text` as text data `key` and is not counted either, so the keys that step a dropdown through its choices never run one. A label that comes from outside goes through `menuLine` (`core.h`), which keeps it one plain choice. `"perColumn": n` beside it lays a menu or submenu longer than n items out in as few columns as hold n each, the items shared evenly between them, for a list too long for one column.
- A `list` with a `param` is a chooser: clicking row `i` sets the param to `values[i]` (or `first + i`, `first` default 0) and every param its `"set"` names (`{ "<param id>": <plain value> }`, `{var}` allowed, or an array of one value per row) to its value, in one gesture; the selected row is the one whose value and `set` values the params hold, and none while they hold others. A browser column of voices from several banks is a list whose `set` gives each row's bank.
- `list` field `"filter"`: a template for the text a row must hold, as `"{data:browse.filter}"` (a text data key, empty until there is some) or `"{search}"` (a skin var); the two mix. A row shows when the filter, whatever the case of its ASCII letters, is part of any one of its cells, so `B028` finds the code column and `zap` the name; an empty filter shows them all. A list is always the rows it is given, the filter only leaves some out: the selected row, the lit row, the row a right-click names (`contextRow` counts rows as if nothing were left out) and what a click sets are the same, and a selected row the filter hides is lit again when it lets it back. When the filter changes the list scrolls back to the top, to the selected row if the filter leaves it. Pair it with a `textbox` that has `"commit": "typing"`, and `"clear": true` for the cross.
- `list` fields: `"columns": [{ "width": 33, "align": "right", "edit": "int" }, { "width": 196 }, { "width": 20, "image": "<image>" }]` (an `image` column draws that image centred in each row whose cell is not empty, its tile 1 on the selected row when it has two, instead of the text), `"colGap"`, `"rowHeight"`, `"rowGap"`, `"gapFill"` (colour behind the rows, showing in the gaps), `"rowFill"`, `"selectFill"`, `"selectRow"` (the selected row's text style, for a text that reads on `selectFill`), `"valign"`, `"scroll"` (as for embeds, plus `"always": true` to draw the scrollbar even when not needed), `"rows"` (static rows, arrays of cell strings; a cell `"{data:<key>|<default>}"` shows the text data under that key, `{var}`s allowed, or the default until there is some), `"dataRows": { "key": "<text key>", "row": ["U{n}", "{1}", "{2}"], "param": "<id>", "first": 0, "set": { "<id>": 0 } }` (after the static rows, a row for each line of the text data under `key`, as many as there are: `{1}`, `{2}` ... are the line's tab-separated fields and `{n}` its number from 1; in a bound list a press sets `param`, else the list's, to `first` plus the row's index among them, with `set`), and the row text style in `"row"`, and `"wheelRows"` (rows a wheel notch scrolls, default 1). `"click": "<text key>"` makes the rows act as buttons: a press on a row writes its first cell, a tab, 1, a tab and a count new with every press to that key, and chooses no row, so a list of switches (a filter column) is the product's to draw and answer. `"rowFont": { "cell": 6, "fonts": { "h": "<font>", "dim": "<font>" } }` draws each row in the font its cell names (`{6}`, from 1 as in `dataRows`), the row's own font where it names none; a column's `"font"` sets its cells' font under that (the selected row keeps `selectRow`'s in every cell), and a column of `"width": 0` keeps its cell for such a use without drawing it. `"grid": { "cell": [152, 44], "gap": 3 }` lays the rows out as cells of that size, that far apart, down each column and then the next, as many columns as fit in the list's width less its scroll bar's (shown or not), each as long as the list is tall, or longer and scrolled when that leaves rows over; a column shows in a grid's cell where its `"at": [x, y, w, h]` puts it, and one without does not, so a cell holds a name over its category with a star in a corner. With `"param": "<id>"` it is a grid only while that param is on, else a list, whose columns take their widths. Height, presses, a right-click's row, the selection's reveal and the wheel (`wheelRows` then counts lines) follow the cells; `"edit": "int"` is for lists that are no grid. Rows fill down to the bottom even when empty (a grid's empty cells are left bare). The rows are read from their text data once and kept until that text, a `lookup` key's text, a `min` param, the filter or a static row's `{data:}` changes, so a list of thousands of rows scrolls as one of ten does. A click selects a row; double-click on an `"edit": "int"` cell edits it; Delete removes a selected row of a `source` list.

- `list` fields `"picked": "<text key>"` and `"pickFill": "#rrggbbaa"`: rows picked besides the one chosen, as in a file list. Ctrl+click (Cmd+click on a Mac) picks a row or lets it go, the chosen row the first pick when there are none; Shift+click picks the rows from the one last pressed (else the chosen one) to it, and Ctrl+Shift+click adds them to the picks; neither chooses a row, so a list of presets loads none. A plain click chooses its row and lets every pick go. The keys are the focus's (above). The picks are the text data under the key, a line for each picked row's first cell in the list's order, so the product reads them, and writing that key picks those rows; they are drawn in `pickFill`, the chosen row in `selectFill` over it. A right-click off the picks lets them go, as a click would; on one of two or more, `{picked:A|B}` in the menu's labels reads A, a `#` in it the number of picks, and B otherwise (`"{picked:# patches|{cell:4}}"` heads the menu with "3 patches" or the row's name), so the menu says it is for them all. `{sum:n|one|many}` is cell n added up over the row or the picks, reading `one` when it comes to 1 and `many` otherwise, a `#` in it the sum, and nothing at 0, which leaves an `optional` item out (`"{sum:10|Analyse 1 New Sound|Analyse # New Sounds}"`).
- Menu items (a dropdown's, a context menu's) take a `"showIf"` condition as widgets do: an item is left out while it does not hold (`"showIf": "analyse.on"`, `"showIf": {"param": "analyse.on", "equals": 0}`), and a context menu's `"key"` chords with it. A separator left beside another, or at either end, by items left out is not drawn.
- `list` field `"empty"`: what the list says, centred on its third row in the `row` style, while it has no rows or the filter keeps none (`"{data:browse.empty}"`, or plain text).
- `list` column fields `"selectFont"` (its cells' font on the selected row, in place of `"selectRow"`'s) and `"hideZero": true` (an image column draws nothing, and its `"click"` takes no press, where the cell is 0: a star only on the rows that have one).
- `list` field `"rowTip"`: the tooltip over a row, a template of its cells (`"{cell:4}"`) and `{data:}`; off the rows, or where it comes out empty, the list's own `tip`. The tip shows again, after the delay, when the pointer moves to another row. It may have several lines (`"{cell:4}\n{cell:5}"`); one its cells leave empty is left out. A `"grid"`'s own `"rowTip"` is the tooltip over its cells instead.

- `list` field `"tree": { "cell": 2, "spaces": 2, "indent": 14, "image": "<image>", "tiles": [5, 6] }`: the rows nest by the spaces that lead their cell `cell` (from 1), `spaces` of them a level, and a row with deeper rows after it holds them. Those rows are folded until it is opened: every one starts folded, and when the list's param chooses a row inside a folded one (a load, a session), the rows over it open to show it. The cell draws `indent` px a level in, the image's tile `tiles[0]` (folded) or `tiles[1]` (open) on a row that holds others (`tiles[2]` and `tiles[3]` on the selected row, when given), then its text without the spaces. A press on the tile opens or folds the row without choosing it, and so does a double-click on the row; Right opens the chosen row (on an open one it goes to its first row), Left folds it (on a row inside another it goes to that one). A filter shows every row it keeps, folded or not, and folds nothing. The opened rows are the view's, kept while it is shown, by their text and their parents'.
- `list` field `"chosen": "<text key>"`: a row the user chooses, with a press or a key (not a param that moved, which a session or the processor may have moved), writes `"<the value the row set its param to>\t<count>"` there, after setting its params; the count makes the same row chosen again news too.
- `list` field `"drag": "<label>"`: a press on a row and 4 px of movement drag it, or every pick when it is one of two or more (`picked`), with a ghost by the pointer captioned by the label (`{cell:n}`, `{picked:A|B}`, as a context menu's). Its `"dragFixed": n` names a cell (from 1) that holds text on a row that cannot move: when every row dragged is one, Shift counts for nothing, in the drop's labels (`{shift:A|B}`) and in what the drop writes (`copy`). A press on such a pick chooses its row at the release, if no drag came first, so a drag keeps the picks; a press on any other row chooses it at once, as always. Escape in a drag drops nothing.
- `"drop": { "key": "<text key>", "cell": 7, "id": "s:1", "label": "Star", "action": {...} }`: where a drag of rows may land. On a `list`, a row takes it when its cell `cell` (from 1) holds text, which the ghost shows under its caption (`{shift:A|B}` reads A while Shift is held); text starting with `!` refuses the drop, the rest saying why, and text starting with `+` takes it and runs `action` after (a modal that asks for a name, say). Any other widget takes every drop, as `id`, the ghost showing `label` (`{data:}` allowed); on a list, `id` (`{cell:n}`) names the row by another cell than its first, as a list whose first column is a `lookup` needs. What it would land on is outlined in the focus colour. The ghost is a box in the `tooltip` style (in the menus' font where the skin has native tooltips). The drop writes `<the row's first cell, its id, or the widget's id>\t<copy|move>\t<count>\t<the dragged rows' first cells, a comma between>\t<the row's number from 0, -1 for a widget>` to the key: `move` when Shift is held at the release, `copy` otherwise, and the count new with every drop, so the product acts on a value it has not seen.
- A context menu item's `"optional": true` leaves it out when a `{cell:}` or `{picked:}` in its label comes out empty (`"{picked:|Rename}"` is for one row alone), and `{cell:n.k}` is the k-th of the `|`-separated parts of cell n, over the row right-clicked and then the other picks, each part once: eight items `"Remove \"{cell:8.1}\""` to `{cell:8.8}` list what the rows hold, as many as they hold.

### MIDI in and MIDI learn

- The piano marks keys held by incoming MIDI as pressed, each from its note on to its note off. A sustain pedal is not followed: a keyboard showing every key played since the pedal went down says nothing about what is being played. Its fields: `"velocity"` (a fixed velocity; without it the height on the key decides), `"glide": false` (dragging across keys does not retrigger).
- A dial with `"midi"` also shows incoming MIDI of that kind (pitch bend, CC n): dragging and incoming messages move the same value.
- MIDI learn: while the internal param named by `skin.json` `"learn": { "param": "gui.midi_learn", "outline": "#ff000099" }` is on, clicking a widget with a host `param` makes it the learn target (drawn with a 1 px outline in that colour on its rect); the next incoming CC is assigned to that param. Assignments are saved with the instance; an assigned CC moves its param. `learn.defaults` (`{ "7": "master.volume", ... }`, CC number to param id) are the assignments a fresh instance starts with. A `"source": "midi_map"` list shows them (`cc | param name`), then its `"fixed"` rows unless already listed: `{ "param": "<id>" }` (that param's assigned CC, or -1) and `{ "label": "<text>", "ccParam": "<internal param>" }` (a row whose CC cell shows and edits that param), its CC cells editable, and its `context` items may use the actions `{ "midi_map": "remove" }` and `{ "midi_map": "reset" }`.

### Animated flow

- A flow view with `"animate": <px per frame>` grows a widget that becomes visible from 0 to its height (and shrinks one before it hides) by that many pixels per 30 Hz frame, moving what follows with it. An embed's `scroll` with `"follow": true` keeps the growing widget in view.

### MIDI from the GUI

- `custom` kind `"piano"` sends note on (velocity from the click's height on the key, higher on the key = softer) and note off to the plug-in's processor, and highlights the held key.
- A `dial` with `"midi": "bend"` sends 14-bit pitch bend (normalized 0.5 = centre), `"midi": "cc<n>"` sends controller `n` (0..127 over the dial's range); `"spring": <normalized>` returns the dial there on release (a pitch wheel springs to 0.5). Such a dial usually has no param, or a `host: false` one.

## Drawn elements

An image can be described instead of painted. `art/<image name>.json` says which shapes an element is made of, how high they stand, what they are made of and which light falls on them, and the runtime draws it at the resolution of each scale, each state or frame when it is first shown. A view names it like any other image: `art/buttons/round.json` is `"fill": { "image": "buttons/round" }`. It needs no PNG and no entry in `skin.json`.

| File | What it holds |
|---|---|
| `art/<image name>.json` | one element, in all its states |
| `art/parts/<name>.json` | parts that several elements share |
| `art/materials.json` | the materials that all of them may use, by name |
| `art/lights.json` | the lights, by name |

Where an image has both an `art/` file and PNGs, the drawing is used, and the PNGs are not embedded in the plug-in. An image without an `art/` file is read from its PNG as before. Of a drawn image's `skin.json` entry only `passes`, `fade` and `surface` count, and `surface` is false unless it says otherwise.

**Units.** Lengths are pixels at 1x and may have decimals. x runs to the right and y down. Heights are in the same pixels, measured up from the sheet the element lies on: the sheet is 0, a raised button is above it and the floor of a well below. Angles are in degrees, clockwise, and 0 points to the top. The same file has to work at any size, one the skin lists in `scales` or not, so no value in it is fitted to one scale.

**Colours** are `"#rrggbb"`, a palette colour `"@name"`, or `[r, g, b]` in linear light, where 1 is full and more than 1 is allowed. Alpha in a colour is ignored; see-through is `opacity`.

### An element

```json
{
  "size": [68, 68],
  "light": "studio",
  "values": { "top": 5 },
  "states": [ {}, { "top": 2 } ],
  "parts": [ { "circle": [34, 34, 12], "height": "$top", "bevel": 1.5, "material": "cap" } ]
}
```

| Field | Meaning | Left out |
|---|---|---|
| `size` | `[width, height]` of one tile | an error |
| `parts` | the parts, drawn in order (below) | an error |
| `light` | a name from `art/lights.json` | no light: everything is black but materials that glow |
| `view` | `[x, y]`: the point of the parts' coordinates that lies in the tile's top left corner | `[0, 0]` |
| `stretch` | `[x, y, width, height]`: the piece of the drawing that fills the tile exactly (below) | drawn at the plain scale |
| `values` | named values with their defaults | none |
| `materials` | materials of this file's own, by name (see Materials) | none |
| `states` | a list with one entry for each tile, saying which values differ there | one tile |
| `frames` | tiles whose values run evenly from one end to the other | one tile |
| `axis` | `"y"` stacks the tiles, `"x"` puts them side by side | `"y"` |
| `slice` | `[top, right, bottom, left]`, the nine-slice bands (see `skin.json`), at 1x | not sliced |
| `recolour` | one colour for the whole finished tile, shadows too, while every pixel keeps its opacity: `#rrggbb`, `@name`, `[r, g, b]` or `"none"`. As `"$value"` a state can set it | `"none"` |

Whatever reaches past the tile is cut off, shadows too. A shadow reaches about three times the height of what throws it, to every side, and in `studio`, whose second lamp stands low, a little over four times. Leave that much room and a pixel or two more round a raised part: 20 px in `pot` round one that is 6 high. With less, the tile cuts the shadow off in a straight line. Close to the part it is strongest on the side away from the lamp, which is below it in both ready lights. Far out it is faint and nearly even, in `studio` a little stronger towards the top left. A light with a low lamp throws it farther.

An outline is softened over about a pixel, half of it inside the shape. An element that has to be solid up to its tile's edge, such as a background, therefore needs a ground that reaches past the tile: `"rect": [-2, -2, 104, 104]` for a tile of 100 by 100. One that ends at the tile's edge leaves the outermost pixels see-through.

**Stretch.** A tile has whole pixels, so at some scales it is a little larger or smaller than `size` times the scale, and the drawing then ends short of its edge or is cut off there. With `stretch` that piece of the drawing, in the parts' own coordinates, fills the tile exactly at every scale, across and down each for itself, while `size` and `view` still say which pixels the tile has. Only places move, the width and height of a `rect` and of a `fit` among them: radii, bevels, heights, the width of a line, shadows, textures and noise stay as they are, and a turned part is stretched before it is turned, so it keeps its shape.

**Values.** `"$top"` anywhere in a part, also inside a list, stands for the value `top`: a number, a material's name, `true` or `false`, or a list. A value has to be named in `values` before a state, a frame or a part uses it. Two exceptions: `radius` takes no whole list from a value, though its four numbers may each be one, and materials and lights use no values.

**States.** Each entry of `states` is a tile. `{}` is a tile with every value at its default. The order is the one the widget reads: a button with `"pressedTiles": true` takes the tile at rest and then the held one, a toggle takes off and then on, and the other layouts are under Types (Button state tile).

**Frames** are for an image that moves, a dial or a meter: `"frames": { "count": 128, "set": { "turn": [-135, 135] } }` makes 128 tiles and runs `turn` from -135 in the first to 135 in the last. A longer list is spread evenly over the frames and read between its entries, which gives a curve. Frames run numbers only, up to 1024 of them. An element has `states` or `frames`, not both.

### A part

A part is an outline with a height. Each has exactly one of these:

| Field | Outline |
|---|---|
| `rect` `[x, y, width, height]` | a rectangle. `radius` rounds the corners: one number, or four from the top left clockwise (default 0). `sides` is under Edges |
| `circle` `[x, y, radius]` | a circle round that point |
| `line` `[[x, y], ...]` | a line through the points, `width` px wide (default 1), with round ends. It closes when the last point repeats the first |
| `polygon` `[[x, y], ...]` | a closed shape through three points or more. `radius`, one number, rounds every corner |
| `path` `"M0 0L..."` | an SVG path (all its commands), filled, with holes where it overlaps itself. `fit` `[x, y, width, height]` is required: the path is scaled to fit in there, keeping its proportions, and centred |
| `parts` `[...]` | a group: parts that are placed, turned, repeated and shown together |
| `use` `"name"` | the parts of `art/parts/<name>.json`, placed like a group. `set` `{ "value": ... }` gives values to that file |

A shared file is `{ "values": {...}, "materials": {...}, "parts": [...] }`, of which only `parts` is needed. It sees only its own values, so pass on what it needs: `{ "use": "cap", "set": { "top": "$top" } }`.

These fields place a part, a group or a `use`:

| Field | Meaning | Left out |
|---|---|---|
| `turn` | degrees it is turned. The light stays where it is | 0 |
| `about` | `[x, y]`: the point it turns round, only together with `turn`. Give the part's own middle to turn it on the spot | `[0, 0]`, the corner of the coordinates |
| `scale` | how many times its stated size it is drawn, measured from the corner of the coordinates: places, widths, heights, `about` and `step` alike, and all that is in a group. `{ "use": "dial", "scale": 0.5 }` draws a shared dial at half its size. Textures and the softness of edges stay as they are | 1 |
| `repeat` | `{ "count": [across, down], "step": [dx, dy] }` for a grid, or `{ "count": n, "turn": degrees, "about": [x, y] }` for a ring, each copy turned that much farther | one copy |
| `only` | `[first, last]`: only these copies are shown, counted from 0, along each row first | all |
| `skip` | `[first, last]`: these copies are left out | none |
| `show` | `true` or `false` | `true` |

To move a group from one state to the next, repeat it at both places and let each state show one of the copies. Here a handle and its mark jump 22 px to the right:

```json
{
  "size": [92, 62],
  "light": "studio",
  "values": { "at": [0, 0] },
  "states": [ {}, { "at": [1, 1] } ],
  "parts": [
    {
      "repeat": { "count": [2, 1], "step": [22, 0] },
      "only": "$at",
      "parts": [
        { "rect": [24, 24, 22, 16], "radius": 4, "height": 5, "bevel": 2, "material": "cap" },
        { "circle": [35, 32, 2], "height": 5, "material": "tick" }
      ]
    }
  ]
}
```

The remaining fields, on heights and looks, belong on the shapes. On a group or a `use` they are a mistake.

### Order, and when a cut shows

Parts are drawn in the order they are written, and there are two kinds:

- **A part that rises or stays level covers what is under it**, whatever the heights are. Write what lies lowest first.
- **A part whose last height is below its first is a cut.** It shows only where it goes deeper than what is already there, and leaves the rest alone. So two wells that overlap join into one, and a cut has to come after the part it is cut into.

A cut starts at the height of the surface it is cut into. A groove 2 px deep in a button whose top is at 6 runs from 6 to 4: `"edge": [[0, 6], [1, 4]]`. Written from 0 to -2 it would go right through the button and 2 px into the sheet, and written from 6 to 4 beside the button it would not show at all, because the sheet there is lower already. Bare ground, where nothing is drawn yet, counts as height 0.

A cut throws no shadow. Its rim shades its walls and floor by itself, more the deeper and narrower it is.

### Heights and edges

The usual part needs two fields:

- `height` (default 0): how high its top lies.
- `bevel` (default 0): how wide its sloping edge is.

`"height": 4, "bevel": 1.5` stands 4 px high, with straight sides up to 2.5 and a slope of 45 degrees from there to the top. A height below 0 is a cut into the sheet: `"height": -6` is a well 6 px deep with upright walls. With a bevel its walls slope all the way from 0 to the floor over that width, so `"height": -6, "bevel": 6` has walls at 45 degrees and `"bevel": 2` steep ones.

For any other shape give the profile yourself, with `edge` in place of `height` and `bevel`. It is a list of `[px inside the outline, height]`, from the outline inwards. The last height goes on to the middle. Two entries at the same place are an upright step. This is `"edge": [[0, 0], [0, 2], [3, 5]]` on a part 14 px wide, seen from the side:

```
height
  5           __________
            /            \
  3        /              \
  2       |                |
          |                |
  0  _____|                |_____   sheet
          0  3          3  0        px inside the outline
```

An `edge` may also have a single entry. `"edge": [[0, -3]]` is a level plate at that height, without an edge, and it covers what is there. That is how a flat mark lies on the floor of a well 3 px deep. `"height": -3` would not show there: it is a cut, and the floor is as deep already.

- `smooth` (default false): `true` rounds the profile. It bends evenly from entry to entry and arrives level at the last one, so `[[0, 0], [5, 5]]` becomes a quarter of a round. Steps stay sharp.
- `sides` `[top, right, bottom, left]` (default all 1; only on a `rect`): how wide the edge is on each side, as a multiple of the profile's. 2 makes that side's slope twice as wide, and 0 leaves the side open: it has no edge there and the top runs straight out, like a tab at its foot.
- `tilt` `[across, down]` (default `[0, 0]`; only on a cut): its rim lies on a slope. All its heights rise by so many px for each px to the right and down, in the part's own coordinates; at the middle of the part they are as written. For a groove in a surface that leans or bends, whose one rim lies higher than the other: `{ "rect": [20, 0, 14, 30], "sides": [0, 1, 0, 1], "edge": [[0, -3], [7, -10]], "tilt": [0.3, 0] }` has its left rim at -5.1 and its right one at -0.9.
- `mirrors` (default false; only on a cut): its walls show each other. Without it they give back the light's `bounce` of what the rim keeps out, in one even tone; with it each point shows what the wall opposite sends its way, as a polished groove does, and `bounce` is the share of that: `{ "rect": [0, 10, 60, 20], "sides": [1, 0, 1, 0], "edge": [[0, 0], [10, -10]], "mirrors": true }`. Drawing it takes longer.

A slope looks lighter or darker by the way it faces: under both ready lights edges that lean to the top of the window are lighter and those that lean to the bottom darker. A cut's far wall leans the other way, so a well has a dark top wall and a light bottom one. That is what makes a part look raised or sunk.

### Looks

| Field | Meaning | Left out |
|---|---|---|
| `material` | a material's name (see Materials) | a cut shows what it is cut into, only lit as its walls and floor are; any other part shows nothing but its shadow |
| `edges` | a list of materials for the profile's stretches, from the outline inwards, where they differ from `material`. An upright step is not a stretch. At most 7; `null` is a stretch without a material | all in `material` |
| `shadow` | how strong a shadow it throws on what is drawn before it: 1 as the light gives it, 0 none; or gradients, by place | 1 |
| `opacity` | 0 (clear) to 1 (solid), or gradients | 1 |
| `blend` | `{ "material": "name", "by": gradients }`: a second material laid over the first, as strongly as the gradients say. Both fields are needed | none |
| `tone` | `[top, right, bottom, left]`: a factor on the brightness of the slopes that lean each way, for a last correction by eye | all 1 |

Only a part above the sheet throws a shadow. On an empty ground the shadow goes into the image's alpha, so it falls on whatever the view has behind the image. A part that fills its image throws it too: it shows in the corners that a round outline leaves free, and through the part where that is see-through.

**Gradients** are one of these or a list of them, whose values add up (and are kept between 0 and 1): `{ "along": "in", "stops": [[0, 1], [6, 0]] }`.

- `along` (required): `"in"` counts px inside the outline, below 0 outside it, where a shadow lies; `"x"` and `"y"` are the part's own coordinates, as they were before it was turned.
- `stops` (required): `[place, value]` pairs in rising order. Between two it runs evenly, and before the first and after the last it stays.
- `facing` (optional): degrees. The gradient then counts in full on the side of the shape that faces that way, less as the outline turns away, and not at all from a right angle on. 0 is the side towards the top. The side is read from the nearest point of the outline. Where that jumps from one edge to another, as in an inner corner, the gradient breaks off along a line. It suits round outlines, not angular ones.

A shadow with gradients is the one the light gives times their value at each place, so it can fade out with the distance. This shared file's shadow is whole up to 1 px outside the outline and gone from 5 px on, and its name lets an element or a theme change that without touching the shape:

```json
{
  "values": { "fade": [[-5, 0], [-1, 1]] },
  "parts": [{ "circle": [20, 20, 8], "height": 4, "bevel": 1, "material": "cap", "shadow": { "along": "in", "stops": "$fade" } }]
}
```

### Materials

A material is described once and used by its name. There are two places for it, both an object of materials by name, `{ "name": { ... }, ... }`:

- `"materials"` in an element's own file, or in a shared one: for that file alone. Two elements may each have a `lamp` of their own.
- `art/materials.json`: for every element.

A name is looked up in the file that names it first, then in `art/materials.json`. The file that names it is also the one that sets a value: an element may give one of its own materials to a shared file with `set`.

A theme changes names, not elements. What it should be able to change therefore stands in a shared file under a name of its own: colours and finishes in `art/materials.json`, and the numbers that shade (`tone`, `shadow`, `opacity` and `blend`) in the `values` of a file in `art/parts/`.

FSVR's `art/materials.json` has these ready:

| Name | Looks like |
|---|---|
| `aqua` | the window's hammered chrome, pale turquoise, with soft light and dark areas that lie across the window |
| `aqua_hover` | the same, a little lighter, for the pointer over it |
| `tab_low`, `tab_high` | the same for the lower and the upper half of a raised tab's slope; with `_hover` for the pointer over it |
| `brushed` | mid grey steel, brushed at 45 degrees: the wells' floors |
| `keybed` | the same, darker: the floor under the keyboard |
| `well_dark`, `well_dark_rim` | dark blue grey, plain: the ground of lists and of the matrix, and the line round one |
| `matrix_slot` | the same, lighter: a raised cell of the matrix |
| `tab_rim` | a little lighter dark blue grey, plain: the line round a tab |
| `glass`, `glass_light`, `glass_dark` | see-through plates that stand on the chrome, white, whiter and nearly black; with `_rim` for their bevel |
| `sheet_light`, `sheet_dark` | the same for sunk panels, clearer; with `_wall` for their walls |
| `graphite`, `slate`, `slate_light` | solid dark greys, slate a little lighter and bluer: small plates and header bars; `slate_light` for the pointer over one |
| `cap` | dark grey lacquer with a soft shine: a knob |
| `fader_cap_face`, `fader_cap_floor` | `cap`, a little lighter, for a fader's handle; and white, the same in any light: what its foot shows of the ground it stands on |
| `drum` | the same with a thinner coat and a coarser grain: a wheel one looks at from the side |
| `dial_cap`, `dial_side` | the same with a stronger shine and no grain to speak of, and its darker side without any shine: a dial's cap; with `_orange` in orange |
| `groove`, `groove_fine`, `groove_black` | `cap` but grainy: the knob's groove; less grainy for a small knob, and nearly black |
| `bezel`, `bezel_dark`, `tick` | flat dark grey, near black and black, the same in any light |
| `button`, `button_light` | dark blue grey with a soft shine: a dark button, and the same a little lighter, for the pointer over it |
| `silver`, `silver_light`, `silver_dark` | blue grey metal with a soft shine: a light button, the same for the pointer over it, and one that is held or on |
| `silver_sunk`, `well_dark_sunk` | `silver` and `well_dark`, a little darker and grainier: the floor of something sunk; with `_wall`, lighter, for its walls |
| `screen` | nearly black with a soft shine: a display that is off or shows curves; with `_wall` for the walls round it |
| `frame` | the same, a little lighter and less shiny: the frame round a display |
| `lcd`, `lcd_dot`, `lcd_ink` | a green display, its dots that are off, a little darker, and the nearly black green of what it shows |
| `blue`, `blue_light` | strong blue metal with a soft shine: a raised sign, and the same lighter, for the pointer over it |
| `socket` | nearly black, plain: a dark inset for a sign |
| `key`, `key_light`, `key_low`, `key_low_light` | neutral grey lacquer, for a button that a view tints: at rest and with the pointer over it, and the same two for the floor of one pressed in |
| `glass_button` | milky see-through glass: a button that stands on the chrome |
| `pale`, `pale_dark` | white and light grey, plain: a light sheet that lies level |
| `paper`, `paper_dark` | flat near white and light grey, the same in any light |
| `mark_red`, `mark_orange`, `mark_yellow`, `mark_green`, `mark_cyan`, `mark_blue`, `mark_purple` | flat colours, the same in any light: the ones a preset can be marked with |
| `shade`, `shade_far` | black with a grain in its opacity, for soft shadows drawn as plates with an `opacity`: by the part, and farther out. Beside a light button they are a little weaker (`_light`, 0.925 times), and a body that glows or is see-through needs a weaker shadow still (`_glow`, 0.617 times, and `_glass`, 0.518 times) |
| `mark`, `mark_dim`, `mark_lit`, `ink` | a printed or cut-out sign in near white, in grey, lit green and in near black |
| `mark_pale`, `mark_black`, `mark_grey`, `mark_ring`, `mark_cross` | flat colours for the small signs in lists: an arrow on a dark row and on a lit one, a grey bar, the dark line round a dot, and a cross |
| `star_white`, `star_line`, `star_line_dark`, `star_grey` | flat colours for stars: a full one, the line of an empty one, and the line and face of an empty one on a light bar |

| Field | Meaning | Left out |
|---|---|---|
| `like` | another material's name. This one is the same but for the fields given here. In an element's file, `"cap": { "like": "cap", ... }` starts from the `cap` in `art/materials.json` | starts from the defaults |
| `colour` | its colour. A material with `patches` has it multiplied with theirs | white |
| `metallic` | 0 matt or lacquer, 1 metal. Metal shows the sky and lamps mirrored in its colour, the rest takes light evenly | 0 |
| `roughness` | 0 to 1: how blurred its mirroring is. Around 0.4 is satin | 0.5 |
| `coat` | 0 to 1: a clear lacquer over it that mirrors for itself | 0 |
| `coatRoughness` | 0 to 1: how blurred the lacquer mirrors | 0 |
| `opacity` | 0 to 1, multiplied with the part's | 1 |
| `glow` | `true` shows the colour as it is, whatever the light and the slope: lamps, printed marks | `false` |
| `noise` | fine grain, one value to a pixel: how far it strays, as a share of the brightness. 0.01 is faint, 0.05 clearly grainy | 0 |
| `opacityNoise` | the same in its opacity, as a share of that; the colour stays even. For see-through plates. The soft pixels along an outline have none. Where a part is fully solid it can only take away, so give the material an `opacity` below 1 if it should go both ways | 0 |
| `textures` | `flecks`, `streaks` and `patches` (below) | none |

To use a new colour, add a material to the element: `"materials": { "red": { "like": "cap", "colour": "#7a2f2a" } }`, and `"material": "red"` on the part.

**Textures** lie in the parts' coordinates, not on the part, so parts of one material match where they meet. An element that has to match the chrome round it takes the same coordinates: it gives its place in the window as `view` and its parts at their places in the window.

- `flecks`: a hammered look, of small leaning strokes. `count` of them (default 0) in every square of `tile` px (16 to 1024, default 256), about `length` px long and `width` px wide (default 1 each), leaning `angle` degrees (0) give or take `scatter` (0). `strength` (0) is how much the brightest add, as a share of the brightness, and `soft` (0) a broad unevenness under them.
- `streaks`: brushing along `angle` degrees (default 0; 45 runs from the bottom left to the top right), in lines about `width` px fine (1) and `length` px long (100). `strength` (0) is how far they stray, as a share of the brightness: 0.005 is what `brushed` has.
- `patches`: lightness and colour that change across the window, in place of one colour. Everything in it is counted in levels from 0 to 255.
  - `ramp` `[[lightness, "#rrggbb"], ...]` (two or more, rising, hex colours only): the colour that goes with each lightness.
  - `gradient` `[[y, lightness], ...]` (two or more, going down): the lightness by height in the window.
  - `patches`: soft-edged boxes that add to it, each `[middle x, middle y, half width, half height, soft left, soft right, soft top, soft bottom, slant, lightness, hue]`. The soft values are how wide each edge is in px, `slant` moves the box that many px to the right for each px down, `lightness` is added, and `hue` (may be left out) is how much of the shared `hue` is added. Default none.
  - `clip` `[low, high]`: the lightness is held between these (default `[0, 255]`). `hue` `[r, g, b]`: a shift of the colour (default none). `bend`: how many px away a sloping face looks the patches up, as if it mirrored them (default 0).

### Lights

`art/lights.json` is one object with every light by name. FSVR's skin has four ready:

| Name | Looks like |
|---|---|
| `studio` | the window's own light: even, from above the window's top edge, with a sky that is lighter towards the top. Nothing shows a lamp's reflection. For anything that lies in or on the chrome |
| `pot` | two lamps close by, a strong one above and a small one at the lower right, that show as highlights on round and shiny parts. For knobs and caps in dark materials. Level parts in `aqua` or `brushed` turn white in it |
| `drum_wide`, `drum_tall` | the same two lamps for a long, narrow element that lies (92 by 17 px) and for one that stands (17 by 92): an area lamp's lengths go by the element's width, so each needs its own. The walls of a cut give back all the light that its rim keeps out, as one with `mirrors` needs |

| Field | Meaning | Left out |
|---|---|---|
| `sky` | `{ "low": colour, "high": colour }`: what comes from the window's bottom and top, even in between. A level face gets the mean of the two: with both at 1 a matt white one shows white. Both are needed | black |
| `suns` | up to four lamps far away: `{ "dir": [x, y, z], "power": colour, "angle": degrees }`. `dir` points **to** the lamp, x right, y down, z up out of the window. At a `power` of 3.14 a matt white face turned to it shows white. `angle` (default 0) is how soft its shadows are. A sun has no reflection, so it hardly lights metal | none |
| `areas` | up to four lamps near by, rectangles (below) | none |
| `bounce` | how much of the light that a cut's rim keeps out comes back from its walls, 0 to 1 | 0.5 |
| `filter` | how many pixels wide edges are softened, at every scale. 1 is crisp, 1.5 softer | 1.5 |

An area lamp's lengths are counted in half widths of the element, from its middle, so an element of another size is lit alike. `at` `[x, y, z]` is its place and `dir` the way it shines, **from** the lamp (both required). `w` and `h` are its size (default 1 each), and `power` a colour (required): from about 5 half widths away, 400 is a bright lamp. `reflected` (default false) lets shiny materials mirror it. `through` (default 0) is the share of its light that gets past a cut's rim that should block it: one number, or three for matt light, blurred reflection and the coat's.

### Example: a round push button

A button with two tiles, at rest and held. Start with the cap: a circle with a rounded profile that rises 3 px straight up and then bends over to its top at 6. The cap is 28 px wide and the tile 68, which leaves 20 px on every side: three times the height for the shadow, and 2 more.

`art/buttons/round.json`, step 1:

```json
{
  "size": [68, 68],
  "light": "pot",
  "parts": [
    { "circle": [34, 34, 14], "edge": [[0, 0], [0, 3], [5, 6]], "smooth": true, "material": "cap" }
  ]
}
```

Now a seat for it. This is a cut, so it runs from the sheet's height down, and it stands before the cap because the cap covers it.

`art/buttons/round.json`, step 2:

```json
{
  "size": [68, 68],
  "light": "pot",
  "parts": [
    { "circle": [34, 34, 17], "edge": [[0, 0], [2, -2]], "material": "tab_rim" },
    { "circle": [34, 34, 14], "edge": [[0, -2], [0, 3], [5, 6]], "smooth": true, "material": "cap" }
  ]
}
```

Held down, the cap lies lower. The heights that change become values, and `states` gives the second tile its own. The shadow follows by itself.

`art/buttons/round.json`, step 3:

```json
{
  "size": [68, 68],
  "light": "pot",
  "values": { "side": 3, "top": 6 },
  "states": [ {}, { "side": 0, "top": 2 } ],
  "parts": [
    { "circle": [34, 34, 17], "edge": [[0, 0], [2, -2]], "material": "tab_rim" },
    { "circle": [34, 34, 14], "edge": [[0, -2], [0, "$side"], [5, "$top"]], "smooth": true, "material": "cap" }
  ]
}
```

Last, a small lamp in the middle that lights while the button is held. It needs two materials, which only this button uses, so they stand in its own file. The lit one glows, so it shows its colour in full.

The lamp sits in a cut in the cap, so the cut starts at the cap's top and ends below it, and both heights go down with the cap.

`art/buttons/round.json`, complete:

```json
{
  "size": [68, 68],
  "light": "pot",
  "values": { "side": 3, "top": 6, "dip": 4.5, "lamp": "lamp" },
  "states": [ {}, { "side": 0, "top": 2, "dip": 0.5, "lamp": "lamp_lit" } ],
  "materials": {
    "lamp": { "colour": "#5e1a12", "roughness": 0.3 },
    "lamp_lit": { "colour": "#ff7550", "glow": true }
  },
  "parts": [
    { "circle": [34, 34, 17], "edge": [[0, 0], [2, -2]], "material": "tab_rim" },
    { "circle": [34, 34, 14], "edge": [[0, -2], [0, "$side"], [5, "$top"]], "smooth": true, "material": "cap" },
    { "circle": [34, 34, 4], "edge": [[0, "$top"], [1.5, "$dip"]], "edges": [null], "material": "$lamp" }
  ]
}
```

In a view, among its `widgets`:

```json
{ "type": "button", "rect": [100, 100, 68, 68], "fill": { "image": "buttons/round" }, "press": "momentary", "pressedTiles": true }
```

### Looking at it

```
hollow-render <skin folder> --element buttons/round out.png --scale 2
```

draws the element alone with all its tiles, on a clear ground. Without `--scale` it is drawn at 1x. Look at it at every scale the skin lists (FSVR's are 0.5, 0.75, 1, 1.5 and 2), enlarged: at 0.5x a line under 1 px wide turns faint, a bevel under 1 px hardly shows, and a curved gap or rim narrower than about 3 px breaks up into beads (all in px at 1x). To see it on the chrome, put `{ "rect": [-2, -2, 72, 72], "material": "aqua" }` first in `parts` for a moment, a ground that reaches 2 px past a tile of 68. In a view, `hollow-render <skin folder> <view> out.png --scale 2` shows it in its place, and a plug-in started with `HOLLOW_SKIN_DIR` (Live editing) shows it live.

### Mistakes

A mistake stops the element from being drawn, and one message says where it is: the file, the part (counted from 1, a group's own parts after it), or the state or material, and the field. Only the first is given, so mend it and look again. `hollow-render --element` prints it and ends with code 1; in the plug-in the image is then missing. The plug-in reads the first state or frame when it loads and each other one when it is first shown: a mistake that only that one has is printed then, and it shows as the first does. `--element` reads them all. Only a skin read from its folder (Live editing) falls back to the PNG, if there is one.

| Message | What to do |
|---|---|
| `no art/buttons/round.json in <skin>` | the file's name or folder is wrong |
| `art/x.json: expected ',' or '}' at line 2` | the JSON is broken there or on the line before |
| `art/x.json: part 1: unknown field "color"` | misspelt, or not a field of a part |
| `art/x.json: part 1: should have one of rect, circle, line, polygon, path, parts and use` | the part has no outline, or two |
| `art/x.json: part 1: rect: should be a list of 4 numbers` | too few or too many |
| `art/x.json: part 1: height: should be a number` | it is text, or a value that isn't a number |
| `art/x.json: part 1: width: does nothing on a rect` | the field belongs to another outline |
| `art/x.json: part 1: material: does nothing on a group: give it to the parts in it` | heights and looks go on the shapes |
| `art/x.json: part 1: material: no value called face` | `$face` isn't in `values` |
| `art/x.json: state 2: no value called x` | the state sets a value that isn't in `values` |
| `art/x.json: part 1: set: art/parts/cap.json has no value called x` | the shared file doesn't have that value |
| `art/x.json: part 2: part 1: material: no material called "gold" in this file or in art/materials.json` | add it to one of them, or mend the name |
| `art/x.json: part 1: edge: stands in place of height and bevel` | use one or the other |
| `art/x.json: part 1: edge: should run inwards from one entry to the next` | the first numbers have to rise or stay |
| `art/x.json: part 1: edges: has more materials than the edge has stretches` | an edge of three entries has two stretches |
| `art/x.json: part 1: path: isn't SVG path data, or has nothing in it to fill` | a letter or number in it is wrong or missing |
| `art/x.json: materials: lamp: colour: no such colour: "red"` | write `#rrggbb`, `@name` or `[r, g, b]` |
| `art/x.json: recolour: no such colour: "red"` | the same, or `none` |
| `art/lights.json: x: suns: dir: is missing` | a lamp needs it |

Some things go wrong without a message:

- A part isn't there: it is a cut that isn't deeper than what is under it, or a later part covers it, or it lies outside the tile (`turn` without `about` can send it there).
- A part is only a shadow: it has no `material`.
- Everything is black: the element has no `light`.
- The outermost pixels are see-through: the ground ends at the tile's edge instead of past it.
- The shadow ends in a straight line: the tile is too small for it. Give it more room, or let it fade out before the edge with gradients in `shadow`.
- The states look alike: they set a value that no part uses.
- A mistake in a part that no state shows, or in a material that no part uses, comes to light only when it is used.

## Fonts

A font is a TrueType file or a PNG glyph strip. `skin.json` `"fonts"` names the TrueType ones: `{ "<font>": { "file": "<a .ttf in fonts/>", "size": <em in px at 1x>, "colour": "#rrggbbaa", "tracking": <px added to every advance>, "shadow": { "colour": "#rrggbbaa", "offset": [dx, dy] } } }`, `caret` and `selection` as for any font (Text entry). The runtime rasterizes its Latin-1 glyphs at the skin's scale when the skin loads, antialiased, the shadow under them, each advance kept to 1/64 px; kerning is not applied. Its box runs from the tallest ASCII ink to the deepest, so a Latin-1 accent above the capitals clips. A widget names it like any font, so a skin moves from strips to TrueType without touching its views.

A glyph strip for another scale is `scales/<s>/fonts/<font>.png`, and it is used as it is at that scale. At a scale without a strip the runtime resizes the nearest larger one the skin has, or the largest where none is larger, each glyph by itself. Every advance is kept to 1/64 px, so a text is as long as the scale says.

A glyph strip is a PNG holding the 256 characters of Latin-1 (codes 0..255) left to right. If row 0 of the image has exactly 256 pixels with non-zero alpha, it is a marker row: each marked column starts the next glyph, a glyph runs to the next marker (the last one to the right edge), and glyph pixels are rows 1..h-1. Otherwise the font is fixed width: each glyph is `w / 256` wide and `h` tall. Glyphs are drawn as they are coloured in the image (alpha blended). Text is UTF-8; code points above 255 draw as `?`.

## Scale

With `skin.json` `"scales": [0.5, 0.75, 1, 1.5, 2]` the skin is drawn at each scale it lists: the runtime loads it again with every rect, pad, offset, row height, column width, view size, slice band and font size multiplied (rects by their edges, so rects that meet at 1x still meet), its `density` multiplied with them, and each image from `scales/<scale>/<group>/<name>.png` (`scales/0.75/knobs/rotary_large.png`), or, where the skin has no such file, from the nearest larger one it has, or the largest where none is larger, resampled tile by tile to the 1x image's size times the scale. A drawn element is drawn again at that scale and needs no file for it. Sizes round half away from zero. The window is that load's root view, shown one pixel to one, so every scale is drawn at its own resolution; the session keeps the scale. A picture font without a strip for the scale (`scales/<s>/fonts/`) is resized (see Fonts), which is softer than a strip made for it, so a skin with scales wants TrueType fonts or a strip per scale.

Without `"scales"` the runtime draws at scale 1 into a buffer and presents it at an integer scale 1..4 with nearest-neighbour pixel replication, so the artwork stays sharp. A `scale` action offers the scales either way. In the standalone the scale chosen is drawn at the one nearest to it times the display's own factor (`Editor::setDisplayScale`, from the app's `set_scale`: DPI over 96 on Windows), so 1x looks the same size on a 100% and a 200% display; the scale saved and shown stays the one chosen.

## Live editing

When the environment variable `HOLLOW_SKIN_DIR` points at a skin folder, the runtime loads the skin from there instead of the copy embedded in the plug-in, and reloads it about once a second when any file's modification time changes. Point it at the skin folder (`hollow.py run` points FSVR's standalone at `../FSVR/plugin/skin`), open the standalone, and edits saved from the web editor appear in the running plug-in.
