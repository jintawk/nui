--[[
    offline.lua - run bagdemo without the game: the addon's own Lua and DLL, a real Direct3D 8 device, and
    a small stand-in for Windower that fires the events.

        lua example/addon/offline.lua <out dir> [ui scale] [width height]

    Same environment as ../render.lua: NUI_TEST_HOST, NUI_FFXI_COPY, NUI_FFXI_DIR. BAGDEMO_DIR is the folder
    build.sh made (default: out/bagdemo beside this file). It checks what the addon does, prints what each
    handler and each prerender cost, and writes pictures for ../raw_to_png.py.

    The UI scale (default 1) and the game window's size (default 1920 1080) are the player's. The checks ask the
    module where the window is and how large its units are, so they hold at any of them.

    The stand-in only knows what bagdemo uses. Real parts: the DLL, its drawing, the fonts, the icons. Made
    up: Windower's functions and events, the inventory, the config and resources libraries.
]]
local out = arg[1] or 'out'
local UI = tonumber(arg[2]) or 1
local X_RES, Y_RES = tonumber(arg[3]) or 1920, tonumber(arg[4]) or 1080
local HERE = (arg[0] or 'offline.lua'):match('^(.*[/\\])') or ''
local ADDON = (os.getenv('BAGDEMO_DIR') or HERE .. 'out/bagdemo'):gsub('\\', '/') .. '/'
local HOST = assert(os.getenv('NUI_TEST_HOST'), 'set NUI_TEST_HOST')
local COPY = assert(os.getenv('NUI_FFXI_COPY'), 'set NUI_FFXI_COPY')
local DIR = assert(os.getenv('NUI_FFXI_DIR'), 'set NUI_FFXI_DIR')

package.loadlib(COPY, 'luaopen_none')                   -- the client's code: the hook patches this copy
package.cpath = HOST .. '/?.dll;' .. package.cpath
local T = require('cr_testhost')
assert(T.make_device())

-------------------------------------------------------------------------------
-- The stand-in for Windower
-------------------------------------------------------------------------------
local handlers, chat, now = {}, {}, 100
os.clock = function() return now end                    -- time moves when frame() says so

local bag = {max = 80, count = 0, enabled = true}
for i = 1, 80 do bag[i] = {id = 0, count = 0, slot = i, status = 0} end
local info = {logged_in = true, chat_open = false}

