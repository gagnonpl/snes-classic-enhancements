-- Stock Clover sends KEYPRESS first, then checks pressed.btn_a for validation.
-- Defer only that edge. Leave the physical pad and all in-game mappings alone.
require("/scripts/sys_resumedatalist.lua")
require("/scripts/sys_resume_lockmode.lua")
require("/scripts/sys_resume_floating_card.lua")

local HOLD_SECONDS = 0.50
local pending
local registering
local function log(message)
    pcall(function()
        local f = io.open("/tmp/nes-hold-a.log", "a")
        if f then f:write(message, "\n"); f:close() end
    end)
end

local function other(p)
    return p.left or p.right or p.up or p.down or p.btn_b or p.btn_y
        or p.btn_x or p.btn_start or p.btn_select or p.btn_l or p.btn_r
end

local function target(owner, e, floating)
    if not e or CloverPadUI.is_enable_user == false or GUI.disabled or GUI.focusedElement ~= e or owner.canceled
        or e.currentState == "disabled" or not owner.elementArray
        or not table_find(owner.elementArray, e) then return nil end
    if floating then
        if system.floating_cards and not system.floating_cards:isMoving() then
            return system.floating_save
        end
        return nil
    end
    return e.resumeinfo
end

local function hook(class, floating)
    local dispatch = class.onElementCommand
    function class:onElementCommand(e, command)
        local p = CloverPadUI.pressed
        if floating and registering and registering.owner == self and self.longpress_delay == nil then
            registering = nil
        end
        if command and command.id == GUI_COMMAND_KEYPRESS and p then
            if other(p) then pending = nil end
            local index = p.btn_a and e and self.elementArray and table_find(self.elementArray, e)
            if p.btn_a and index then
                local info = target(self, e, floating)
                if info then
                    -- Prevent both push-mode validation and a deferred release click.
                    p.btn_a = false
                    if not other(p) and not other(CloverPadUI.down) then
                        if floating and CloverPad1P.down.btn_a and self.menu then
                            -- Same card lookup and emptiness check as the stock
                            -- register handler. Only an empty slot permits a tap.
                            local card = self.menu:getCard(index)
                            if card and card:isEmpty() and not card:isLocked() then
                                pending = nil
                                local key = Pad.register_btn
                                local previous = p[key]
                                p[key] = true
                                local ok, err = pcall(dispatch, self, e, command)
                                p[key] = previous
                                if not ok then log("Tap A save error: "..tostring(err)) end
                                return true
                            end
                        end
                        if not pending then
                            pending = {owner=self, element=e, info=info, floating=floating,
                                       dispatch=dispatch, elapsed=0}
                        end
                        return true
                    end
                end
            end
        end
        return dispatch(self, e, command)
    end
end

local function step(dt)
    local q = pending
    local pad = CloverPadUI
    if target(q.owner, q.element, q.floating) ~= q.info
        or other(pad.pressed) or other(pad.down) then
        pending = nil
        return
    end
    if not pad.down.btn_a then
        pending = nil
        -- A release must be genuine. Losing focus/input must never load a slot.
        if not q.floating and pad.release and pad.release.btn_a then
            GUI:clickElement(q.element)
        end
        return
    end
    q.elapsed = q.elapsed + math.min(dt or 1/60, 0.1)
    if q.elapsed + 0.000001 < HOLD_SECONDS then return end
    pending = nil
    -- Floating card: use the exact stock register action (including lock checks).
    -- Saved card: use the existing stock rewind action.
    local key = q.floating and Pad.register_btn or "btn_x"
    if q.floating and not CloverPad1P.down.btn_a then return end
    local p = pad.pressed
    local previous = p[key]
    p[key] = true
    local ok, err = pcall(q.dispatch, q.owner, q.element, {id=GUI_COMMAND_KEYPRESS})
    p[key] = previous
    if q.floating and q.owner.longpress_delay ~= nil then
        -- The stock occupied-slot handler disables UI input during its gauge
        -- animation and reads the physical P1 pad instead of CloverPadUI.
        registering = {owner=q.owner, element=q.element, info=q.info, held=true}
    end
    if not ok then error(err) end
end

-- Only during an A-initiated overwrite, expose physical A as stock Y to the
-- native update. An observed release is latched: re-pressing cannot revive a
-- cancelled overwrite, even during the native initial grace period.
local nativeUpdate = sys_resume_lockmode.update
function sys_resume_lockmode:update(dt)
    local q = registering
    if not q or q.owner ~= self then return nativeUpdate(self, dt) end
    if self.longpress_delay == nil then
        registering = nil
        return nativeUpdate(self, dt)
    end
    local down = CloverPad1P.down
    if not down.btn_a or other(down) or GUI.focusedElement ~= q.element
        or system.floating_save ~= q.info or self.canceled or GUI.disabled then
        q.held = false
    end
    local key = Pad.register_btn
    local previous = down[key]
    down[key] = q.held
    local ok, err = pcall(nativeUpdate, self, dt)
    down[key] = previous
    if self.longpress_delay == nil or not ok then registering = nil end
    if not ok then error(err) end
end

-- The yellow prompt is laid out dynamically by stock refresh(). Use its
-- measured label width and the two scene-supplied button sprites.
local refresh = sys_resume_floating_card.refresh
function sys_resume_floating_card:refresh()
    refresh(self)
    if not self.register_node or not self.register_label or not self.register_button then return end
    local a = self.register_node:getChildByName("icon_a")
    local slash = self.register_node:getChildByName("hold_slash")
    if not a or not slash then return end
    local label = self.register_label
    local w = label:getSize()
    local scale = w > 0 and math.min(1, 128 / w) or 1
    label:setTextScale(scale, 1)
    w = w * scale
    -- 30 px icons, 10 px slash cell, 4 px gap, up to 128 px of text.
    local x = -(74 + w) / 2
    self.register_button:getNode():setLocalPosition(x + 15, 0)
    slash:setLocalPosition(x + 35, 5)
    a:setLocalPosition(x + 55, 0)
    label:getNode():setLocalPosition(x + 74 + w/2, 5)
end

local update = GUI.updateInputs
function GUI:updateInputs(dt)
    update(self, dt)
    if pending then
        local ok, err = pcall(step, dt)
        if not ok then pending = nil; log("Hold A error: "..tostring(err)) end
    end
end
hook(sys_resumedatalist, false)
hook(sys_resume_lockmode, true)
log("Hold A ready (context-sensitive save/rewind)")
