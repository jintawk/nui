# nui for an agent writing an addon

- nui draws windows, text, gauges, item icons and pictures inside Final Fantasy XI with Direct3D 8, in the game's own art.
- You compile it into your addon's own 32-bit DLL and call it from the addon's Windower Lua (stock Lua 5.1).
- It draws and measures. Layout, buttons, scrolling and settings are your Lua.

Read this page, then copy [`example/addon`](example/addon) and change it. The code in `src/` decides when a
document and the code disagree.

## Where to look

| You want | Read |
|---|---|
| A complete addon, explained piece by piece | [docs/llm-guide.md](docs/llm-guide.md) |
| Wrapping, scrolling, clicks, pictures, scaling, several windows | [docs/llm-guide.md, Recipes](docs/llm-guide.md#recipes) |
| Something does not draw, or stutters | [docs/llm-guide.md, Troubleshooting](docs/llm-guide.md#troubleshooting) |
| Every Lua call | [docs/lua-api.md](docs/lua-api.md) |
| Every drawing command | [docs/layer-commands.md](docs/layer-commands.md) |
| A helper that writes the commands | [example/layer.lua](example/layer.lua) |
| Drawing without the game | [example/README.md](example/README.md) |
| How addons share the hooks and textures | [docs/abi.md](docs/abi.md) |

## The files of an addon

```
addons/myaddon/
  myaddon.lua               the addon; the name must be the folder's
  layer.lua                 copied from example/layer.lua
  libs/_myaddon.dll         what you build
  plugin/MyaddonModule.cpp  the glue, below
  plugin/exports.def
  plugin/nui/               an exact copy of nui's src/ and its LICENSE; never edited
```

`plugin/MyaddonModule.cpp`, whole:

```cpp
#include <windows.h>
#include "host.hpp"

namespace { nui::HostConfig const kConfig {"myaddon", "1.0.0"}; }   // the name: 15 characters at most

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_DETACH) nui::host_detach();
    return TRUE;
}

extern "C" __declspec(dllexport) int __cdecl luaopen__myaddon(lua_State* L) {
    return nui::host_open(L, kConfig);
}
```

`plugin/exports.def`:

```
LIBRARY "_myaddon.dll"
EXPORTS
    luaopen__myaddon
```

Build, from `plugin/`, with MinGW-w64 for i686:

```sh
i686-w64-mingw32-g++ -std=c++17 -O2 -m32 -shared -Wall -Wextra -Inui MyaddonModule.cpp nui/*.cpp exports.def \
    -o ../libs/_myaddon.dll -s -static -static-libgcc -static-libstdc++
```

The three names must agree: the file `_myaddon.dll`, the function `luaopen__myaddon`, and `require('_myaddon')`.

## The smallest addon

```lua
_addon.name = 'myaddon'
_addon.version = '1.0.0'
_addon.commands = {'myaddon'}

local Layer = require('layer')
package.cpath = windower.addon_path:gsub('\\', '/') .. 'libs/?.dll;' .. package.cpath
local nui = require('_myaddon')

local running, retry_at, sent = false, 0, nil

local function start(now)
    local ws = windower.get_windower_settings()
    nui.screen(ws.x_res, ws.y_res, true, ws.x_res / ws.ui_x_res, ws.ui_x_res)   -- one unit = one pixel of the game's UI
    nui.wintype(nui.wtread() or 6)                                    -- the window style the player chose
    local ok, msg, retry_ms = nui.start()
    running = ok
    if not ok then
        retry_at = retry_ms and now + retry_ms / 1000                 -- no retry_ms: never try again
        if not retry_ms then windower.add_to_chat(167, 'myaddon: ' .. msg) end
    end
end

local function draw()
    local b = Layer.new()
    b:window(40, 40, 300, 90, 'My addon')
    b:text(60, 78, 'Hello', 'FFFFFFFF')
    local text = b:out()
    if text ~= sent then                                              -- only when something changed
        sent = text                                                   -- refused too: it would be again
        local n, err = nui.layer(1, 0, text)
        if not n then windower.add_to_chat(167, 'myaddon: ' .. err) end
    end
end

windower.register_event('prerender', function()
    local now = os.clock()
    if running then draw()
    elseif retry_at and now >= retry_at then start(now) end
end)

windower.register_event('unload', function() nui.stop() end)
```

## Rules

| Rule | Why |
|---|---|
| In `mouse`, `keyboard`, `incoming chunk` and `incoming text` handlers, only set variables. Draw in `prerender` | The game waits for those handlers. It does not wait for `prerender` |
| Never call `start`, `stop`, `wintype`, `font`, `tex_load`, `icon_pixels` or `wtfind` from those handlers | Each reads files or opens a font, or can wait for another thread |
| While a font is open, never call `screen()` from those handlers either: set a variable and call it from `prerender` | A new scale opens every font again on that thread: about 1.5 ms for one font, 4 ms for three, 19 ms at worst (measured under Wine). Without a font it takes 0.001 ms |
| Text in a system font that stands beside `T`, or replaces it, in a window of the game's look: `F` with `style` 2. Exact colours, text over pictures, dark text on light: `style` 0 | `T` is added to what is behind it and its colours are chosen for that. Blended, a dim one is lost on a light window |
| Give that `F` the `y` of the `T` + `metrics().base` - the font's `ascent`, not rounded | `y` is the top of the line for both, and the fonts' ascents differ |
| To list the fonts a PC has, ask `font_have(name)`, not `font(name, size)` | It opens nothing and gives the same answer, in about 0.01 ms |
| When `start()` returns `false` with a third value, call it again after that many milliseconds | Another addon may still install the hook |
| When it returns `false` without a third value, print the message and never call it again | It cannot succeed in this process. Running out of memory is the one exception, and not worth a retry |
| Call `layer()` when its text changed, not every frame | It parses the text and builds every quad on the Lua thread |
| Call `layer_pos()` when the position changed, and give long layers a clip | With a clip a step builds only what is in view; without one it builds every quad again |
| Give `screen()` Windower's `ui_x_res` as its last argument, and pass every mouse position through `nui.mouse(x, y)` | Windower reports UI pixels, layers have units of their own. The two are the same on a PC without UI scaling, so the mistake does not show there |
| Lay out with the `f` that `screen()` returns | It is the limit when you asked for less than 0.25 or more than 4 |
| Give `layer_pos()` its clip in the layer's own coordinates | The clip moves with the offset |
| Return `true` from the mouse handler only over your window, and keep the release of every press you kept | Anything else takes the player's clicks |
| While you hide keys, call `key_hide()` every frame; while you hold the pad, call `pad()` every frame | Both lapse after 250 ms |
| Never wait for a picture, an icon or a font | They are made on another thread and appear a frame or more later |
| Strip tabs and newlines from text, and turn non-ASCII into ASCII for `T`, `H` and `M` | A tab ends the field, a newline the command; those fonts have ASCII only |
| `unload`: call `stop()` first, then save | An error in the save must not leave the game drawing from a DLL that is going away |
| Load every handle again after `stop()` | `stop()` drops all pictures and fonts, and old numbers are never used again |
| Join long text with the original `table.concat`: `_raw.table.concat` once `config`, `resources` or another Windower library is loaded | Their `tables` library replaces it with a slow loop. `layer.lua` finds the original itself |
| Never edit `plugin/nui/` | `sync.py check` compares it byte for byte; add your native code in the glue file with `host_open`'s extra functions |
| Never change a shared-memory layout, and never take a new bus revision number in your copy | Every addon in the process shares them |

## Taking a new version of nui

1. Replace `plugin/nui/` with the new `src/` and `LICENSE`, whole. Or list the folder in `consumers.txt` and run
   `python sync.py sync`. Paths there are relative to the folder two levels above `sync.py`.
2. Build again. Addons with different versions of nui run side by side.
3. `python sync.py check --dll path/to/_myaddon.dll` says whether the DLL was built from this source.

The game locks a loaded DLL. Build to another path, `//lua unload myaddon`, copy the file, `//lua load myaddon`.

## Seeing it without the game

The same DLL draws into a hidden window. You need a copy of `FFXiMain.dll` as shipped (never the installed file itself),
a Final Fantasy XI install to read, and the stock 32-bit Lua 5.1 for Windows.

```sh
export NUI_FFXI_COPY=/path/to/copy/of/FFXiMain.dll
export NUI_FFXI_DIR="/path/to/FINAL FANTASY XI"
sh test/build_test.sh                          # all tests; also builds cr_testhost.dll into $NUI_TEST_OUT
sh example/addon/build.sh                      # the example addon
export NUI_TEST_HOST=/path/to/the/folder/of/cr_testhost.dll
mkdir -p out && lua example/addon/offline.lua out      # runs it with made-up events and checks it
python example/raw_to_png.py out               # pictures to look at (needs Pillow)
```

- **Windows:** run these in an MSYS shell.
- **Linux:** start `lua.exe` with `wine`, and set the variables in [README.md, On Linux](README.md#on-linux). Give the
  Windows programs `Z:/...` paths. The display must have a working output; a virtual one is enough.
- Look at the picture of every window you make. Then test in the game what cannot run here: Windower's real events, other
  addons beside yours, zoning, and alt-tab.

If you change nui itself, `sh test/build_test.sh --self-test` must pass too, and `test/docs_check.py` fails until a new
Lua call or command is in `docs/`.
