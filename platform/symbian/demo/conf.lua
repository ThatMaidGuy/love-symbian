function love.conf(t)
    t.identity = "love_symbian"
    t.version = "11.4"
    t.console = false

    t.window.title = "LOVE 11.4 - Symbian"
    t.window.width = 640
    t.window.height = 360
    t.window.fullscreen = false
    t.window.resizable = false
    t.window.vsync = 0
    t.window.msaa = 0
    t.window.depth = 0
    t.window.stencil = false
    t.window.highdpi = false

    -- All standard LOVE modules are enabled in this build.
end
