# The Lua module

`require('_youraddon')` returns a table with the functions below. They are the whole API; there is
no global state to configure and nothing else to call.

New to nui? [llm-guide.md](llm-guide.md) builds an addon with these calls step by step.

Everything here runs on Windower's Lua thread, which the game thread waits on for packets, mouse and
keys. Most calls take microseconds. These read files, open a font or can wait for another thread, so
keep them out of those handlers: `start`, `stop`, `wintype`, `tex_load`, `font`, `icon_pixels`, `wtfind`,
and [`screen`](#screenw-h--auto--f--ui_w---true-f) while a font is open.

A call that is refused returns `nil` (or `false`) and the reason. A native error, such as no memory
left, does the same and counts in `status().native_errors`. No call raises a Lua error.

## Lifecycle

### `start([ffxi_dir [, flags]]) -> ok, msg [, retry_ms]`

Reads the game's art, then joins the hook.

- `ok == true`: you are in. Nothing is drawn until you send a layer and a frame runs.
- `ok == false` **with** `retry_ms` (5000): nui did not find the client's `EndScene` wrapper, and no
  other module has patched it. The client changed, or another tool patched the wrapper. A module that
  knows the wrapper may still come, so call `start` again after `retry_ms` milliseconds, from `prerender`.
  Say so once, and stay quiet after.
- `ok == false` **without** `retry_ms`: final. Print `msg` and do not retry. The game's text font could
  not be read, 32 modules are on the hook already, or a pre-release hook holds the wrapper. Running out
  of memory also ends here (`status().native_errors` counts it), the one case where a later call could
  succeed.

Called while running, it returns `true, "already running"`.

`ffxi_dir` overrides where the install is looked for; leave it out in game. `flags` is a string
that may contain:

| Flag | Effect |
|---|---|
| `noshare` | keep this module's own textures instead of the shared cache's. The pixels are identical; it costs memory. An escape hatch, worth exposing as a setting. |
| `nosig` | search for a deliberately wrong signature. The fail-closed test: `start` must fail with a retry. |

### `stop() -> "stopped"`

Leave the hook and the cache, release every texture and layer. Call it from your addon's unload
handler, **before** you save anything, so the game is not drawing while your addon winds down. It
gives the controller and the keys back too. It waits for the render thread and for a picture that is
being decoded, usually far less than a millisecond, at worst a little under a second.

When the Lua state closes with the module still running, nui does all this by itself: the addon's unload
handler failed, or the addon stopped with an error while it loaded. The DLL is not unmapped until the
render thread has left it. Still call `stop`: until the state closes, your last layers stay on the
screen.

After `stop` you can `start` again. The settings of `order`, `icon_pages`, `screen` and `wintype` are
kept. Layers, pictures and fonts are gone, and their old handles are never given out again.

### `order([n]) -> n`

Where this addon draws among the other addons that use nui. The lowest order is drawn first, so it is
underneath. Equal orders are drawn by place in the hook's list, where an addon takes the first free
place when it starts. The default is 0. `n` is a whole number from -1000000 to 1000000; anything else
returns `nil, err` and changes nothing.

An addon that takes a place which another one gave up while a frame was being drawn is first drawn in the
next frame.

Call it at any time, before `start` too. A change counts from the next frame, and the number you set
is used again after `stop` and `start`. Without `n` it returns the order in use now. That can differ
from what you set, because an addon that manages the others' windows may change it on the bus.

It orders whole addons. Inside your own addon, use `layer`'s `z`.

It works while the module that drives the hook is of UiHook revision 2 or later (`status().owner_rev`).
Revision 1, which nui 1.3.1 and older carry, draws in list order. Your own module is revision 3, so
yours, or a newer one, drives while your addon runs.

### `version() -> string`

The version string from your `HostConfig`.

## Drawing

### `screen(w, h [, auto [, f [, ui_w]]]) -> true, f`

The coordinate space your Lua draws in. Pass the client's resolution for 1:1 pixels.

Three spaces meet here, and only two of them are the same size:

| Space | What it is |
|---|---|
| render px | the target nui draws into, which `auto` scales to by `render width / w` |
| window px | the game window, `x_res` from `windower.get_windower_settings()` |
| UI px | the UI drawn in that window, `ui_x_res`, the window over the launcher's UI Scale |

`w` and `h` are window px, 0 to 16384 (a number outside is refused), and one Lua unit is `f` of them. `f` is 0.25 to 4, 1 when you
leave it out. Outside the limits it is the nearest one: a UI scale of 3 times a size setting of 1.5
is drawn at 4. The second result is the `f` in use, so lay out with that one:

```lua
local ws = windower.get_windower_settings()
local _, f = nui.screen(ws.x_res, ws.y_res, true, ws.x_res / ws.ui_x_res * size, ws.ui_x_res)
local screen_w, screen_h = ws.x_res / f, ws.y_res / f          -- in Lua units
```

(nui 1.3.1 and older used 1 for an `f` outside the limits, and returned only `true`.) An `f` that is not
a finite number returns `nil, why` and changes nothing. Layers are drawn at the new scale without being
sent again.

**While a font is open, never call it from a packet, mouse or keyboard handler.** A new scale opens every font again on
the calling thread, and the game waits for those handlers. Set a variable there and call it from `prerender`. Measured
under Wine on a busy PC, fonts of 14 units, scales from 1 to 2, four runs of 120 changes (Windows is not measured):

| Fonts open | A call that changes the scale: the runs' medians, the worst call | A call that keeps it: median |
|---|---|---|
| 0 | 0.001 ms, 0.003 ms | 0.001 ms |
| 1 | 1.2 to 1.6 ms, 3.9 ms | 0.001 ms |
| 3 | 3.3 to 4.5 ms, 19 ms | 0.001 ms |

`ui_w` is Windower's `ui_x_res`. Only `mouse()` uses it. Every call sets the whole space, so pass it
each time.

### `mouse(x, y) -> x, y`

The position of Windower's `mouse` event in Lua units, for the last `screen()`.

**The event reports UI px, not window px.** They are equal only at UI Scale 1, so a missing
conversion costs nothing on the machine you develop on and makes every click land short for anyone
who scales their UI. (It is the space of Windower's own `libs/texts.lua`, which anchors a
right-aligned text at `ui_x_res`.)

```lua
windower.register_event('mouse', function(kind, mx, my, delta, blocked)
    local x, y = nui.mouse(mx, my)
    x, y = x - win.x, y - win.y            -- your window's own units, if layer_pos() moved it to win
    -- ...
end)
```

- It is `x * (w / ui_w) / f`, and takes no lock, so it is safe in that handler.
- `nil, why` when the last `screen()` had no `ui_w`: a forgotten conversion then shows on every PC.

### `layer(id, z, text)` and `layer(id)`

Set or remove one of 16 layers. `z` orders them back to front. `text` is the command string
documented in [layer-commands.md](layer-commands.md). Returns the command count, or `nil, err` with
the line number when a command is malformed; the layer then stays as it was. The same text is refused
again, so remember it as sent and report the error once. A number too large to mean anything is not an
error: [layer-commands.md](layer-commands.md) has the limits it is held to.

- `id` is 1 to 16. `z` is a whole number from -1000 to 1000. Equal `z` is drawn by `id`.
- It needs the game's art, so call it after `start`.
- A layer that you send again keeps its offset and clip from `layer_pos`. `layer(id)` forgets them.
- An empty text is allowed.

### `layer_pos(id, ox, oy [, x0, y0, x1, y1])`

Move a layer by an offset, and optionally clip it, without re-sending its commands. This is how you
scroll.

- The clip is in the **layer's own coordinates** and moves with the offset. For a box that stands still
  on the screen, pass the box minus the offset. Without the four numbers there is no clip.
- The offset and the clip are -32768 to 32768.
- **Give a long layer a clip: that is what makes a step cheap.** With one, only the commands that reach
  into it are run, so a step costs what is in view, not the length of the layer: about 0.06 ms for 1,000
  letters in view, of 4,600 or of 46,000. A system font costs about a quarter more, and twice as much
  with a shadow.
- The first step with a clip after a new text also finds where each command draws: about 0.13 ms for
  4,600 letters, 1 ms for 46,000. So does the first one after `wintype`, and with text in a system font
  after `font`, `font_free` or another scale.
- Without a clip every quad is built again, about 0.4 ms for 4,600 letters; only the text and the
  parsing are saved. The same place and clip as before costs nothing.
- A command is run or left out as a whole. Send a long text as a command a line, not as few wide ones.
- `nil, "layer_pos: no such layer"` when the layer has not been sent.

## Textures

### `tex_load(path [, max_w, max_h]) -> handle, w, h`

Load a PNG, JPEG or BMP, downscaled to fit the bound you give (at most 4096 each way). The size it
will have is returned at once. The file is read and hashed, then looked for in the shared cache: if another addon already has those bytes, nothing is decoded at all.
Otherwise it decodes on a thread of this module's own and is drawn from the first frame after the
pixels arrive, so the decoding never stalls the game.

- `path` is a full path. A relative one starts at the game's folder, not the addon's: use
  `windower.addon_path .. 'data/map.png'`.
- `nil, why` when the file cannot be opened, is not a picture, or has more than 16 megapixels. A file
  whose header is fine and whose body does not decode gets a handle and is never drawn;
  `prof().decode_failed` counts those.
- A file of 1 MiB or less is read on the Lua thread. Of a larger one only the first 1 MiB is; the rest
  is read, and hashed, on the decode thread.
- Every call gives a new handle, also for the same file. Handles end at `stop()`.

### `tex_free(handle)`

Drop a picture. The texture goes when the last holder lets go. For a font use `font_free`.

### `font(name, size [, weight]) -> handle, metrics`

Open a font installed on the player's system, for the
[`F` command](layer-commands.md#f-text-in-a-system-font). `size` is the em height in Lua units, 6 to
64. `weight` is 400 (the default) or 700.

`name` is a name Windows opens the font by: its family (`Arial`) or its full name (`Arial Bold`), in any
language the font has it in, upper or lower case. A name of more than 31 characters works whole or cut to
its first 31, which is how Windows lists it. Not accepted, because Windows answers them with some other
font: a name Windows maps (`MS Shell Dlg`), the typographic family and style that newer programs show
where they differ from the family, a PostScript name, and a style of a variable font (`Name SemiBold`).
`why` then names the font Windows would have used. Text
in a font nobody chose would have other widths on every PC.

```lua
local font, m = nui.font('Tahoma', 14)
if not font then print(m) end                 -- m says why; stay with T, the client's font
nui.layer(1, 0, table.concat({'F', font, 60, 78, 'FFFFFFFF', 0, 'Hello'}, '\t'))
```

| `metrics` | |
|---|---|
| `adv` | 96 advance widths, 0x20 to 0x7F: the shape of `metrics().moji`, so the same wrapping code works |
| `height`, `ascent`, `descent` | of a line. `F`'s `y` is its top, the baseline is `y + ascent` |
| `cap` | the height of a capital |
| `name` | the font's own name |
| `px` | the size its glyphs are drawn at now, in pixels of the render target, 4 to 48 |
| `sharp` | whether that is the size on the screen. `false`: size times scale is beyond 4 to 48, and the glyphs are stretched from `px`. The other numbers are right all the same |

- **Call it when your addon starts or when the player changes the setting, never from a packet or
  mouse handler.** It opens the font and reads its metrics on the thread the game waits for: a
  millisecond or two, more the first time the system uses a font.
- The glyphs are drawn on the decode thread. The text appears from the first frame after that, a
  frame or two later.
- The same arguments give the same handle. A module can have eight fonts open. Handles end at `stop()`.
- Should the glyphs fail to draw (`prof().decode_failed` counts it), the text is missing and the handle
  stays good. `font()` with the same arguments tries again, at most every 2 seconds.
- Nothing is drawn above 48 pixels because of what it costs a 32-bit client. The page of glyphs is 1 MiB at
  48 px, 2 MiB at 64 and 4 MiB at 96, for every font and weight. For large headings use `H`.
- `nil, why` when the font is not installed (Windows would quietly offer another one, and `why` names
  it), is not an outline font, or the size is out of range. Which fonts there are differs from PC to
  PC, and so do their pixels: always have the client's font to fall back on.
- After `screen()` with another `f` the handles still work, and layers are redrawn at the new size.
  Advances are whole pixels, so they change with `f`: ask `font_metrics()` and lay out again.
- Two addons with the same font at the same size share one texture.

### `font_have(name) -> true | false`

Whether `font()` would find a font of that name, without opening one: for a settings screen that steps through a list
and skips what this PC lacks.

```lua
local names = {}
for _, name in ipairs({'Tahoma', 'Verdana', 'Segoe UI', 'Arial'}) do
    if nui.font_have(name) then names[#names + 1] = name end
end
```

- It is the check `font()` itself makes, with [the names it takes](#fontname-size--weight---handle-metrics), so the two agree on every name: a font Windows would put in its place, a bitmap
  font and a font without Latin letters are all `false`. `font()` can still refuse a name that is there for its size or
  weight, because eight fonts are open, or before `start()`.
- It makes no page and no cache entry, takes no lock, and works before `start()`. Anything that is not a string is `false`.
- Cost, measured under Wine: 0.01 ms a name, and 0.3 to 0.5 ms for the first one in a process. A few names in the
  handler of a click are fine. On Windows it is not measured: ask for a long list once, when the addon loads.

### `font_metrics(handle)`, `font_w(handle, text)`, `font_free(handle)`

The metrics again; the width of a UTF-8 string, for text beyond ASCII; drop a font.

### `icon(item_id) -> boolean` and `icon_pixels(item_id) -> string`

Whether the client has an icon for that item, and its 32 by 32 BGRA pixels as a 4,096-byte string
if you want to do something else with them. Drawing one is the `I` command; you do not need either
of these for that. `icon` is `false` before `start`. `icon_pixels` reads the file on the Lua thread, and
returns `nil` when there is no such icon.

An icon is cut from the client's item DATs on a thread of this module's own, ahead of any picture
waiting there. `layer()` does not wait for it: an icon seen for the first time is drawn from the first
frame after its cut, a frame or two later.

While the DAT with an icon cannot be opened (another program holds it), `icon` is `false` and the icon is
not drawn. That is not remembered: a `layer()` or `icon()` a second or more later tries the file again, and
so does the first one after `stop()` and `start()`. A layer that is not sent again does not try.

### `icon_pages(on) -> true` or `nil, err`

How this module keeps its item icons. By default (`false`) each icon is a texture of its own, shared
with every other addon that draws it, and each is a draw call. With `icon_pages(true)` the module puts
its icons side by side on textures of its own, 225 to a page, so a window with 600 icons is 3 draw
calls instead of 600. The pixels are the same.

Turn it on for a window with a hundred or more different icons. Leave it off for a handful: a page is
1 MiB, and its icons are not shared with other addons.

Call it before the first layer; while the module has a layer, a change is refused. The setting stays
until you change it, over `stop()` and `start()` too. There are at most 8 pages (1,800 icons); a module
that draws more gets a texture for each of the rest. Pages nothing draws from are given back after 10
seconds, except one kept spare while others are in use, so icons that were just scrolled away come back
at once.

### What one draw may make

A window opened for the first time can need hundreds of new textures. One draw makes at most 16, at
most 4 MiB, and starts no more after 2 ms; it puts at most 64 icons on pages. The rest follow in the
next draws, and until then they are not drawn: a window of 200 new icons fills in over about 13 frames, a
quarter of a second, or 4 frames with `icon_pages`. One texture is always allowed, so a picture over 4 MiB
still appears. Textures another module already made cost nothing and are not counted. A frame drawn on
the Lua thread, as offline test harnesses do, has no limit.

## Layout

### `metrics() -> table`

`nil` before `start`. It builds a new table on every call, so keep the one you have.

| Field | What |
|---|---|
| `moji` | 96 advance widths, ASCII 0x20 to 0x7F, for the body font. The width of character `c` is `moji[c:byte() - 31]` |
| `base` | the body font's baseline: the letters of a `T` stand this many units under its `y`. Read from the font's own pixels when the art is loaded, 14 where that fails (and on the client nui was written against). For a system font in its place, `F`'s `y` is `T`'s `y + base - ascent` |
| `title` | 95 glyphs of the nameplate serif, ASCII 0x20 to 0x7E, each a list of three numbers: width, height, top. A text drawn with `H` at cap height `px` is as wide as the sum of its widths, with 4 for a space, times `px / title[46][2]` (46 is `M`) |
| `wtitle` | 95 advances for the window-title font; absent when that font could not be read |
| `from_game` | false when the client's own width table could not be read and fallbacks are in use |
| `title_font` | false when the nameplate serif is not available |

These are the client's own numbers, so a string you measure measures the same in game.

## The window style

### `wintype(n)`

Draw in window style `n`, 1 to 8. The layers are built again in the new style by themselves. It reads
the style's art on the Lua thread, a few milliseconds, so call it only when the style changed. Before
`start` the number is only kept.

### `wtread() -> type, source`

The style the player has chosen, read from the client's config table. `source` is `"config"` or
`"watch"`. `nil` when it cannot be read. Call it when you load and about once a second, and pass the
result to `wintype` when it differs from the last one.

### `wtfind(value [, restart])` and `wtwatch(rva, enc)`

A fallback scanner for a future client where the config table has moved: ask the player what style
they are using, call `wtfind` with it, and `wtread` uses what it learns. Most addons never need
these.

## The controller

nui can read the pad the game reads, and keep presses from the game while the addon uses them. It
hooks the client's XInput read once per process, shared by every nui module (PadHook 1, see
[abi.md](abi.md)). Since PadHook revision 3, the hook patches the client's own XInput wrapper in `FFXiMain.dll`.
Where that wrapper is not found, it hot-patches `xinput1_3.dll!XInputGetState` instead. Only XInput is
read in this version. With the client's **Enable XInput** setting off, the game uses DirectInput, and
`pad()` never sees a pad.

### `pad_start([flags]) -> ok, msg [, retry_ms]`

Join the pad hook, and patch the client's XInput read if no module has. On the client's wrapper
(revision 3), this succeeds before the client loads its XInput shim, and in DirectInput mode too.

When the wrapper is not found, the hook tries `xinput1_3.dll!XInputGetState`. As with `start()`,
`retry_ms` then means try again later (`xinput1_3.dll` is not loaded yet, or the wrapper can still
work). No `retry_ms` means never in this process: the wrapper is refused for good, and the function
is already hooked by another tool or is not hot-patchable. `msg` gives the reason for both routes. `flags` may contain `nosig`, which always takes both not-found paths (the
fail-closed test).

### `pad() -> seq, buttons, lt, rt, lx, ly, rx, ry, index, holding`

What the game last read, raw (before any mask), from the user index that last read a connected pad.
Returns numbers, not a table, so polling it every frame allocates nothing. Before `pad_start` it returns
`nil`, and after a torn read only the `-1`: look at `seq` before you use the rest.

| Value | What |
|---|---|
| `seq` | changes with every change of the rest; 0 = nothing read yet; -1 = the read was torn (try next frame) |
| `buttons` | `XINPUT_GAMEPAD_*` bits; `0x10000` LT held, `0x20000` RT held |
| `lt`, `rt` | 0 to 255 |
| `lx`, `ly`, `rx`, `ry` | -32768 to 32767 |
| `index` | the XInput user index, -1 when not connected |
| `holding` | this module holds the pad |

Each call is also the hold's heartbeat: poll it from `prerender`. On the client's wrapper, the first
call that finds the client's shim loaded also pins `xinputdll.dll`, so the client can never unload it
while a read is on its way through the hook.

### `pad_capture(on)`

Hold the pad (`true`) or give it back. While held, new presses, the sticks and the triggers are hidden
from the game; see [abi.md](abi.md) for the exact rules on buttons held across the change. A hold
lapses by itself 250 ms after the last `pad()`. Returns `false` when `pad_start` has not succeeded;
so do `pad_chord` and `key_hide` for their hooks.

### `pad_chord(buttons)` (revision 2)

The buttons that, pressed together, take your pad: `0xC0` for L3 + R3. The hook keeps that chord from
the game, even when the game maps those buttons itself. You still see it raw in `pad()`, and call
`pad_capture(true)` yourself. A chord button pressed alone reaches the game up to 150 ms late, and
a tap of one still reaches it. `0` turns the chord off.

### `pad_config() -> {key, padmode, padsin}` or `nil, why`

The game's own pad settings, read from the registry, as the client's config tool writes them:
`padmode` is six comma-separated flags (the sixth is Enable XInput), `padsin` is 27 button ids, one per
game action (5 Cancel, 6 Main menu, 7 Confirm, 8 Active window, ...).

### `pad_status() -> table`

`state` (`live`, `waiting`, `blocked`, `no bus`), `describe` (one line), `joined`, `holding`, `calls`,
`clients`, `masked`, `hidden`, `lapses`, `reads`, `source`, `site`, `rev`, `owner_rev`.

Since revision 3 it also has:

| Field | What |
|---|---|
| `route` | `wrapper` (the client's XInput wrapper), `export` (`xinput1_3.dll!XInputGetState`), or `none` while nothing is patched |
| `shim` | on `wrapper`: the client has loaded `xinputdll.dll` (it has not with Enable XInput off) |
| `pinned` | on `wrapper`: this module has pinned `xinputdll.dll` |

`site` is the patched address: the wrapper on `wrapper`, the function on `export`. `describe` names the
route, for example `live at FFXiMain's XInput wrapper 10008EA0; 1 client: chronicle r3 (drives)`.

### `pad_stop()`

Give the pad back and leave the hook. `stop()` and unloading do this too.

## The keyboard

nui can keep single keys from the game. Windower's `keyboard` event cannot do that: a `true` return
leaves the key with the game. `keyboard_blockinput` blocks every key, so the player cannot chat, use a
macro or run a Windower bind meanwhile. nui patches the client's two keyboard reads once per
process, shared by every nui module (KeyHook 1, see [abi.md](abi.md#keyhook-1)). The keys you name
are hidden from the game's actions: the camera, the menus, the action bindings, and Enter and Escape
in the chat line.

What the hook does not see: the chat line's own keys. Space, `/` and typed characters reach the chat
line as window messages, so a key you hide can still open the chat line or type into it. While the
player types into your addon, use `keyboard_blockinput` to keep the text from the game.

Windower reads the keyboard before nui does. Its `keyboard` event, its binds and its console see every
key, hidden or not.

### `key_start([flags]) -> ok, msg [, retry_ms]`

Join the key hook, and patch the client's keyboard reads if no module has. `retry_ms` means try again
later (`FFXiMain.dll` is not loaded yet, which never happens in game). No `retry_ms` means never in this
process: the reads were not found, are not unique, or do not have the expected shape. Keep keys from
the game some other way then. `msg` gives the reason. `flags` may contain `nosig`, which always takes
the not-found path (the fail-closed test).

### `key_hide(code, ...)`

The DirectInput key codes (0 to 255) to hide from the game, one argument each. To pass a list, call
`key_hide(unpack(t))`. With no codes, nothing is hidden. Each call replaces the list before it, and
each call is also its heartbeat. The list lapses by itself 250 ms after the last call, so call it
every frame while it holds keys, from `prerender`.

The hook decides each press when the game first reads it: hidden if its key is in the list then. A
hidden press stays hidden until its release, even after the key leaves the list or the list lapses. A
press the game saw stays the game's until its release, even if the key goes into the list meanwhile.
So the game never sees half a press. The hook decides a tap shorter than a frame the same way.

### `key_status() -> table`

`state` (`live`, `waiting`, `blocked`, `no bus`), `describe` (one line), `joined`, `hiding` (this
module's list holds keys), `keys` (how many), `held_hidden` (presses hidden now, until their release),
`reads`, `events`, `hidden`, `dropped`, `ended`, `lapses`, `calls`, `clients`, `rev`, `owner_rev`,
`site_state`, `site_events`, and `device`: the module that owns the keyboard device the game reads
(`Hook.dll` for Windower's wrapper). `describe` reads, for example, `live at FFXiMain's keyboard
reads 10005A89, 10005B20; 1 client: chronicle r1 (drives, hides 10)`.

### `key_stop()`

Give the keys back and leave the hook. `stop()` and unloading do this too.

## Changes from 1.3.1

What an addon written for 1.3.1 can notice. Its layer texts and calls work as they are.

| Where | 1.3.1 | Now |
|---|---|---|
| `screen()` result | `true` | `true, f`: the scale in use |
| `f` outside 0.25 to 4 | 1 was used | the nearest limit is used |
| `f` that is not a finite number | 1 was used | `nil, why`, and nothing changes |
| `icon(id)` | read the icon | answers from the id and the file's size, and reads no pixels. For a file that could not be opened it is `false`, and a call a second or more later asks again |
| a new icon in `layer()` | read on the Lua thread, there in the next frame | cut on the decode thread, there a frame or two later. One that cannot be read is not drawn |
| many new textures | all in one frame | at most 16, 4 MiB or 2 ms a draw; the rest [in the next ones](#what-one-draw-may-make) |
| scales that are not whole | texels and thin lines fell between pixels | art is sampled at the texel under each pixel, and lines up to 4 units thin are fitted to whole pixels. Whole scales draw the same pixels as before |
| addons on top of each other | by their place in the hook's list | by `order()`, then as before |
| an addon that takes a place freed during a frame | could be drawn in that frame | is first drawn in the next one |
| `layer_pos()` with a clip | built every quad | builds what is in view |
| a Lua state that closes without `stop()` | could end in a crash | stops the module, and waits for a draw in progress |
| the command `F` | `unknown command` | text in a system font, blended (`style` 0 and 1) or added like `T` (2 and 3) |
| handles of `tex_load()` | counted by pictures | shared with `font()`: do not assume the next number |
| `metrics()` | | more fields: `base`, the baseline of `T` |
| `status()` | | `rev` is 3, `pictures` leaves out fonts; more fields |
| `prof()` | | more fields |
| a picture file that is damaged | read by stb_image 2.30 | read by 2.34, with its fixes for bad PNG, JPEG and BMP files and one change of nui's own ([Licence](../README.md#licence)) |

New: `order`, `mouse`, `font`, `font_have`, `font_metrics` (with `sharp`), `font_w`, `font_free`, `icon_pages`, and
`screen()`'s last argument `ui_w`. A copy of nui from between the two releases that has `F` without `font_have` draws
`style` 2 and 3 as plain text, without the shadow. Test for one (`if nui.font then`) only if your Lua can meet an older DLL of your own.

## Diagnostics

### `status() -> table`

The table worth putting behind a `//youraddon status` command.

| Field | What |
|---|---|
| `running`, `message` | whether it is drawing, and why not |
| `hook`, `hook_state`, `describe` | the shared hook: `live`, `waiting`, `blocked` or `no bus`, and one line a player can read out to you |
| `owner`, `owner_rev`, `rev`, `clients`, `slot`, `site` | who drives the hook, who else is on it, where it is patched |
| `drawing` | running, and not held back by a texture upload that failed and is being retried |
| `device_ok`, `calls`, `drawn`, `uploads` | the renderer |
| `layers`, `quads`, `batches` | what all the layers you have now came to |
| `pictures`, `fonts` | loaded and open now |
| `drawn_batches` | batches drawn in the last frame, all layers together. At a fractional scale thin lines are fitted to whole pixels after the layer is built, which can add a few to `batches`; a texture that is not there yet leaves its batches out |
| `last_us`, `max_us` | time in the last draw, and in the longest since `start` |
| `build_us` | time in the last `layer()` or `layer_pos()` that built quads |
| `cache` | `shared`, `why`, `shared_textures`, `private_textures`, `hits`, `creates`, `live_kb`, `clients`, and more |
| `icon_pages`, `pages`, `page_icons` | whether item icons go on pages, how many pages there are now, and how many icons the layers draw from them. Pages count in `cache.private_textures` |
| `icons_pending` | icons waiting to be cut |
| `native_errors`, `pending_releases`, `final_render` | counters that should stay at zero or near it |
| `window_type`, `scale`, `view_f`, `rt_w`, `rt_h`, `ui_w`, `ui_h`, `ui_found` | the style and scale in use, the size of the target drawn into, the game's UI size as the client holds it |
| `assets` | what was read from the install, and what was missing |

`site` is the address of the patched wrapper as a hex string of eight digits, and `00000000` while no
module has patched it. Before the first `start` got as far as the hook there is no `site` (`nil`). There are more fields than these; they are for nui's own tests and may change.

### `prof() -> table`

Counters since the last call, then reset. Render thread, Lua thread and decode thread are reported
separately: lock waits, build times, commands run (`cmds`), draws, uploads, file reads, decode failures, fonts opened
(`font_opens`, `us_font_max`) and font pages drawn (`font_pages_bg`). `batches` here is the average drawn
per frame, counted as `status().drawn_batches` is. Reading it costs
nothing between calls, so it is safe to poll.

`cmds` counts the commands that `layer()`, `layer_pos()` and `wintype()` ran to build quads. Read it
around one scroll step: it should be near the number of commands in view. If it is the whole layer on
every step, the layer has no clip, or its text is sent again each time.

For item icons and the limits of one draw:

| Field | What |
|---|---|
| `icons_bg`, `us_icons_bg`, `us_icons_bg_max` | icons cut on the decode thread, the time they took, and the longest one |
| `icons_failed` | of those, the ones that could not be read; they are not drawn until a layer shows them anew. An id without an icon is not cut and does not count |
| `icons_pending` | icons waiting to be cut now |
| `cell_fills` | icons put on pages |
| `capped` | draws that left something for the next draw |

`decodes_bg`, `decode_failed` and `decodes_pending` count pictures only.

### `us() -> number`

Microseconds since the module was opened, from the performance counter. Useful because Windower's
own clock is not fine enough to measure a frame.
