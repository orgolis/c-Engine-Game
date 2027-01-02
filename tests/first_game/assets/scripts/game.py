import engine

needed = 5

_playing = False

def on_start(e):
    engine.set_flag("crystals", 0)
    engine.ui_show("ui/menu.ui")

def on_update(e, dt):
    global _playing
    for name, by, target, value, button in engine.events("ui.click"):
        if button == "start":
            engine.ui_hide("ui/menu.ui")
            engine.ui_show("ui/hud.ui")
            _playing = True
        elif button == "again":
            engine.open_scene("main")
        elif button == "quit":
            engine.quit_game()
    if _playing and engine.get_flag("crystals") >= needed:
        _playing = False
        engine.ui_show("ui/won.ui")
