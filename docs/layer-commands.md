# Layer commands

A layer is a string. One command per line, fields separated by **tab** characters, lines separated
by `\n`. A line starting with `#` is a comment. A blank line is ignored.

`nui.layer(id, z, text)` hands one to the library. It is parsed once, turned into vertices, and
replayed every frame until you send a different one for that id. `nui.layer(id)` removes it. There
are 16 layers, drawn back to front by `z`, and by `id` where `z` is equal.

A text field cannot hold a tab or a newline: clean what you did not write yourself. When a line is
wrong, `layer()` returns `nil` and a message such as `layer: line 3: T needs 5 fields`. That count
includes the letter.

Numbers are decimal, and whole pixels unless you want blurred art. A position (also a texel of `Q`) is
used within ±65536 and a size (`w`, `h`, `px`, `size`) within 0 to 16384: a number outside is drawn as the
nearest limit, and one that is not finite (`nan`, `inf`) as 0. None of that is an error. Colours are `RRGGBBAA` hex, so
opaque white is `FFFFFFFF` and half-transparent white is `FFFFFF80`.

## The commands

| Command | Fields | What it draws |
|---|---|---|
| `W` | `x  y  w  h  title  [focus]` | A window frame in the current window style, assembled to any size. `title` may be empty. `focus` `1` draws the brighter variant the client uses for the window you are typing in. |
| `T` | `x  y  colour  text` | Body text in the client's chat and menu font, 1:1, drawn additively exactly as the client draws its own. `y` is the top of its 16-unit cell, and `x` and `y` are rounded to [whole units](#where-a-line-of-t-stands). |
| `H` | `x  y  px  colour  text` | The client's nameplate serif. `px` is cap height, and the glyphs scale smoothly, so this one is for headings. |
| `M` | `x  y  colour  text` | The client's window-title font. `y` is the **window's top edge**: the glyphs are placed on the frame the way the client places its own window titles. `W` already does this for its `title` field; `M` is for when you want one somewhere else. |
| `F` | `font  x  y  colour  style  text` | Text in a system (TrueType) font, a handle from [`font()`](lua-api.md#fontname-size--weight---handle-metrics). `y` is the **top of the line**. `style` is a sum: `1` for a black shadow one pixel right and down, `2` to [add the text like `T`](#blended-or-added). `0` is plain. The text is UTF-8. |
| `R` | `x0  y0  x1  y1  colour` | A filled rectangle. |
| `Q` | `h  dx0  dy0  dx1  dy1  sx0  sy0  sx1  sy1  colour  filter` | Part of texture handle `h`, from source texels `s*` to destination pixels `d*`. The colour multiplies the texels, so it tints, fades or both. |
| `I` | `x  y  size  item_id  colour  [2]` | An item icon, cut from the client's item DATs on first use. The client's own cell size is 32. A trailing `2` draws it greyed. An id without an icon draws nothing. A new icon appears a frame or two later. |
| `G` | `x  y  w  h  frac  colour` | An HP/MP/TP gauge from the client's gauge art. `frac` is 0 to 1; the colour tints the fill, not the groove or the end caps. A height near 7 matches the client at 1:1. |
| `C` | `x0  y0  x1  y1` | Push a clip rectangle. Clips nest. |
| `c` | | Pop the innermost clip. |

`T`, `H` and `M` have ASCII 0x20 to 0x7E. Any other byte draws a `?`, so a UTF-8 letter becomes two or
three of them. `T` adds light to what is behind it, so it fades on a bright rectangle.

### Where a line of `T` stands

`T`'s `y` is the top of a cell 16 units high, and the letters stand `metrics().base` units under it: 14 on the client nui
was written against. `x` and `y` are rounded to whole Lua units first, before the layer's offset is added.

At a scale `f` that is not a whole number the cell is stretched with everything else, so the baseline is at
`(round(y) + offset + base) * f` pixels, which need not be a whole pixel: the letters then end on the pixel row just
above or just below it.

### `F`, text in a system font

#### Blended or added

| `style` | Drawn | Use it for |
|---|---|---|
| `0`, or `1` with a shadow | Blended: the colour you give is the colour on the screen, whatever is behind it | Exact colours, dark text on a light panel, text over pictures |
| `2`, or `3` with a shadow | Added to what is behind it, exactly as `T` is | Text in a window of the game's look that stands beside `T` text, or takes its place, and uses the same colours |

The game's text colours are chosen to be added. A dim grey that reads well as `T` on a light, sand-coloured window
loses half its contrast or more when it is blended; with `style` `2` it brightens the window as `T` does. The other way
round, added text cannot be darker than what is behind it: black draws nothing, and on white nothing can be read.

The shadow is always blended, since black added is nothing. Any `style` but `0`, `1`, `2` and `3` counts as `0`.

#### Size and place

A page of glyphs is made for the size it is shown at, and every glyph is placed on whole pixels, so
`F` stays sharp at any `f` of `screen()` and with supersampling, where `T` is stretched. That holds while
the size times the scale is 4 to 48 pixels of the render target: a page is made no larger or smaller, and
beyond that its glyphs are stretched too. `font_metrics(font).sharp` says which it is now.

To put `F` on the line where a `T` stands, give it `y = T's y + metrics().base - ascent`, with the `ascent` that `font()`
returned. Do not round it: a font's metrics are whole pixels, not whole units. At a scale that is not a whole number the
two can still end a pixel apart, because `T` is stretched and `F` is not.

ASCII, Latin-1 and ten punctuation marks (the dashes, curly quotes, bullet, ellipsis, euro
and trade mark signs) are drawn. Anything else, and broken UTF-8, draws `?`. A handle that is not a font draws nothing.

An older module refuses a layer with an `F` in it. That only matters if your Lua can meet another
version of your DLL: test for `nui.font` first.

### `Q` filter values

| | |
|---|---|
| `0` | point sampling, for pixel art and anything at 1:1 |
| `1` | linear, for anything scaled |
| `2` | point, desaturated |
| `3` | linear, desaturated |

Desaturation is Rec. 601 luma, done by the fixed-function pipeline, then multiplied by the vertex
colour, so you can grey something and tint it in one quad.

### Texture handles

| Handle | What |
|---|---|
| `0` | the atlas of game art: window frames, the three fonts, the gauge |
| `2` and up | pictures you loaded with `tex_load()` and fonts you opened with `font()`, in order |
| anything else | item icons, which you should draw with `I` rather than by handle |

## An example

```
# the window, then its contents
W	40	40	560	150	Inventory
T	60	78	FFFFFFFF	Hi-Potion
T	520	78	A8B0BCFF	x12
I	540	74	24	4116	FFFFFFFF
G	60	100	300	9	0.82	7CD97CFF
C	56	120	544	180
T	60	130	FFFFFFFF	clipped to the rectangle above
c
```

Building that by hand gets old quickly. [`example/layer.lua`](../example/layer.lua) is about a hundred
lines that turns it into method calls, and is meant to be copied into your addon and changed.

## Cost

A command costs roughly one quad, except `W`, which costs a handful plus one per 128 pixels of body
tile, and `T`/`H`/`M`/`F`, which cost one per character (`F` with a shadow, two).

After parsing, nui reorders the quads into as few batches as their overlaps allow, so a layer that
alternates between text and rectangles does not alternate between draw calls. The HUD screenshot in
the README is 1,037 quads in 18 batches. Text of one font is one batch for each way it is blended: `F` with `style` `0`
and `1` one, `2` another, and `3` is in both, its shadow in the first and its letters in the second. So a layer that uses
blended and added `F` costs one draw call more than a layer with only one of them, as long as no letter lies on another
line's: every such overlap that needs its order kept can start a new batch. `status().quads` and `status().batches` tell you what your
layers came to together.
