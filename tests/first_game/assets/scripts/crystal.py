import engine

turns = 90.0      # degrees a second
reach = 1.5       # how close the player has to come, in metres

_player = 0

def on_start(e):
    global _player
    _player = engine.find("Player")
    engine.set_emissive(e, 0.2, 0.7, 1.0, 4.0)

def on_update(e, dt):
    x, y, z = engine.get_rotation(e)
    engine.set_rotation(e, x, y + turns * dt, z)
    if _player and engine.distance(e, _player) < reach:
        engine.set_flag("crystals", engine.get_flag("crystals") + 1)
        engine.destroy(e)
