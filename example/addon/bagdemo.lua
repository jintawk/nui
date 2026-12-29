--[[
    bagdemo - a small, complete addon on nui: a window that lists what is in your inventory.

        //bagdemo               show or hide the window
        //bagdemo scale 1.25    its size, 0.5 to 2 (1 = the size of the game's own UI)
        //bagdemo status        what the module says about itself

    Drag the frame to move the window. The wheel scrolls. Click a row, or press Enter, to print the
    item's name. After a click in the window the arrow keys, Page Up, Page Down and Enter belong to it;
    Escape or a click outside gives them back to the game.

    The one rule everything here follows: event handlers only change variables. prerender compares and
    draws. The game waits for the mouse and keyboard handlers, and does not wait for prerender.

    docs/llm-guide.md explains it piece by piece. offline.lua runs it without the game.
]]
_addon.name = 'bagdemo'
_addon.author = 'nui'
_addon.version = '1.0.0'
_addon.commands = {'bagdemo'}

local Layer = require('layer')
local config = require('config')
local res = require('resources')

local settings = config.load({
    pos = {x = 200, y = 200},           -- in Lua units
    scale = 1,
    visible = true,
    by_name = false,                    -- the Sort button
})

local function say(msg) windower.add_to_chat(207, 'bagdemo: ' .. msg) end

-------------------------------------------------------------------------------
-- The module
-------------------------------------------------------------------------------
local nui                               -- the DLL's table, nil if it did not load
local running = false                   -- start() returned true
local retry_at = 0                      -- os.clock() of the next start(); nil = never again
local told = false                      -- "waiting" was printed once
local drawing = true                    -- status().drawing, read once a second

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

-------------------------------------------------------------------------------
-- Layout, in Lua units from the window's top left corner
-------------------------------------------------------------------------------
local W, H = 340, 292
local TOP = 4                                           -- the title stands out above the frame by this much
local ROW, ROWS = 34, 6
local LIST = {x0 = 14, y0 = 66, x1 = 314, y1 = 66 + ROW * ROWS}
local BAR = {x0 = 318, x1 = 324}
local BUTTON = {x0 = 214, y0 = 32, x1 = 324, y1 = 56}
local FRAME, MARK, ITEMS, THUMB = 1, 2, 3, 4            -- layer ids; also their z, back to front

local WHITE, DIM = 'FFFFFFFF', 'A8B0BCFF'

local win = {x = settings.pos.x, y = settings.pos.y}
local screen_w, screen_h = 1920, 1080                   -- the screen in Lua units
local adv                                               -- the chat font's advance widths

local items = {}                                        -- {id, name, count}, as listed
local bag_max = 0
local scroll, cur = 0, 1                                -- Lua units; the marked row
local shown = false
local focus = false                                     -- the window has the keys
local window_type                                       -- the game's window style, 1 to 8
local press                                             -- what the left button went down on

-- What prerender has to do. A handler sets these and returns.
local bag_dirty, frame_dirty, list_dirty, place_dirty = true, true, true, true
local save_due = false

-- nui draws ASCII in the game's fonts, and a tab or newline would end the field.
local function ascii(s) return (tostring(s):gsub('[^\32-\126]', '?')) end

local function text_w(s)
    local w = 0
    for i = 1, #s do w = w + (adv[s:byte(i) - 31] or 0) end
    return w
end

local function fit(s, w)
    if text_w(s) <= w then return s end
    while #s > 0 and text_w(s .. '..') > w do s = s:sub(1, -2) end
    return s .. '..'
end

