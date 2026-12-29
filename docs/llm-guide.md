# Building an addon on nui

A walkthrough of one real addon, then recipes, performance, and what to do when something is wrong. It is written
for LLM coding agents, and works for people too. [AGENTS.md](../AGENTS.md) is the short version with the rules.
[lua-api.md](lua-api.md) and [layer-commands.md](layer-commands.md) are the reference.

- [How nui works inside](#how-nui-works-inside)
- [The walkthrough: bagdemo](#the-walkthrough-bagdemo)
- [Recipes](#recipes)
- [Performance](#performance)
- [Troubleshooting](#troubleshooting)
- [Before you call it done](#before-you-call-it-done)

## How nui works inside

Three threads are involved, and most rules follow from which one does what.

| Thread | What it does | What waits for it |
|---|---|---|
| Lua thread (Windower gives each addon one) | Your Lua. Every nui call. `layer()` parses the text and builds the quads here | The game waits for your packet, mouse, keyboard and incoming-text handlers. It does not wait for `prerender` |
| Render thread (the game's) | Draws the finished quads once per displayed frame, just before the game ends the frame. Creates the textures | The player sees this as the frame rate |
| Decode thread (the module's own) | Decodes pictures, cuts item icons, draws system-font glyphs | Nothing. The result appears when it is ready |

- **A layer** is a text of drawing commands. nui keeps the quads it built from it and draws them every frame until
  you send another text, move it, or remove it. You send nothing for a frame where nothing changed.
- **The hook** is one patch at the end of the game's frame. All nui addons in the process share it, whatever their
  versions, so an addon can also join a hook that another one installed.
- **Textures** (the game's art, icons, pictures) are shared between addons too, except icon pages.
- **Input** is yours. nui reads no mouse. It can hide single keys or the controller from the game when you ask.

## The walkthrough: bagdemo

[`example/addon`](../example/addon) is a complete addon: a window with a title, a scrolling list of what is in your
bag with item icons, a sort button, saved settings, mouse and keyboard, show and hide, and a clean unload. The Lua
below is cut from [`bagdemo.lua`](../example/addon/bagdemo.lua); read that file beside this text.

### 1. Native side and build

[`BagdemoModule.cpp`](../example/addon/BagdemoModule.cpp) is the whole native side: a name, `DllMain`, and one exported
function. [`build.sh`](../example/addon/build.sh) compiles it with nui's sources into `_bagdemo.dll` and makes a folder
that can be copied to Windower's `addons/`:

```sh
sh example/addon/build.sh       # -> example/addon/out/bagdemo/ {bagdemo.lua, layer.lua, libs/_bagdemo.dll}
```

### 2. Load the DLL

```lua
package.cpath = windower.addon_path:gsub('\\', '/') .. 'libs/?.dll;' .. package.cpath
do
    local ok, mod = pcall(require, '_bagdemo')
    if ok and type(mod) == 'table' then
        nui = mod
    else
        retry_at = nil
        say('_bagdemo.dll did not load: ' .. tostring(mod))
    end
end
```

With `pcall` a missing or wrong DLL gives one chat line and an addon that does nothing, not a Lua error.

### 3. Choose the units

```lua
local function apply_scale()
    local ws = windower.get_windower_settings()
    local ui = ws.x_res / ws.ui_x_res                   -- the player's UI scale
    local want = math.min(ui * settings.scale, ws.x_res / W, ws.y_res / (TOP + H))  -- never larger than the screen
    local _, f = nui.screen(ws.x_res, ws.y_res, true, want, ws.ui_x_res)
    screen_w, screen_h = math.floor(ws.x_res / f), math.floor(ws.y_res / f)
    clamp_window()
    place_dirty = true
end
```

and, before it, what keeps the window on the screen:

```lua
local function clamp_window()
    win.x = math.floor(math.max(0, math.min(screen_w - W, win.x)))
    win.y = math.floor(math.max(TOP, math.min(screen_h - H, win.y)))
end
```

- `f` is how many window pixels one Lua unit covers. With `f = ui`, your window is as large as the game's own.
- `true` lets nui follow the size of the target it draws into, so supersampling needs nothing from you.
- nui takes 0.25 to 4. Outside that it uses the nearest limit, so lay out with the `f` that `screen()` returns, not with
  the one you asked for.
- A large UI scale leaves few units: 1280 x 720 at UI scale 3 is 427 x 240, less than this window is high. `want` makes
  the window smaller there, so that all of it can be reached.
- A saved position can be off the screen after the player changed the UI scale. `clamp_window()` runs after a load, a
  drag and a scale change.
- `TOP` is 4: the title sits across the frame's upper edge and stands out above it, so a window at y = 0 would lose the
  top of its title.
- The last argument is for `mouse()`, the only place where the mouse's units are handled.

### 4. Start, and start again

```lua
local function start(now)
    apply_scale()
    window_type = nui.wtread() or 6
    nui.wintype(window_type)
    local ok, msg, retry_ms = nui.start()
    if ok then
        running, sent = true, {}
        adv = nui.metrics().moji
        nui.key_start()                                 -- if it fails, the game sees the keys too
        frame_dirty, list_dirty, place_dirty = true, true, true
    elseif retry_ms then
        retry_at = now + retry_ms / 1000
        if not told then told = true say(msg .. '; trying again') end
    else
        retry_at = nil                                  -- final: say why, never try again
        say(msg)
    end
end
```

| `start()` returns | Meaning | Do |
|---|---|---|
| `true, msg` | You are in. `metrics()` works from here on | Send layers |
| `false, msg, 5000` | nui did not find the code to hook, and no other addon has hooked it | Try again after 5000 ms, say so once |
| `false, msg` | It can never work in this process | Say `msg`, stop |

`prerender` calls it, so a retry is a comparison of two numbers per frame.

### 5. Four layers, so that little is rebuilt

| Layer | Holds | Sent again when | Moved when |
|---|---|---|---|
| `FRAME` | window, title, count, button, scroll bar track | the bag, the button or the focus changed | the window moves |
| `MARK` | the bar behind the marked row | never | the mark moves, or the list scrolls |
| `ITEMS` | icons, names, counts | the bag or the order changed | the list scrolls |
| `THUMB` | the scroll bar's thumb | the number of items changed | the list scrolls |

Each layer is drawn from (0, 0) and put in its place with `layer_pos()`. One function sends them, and sends only what
is new:

```lua
local function send(id, text)
    if sent[id] == text then return end
    local n, err = nui.layer(id, id, text)
    if n then sent[id] = text else say(tostring(err)) end
end
```

The list itself:

```lua
    local b, w = Layer.new(), LIST.x1 - LIST.x0
    for i, it in ipairs(items) do
        local y = (i - 1) * ROW
        local n = it.count > 1 and ('x' .. it.count) or ''
        b:icon(0, y + 1, 32, it.id)
        b:text(40, y + 9, fit(it.name, w - 40 - 50), WHITE)
        b:text(w - 6 - text_w(n), y + 9, n, DIM)
    end
    send(ITEMS, b:out())
```

`text_w` adds up `metrics().moji`, the widths the game's own font uses, so right-aligned text ends where you
expect. Names go through this first, because a tab in a name would end the field:

```lua
local function ascii(s) return (tostring(s):gsub('[^\32-\126]', '?')) end
```

### 6. Scroll with an offset and a clip

```lua
local function place_in_list(id, x, y)
    if not sent[id] then return end
    nui.layer_pos(id, win.x + x, win.y + y, LIST.x0 - x, LIST.y0 - y, LIST.x1 - x, LIST.y1 - y)
end
```

The clip rectangle is in the **layer's own coordinates**: it moves with the offset. A box that stands still on the
screen is therefore the box minus the offset. The items are placed with `place_in_list(ITEMS, LIST.x0, LIST.y0 - scroll)`.

A layer keeps its offset and clip when you send it a new text. `layer(id)` forgets both.

### 7. Handlers set variables, prerender draws

```lua
    if frame_dirty then draw_frame() frame_dirty, place_dirty = false, true end
    if list_dirty then draw_list() list_dirty, place_dirty = false, true end
    if place_dirty then place() place_dirty = false end
```

Ten mouse moves between two frames then cost one update, and the game never waits for a build. Things that need no
faster answer are asked once a second in the same handler: the player's window style, whether the module draws, and the
bag after an item arrived:

```lua
        drawing = nui.status().drawing
        local t = nui.wtread()
        if t and t ~= window_type and nui.wintype(t) then window_type = t end   -- nui redraws the layers
        if bag_dirty then read_bag() end                -- an item arrived, or the last read failed
```

### 8. The mouse

`mouse` gets `(kind, x, y, delta, blocked)`: 0 move, 1 and 2 left button down and up, 10 the wheel. Its first lines
turn the position into the window's own units:

```lua
    if not (running and shown and drawing) then return end
    mx, my = nui.mouse(mx, my)                          -- the event speaks UI pixels
    local x, y = mx - win.x, my - win.y
    local over = x >= 0 and x < W and y >= 0 and y < H
```

- `return true` keeps the event from the game. Do it for a press over your window, for the release of a press you kept,
  and for the wheel over your window. Leave plain moves to the game.
- A window that is not drawn must not take clicks, which is what `drawing` is for.
- `blocked` is true when another addon took the event already. Leave such a press alone.
- A press remembers what it went down on. The release acts only when it is on the same thing.

### 9. The keyboard

Windower's `keyboard` event sees each key but cannot keep it from the game. `key_hide()` does that, for the keys you
name, while you call it every frame:

```lua
    if focus then
        if windower.ffxi.get_info().chat_open then nui.key_hide()
        else nui.key_hide(200, 208, 201, 209, 28, 1) end    -- every frame: the list lapses after 250 ms
    end
```

Take keys only after a clear act of the player (here a click in the window), show that you have them (here the
brighter frame), and give them back on Escape, a click outside, an open chat line, and `lose focus`.

```lua
    if dik == ESCAPE then
        -- On the release: this event comes before the game reads the key, so a list emptied on the
        -- press would hand that same press to the game.
        if not down then set_focus(false) end
```

### 10. Settings, show and hide

Windower's `config` library reads the settings at load, and again at login, when it knows the character. Its callback
is the one place that applies them:

```lua
config.register(settings, function(s)
    win.x, win.y = s.pos.x, s.pos.y
    if nui and running then apply_scale() end
    show(s.visible and windower.ffxi.get_info().logged_in or false)
end)
```

- `config.save()` writes a file. The mouse handler sets `save_due`, and `prerender` saves.
- `config.save()` does nothing while nobody is logged in.
- A settings key with a space in it makes a file that `config` cannot read again.
- To hide, remove the layers with `layer(id)`. The module keeps running with nothing to draw.

### 11. Unload

```lua
windower.register_event('unload', function()
    if nui then pcall(nui.stop) end                     -- first: the game stops drawing this module here
end)
```

`stop()` also gives back held keys and the controller. Anything you save on unload goes after it.

If the handler fails, or the addon stopped with an error while it loaded, nui stops itself when Lua closes. Do not
count on it: until then the game goes on drawing your window.

### 12. Run it without the game

[`offline.lua`](../example/addon/offline.lua) loads the addon's own Lua and DLL, stands in for Windower, fires the events
(clicks, wheel, keys, commands), checks what happens, and writes pictures. [example/README.md](../example/README.md) lists
the variables it needs.

```sh
lua example/addon/offline.lua out 1.5       # 1.5: a player whose UI scale is 1.5
lua example/addon/offline.lua out 2 1280 720    # and a small game window: the addon's window has to be kept on it
python example/raw_to_png.py out
```

Always run it with a UI scale other than 1: it is the only way to see a wrong mouse conversion on a machine that uses 1.

| Checked by that run | Only in the game |
|---|---|
| Your Lua's logic, layout, drawing, hit testing, settings calls, the retry, `stop()` | Windower's real events and their order, real `config` and `resources` |
| That `key_start()` joins and `key_hide()` holds and lets go | That the game does not act on a hidden key |
| Pixels, at any UI scale and supersampling | Zoning, cutscenes, alt-tab, other addons beside yours |

## Recipes

The samples use these names from the walkthrough: `nui` (started), `Layer`, `say`, and `adv = nui.metrics().moji`.
The second one also uses `wrap` from the first.

### Measure and wrap text

The same code works for the game's chat font (`T`) and a system font (`F`): both give 96 advances for the characters
0x20 to 0x7F.

```lua
local function width(adv, s)
    local w = 0
    for i = 1, #s do w = w + (adv[s:byte(i) - 31] or adv[32]) end      -- 32 is '?', which stands in for the rest
    return w
end

local function wrap(adv, text, max)
    local lines, line, line_w = {}, nil, 0
    for word in text:gmatch('%S+') do
        local w = width(adv, word)
        if line and line_w + adv[1] + w <= max then
            line, line_w = line .. ' ' .. word, line_w + adv[1] + w
        else
            lines[#lines + 1] = line                                    -- nothing on the first word
            line, line_w = word, w
        end
    end
    lines[#lines + 1] = line
    return lines
end

local b = Layer.new()
for i, line in ipairs(wrap(adv, 'A long description of a quest that does not fit on one line.', 200)) do
    b:text(0, (i - 1) * 18, line, 'FFFFFFFF')                           -- the chat font's cell is 16 high
end
nui.layer(1, 0, b:out())
```

- A word wider than `max` sticks out. Clip the text, or cut the word.
- For UTF-8 in a system font, ask `nui.font_w(handle, text)`; the loop above counts bytes.
- `H` has its own widths: add up `metrics().title[i][1]`, with 4 for a space, and multiply by
  `px / metrics().title[46][2]` (46 is `M`, and the second number a letter's height).

### Let the player choose a system font

```lua
local face, fm                                      -- nil: the game's chat font
local function set_font(name, size)                 -- from start or a command, never from a mouse handler
    if face then nui.font_free(face) face, fm = nil, nil end
    if not name then return end
    local handle, m = nui.font(name, size)
    if handle then face, fm = handle, m else say(m) end       -- not installed: m says so
end

local base = nui.metrics().base                     -- where the chat font's letters stand under y
local function label(b, x, y, s, colour)            -- y is the chat font's, whichever font is drawn
    if face then b:font(face, x, y + base - fm.ascent, s, colour, false, true)      -- added, as b:text is
    else b:text(x, y, s, colour) end
end

set_font('Tahoma', 14)
local lines = wrap(fm and fm.adv or adv, 'Measured with the font it is drawn in.', 200)
local step = fm and fm.height or 18
local b = Layer.new()
for i, line in ipairs(lines) do label(b, 0, (i - 1) * step, line, 'FFFFFFFF') end
nui.layer(1, 0, b:out())
```

After `screen()` with another `f`, take `fm = nui.font_metrics(face)` and lay out again: the widths are whole pixels
and change with the scale. After `stop()` the handle is gone.

**On one line with the chat font.** `F`'s `y` = `T`'s `y` + `metrics().base` - `ascent`. Both fonts then stand on the same
line, so a layout made for `T` keeps its rows, and lines that stay in `T` match the others. Do not round the result.

**Blended or added.** `T` is drawn by adding light, as the game does it, and the game's colours are chosen for that.

| The text | Draw it with |
|---|---|
| In a window of the game's look, beside `T` or in its place, in the same colours | `b:font(face, x, y, s, colour, false, true)`: added (`style` 2), like `T` |
| In an exact colour, over a picture, or dark on a light panel | `b:font(face, x, y, s, colour)`: blended (`style` 0) |

Blended, the dim grey of a `T` palette loses half its contrast or more on a light window. Added text, like `T`, fades away on a bright
rectangle and can never be dark.

**A list of fonts to choose from.** Step through it with `nui.font_have(name)`, which answers in about 0.01 ms, and open
only the one the player stops at.

**Changing the scale.** With a font open, a `screen()` with another `f` opens it again on the calling thread: about 1.5 ms
for one font and 4 ms for three, 19 ms at worst (measured under Wine). Never call it from a mouse, keyboard or packet
handler: set a variable there, and call `screen()` from `prerender`.

### Scroll something long

bagdemo sends all its rows, at most 80. A layer of a few hundred rows is fine too: with a clip, a step costs what is
in view. Sending the text still grows with all of it, so for thousands of rows send only what is near the view, and
send again when the view leaves it:

```lua
local ROW, VIEW, WIDTH, X, Y = 18, 180, 300, 60, 80
local rows = {}
for i = 1, 2000 do rows[i] = 'Line ' .. i end

local first, last = 1, 0                            -- the rows the layer holds
local function show_rows(scroll)
    local a = math.floor(scroll / ROW) + 1          -- the rows in view: a to z
    local z = math.min(#rows, math.ceil((scroll + VIEW) / ROW))
    if a < first or z > last then
        local n = z - a + 1
        first, last = math.max(1, a - n), math.min(#rows, z + n)        -- a view above and a view below
        local b = Layer.new()
        for i = first, last do b:text(0, (i - first) * ROW, rows[i], 'FFFFFFFF') end
        nui.layer(2, 1, b:out())
    end
    local y = scroll - (first - 1) * ROW            -- the view's top in the layer, whose y = 0 is row `first`
    nui.layer_pos(2, X, Y - y, 0, y, WIDTH, y + VIEW)                   -- the clip is in the layer's coordinates
end
show_rows(0)
show_rows(35820)                                    -- the last page: (2000 rows - 10 in view) * 18
```

The rows are drawn relative to `first`, not at `(i - 1) * ROW`, so the list can have any length: `layer_pos()`
refuses an offset or a clip beyond ±32768 (row 1,820 here), and a command's own position is held to ±65536. Keep what
one layer holds within 32768 units. A list that sends all its rows once can be that tall and no taller.

### Hover and click

Record a rectangle for everything clickable while you draw it. Then what you see and what you hit cannot differ.

```lua
local hits = {}
local function button(b, x0, y0, x1, y1, text, action, hovered)
    b:rect(x0, y0, x1, y1, hovered and 'FFFFFF40' or 'FFFFFF20')
    b:text(x0 + 8, y0 + 4, text, 'FFFFFFFF')
    hits[#hits + 1] = {x0 = x0, y0 = y0, x1 = x1, y1 = y1, action = action}
end

local function hit(x, y)                            -- window units: nui.mouse(mx, my) - window position
    for i = #hits, 1, -1 do                         -- the last one drawn is on top
        local h = hits[i]
        if x >= h.x0 and x < h.x1 and y >= h.y0 and y < h.y1 then return h end
    end
end

local b = Layer.new()
hits = {}                                           -- empty it each time you draw
button(b, 10, 10, 90, 34, 'Reset', function() say('reset') end)
nui.layer(1, 0, b:out())
local h = hit(20, 20)
if h then h.action() end
```

- Inside a scrolled list add the scroll offset to `y`, and test the list's box first.
- Redraw for hover only when the thing under the mouse changed. Better, put the highlight in a layer of its own and move
  it, as bagdemo's `MARK` does.

### Pictures

```lua
local path = windower.addon_path .. 'data/map.png'
local pic, pw, ph = nui.tex_load(path, 512, 512)    -- PNG, JPEG or BMP, made to fit 512 x 512
local b = Layer.new()
b:rect(40, 40, 296, 296, '20283080')                -- what shows until the picture is there
if pic then
    b:pic(pic, 40, 40, 256, 256 * ph / pw, 0, 0, pw, ph, nil, 'linear')
else
    b:text(48, 48, 'No map', 'A8B0BCFF')            -- pw is the reason here
end
nui.layer(1, 0, b:out())
```

- The size is known at once, so lay out and send at once. The picture appears a frame or more later, by itself.
- Give a full path. A relative one starts at the game's folder, not at your addon's.
- `tex_load` reads up to 1 MiB of the file on the Lua thread. Call it when the player opens the page.
- Load a picture once and keep the handle. Each call makes a new handle; free it with `tex_free` when the page closes.
- A file whose header is fine and whose data is broken gives a handle and never appears. `prof().decode_failed` counts it.

### Item icons

`b:icon(x, y, 32, id)` is all you need; 32 is the size of the game's art. A new icon appears a frame or two after
`layer()`, and a window with hundreds of them fills over several frames, 16 textures at a time.

A window with a hundred or more different icons draws faster with pages:

```lua
if nui.icon_pages then nui.icon_pages(true) end     -- before the first layer(), once
```

For a handful leave it off: a page is 1 MiB, and its icons are not shared with other addons.

### Sizes, scales and sharpness

| Goal | `f` in `screen(x_res, y_res, true, f, ui_x_res)` |
|---|---|
| As large as the game's own UI | `x_res / ui_x_res` |
| The same, times a setting | `x_res / ui_x_res * size` |
| One unit is one window pixel | `1` |

- The game's art is sharpest when the drawn scale is a whole number. At 1.25 it is stretched. System fonts (`F`) stay
  sharp as long as size times scale is at most 48 pixels: 32 at scale 2 is 64, and is stretched from 48. Ask
  `font_metrics(font).sharp`.
- Use whole numbers for coordinates. `layer.lua` rounds them.
- The game has no event for a changed resolution. If your addon must follow one, compare `get_windower_settings()` once
  a second and call `screen()` when it differs. The layers are drawn at the new scale without being sent again.

### Several windows

Give each window its own layer ids, from 1 to 16 for the whole addon. `z` decides which is on top, and equal `z` is drawn
by id. To bring a window to the front, send its layers again with a higher `z`: `z` is an argument of `layer()`, so moving
a window in the order means sending its text.

```lua
local windows = {{x = 40, y = 40, text = 'One'}, {x = 120, y = 70, text = 'Two'}}
local function draw_windows()                       -- the list is in drawing order, the last on top
    for z, w in ipairs(windows) do
        w.id = w.id or z                            -- the id stays, z changes
        local b = Layer.new():window(0, 0, 220, 80, w.text):text(16, 36, w.text, 'FFFFFFFF')
        nui.layer(w.id, z, b:out())
        nui.layer_pos(w.id, w.x, w.y)
    end
end
draw_windows()
table.insert(windows, table.remove(windows, 1))     -- the first window comes to the front
draw_windows()
```

Look for the window under the mouse from the last to the first.

### Above or below other addons

`nui.order(10)` draws your whole addon after, so above, the nui addons with a lower order. The default is 0. Leave it
there unless the player asks; make it a setting if they do. It orders nui
addons only: not the game's UI, which nui is always above, and not Windower's text and image objects.

### Something that changes all the time

A clock or a bar that moves needs a new `layer()` for each step. Put it in a small layer of its own, and round the value
to what can be seen, so that equal texts are not sent:

```lua
local last_text
local function draw_timer(left, total)
    local b = Layer.new()
    b:gauge(0, 0, 200, 9, math.floor(left / total * 200) / 200, '7CD97CFF')     -- steps of one pixel
    b:text(206, -4, ('%d'):format(left), 'FFFFFFFF')
    local text = b:out()
    if text ~= last_text then last_text = text nui.layer(3, 5, text) end
end
draw_timer(41.7, 60)
```

### Hide with the game

nui does not know when the game hides its own windows. For cutscenes and menus with an NPC, Windower's `status change`
event says when the player's status becomes 4 (event):

```lua
local in_event = false
windower.register_event('status change', function(new) in_event = new == 4 end)    -- prerender hides or shows
```

### The controller

```lua
local pad_ok = nui.pad_start()
local last_buttons = 0
local function poll_pad(open)                       -- from prerender, every frame while your window is open
    if not pad_ok then return end
    nui.pad_capture(open)                           -- the game sees no new press while this is true
    local seq, buttons = nui.pad()                  -- also what keeps the hold alive
    if not seq or seq <= 0 then return end          -- nothing read yet, or changed during the read
    if buttons % 0x2000 >= 0x1000 and last_buttons % 0x2000 < 0x1000 then say('A pressed') end
    last_buttons = buttons
end
poll_pad(true)
poll_pad(false)
```

## Performance

### What costs what

Measured offline on one desktop PC, on Linux under Wine: the middle of 200 calls in a row. Read the numbers as "about",
and the proportions as the point. A single call between two frames on a busy PC took up to five times as long.

| Call | About | Grows with |
|---|---|---|
| `layer()`, 460 letters | 30 us | letters and other quads, 0.1 us each |
| `layer()`, 4,600 letters | 460 us | |
| `layer_pos()` to a new place, 4,600 letters, no clip | 430 us | the same: it builds every quad again |
| `layer_pos()`, the same layer clipped to 22 of its 100 lines | 60 us | the letters in view; the same with 1,000 lines |
| the first such step after a new text | 130 us | the whole layer: 1 ms for 1,000 lines |
| the same step with `F` text; with a shadow | 75 us; 145 us | |
| `layer_pos()` to the same place and clip | under 1 us | |
| `metrics()` | 9 us | keep the table, do not ask again |
| `status()` | 7 us | |
| `prof()` | 4 us | |
| `wtread()` | 2 us | |
| `wintype()` | 4 ms | |
| `start()` | 4 to 10 ms | |
| `tex_load()` | the time to read the file | file size, up to 1 MiB |

At 60 frames a second a frame is 16.7 ms, shared with the game and every other addon. Aim for:

| Where | At most |
|---|---|
| A mouse, keyboard, packet or incoming-text handler | 0.1 ms: set variables |
| A `prerender` in which something changed | 1 ms |
| A `prerender` in which nothing changed | 0.05 ms: no `layer()`, no `layer_pos()`, no string building |
| Opening a window or a page | 5 ms, once |

In bagdemo's offline run the worst mouse handler and the worst keyboard handler each take about 10 us.

Your own Lua is often the larger part. Two habits matter most:

- **Do not build the text to find out that it is the same.** Keep a flag that says something changed.
- **Join with the original `table.concat`.** Windower's `tables` library, which `config`, `resources`, `packets`, `sets` and
  `lists` load, replaces it with a loop that copies the result once per element. `layer.lua` uses
  `_raw.table.concat` when it is there. Do the same in your own code for anything longer than a few dozen pieces.

### Measure

`os.clock()` is too coarse in the game. Use `nui.us()`, and look at the worst pass, not the average:

```lua
local worst = 0
local function timed(fn, ...)
    local t0 = nui.us()
    fn(...)
    worst = math.max(worst, nui.us() - t0)
end
timed(function() nui.layer(1, 0, 'T\t0\t0\tFFFFFFFF\tHello') end)
```

`prof()` returns counters since the last call and resets them. Put it behind a command and call it twice, some
seconds apart:

| Field | Good | Otherwise |
|---|---|---|
| `layers` | near 0 while nothing changes | you send every frame: compare the text, or use a flag |
| `layer_us_max` | below 1000 | split the layer, or send only what is near the view |
| `layer_pos`, `pos_same` | near 0 while nothing moves | you place every frame |
| `cmds` | after one scroll step, about the commands in view | the layer has no clip, or you send its text on every step |
| `draws` | the frame rate times the seconds | see [Troubleshooting](#troubleshooting) |
| `us_draw_max` | after the first frames, well below 1000 | many batches or textures: see `batches` |
| `batches` | tens | icons: `icon_pages(true)`. Overlapping text and rectangles in one layer also split batches |
| `capped` | 0 after a window has filled | new textures arrive all the time |
| `reads_render` | 0 | the render thread had to read a file |
| `decode_failed`, `icons_failed` | 0 | a broken picture; an icon whose file could not be read. An item id without an icon does not count |
| `w_wait_max_us`, `wait_max_us` | below 50 | the two threads wait for each other |

`status()` tells the state now: `layers`, `quads` and `batches` for all layers you have, `drawn_batches` for the last
frame, `last_us` and `max_us` for the draw, `build_us` for the last `layer()` or `layer_pos()`.

Offline, a frame is drawn on the Lua thread and waits for all icons and pictures. Its draw times are not the game's, and
nothing appears late there.

## Troubleshooting

Ask `status()` first: `message`, `describe`, `running`, `drawing`, `drawn`, `layers`, `quads`. `drawn` must grow.

### Loading and starting

| Symptom | Cause | Fix |
|---|---|---|
| `module '_x' not found` | The DLL is not in a `package.cpath` folder, or has another name | Compare `libs/`, `package.cpath` and `require` |
| `%1 is not a valid Win32 application` | A 64-bit DLL | Build with the i686 compiler and `-m32` |
| `The specified procedure could not be found` | `luaopen_` name and file name differ | `luaopen__x` for `_x.dll`, also in `exports.def` |
| `The specified module could not be found`, and the file is there | The DLL needs a runtime DLL | Link with `-static -static-libgcc -static-libstdc++` |
| `not hooked: EndScene wrapper signature not found ...`, with a retry | The client's code is not what nui knows: a client update, or another tool changed it. Nothing is patched | Keep trying every 5 s: a newer addon may hook it. If it never works, take a newer nui |
| `not hooked: an older pre-release UiHook (ABI 1) holds the hook ...`, no retry | An addon built on a pre-release nui | Update that addon, restart the game |
| `UiHook is full` | 32 modules are registered | Unload something |
| `assets missing: ...` | The game's text font could not be read; the line names the file | Check the install. Other missing art does not stop `start()`: a plain frame is drawn |
| `FFXiMain.dll is not loaded (no game) ...` | Not inside the game, and no folder given | Offline, load the copy of the client first and pass the install's folder |

### Nothing, or the wrong thing, is drawn

| Symptom | Cause | Fix |
|---|---|---|
| `start()` is true, nothing shows | No layer was accepted | Look at what `layer()` returned: `nil, err` |
| `layer: line 12: T needs 5 fields` | Too few fields, or a newline inside the text. The count includes the letter | Clean the text; build with `layer.lua` |
| `layer: line 12: unknown command` | The text after a newline was read as a command | The same |
| Text stops in the middle | A tab in the text | The same |
| `layer: start() first`, `font: start() first` | Called before `start()` returned true | Wait for it |
| A layer is there, `quads` is 0 | Everything is clipped away | The clip of `layer_pos()` is in the layer's coordinates |
| `quads` is right, nothing shows | Off the screen, or alpha 00 | Colours are `RRGGBBAA`, alpha last. Check the position and `screen()` |
| A new text appears in an old place | A layer keeps its offset and clip | Call `layer_pos()`, or `layer(id)` first |
| Text is pale or gone on a bright rectangle | `T` adds light, and so does `F` with `style` 2 or 3 | Darken the rectangle, or use `F` with `style` 0 |
| Dim `F` text cannot be read on a light window, where the same colour is fine as `T` | `F` is blended, the colours were chosen to be added | `style` 2 |
| `F` stands higher or lower than the `T` it replaced | `y` is the top of the line for both, the fonts' ascents differ | `y + metrics().base - ascent` |
| `?` in the text | Not ASCII; one `?` for each byte | Replace the characters, or use `F` with UTF-8 |
| Everything is blurred | A scale that is not a whole number | See [Sizes, scales and sharpness](#sizes-scales-and-sharpness) |
| Pictures or fonts are gone after a restart of the module | `stop()` dropped them | Load them again after `start()` |
| A picture never appears | Broken data | `prof().decode_failed` |
| An icon never appears | No icon for that id: `nui.icon(id)` is false. Or its file could not be read: `prof().icons_failed` | A file that could not be opened is tried again by a `layer()` or `icon()` a second later |
| Icons arrive in groups | At most 16 textures a draw | Normal; `icon_pages(true)` for many |
| `icon_pages: call it before the first layer` | A layer exists | Remove all layers, or call it earlier |
| `font 'X' is not installed ...` | The player does not have it | Fall back to `T` |
| The window style does not follow the player's | `wtread()` was asked once | Ask it once a second |

### Input

| Symptom | Cause | Fix |
|---|---|---|
| Clicks land beside the target, more so further from the corner | The UI scale, or `f`, is missing in the conversion | `nui.mouse(x, y)`, with `ui_x_res` as `screen()`'s last argument |
| The game reacts to clicks on the window | The handler did not return `true` for the press | Return it for the press and its release |
| The player cannot click the game | `true` is returned outside the window, or while it is hidden | Test the rectangle, `shown` and `drawing` |
| A hidden key still acts in the game | `key_hide()` is not called every frame, or `key_start()` failed | Call it from `prerender`; print `key_status().describe` |
| Escape closes your window and opens the game's menu | The list was emptied on the press | Give the keys back on the release |
| `/` opens the chat line though it is hidden | The chat line reads typed characters another way | See [The keyboard](lua-api.md#the-keyboard) |

### The addon's Lua and the build

| Symptom | Cause | Fix |
|---|---|---|
| An argument of a command is always nil | A parameter called `arg` in a function with `...`; Lua 5.1 has a hidden local of that name | Give it another name |
| Stutter while the list is rebuilt | `table.concat` was replaced | `_raw.table.concat` |
| Stutter while the mouse moves | Drawing in the mouse handler | Set a flag, draw in `prerender` |
| The compiler cannot write the DLL | The game has it open | Build elsewhere, unload, copy, load |
| Your change has no effect | The old DLL is loaded | `lua unload` and `lua load`; `sync.py check --dll` |
| `sync.py` deleted a file | It was in `plugin/nui/` | Keep your files outside it |
| Offline: a crash in `T.frame()` | `status().site` is not an address before `start()` returned true | Draw frames only while `status().running` |

## Before you call it done

1. The offline run passes at UI scale 1, 1.5 and 3, and at 3 in a 1280 x 720 window, and you looked at the pictures.
2. A second in which nothing happens sends nothing: `prof().layers` and `prof().layer_pos` are 0.
3. No handler but `prerender`, commands and load draws, reads or writes a file, or calls `start`, `font`, `wintype`,
   `tex_load` or, with a font open, `screen`.
4. `start()` failing with a retry prints one line and recovers. Failing without one prints one line and stops.
5. Hidden means hidden: no layers, no clicks taken, no keys held.
6. Every press you keep has its release kept. A press that began in the game stays the game's.
7. Text from the game or a file is cleaned of tabs, newlines and, for `T`, `H` and `M`, of non-ASCII.
8. The window is clamped to the screen after a load, a drag and a scale change.
9. `unload` calls `stop()` first.
10. `plugin/nui/` is unedited, and `sync.py check --dll` says `current`.
11. In the game: load, reload, unload with another nui addon running; log out and in; zone; change the window style in the
    game's config; alt-tab.
