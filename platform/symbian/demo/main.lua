-- LÖVE 11.4 Symbian^3 PoC + feature self-test
local palettes = {
    {0.08, 0.10, 0.20},
    {0.18, 0.08, 0.22},
    {0.06, 0.18, 0.18},
    {0.22, 0.12, 0.09},
}
local colorIndex = 1
local t = 0
local frame = 0
local chime = nil
local world = nil
local ballBody = nil
local groundBody = nil
local physicsOk = false
local pendingTapSound = false
local testVideo = nil

local function report(ok, name, detail)
    if detail ~= nil and detail ~= "" then
        print(string.format("[selftest] %s %-22s %s", ok and "PASS" or "FAIL", name, tostring(detail)))
    else
        print(string.format("[selftest] %s %s", ok and "PASS" or "FAIL", name))
    end
end

local function check(name, fn)
    local ok, a, b, c = pcall(fn)
    if ok then
        report(true, name, a)
    else
        report(false, name, tostring(a))
    end
    return ok, a, b, c
end

print("[main] main.lua loaded; LÖVE " .. tostring(love.getVersion and (select(1, love.getVersion())) or "?"))

local function run_selftest()
    print("[selftest] begin")

    -- love.system
    check("system.getOS", function() return love.system.getOS() end)
    check("system.getProcessorCount", function() return love.system.getProcessorCount() end)
    check("system.getPowerInfo", function()
        local state, percent, seconds = love.system.getPowerInfo()
        return string.format("state=%s percent=%s seconds=%s", tostring(state), tostring(percent), tostring(seconds))
    end)
    check("system.clipboard", function()
        love.system.setClipboardText("love-symbian-clipboard-test")
        local text = love.system.getClipboardText()
        assert(text == "love-symbian-clipboard-test", "clipboard mismatch: " .. tostring(text))
        return "roundtrip ok"
    end)
    check("system.vibrate", function()
        love.system.vibrate(0.12)
        return "called 0.12s"
    end)

    -- love.joystick (no physical gamepad on C6-01; module must work and be empty)
    check("joystick.getJoystickCount", function() return love.joystick.getJoystickCount() end)

    -- love.image decoders
    local imageFiles = {"test.png", "test.jpg", "test.bmp", "test.tga", "test.exr"}
    for _, filename in ipairs(imageFiles) do
        check("image." .. filename, function()
            local data = love.image.newImageData(filename)
            return string.format("%dx%d", data:getWidth(), data:getHeight())
        end)
    end
    check("graphics.newImage(png)", function()
        local img = love.graphics.newImage("test.png")
        local w, h = img:getDimensions()
        return string.format("%dx%d", w, h)
    end)

    -- love.sound / love.audio loaders
    check("sound.wav->SoundData", function()
        local sd = love.sound.newSoundData("test.wav")
        return string.format("%.3fs %dHz %dbit %dch", sd:getDuration(), sd:getSampleRate(), sd:getBitDepth(), sd:getChannelCount())
    end)
    check("audio.source(wav/static)", function()
        local src = love.audio.newSource("test.wav", "static")
        return string.format("%.3fs", src:getDuration())
    end)
    check("audio.source(ogg/stream)", function()
        local src = love.audio.newSource("test.ogg", "stream")
        return string.format("%.3fs", src:getDuration())
    end)
    check("audio.source(flac/static)", function()
        local src = love.audio.newSource("test.flac", "static")
        return string.format("%.3fs", src:getDuration())
    end)
    check("audio.source(mp3/static)", function()
        local src = love.audio.newSource("test.mp3", "static")
        return string.format("%.3fs", src:getDuration())
    end)
    check("audio.source(mod/stream)", function()
        local src = love.audio.newSource("test.mod", "stream")
        local dur = src:getDuration()
        src:setVolume(0.25)
        src:play()
        love.timer.sleep(0.15)
        local playing = src:isPlaying()
        src:stop()
        assert(dur and dur > 1.0, "bad duration: " .. tostring(dur))
        assert(playing == true, "mod did not play")
        return string.format("%.3fs playing=%s", dur, tostring(playing))
    end)

    -- love.audio EFX: scene effects, source sends/filters
    check("audio.effectsSupported", function()
        local supported = love.audio.isEffectsSupported()
        assert(supported == true, "EFX not supported")
        return string.format("scene=%d source=%d", love.audio.getMaxSceneEffects(), love.audio.getMaxSourceEffects())
    end)
    check("audio.effects(all types)", function()
        local defs = {
            {name = "t_reverb", params = {type = "reverb", gain = 0.5, decaytime = 1.5, lategain = 1.2, earlygain = 0.3}},
            {name = "t_chorus", params = {type = "chorus", waveform = "sine", rate = 1.2, depth = 0.3, feedback = 0.2, delay = 0.012, phase = 90}},
            {name = "t_distortion", params = {type = "distortion", gain = 0.3, edge = 0.4, lowcut = 6000, center = 2000, bandwidth = 1000}},
            {name = "t_echo", params = {type = "echo", delay = 0.15, tapdelay = 0.18, damping = 0.5, feedback = 0.3, spread = 0.5}},
            {name = "t_flanger", params = {type = "flanger", waveform = "triangle", rate = 0.5, depth = 0.8, feedback = 0.4, delay = 0.002, phase = 0}},
            {name = "t_ringmodulator", params = {type = "ringmodulator", waveform = "sine", frequency = 440, highcut = 500}},
            {name = "t_compressor", params = {type = "compressor", enable = true}},
            {name = "t_equalizer", params = {type = "equalizer", lowgain = 1.5, lowcut = 200, lowmidgain = 1.0, lowmidfrequency = 500, lowmidbandwidth = 1, highmidgain = 1.0, highmidfrequency = 3000, highmidbandwidth = 1, highgain = 0.8, highcut = 6000}},
        }
        local out = {}
        for _, d in ipairs(defs) do
            local ok, err = love.audio.setEffect(d.name, d.params)
            assert(ok, "setEffect failed: " .. d.params.type .. " " .. tostring(err))
            local got = love.audio.getEffect(d.name)
            assert(type(got) == "table" and got.type == d.params.type, "getEffect failed: " .. d.params.type)
            local unset = love.audio.setEffect(d.name, false)
            assert(unset == true, "unsetEffect failed: " .. d.params.type)
            assert(love.audio.getEffect(d.name) == nil, "effect still active: " .. d.params.type)
            out[#out + 1] = d.params.type
        end
        return table.concat(out, ",")
    end)
    check("audio.setEffect(echo)", function()
        local ok, err = love.audio.setEffect("demo_echo", {
            type = "echo", volume = 0.9, delay = 0.18, tapdelay = 0.22, damping = 0.4, feedback = 0.35, spread = 0.5,
        })
        assert(ok, "setEffect: " .. tostring(err))
        local got = love.audio.getEffect("demo_echo")
        assert(type(got) == "table" and got.type == "echo", "getEffect type mismatch")
        assert(math.abs(got.delay - 0.18) < 1e-3, "delay mismatch: " .. tostring(got.delay))
        local active = love.audio.getActiveEffects()
        local found = false
        for _, name in ipairs(active or {}) do if name == "demo_echo" then found = true end end
        assert(found, "demo_echo not in active effects")
        return string.format("delay=%.2f tapdelay=%.2f feedback=%.2f", got.delay, got.tapdelay, got.feedback)
    end)

    -- love.thread + Channel
    local threadChannel = love.thread.getChannel("poc_selftest_channel")
    threadChannel:clear()
    check("thread.create", function()
        local code = "local ch = love.thread.getChannel('poc_selftest_channel')\nch:push('thread-ok')\nch:push(1234)\n"
        local thread = love.thread.newThread(code)
        local started = thread:start()
        local got1, got2 = nil, nil
        for i = 1, 100 do
            local v = threadChannel:pop()
            if v ~= nil then
                if got1 == nil then got1 = v else got2 = v end
                if got2 ~= nil then break end
            end
            love.timer.sleep(0.01)
        end
        -- wait for thread to finish (should already be done)
        local waited = 0
        while thread:isRunning() and waited < 100 do
            love.timer.sleep(0.01)
            waited = waited + 1
        end
        if thread:isRunning() then thread:wait() end
        local err = thread:getError()
        assert(got1 == "thread-ok" and got2 == 1234, string.format("channel got %s/%s err=%s", tostring(got1), tostring(got2), tostring(err)))
        return "channel roundtrip ok"
    end)

    -- love.physics (Box2D)
    check("physics.world", function()
        world = love.physics.newWorld(0, 64 * 9.81, true)
        local ground = love.physics.newBody(world, 320, 330, "static")
        local gshape = love.physics.newRectangleShape(600, 20)
        local gfix = love.physics.newFixture(ground, gshape)
        gfix:setRestitution(0.4)
        local ball = love.physics.newBody(world, 320, 90, "dynamic")
        local bshape = love.physics.newCircleShape(18)
        local bfix = love.physics.newFixture(ball, bshape, 1)
        bfix:setRestitution(0.65)
        for i = 1, 30 do
            world:update(1/60)
        end
        local before = ball:getY()
        assert(before > 120, "ball did not fall: y=" .. tostring(before))
        groundBody = ground
        ballBody = ball
        physicsOk = true
        return string.format("ball y=%.1f after 0.5s", before)
    end)

    -- love.graphics: canvas (FBO) and custom GLSL/ESSL1 shader
    check("graphics.canvas(FBO)", function()
        local canvas = love.graphics.newCanvas(32, 32)
        love.graphics.setCanvas(canvas)
        love.graphics.clear(1.0, 0.0, 0.0, 1.0)
        love.graphics.setCanvas()
        local img = canvas:newImageData()
        local r, g, b, a = img:getPixel(0, 0)
        local cfmt = canvas.getFormat and canvas:getFormat() or "?"
        local ifmt = img.getFormat and img:getFormat() or "?"
        local detail = string.format("%s->%s px=%.2f,%.2f,%.2f,%.2f", tostring(cfmt), tostring(ifmt), r, g, b, a)
        canvas:release()
        assert(r > 0.9 and g < 0.1 and b < 0.1, "unexpected pixel " .. detail)
        return detail
    end)
    check("graphics.newShader", function()
        local shader = love.graphics.newShader([[
            vec4 effect(vec4 color, Image tex, vec2 texture_coords, vec2 screen_coords) {
                vec4 texcolor = Texel(tex, texture_coords);
                return texcolor * color;
            }
        ]])
        assert(shader ~= nil, "shader is nil")
        return "compiled"
    end)

    -- love.video (Theora decoding via libtheora + YUV shader)
    check("video.newVideo(ogv)", function()
        testVideo = love.graphics.newVideo("test.ogv")
        return string.format("%dx%d", testVideo:getWidth(), testVideo:getHeight())
    end)
    check("video.play", function()
        assert(testVideo, "no video object")
        testVideo:play()
        return "playing=" .. tostring(testVideo:isPlaying())
    end)

    -- love.audio real playback check
    check("audio.play(wav)", function()
        chime = love.audio.newSource("test.wav", "static")
        chime:setVolume(0.35)
        local ok = love.audio.play(chime)
        local playing = chime:isPlaying()
        return string.format("play=%s isPlaying=%s", tostring(ok), tostring(playing))
    end)
    check("audio.source:setEffect/filter", function()
        assert(chime, "no chime source")
        local ok = chime:setEffect("demo_echo", {type = "lowpass", volume = 1.0, highgain = 0.85})
        assert(ok == true, "setEffect returned false")
        local has, sendfilter = chime:getEffect("demo_echo")
        assert(has == true and type(sendfilter) == "table" and sendfilter.type == "lowpass", "getEffect failed")
        local ok2 = chime:setFilter({type = "lowpass", volume = 1.0, highgain = 0.5})
        assert(ok2, "setFilter returned false")
        local f = chime:getFilter()
        assert(type(f) == "table" and f.type == "lowpass", "getFilter failed")
        chime:setFilter()
        assert(chime:getFilter() == nil, "clearFilter failed")
        return string.format("send=%s filter=%s", tostring(sendfilter.type), tostring(f.type))
    end)

    -- love.audio recording (microphone via CMdaAudioInputStream)
    check("audio.recordingDevice", function()
        local devices = love.audio.getRecordingDevices()
        assert(type(devices) == "table" and #devices >= 1, "no recording devices")
        local dev = devices[1]
        local name = dev:getName()
        local started = dev:start(16384, 44100, 16, 1)
        assert(started == true, "recording start returned false")
        love.timer.sleep(0.4)
        local count = dev:getSampleCount()
        local data = dev:getData()
        dev:stop()
        assert(count > 0 and data ~= nil, string.format("no samples (count=%s)", tostring(count)))
        local frames = data:getSampleCount()
        return string.format("%s: %d frames %.3fs @%dHz", tostring(name), frames, data:getDuration(), data:getSampleRate())
    end)

    print("[selftest] end")
end

function love.load(args, rawargs)
    print("[main] love.load called")
    print("[main] renderer = " .. tostring(love.graphics.getRendererInfo()))
    print("[main] dimensions = " .. love.graphics.getWidth() .. "x" .. love.graphics.getHeight())
    run_selftest()
end

local function cycleColor()
    colorIndex = colorIndex % #palettes + 1
end

function love.mousepressed(x, y, button, istouch, presses)
    print(string.format("[main] mousepressed x=%d y=%d b=%d touch=%s", x, y, button, tostring(istouch)))
    cycleColor()
    if chime then
        chime:stop()
        chime:setVolume(0.4)
        chime:play()
    end
end

function love.touchpressed(id, x, y, dx, dy, pressure)
    print(string.format("[main] touchpressed x=%.1f y=%.1f", x, y))
end

function love.update(dt)
    t = t + dt
    frame = frame + 1
    if physicsOk and world then
        world:update(dt)
        -- keep the test ball on screen if it settles; reset if it rolls off
        if ballBody:getX() < 30 or ballBody:getX() > 610 or ballBody:getY() > 500 then
            ballBody:setPosition(320, 90)
            ballBody:setLinearVelocity(0, 0)
        end
    end
    if frame <= 3 or frame % 180 == 0 then
        print(string.format("[main] frame=%d dt=%.4f t=%.2f", frame, dt, t))
    end
end

function love.draw()
    local bg = palettes[colorIndex]
    love.graphics.clear(bg[1], bg[2], bg[3], 1)

    local w, h = love.graphics.getDimensions()
    local bx = (w - 90) * (0.5 + 0.45 * math.sin(t * 1.7))
    local by = (h - 70) * (0.5 + 0.40 * math.cos(t * 2.3))
    love.graphics.setColor(1.0, 0.55, 0.72, 1)
    love.graphics.rectangle("fill", bx, by, 90, 70)

    if physicsOk and ballBody then
        love.graphics.setColor(0.45, 0.85, 1.0, 1)
        love.graphics.circle("fill", ballBody:getX(), ballBody:getY(), 18)
        love.graphics.setColor(1.0, 1.0, 1.0, 1)
        love.graphics.circle("line", ballBody:getX(), ballBody:getY(), 18)
    end

    love.graphics.setColor(1.0, 1.0, 1.0, 1)
    love.graphics.print("LOVE 11.4 on Symbian^3 / C6-01", 16, 14)
    love.graphics.print("Tap screen: color + chime", 16, 38)
    love.graphics.print(string.format("frame %d  t=%.1fs  color %d", frame, t, colorIndex), 16, 62)

    love.graphics.setColor(1.0, 0.85, 0.4, 1)
    love.graphics.rectangle("line", bx, by, 90, 70)

    if testVideo then
        love.graphics.setColor(1.0, 1.0, 1.0, 1)
        love.graphics.draw(testVideo, w - 136, h - 104, 0, 0.75, 0.75)
    end
end
