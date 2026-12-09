"""Layer modes show exactly their keep-list and fail closed."""
import unittest

from dolly.layer_modes import LayerModesMixin


class _Game(LayerModesMixin):
    def __init__(self, classes):
        self.classes = classes
        self.commands = []
        self._layer_hidden = None

    def _request(self, command):
        if command == "sc_showclasses":
            return "\n".join(self.classes)
        self.commands.append(command)
        return ""


class LayerModeTests(unittest.TestCase):
    def test_every_mode_is_a_keep_list(self):
        for mode, spec in LayerModesMixin.LAYER_MODES.items():
            self.assertTrue(spec["keep"], mode)
            self.assertLessEqual(set(spec), {"keep", "optional_keep"}, mode)

    def test_layer_hides_every_class_it_does_not_keep(self):
        game = _Game(["SkinnedObject", "ParticleSystem", "projectedDecal", "NewClass"])
        result = game.apply_layer_mode("players")
        self.assertEqual(result["hidden"], ["ParticleSystem", "projectedDecal", "NewClass"])
        self.assertEqual(game._layer_hidden, {"ParticleSystem", "projectedDecal", "NewClass"})
        self.assertEqual(game.commands[-3:], ["sc_setclassflags ParticleSystem 8",
                                              "sc_setclassflags projectedDecal 8",
                                              "sc_setclassflags NewClass 8"])

    def test_optional_classes_are_kept_when_present(self):
        world = LayerModesMixin.LAYER_MODES["world"]
        game = _Game(list(world["keep"]) + ["projectedDecal", "SkinnedObject"])
        self.assertEqual(game.apply_layer_mode("world")["hidden"], ["SkinnedObject"])

    def test_missing_required_class_fails_closed(self):
        game = _Game(["ParticleSystem"])
        with self.assertRaisesRegex(RuntimeError, "SkinnedObject"):
            game.apply_layer_mode("players")
        self.assertEqual(game.commands, [])

    def test_reset_without_a_layer_clears_stray_flags_once_per_session(self):
        game = _Game(["SkinnedObject", "ParticleSystem", "Default"])
        game._session = object()
        game.reset_layer_modes()
        self.assertEqual(game.commands, ["sc_setclassflags SkinnedObject 0",
                                         "sc_setclassflags ParticleSystem 0",
                                         "sc_setclassflags Default 0"])
        # Later resets in the same session (every shot play) send nothing.
        game.commands.clear()
        game.reset_layer_modes()
        game.reset_layer_modes()
        self.assertEqual(game.commands, [])
        # A new game session cleans its registry again.
        game._session = object()
        game.reset_layer_modes()
        self.assertEqual(len(game.commands), 3)

    def test_an_applied_layer_is_always_restored(self):
        game = _Game(["SkinnedObject", "ParticleSystem", "Default"])
        game._session = object()
        game.reset_layer_modes()
        game.apply_layer_mode("players")
        game.commands.clear()
        game.reset_layer_modes()
        self.assertEqual(game.commands, ["sc_setclassflags Default 0",
                                         "sc_setclassflags ParticleSystem 0"])
        self.assertIsNone(game._layer_hidden)
        # Restored completely: the next reset is free again.
        game.commands.clear()
        game.reset_layer_modes()
        self.assertEqual(game.commands, [])

    def test_a_failed_or_unreadable_reset_is_retried(self):
        class Flaky(_Game):
            fail = True
            unreadable = False

            def _request(self, command):
                if command == "sc_showclasses" and self.unreadable:
                    raise RuntimeError("no registry")
                if command == "sc_setclassflags Default 0" and self.fail:
                    raise RuntimeError("timed out")
                return super()._request(command)

        game = Flaky(["SkinnedObject", "Default"])
        game._session = object()
        with self.assertRaisesRegex(RuntimeError, "Default"):
            game.reset_layer_modes()
        game.fail = False
        game.commands.clear()
        game.reset_layer_modes()
        self.assertEqual(game.commands, ["sc_setclassflags SkinnedObject 0", "sc_setclassflags Default 0"])
        # An unreadable registry sends nothing and is not remembered as clean.
        other = Flaky(["SkinnedObject"])
        other._session = object()
        other.fail, other.unreadable = False, True
        other.reset_layer_modes()
        other.unreadable = False
        other.reset_layer_modes()
        self.assertEqual(other.commands, ["sc_setclassflags SkinnedObject 0"])

    def test_game_exit_clears_pending_layer_queue_and_restores_minimized_chrome(self):
        from types import SimpleNamespace
        from dolly.gui import DollyApp

        session = object()
        logged = []
        restored = []
        after_idle_calls = []
        fake_chrome = SimpleNamespace(active=True, minimized=lambda: True)
        app = SimpleNamespace(
            controller=SimpleNamespace(_session=session),
            _last_game_session=session,
            _game_exit_shown=None,
            busy=True,
            playing=True,
            preview_attach=False,
            _bone_picker_context=None,
            native_editor_active=True,
            _native_editor_bridge=object(),
            _native_visualization_bridge=object(),
            _native_visualization_cache=object(),
            _layer_queue=[("effects", "black"), ("effects", "white")],
            _active_layer_take=("players", "capture"),
            _pending_combine=None,
            _pending_auto_play=True,
            _auto_finish_layered=True,
            startup_cancel=None,
            window_chrome=fake_chrome,
            root=SimpleNamespace(state=lambda: "normal", after_idle=lambda fn: after_idle_calls.append(fn)),
            _log=lambda msg: logged.append(msg),
            _restore_from_taskbar=lambda: restored.append(True),
            _offer_session_graphics=lambda _s: None,
        )
        DollyApp._handle_game_exit(app, {"game_running": False, "startup_stage": "game_closed"})
        self.assertEqual(app._layer_queue, [])
        self.assertIsNone(app._active_layer_take)
        self.assertFalse(app._auto_finish_layered)
        self.assertEqual(restored, [True])
        self.assertTrue(any("remaining layer passes" in m for m in logged))


if __name__ == "__main__":
    unittest.main()