local function max_scroll() return math.max(0, #items * ROW - (LIST.y1 - LIST.y0)) end

local function scroll_to(v)
    scroll = math.max(0, math.min(max_scroll(), math.floor(v)))
    place_dirty = true
end

local function mark(i)
    i = math.max(1, math.min(#items, i))
    if i ~= cur then cur, place_dirty = i, true end
end

local function mark_and_show(i)
    mark(i)
    local top = (cur - 1) * ROW
    if top < scroll then scroll_to(top)
    elseif top + ROW > scroll + (LIST.y1 - LIST.y0) then scroll_to(top + ROW - (LIST.y1 - LIST.y0)) end
end

local function clamp_window()
    win.x = math.floor(math.max(0, math.min(screen_w - W, win.x)))
    win.y = math.floor(math.max(TOP, math.min(screen_h - H, win.y)))
end

-------------------------------------------------------------------------------
-- Drawing. Called from prerender only.
-------------------------------------------------------------------------------
local sent = {}                                         -- the text each layer holds now

local function send(id, text)
    if sent[id] == text then return end
    local n, err = nui.layer(id, id, text)
    if n then sent[id] = text else say(tostring(err)) end
end

local function drop(id)
    if sent[id] then nui.layer(id) sent[id] = nil end
end

local function draw_frame()
    local b = Layer.new()
    b:window(0, 0, W, H, 'Inventory', focus)
    b:text(16, 36, ('%d / %d'):format(#items, bag_max), DIM)
    local label = settings.by_name and 'By name' or 'By slot'
    b:rect(BUTTON.x0, BUTTON.y0, BUTTON.x1, BUTTON.y1, press == 'button' and 'FFFFFF50' or 'FFFFFF20')
    b:text(BUTTON.x0 + (BUTTON.x1 - BUTTON.x0 - text_w(label)) / 2, BUTTON.y0 + 4, label, WHITE)
    b:rect(BAR.x0, LIST.y0, BAR.x1, LIST.y1, '00000060')
    send(FRAME, b:out())
end

local function thumb_h()
    local view, all = LIST.y1 - LIST.y0, math.max(1, #items * ROW)
    return math.max(16, math.floor(view * math.min(1, view / all)))
end

local function draw_list()
    if #items == 0 then drop(ITEMS) drop(MARK) drop(THUMB) return end
    local b, w = Layer.new(), LIST.x1 - LIST.x0
    for i, it in ipairs(items) do
        local y = (i - 1) * ROW
        local n = it.count > 1 and ('x' .. it.count) or ''
        b:icon(0, y + 1, 32, it.id)
        b:text(40, y + 9, fit(it.name, w - 40 - 50), WHITE)
        b:text(w - 6 - text_w(n), y + 9, n, DIM)
    end
    send(ITEMS, b:out())
    send(MARK, Layer.new():rect(0, 0, w, ROW, 'FFFFFF28'):out())
    send(THUMB, Layer.new():rect(0, 0, BAR.x1 - BAR.x0, thumb_h(), 'C0C8D8C0'):out())
end

-- Put a layer at (x, y) in the window and show only what falls inside the list. The clip rectangle is
-- in the layer's own coordinates, so it is the list's box minus the offset.
local function place_in_list(id, x, y)
    if not sent[id] then return end
    nui.layer_pos(id, win.x + x, win.y + y, LIST.x0 - x, LIST.y0 - y, LIST.x1 - x, LIST.y1 - y)
end

local function place()
    nui.layer_pos(FRAME, win.x, win.y)
    place_in_list(ITEMS, LIST.x0, LIST.y0 - scroll)
    place_in_list(MARK, LIST.x0, LIST.y0 - scroll + (cur - 1) * ROW)
    if sent[THUMB] then
        local room, m = LIST.y1 - LIST.y0 - thumb_h(), max_scroll()
        nui.layer_pos(THUMB, win.x + BAR.x0, win.y + LIST.y0 + (m > 0 and math.floor(room * scroll / m) or 0))
    end
end

local function read_bag()
    local bag = windower.ffxi.get_items(0)
    if not bag or not bag.max then return end           -- not logged in yet: stays dirty, asked again
    items, bag_max = {}, bag.max
    for slot = 1, bag.max do
        local it = bag[slot]
        if it and it.id and it.id > 0 then
            local r = res.items[it.id]
            items[#items + 1] = {id = it.id, name = ascii(r and r.en or ('item ' .. it.id)), count = it.count or 1}
        end
    end
    if settings.by_name then
        table.sort(items, function(a, b)
            if a.name ~= b.name then return a.name < b.name end
            return a.count > b.count
        end)
    end
    bag_dirty, frame_dirty, list_dirty = false, true, true
    mark(cur)
    scroll_to(scroll)
end

-------------------------------------------------------------------------------
-- Start, stop, show, hide
-------------------------------------------------------------------------------
local function apply_scale()
    local ws = windower.get_windower_settings()
    local ui = ws.x_res / ws.ui_x_res                   -- the player's UI scale
    local want = math.min(ui * settings.scale, ws.x_res / W, ws.y_res / (TOP + H))  -- never larger than the screen
    local _, f = nui.screen(ws.x_res, ws.y_res, true, want, ws.ui_x_res)
    screen_w, screen_h = math.floor(ws.x_res / f), math.floor(ws.y_res / f)
    clamp_window()
    place_dirty = true
end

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

local function set_focus(on)
    if focus == on then return end
    focus, frame_dirty = on, true
    if not on and running then nui.key_hide() end
end

local function show(on)
    shown = on
    if on then
        bag_dirty, frame_dirty, list_dirty, place_dirty = true, true, true, true
    else
        set_focus(false)
        press = nil
        if running then for id = FRAME, THUMB do drop(id) end end
    end
end

-------------------------------------------------------------------------------
-- prerender: the only place that draws
-------------------------------------------------------------------------------
local next_second = 0

windower.register_event('prerender', function()
    if not nui then return end
    local now = os.clock()
    if not running then
        if shown and retry_at and now >= retry_at then start(now) end
        return
    end
    if not shown then return end

    if now >= next_second then                          -- things worth asking once a second
        next_second = now + 1
        drawing = nui.status().drawing
        local t = nui.wtread()
        if t and t ~= window_type and nui.wintype(t) then window_type = t end   -- nui redraws the layers
        if bag_dirty then read_bag() end                -- an item arrived, or the last read failed
    end
    if focus then
        if windower.ffxi.get_info().chat_open then nui.key_hide()
        else nui.key_hide(200, 208, 201, 209, 28, 1) end    -- every frame: the list lapses after 250 ms
    end
    if frame_dirty then draw_frame() frame_dirty, place_dirty = false, true end
    if list_dirty then draw_list() list_dirty, place_dirty = false, true end
    if place_dirty then place() place_dirty = false end
    if save_due then                                    -- a file write: never from the mouse handler
        save_due = false
        settings.pos.x, settings.pos.y = win.x, win.y
        config.save(settings)
    end
end)

-------------------------------------------------------------------------------
-- Input. Only variables change here. true keeps a mouse event from the game.
-------------------------------------------------------------------------------
local function inside(r, x, y) return x >= r.x0 and x < r.x1 and y >= r.y0 and y < r.y1 end

local function row_at(x, y)
    if not inside(LIST, x, y) then return nil end
    local i = math.floor((y - LIST.y0 + scroll) / ROW) + 1
    return items[i] and i or nil
end

local function use_row(i) if items[i] then say(items[i].name) end end

windower.register_event('mouse', function(kind, mx, my, delta, blocked)
    if not (running and shown and drawing) then return end
    mx, my = nui.mouse(mx, my)                          -- the event speaks UI pixels
    local x, y = mx - win.x, my - win.y
    local over = x >= 0 and x < W and y >= 0 and y < H

    if kind == 0 then                                   -- move
        if type(press) == 'table' then
            win.x, win.y = mx - press.x, my - press.y
            clamp_window()
            place_dirty = true
            return true
        end
        local i = over and row_at(x, y)
        if i then mark(i) end
        return
    end

    if kind == 1 then                                   -- left button down
        if blocked then return end
        set_focus(over)
        if not over then return end
        if inside(BUTTON, x, y) then press, frame_dirty = 'button', true
        elseif row_at(x, y) then press = row_at(x, y) mark(press)
        elseif inside(LIST, x, y) then press = 'list'
        else press = {x = x, y = y} end                 -- the frame: a drag
        return true
    end

    if kind == 2 then                                   -- left button up
        if press == nil then return end                 -- the press was the game's: so is the release
        local p = press
        press = nil
        if p == 'button' then
            frame_dirty = true
            if inside(BUTTON, x, y) then
                settings.by_name = not settings.by_name
                bag_dirty, next_second, save_due = true, 0, true
            end
        elseif type(p) == 'table' then save_due = true
        elseif p == row_at(x, y) then use_row(p) end
        return true
    end

    if kind == 10 and over and not blocked then         -- wheel: delta > 0 is away from you
        scroll_to(scroll - (delta > 0 and 1 or -1) * ROW * 2)
        return true
    end
    return over and not blocked or nil                  -- other buttons over the window
end)

local KEYS = {                                          -- DirectInput key codes
    [200] = function() mark_and_show(cur - 1) end,      -- up
    [208] = function() mark_and_show(cur + 1) end,      -- down
    [201] = function() mark_and_show(cur - ROWS) end,   -- page up
    [209] = function() mark_and_show(cur + ROWS) end,   -- page down
    [28] = function() use_row(cur) end,                 -- enter
}
local ESCAPE = 1

windower.register_event('keyboard', function(dik, down)
    if not focus or windower.ffxi.get_info().chat_open then return end
    if dik == ESCAPE then
        -- On the release: this event comes before the game reads the key, so a list emptied on the
        -- press would hand that same press to the game.
        if not down then set_focus(false) end
    elseif down and KEYS[dik] then KEYS[dik]() end
end)

windower.register_event('lose focus', function()
    if focus then set_focus(false) end
    press = nil
end)

-------------------------------------------------------------------------------
-- The rest
-------------------------------------------------------------------------------
windower.register_event('add item', 'remove item', 'zone change', function() bag_dirty = true end)

-- config calls this at load, login and logout, after it has read the character's own settings
config.register(settings, function(s)
    win.x, win.y = s.pos.x, s.pos.y
    if nui and running then apply_scale() end
    show(s.visible and windower.ffxi.get_info().logged_in or false)
end)

windower.register_event('addon command', function(cmd, ...)
    cmd = cmd and cmd:lower()
    if not cmd then
        settings.visible = not shown
        show(settings.visible)
        config.save(settings)
    elseif cmd == 'scale' then
        local v = tonumber((...))
        if not v or v < 0.5 or v > 2 then say('scale 0.5 to 2') return end
        settings.scale = v
        if running then apply_scale() end
        config.save(settings)
    elseif cmd == 'status' then
        if not nui then say('the DLL did not load') return end
        local s = nui.status()
        say(('%s; %s; %d quads in %d batches; last draw %d us'):format(
            s.message, s.describe, s.quads, s.drawn_batches, s.last_us))
    else
        say('//bagdemo | scale <0.5-2> | status')
    end
end)

windower.register_event('unload', function()
    if nui then pcall(nui.stop) end                     -- first: the game stops drawing this module here
end)