_addon = {}
windower = {
    addon_path = ADDON,
    register_event = function(...)
        local a = {...}
        for i = 1, #a - 1 do
            handlers[a[i]] = handlers[a[i]] or {}
            table.insert(handlers[a[i]], a[#a])
        end
    end,
    add_to_chat = function(_, s) chat[#chat + 1] = s end,
    get_windower_settings = function()
        return {x_res = X_RES, y_res = Y_RES, ui_x_res = X_RES / UI, ui_y_res = Y_RES / UI}
    end,
    ffxi = {
        get_info = function() return info end,
        get_items = function(id) return id == 0 and bag or nil end,
    },
}

local ITEMS = {
    {4096, 'Fire Crystal', 12}, {4097, 'Ice Crystal', 12}, {4098, 'Wind Crystal', 7}, {4099, 'Earth Crystal', 3},
    {4100, 'Lightng. Crystal', 12}, {4101, 'Water Crystal', 1}, {4102, 'Light Crystal', 9}, {4103, 'Dark Crystal', 2},
    {4112, 'Potion', 12}, {4116, 'Hi-Potion', 6}, {4128, 'Ether', 4}, {4148, 'Antidote', 12}, {4150, 'Eye Drops', 12},
    {4151, 'Echo Drops', 12}, {4145, 'Elixir', 1}, {4155, 'Remedy', 5}, {4165, 'Silent Oil', 12},
    {4164, 'Prism Powder', 12}, {4509, 'Distilled Water', 1}, {640, 'Copper Ore', 12}, {641, 'Tin Ore', 12},
    {643, 'Iron Ore', 8}, {644, 'Mythril Ore', 1}, {1126, "Beastmen's Seal", 99}, {17440, 'Kraken Club', 1},
    {4381, 'Meat Mithkabob', 11}, {4488, "Jack-o'-Lantern", 1}, {4356, 'White Bread', 3},
}
local names = {}
for i, it in ipairs(ITEMS) do
    names[it[1]] = {id = it[1], en = it[2]}
    bag[i] = {id = it[1], count = it[3], slot = i, status = 0}
end

local store, saves, on_settings = nil, 0, {}
package.preload.config = function()
    return {
        load = function(defaults) store = defaults return store end,
        save = function() saves = saves + 1 end,
        register = function(s, fn) on_settings[#on_settings + 1] = function() fn(s) end end,
    }
end
package.preload.resources = function() return {items = names} end

-- The addon calls start() without a folder, and in game nui finds the install by itself. Here FFXiMain is a
-- copy outside the install, so start() is told where the art is. screen() and layer_pos() are listened to, not changed.
package.path = ADDON .. '?.lua;' .. package.path
package.cpath = ADDON .. 'libs/?.dll;' .. package.cpath
local N = require('_bagdemo')
local real_start = N.start
local refuse = 1                                        -- the first start() says "try again", as a missing hook does
function N.start()
    if refuse > 0 then refuse = refuse - 1 return real_start(DIR, 'nosig') end
    return real_start(DIR)
end
local f = 1                                             -- screen px to one Lua unit, as the module has it
local real_screen = N.screen
function N.screen(...)
    local ok, r = real_screen(...)
    if ok then f = r end
    return ok, r
end
local at = {x = 0, y = 0}                               -- where the window is drawn; its frame is layer 1
local real_layer_pos = N.layer_pos
function N.layer_pos(id, x, y, ...)
    if id == 1 then at.x, at.y = x, y end
    return real_layer_pos(id, x, y, ...)
end

-------------------------------------------------------------------------------
-- Events, frames, checks
-------------------------------------------------------------------------------
local cost = {}                                         -- worst microseconds per event
local function fire(name, ...)
    local result
    local t0 = N.us()
    for _, fn in ipairs(handlers[name] or {}) do result = fn(...) or result end
    local us = N.us() - t0
    cost[name] = math.max(cost[name] or 0, us)
    return result
end
local function frame(n)
    for _ = 1, n or 1 do
        now = now + 1 / 60
        fire('prerender')
        T.fill(0xFF27323F)
        if N.status().running then T.frame(N.status().site) end     -- before that there is no hook to run
    end
end
local shots = assert(io.open(out .. '/shots.txt', 'w'))
local function shot(name)
    frame(2)
    -- the back buffer is 3840 px wide, more than the window: nui scales by itself, as it does under supersampling
    local k = 3840 / X_RES * f
    local x, y = math.floor((at.x - 12) * k), math.floor((at.y - 12) * k)
    local x1, y1 = math.floor(x + 364 * k), math.floor(y + 316 * k)
    x, y, x1, y1 = math.max(0, x), math.max(0, y), math.min(3840, x1), math.min(2160, y1)
    assert(T.dump_rect(out .. '/' .. name .. '.raw', x, y, x1, y1))
    shots:write(('%s %d %d %d %d\n'):format(name, x, y, x1, y1))
end
local passed = 0
local function check(what, ok)
    if not ok then io.stderr:write('FAIL: ' .. what .. '\n') os.exit(1) end
    passed = passed + 1
end

-- the mouse, in the window's own units; the event carries whole UI pixels
local function ui_px(units) return math.floor(units * f / UI + 0.5) end
local function mouse(kind, x, y, delta)
    return fire('mouse', kind, ui_px(at.x + x), ui_px(at.y + y), delta or 0, false)
end
local W, H, TOP = 340, 292, 4                           -- bagdemo's window, and what its title needs above it
local function room() return math.floor(X_RES / f) - W, math.floor(Y_RES / f) - H end
local function on_screen()
    local rx, ry = room()
    return at.x >= 0 and at.y >= TOP and at.x <= math.max(0, rx) and at.y <= math.max(TOP, ry) and rx >= -1 and ry >= TOP - 1
end
-- press on the title, move by (dx, dy) UI pixels, release; true if the window went along, as far as the screen goes
local function drag(dx, dy)
    local rx, ry = room()
    local px, py = ui_px(at.x + 30), ui_px(at.y + 10)
    local x = math.max(0, math.min(rx, at.x + dx * UI / f))
    local y = math.max(TOP, math.min(ry, at.y + dy * UI / f))
    fire('mouse', 1, px, py, 0, false)
    fire('mouse', 0, px + dx, py + dy, 0, false)
    fire('mouse', 2, px + dx, py + dy, 0, false)
    frame()
    return math.abs(at.x - x) <= 1 and math.abs(at.y - y) <= 1      -- whole units
end
local function click(x, y) return mouse(1, x, y), mouse(2, x, y) end
local function key(dik) fire('keyboard', dik, true, 0, false) frame() fire('keyboard', dik, false, 0, false) frame() end

assert(loadfile(ADDON .. 'bagdemo.lua'))()
for _, fn in ipairs(on_settings) do fn() end            -- config does this at load
fire('load')

frame()
check('start() was refused once, and said so once', not N.status().running and #chat == 1)
now = now + 6
frame(3)
check('it started by itself', N.status().running)
check('four layers', N.status().layers == 4)
check('the saved place, as far as the screen allows', on_screen() and (at.x == 200 or at.x < 200 and at.x == room()))
check('the key hook is joined', N.key_status().joined)
shot('bagdemo_open')

local before = N.prof()
frame(60)
local idle = N.prof()
check('an idle second sends and moves nothing', idle.layers == 0 and idle.layer_pos == 0 and idle.draws == 60)

mouse(0, 100, 66 + 34 * 2 + 5)
check('a move is not kept from the game', not mouse(0, 100, 66 + 34 * 2 + 5))
local down, up = click(100, 66 + 34 * 2 + 5)
check('a click on row 3 is kept and prints it', down and up and chat[#chat] == 'bagdemo: Wind Crystal')
check('a click outside is the game\'s', not click(-20, -20))

click(100, 70)
frame()
check('the window has the keys', N.key_status().hiding)
for _ = 1, 9 do key(208) end
key(28)
check('nine times Down, then Enter: row 10', chat[#chat] == 'bagdemo: Hi-Potion')
shot('bagdemo_keys')
info.chat_open = true
frame()
check('with the chat line open the game has the keys', not N.key_status().hiding)
info.chat_open = false
frame()
fire('keyboard', 1, true, 0, false)
frame()
check('Escape is still hidden while it is down', N.key_status().hiding)
fire('keyboard', 1, false, 0, false)
frame()
check('Escape gives the keys back', not N.key_status().hiding)

check('the wheel is kept over the window', mouse(10, 100, 100, -120))
for _ = 1, 40 do mouse(10, 100, 100, -120) end
frame()
click(100, 66 + 34 * 5 + 5)
check('scrolled to the end, the last row is the last item', chat[#chat] == 'bagdemo: White Bread')
shot('bagdemo_end')

local n = saves
click(270, 44)
check('the handler writes no file', saves == n)
frame(2)
check('prerender saved the setting', saves == n + 1 and store.by_name)
for _ = 1, 40 do mouse(10, 100, 100, 120) end
frame()
click(100, 70)
check('sorted by name', chat[#chat] == 'bagdemo: Antidote')

n = saves
check('dragged by the frame', drag(-30, -20) and drag(53, 41))
check('and saved', saves == n + 2 and store.pos.x == at.x and store.pos.y == at.y)
local x0, y0 = at.x, at.y
for _ = 1, 20 do drag(0, 0) end
check('a drag to where it was moves nothing', at.x == x0 and at.y == y0)
check('dragged past the corners, all of it stays on the screen',
    drag(9999, 9999) and on_screen() and drag(-9999, -9999) and at.x == 0 and at.y == TOP and drag(60, 40))

bag[29] = {id = 4383, count = 1, slot = 29, status = 0}
names[4383] = {id = 4383, en = 'Gold Lobster'}
fire('add item', 0, 29, 4383, 1)
now = now + 1
frame(2)
click(100, 66 + 34 * 5 + 5)
local rows = N.status().quads
fire('addon command', 'scale', '1.25')
frame()
click(100, 70)
check('the mouse still hits at another scale', chat[#chat] == 'bagdemo: Antidote')
drag(9999, 9999)
fire('addon command', 'scale', '2')
frame()
check('larger in the corner: still all on the screen', on_screen())
fire('addon command', 'scale', '1.25')
frame()
fire('addon command', 'status')
print(chat[#chat])
shot('bagdemo_scaled')

fire('addon command')
frame()
check('hidden: no layers, no clicks', N.status().layers == 0 and not mouse(1, 100, 100))
fire('addon command')
frame(2)
check('shown again', N.status().layers == 4)

fire('unload')
check('unload stops the module', not N.status().running)
T.fill(0xFF27323F)
shots:close()

print(('%d checks passed at UI scale %g, %d x %d'):format(passed, UI, X_RES, Y_RES))
for _, name in ipairs({'prerender', 'mouse', 'keyboard', 'addon command'}) do
    print(('  worst %-14s %6.0f us'):format(name, cost[name] or 0))
end
