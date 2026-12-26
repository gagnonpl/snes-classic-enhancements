-- Controller configuration, temporary development build.
-- Independent partial mappings for the two physical ports and emulators.
local config_path = "/var/lib/clover/controller-enhancements.conf"
local log_path = "/tmp/controller-ui-dev.log"
local function log(s)
    pcall(function()
        local f = io.open(log_path,"a")
        if f then f:write(tostring(s).."\n"); f:close() end
    end)
end

-- SDL2 GameController enum values; names match Clover's physical pad labels.
local keys = {
    {0,"A","btn_a"}, {1,"B","btn_b"}, {2,"X","btn_x"}, {3,"Y","btn_y"},
    {9,"L","btn_l"}, {10,"R","btn_r"}, {4,"Select","btn_select"}, {6,"Start","btn_start"},
    {11,"Up","up"}, {12,"Down","down"}, {13,"Left","left"}, {14,"Right","right"}
}
local labels, allowed = {[-1]="None"}, {}
for i,k in ipairs(keys) do
    labels[k[1]]=k[2]
    if i<=8 then allowed[k[1]]=true end
end
local platforms={"snes","nes"}
local targets={snes={0,1,2,3,9,10,4,6},nes={0,1,4,6}}
local cfg={}
local shortcuts={snes={load=0,save=0},nes={load=0,save=0}}
local shortcut_names={"load","save"}
local function has(mask,id) return math.floor(mask/2^id)%2==1 end
local function combo_valid(mask)
    if mask==0 then return true end
    if not mask or mask<0 or mask>32767 or mask~=math.floor(mask) then return false end
    local n,known=0,0
    for _,k in ipairs(keys) do
        if has(mask,k[1]) then n=n+1;known=known+2^k[1] end
    end
    return known==mask and n>=1 and n<=3 and not (has(mask,4) and has(mask,12))
end
local function subset(a,b)
    for _,k in ipairs(keys) do if has(a,k[1]) and not has(b,k[1]) then return false end end
    return true
end
local function conflict(a,b)
    return a~=0 and b~=0 and (subset(a,b) or subset(b,a))
end
local function combo_text(mask)
    local a={}
    for _,k in ipairs(keys) do if has(mask,k[1]) then a[#a+1]=k[2] end end
    return #a==0 and "None" or table.concat(a," + ")
end
local function defaults()
    local m={}
    for id in pairs(allowed) do m[id]=id end
    return m
end
local function load()
    shortcuts={snes={load=0,save=0},nes={load=0,save=0}}
    local legacy={load=0,save=0}
    local overrides={snes={},nes={}}
    for _,s in ipairs(platforms) do cfg[s]={defaults(),defaults()} end
    local f=io.open(config_path,"r")
    if not f then return end
    for line in f:lines() do
        local s,p,d,v=line:match("^(%a+)%s+(%d+)%s+(%d+)%s+(%-?%d+)%s*$")
        p,d,v=tonumber(p),tonumber(d),tonumber(v)
        local system,action,mask=line:match("^shortcut%s+(%a+)%s+(%a+)%s+(%d+)%s*$")
        if system then
            mask=tonumber(mask)
            if overrides[system] and legacy[action]~=nil and combo_valid(mask) then
                overrides[system][action]=mask
            end
        else
            action,mask=line:match("^shortcut%s+(%a+)%s+(%d+)%s*$")
            mask=tonumber(mask)
            if action and legacy[action]~=nil and combo_valid(mask) then legacy[action]=mask end
        end
        if cfg[s] and cfg[s][p] and allowed[d] and (v==-1 or allowed[v]) then cfg[s][p][d]=v end
    end
    f:close()
    for _,system in ipairs(platforms) do
        for _,action in ipairs(shortcut_names) do
            -- Lua zero is truthy, so an explicit clear overrides legacy.
            shortcuts[system][action]=overrides[system][action] or legacy[action]
        end
        local pair=shortcuts[system]
        if conflict(pair.load,pair.save) then shortcuts[system]={load=0,save=0} end
    end
    -- Reject malformed/duplicate assignments, rather than producing double presses.
    for _,s in ipairs(platforms) do
        for p=1,2 do
            local seen={}
            for _,v in pairs(cfg[s][p]) do
                if v~=-1 then
                    if seen[v] then cfg[s][p]=defaults();break end
                    seen[v]=true
                end
            end
        end
    end
end
local function save()
    local tmp=config_path..".tmp"
    local f,err=io.open(tmp,"w")
    if not f then log(err);return false end
    local success=true
    for _,s in ipairs(platforms) do
        for p=1,2 do
            for _,k in ipairs(keys) do
                local d=k[1]
                if allowed[d] and not f:write(string.format("%s %d %d %d\n",s,p,d,cfg[s][p][d])) then
                    success=false
                end
            end
        end
    end
    for _,system in ipairs(platforms) do
        for _,action in ipairs(shortcut_names) do
            if not f:write(string.format("shortcut %s %s %d\n",system,action,shortcuts[system][action])) then success=false end
        end
    end
    if not f:close() then success=false end
    if success then
        local ok,e=os.rename(tmp,config_path)
        if ok then log("Saved mapping");return true end
        log(e)
    end
    os.remove(tmp)
    return false
end
local main,panel,components,highlights,huds
local visible_hud=nil
local active=false
local closing=false
local input_locked=false
local focus_left=false
local demo_disabled=false
-- Only the optional NES settings provider creates this launcher.
local function has_nes()
    local f=io.open("/tmp/controller-ui-dev/kachi","r")
    if not f then return false end
    f:close()
    return true
end
local home_rows = has_nes() and {1,2,3,4,5,6,7} or {1,2,3,6}
local home_index=1
local screen="home"
local selection=1
local platform,player
local waiting=false
local capture=nil
local capture_timeout=0
local status=""
local bhold={0,0}
local previous={}
local shown={}
local drawn_rows={}
local highlighted_row=nil
local desired_highlight=nil
local function field(name,s)
    s=s or ""
    if shown[name]~=s then components[name]:setText(s);shown[name]=s end
end
local function row(i,s,sel)
    drawn_rows[i]=s
    if sel then desired_highlight=i end
end
local function target_text(i)
    local t=targets[platform][i]
    return labels[t].."  =  "..labels[cfg[platform][player][t]]
end
local function held(pad)
    local h={}
    for _,k in ipairs(keys) do
        -- Clover uses pressed for a single-frame edge, and down for held input.
        if pad.down[k[3]] or pad.pressed[k[3]] then h[k[1]]=true end
    end
    return h
end
local function no_buttons(h) return next(h)==nil end
local function only(h,k)
    if not h[k] then return false end
    for id in pairs(h) do if id~=k then return false end end
    return true
end
local function held_text(h)
    local str={}
    local mask=0
    for _,k in ipairs(keys) do
        if h[k[1]] then str[#str+1]=k[2];mask=mask+2^k[1] end
    end
    return (#str>0 and table.concat(str," + ") or "(none)"),string.format("0x%04X",mask)
end
local function draw(h1,h2)
    local title,hint,hud
    drawn_rows={}
    desired_highlight=nil
    if screen=="home" then
        title="Controller configuration"; hint="In-game mappings are independent of menu navigation."
        local items={"Controller Test","SNES button mapping - Player 1","SNES button mapping - Player 2",
                     "NES button mapping - Player 1","NES button mapping - Player 2",
                     "SNES quick save / load shortcuts","NES quick save / load shortcuts"}
        for i,id in ipairs(home_rows) do row(i,items[id],selection==i) end
        hud="home"
    elseif screen=="test" then
        title="Controller Test"
        local p1,m1=held_text(h1);local p2,m2=held_text(h2)
        row(1,"Player 1",false);row(2,p1,false);row(3,"Mask: "..m1,false)
        row(5,"Player 2",false);row(6,p2,false);row(7,"Mask: "..m2,false)
        hint="Raw Clover button state. Hold only B on either controller to return."
        hud="test"
    elseif screen=="shortcut" then
        title=string.upper(platform).." quick save / load"
        hint="Player 1. Uses the last selected suspend point."
        row(1,"Quick load  =  "..combo_text(shortcuts[platform].load),selection==1)
        row(2,"Quick save  =  "..combo_text(shortcuts[platform].save),selection==2)
        if capture then
            hint="Press or hold 1 to 3 buttons, then release to assign."
        else hud="map" end
    elseif screen=="map" then
        title=string.upper(platform).." button mapping - Player "..player
        hint="Game button = Physical button. Reusing a button clears its previous assignment."
        local t=targets[platform]
        for i=1,#t do row(i,target_text(i),selection==i) end
        row(#t+1,"Restore defaults",selection==#t+1)
        if capture then
            hint="Press one button on Player "..player.." controller, release to assign. Wait 5 seconds to cancel."
        else hud="map" end
    end
    for i=1,10 do field("line"..i,drawn_rows[i] or "") end
    if highlighted_row~=desired_highlight then
        if highlighted_row then highlights[highlighted_row]:disable() end
        if desired_highlight then highlights[desired_highlight]:enable() end
        highlighted_row=desired_highlight
    end
    if visible_hud~=hud then
        if visible_hud then huds[visible_hud]:disable() end
        if hud then huds[hud]:enable() end
        visible_hud=hud
    end
    field("header",title);field("hint",hint);field("status",status)
end
local function cleanup()
    if panel then pcall(function() panel:disable() end) end
    if input_locked then pcall(function() CloverPadUI:EnableUserInput(true,"controller_config") end) end
    if focus_left and main then pcall(function() main:unleaveGUIForcus() end) end
    if demo_disabled then pcall(function() CloverDemo.Enable() end) end
    input_locked=false;focus_left=false;demo_disabled=false
    active=false;closing=false
    log("Controller panel closed")
end
local function open()
    if active then return end
    main=assert(Main.instance,"Main.instance missing")
    panel=assert(main:getChildByName("controller_config_panel"),"panel missing")
    components={};highlights={};highlighted_row=nil
    huds={};visible_hud=nil
    for _,name in ipairs({"home","map","test"}) do
        huds[name]=assert(panel:getChildByName("hud_"..name),"hud_"..name)
        huds[name]:disable()
    end
    for _,name in ipairs({"header","hint","status"}) do
        components[name]=assert(panel:getChildByName(name):getComponent(LabelComponent),name)
    end
    for i=1,10 do
        local name="line"..i
        components[name]=assert(panel:getChildByName(name):getComponent(LabelComponent),name)
        highlights[i]=assert(panel:getChildByName("highlight"..i),"highlight"..i)
        highlights[i]:disable()
    end
    load()
    shown={};active=true;closing=false;screen="home";selection=1;waiting=true;capture=nil;status=""
    previous={};bhold={0,0}
    main:leaveGUIForcus();focus_left=true
    CloverPadUI:EnableUserInput(false,"controller_config");input_locked=true
    CloverDemo.Disable();demo_disabled=true
    panel:enable()
    draw({},{});log("Controller panel opened")
end
local function transition(new,sel)
    screen=new;selection=sel or 1;waiting=true;capture=nil;status="";bhold={0,0}
end
local function apply(index,input)
    local m=cfg[platform][player]
    local t=targets[platform][index]
    if input~=-1 then
        for d,v in pairs(m) do
            if d~=t and v==input then m[d]=-1 end
        end
    end
    m[t]=input
    if save() then status="Saved. New mapping applies when a game starts."
    else load();status="Could not save mapping. Previous settings restored." end
    capture=nil;waiting=true
end
local function assign_combo(index,mask)
    local action=shortcut_names[index]
    local other=shortcut_names[3-index]
    local pair=shortcuts[platform]
    if not combo_valid(mask) then
        status="Use 1 to 3 buttons. Down + Select is reserved."
    elseif conflict(mask,pair[other]) then
        status="Conflicts with the other shortcut."
    else
        pair[action]=mask
        if save() then status="Saved. Applies when a game starts."
        else load();status="Could not save shortcut. Previous settings restored." end
    end
    capture=nil;waiting=true
end
local function step_combo(h)
    capture_timeout=capture_timeout-1
    if no_buttons(h) and capture.count>0 then
        assign_combo(capture.index,capture.mask)
        return
    end
    local added=false
    for _,k in ipairs(keys) do
        local id=k[1]
        if h[id] and not has(capture.mask,id) and capture.count<3 then
            capture.mask=capture.mask+2^id
            capture.count=capture.count+1
            added=true
        end
    end
    if added then capture_timeout=60 end
    if capture.count>0 then
        status=combo_text(capture.mask).." - release to assign."
    end
    if capture_timeout<=0 then
        if capture.count>0 then assign_combo(capture.index,capture.mask)
        else capture=nil;waiting=true;status="Assignment cancelled." end
    end
end
local function step()
    local h1,h2=held(CloverPad1P),held(CloverPad2P)
    local edge={}
    for id in pairs(h1) do if not previous[id] then edge[id]=true end end
    previous=h1
    if closing then
        if no_buttons(h1) and no_buttons(h2) then cleanup() end
        return
    end
    if waiting then
        if no_buttons(h1) and no_buttons(h2) then waiting=false end
    elseif screen=="test" then
        for i,h in ipairs({h1,h2}) do
            if only(h,1) then bhold[i]=bhold[i]+1 else bhold[i]=0 end
        end
        if bhold[1]>=45 or bhold[2]>=45 then transition("home",1) end
    elseif capture and screen=="shortcut" then
        step_combo(h1)
        if not capture and no_buttons(h1) and no_buttons(h2) then waiting=false end
    elseif capture then
        local h=player==1 and h1 or h2
        capture_timeout=capture_timeout-1
        if capture_timeout<=0 then capture=nil;waiting=true;status="Assignment cancelled."
        elseif no_buttons(h) and capture.input then
            apply(capture.index,capture.input);waiting=not (no_buttons(h1) and no_buttons(h2))
        elseif not capture.input then
            for _,k in ipairs(keys) do
                if allowed[k[1]] and only(h,k[1]) then
                    capture.input=k[1];status="Release "..k[2].." to assign.";break
                end
            end
        end
    elseif edge[1] then
        if screen=="home" then closing=true;panel:disable()
        else transition("home",home_index) end
    elseif edge[11] or edge[12] then
        local max=screen=="home" and #home_rows or (screen=="shortcut" and 2 or #targets[platform]+1)
        selection=(selection-1+(edge[11] and -1 or 1))%max+1
        status=""
    elseif screen=="shortcut" and edge[6] then
        assign_combo(selection,0)
    elseif screen=="map" and edge[6] and selection<=#targets[platform] then
        apply(selection,-1)
    elseif edge[0] then
        if screen=="home" then
            home_index=selection
            local id=home_rows[selection]
            if id==1 then transition("test")
            elseif id>=6 then
                platform=id==6 and "snes" or "nes"
                transition("shortcut")
            else
                platform=id<=3 and "snes" or "nes"
                player=(id-2)%2+1
                transition("map")
            end
        elseif screen=="shortcut" then
            capture={index=selection,mask=0,count=0}
            capture_timeout=300;waiting=true;status=""
        elseif selection==#targets[platform]+1 then
            cfg[platform][player]=defaults()
            if save() then status="Defaults restored." else load();status="Could not save defaults." end
            waiting=true
        else capture={index=selection};capture_timeout=300;waiting=true;status="" end
    end
    if not closing then draw(h1,h2) end
end
require("/scripts/sys_menubaru.lua")
local old_click=assert(sys_menubarU.onButtonClick)
local old_update=assert(Main.update)
function sys_menubarU:onButtonClick(element)
    if element and element:getName()=="controller_config" then
        local ok,e=pcall(open)
        if not ok then log("OPEN ERROR: "..tostring(e));cleanup() end
        return
    end
    if not active then return old_click(self,element) end
end
function Main:update(dt)
    old_update(self,dt)
    if active then
        local ok,e=pcall(step)
        if not ok then log("UPDATE ERROR: "..tostring(e));cleanup() end
    end
end
log("Controller configuration hook loaded (platform shortcuts)")
