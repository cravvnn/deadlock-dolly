"""Stage weather: the Stage session names its map for the weather grid bake and
its weather clock starts at tick 0, without a game."""
from __future__ import annotations

import unittest

from dolly.weather import WeatherSettings
from test_stage_mode import MidtownBridge, startup_controller, stage_controller


class WeatherBridge(MidtownBridge):
    """A Stage bridge that records the weather wire it is asked to publish."""

    def __init__(self, name="stage:dl_midtown"):
        super().__init__(name)
        self.weather_map = ""
        self.weather = []

    def set_weather_map(self, map_name):
        self.calls.append(("set_weather_map", map_name))
        self.weather_map = map_name

    def set_weather(self, settings, start_tick=None):
        self.calls.append(("set_weather", start_tick))
        self.weather.append((self.weather_map, start_tick))


class StageWeatherMapTests(unittest.TestCase):
    def start(self, stage):
        controller, console, bridge, patches = startup_controller(stage, WeatherBridge)
        self.addCleanup(lambda: [active.stop() for active in patches])
        controller.start_stage("game", stage)
        return controller, console, bridge

    def test_start_stage_names_the_midtown_map_after_entering_it(self):
        controller, console, bridge = self.start("dl_midtown")
        self.assertEqual(bridge.weather_map, "dl_midtown")
        self.assertIn(("set_weather_map", "dl_midtown"), bridge.calls)
        # Named once the map is loaded and before the stage opens for editing.
        first = bridge.calls.index(("set_weather_map", "dl_midtown"))
        configure = next(i for i, call in enumerate(bridge.calls)
                         if isinstance(call, tuple) and call[0] == "configure_editor")
        self.assertLess(first, configure)
        self.assertIn("map dl_midtown", console.requests)

    def test_start_stage_names_the_hideout_map(self):
        controller, console, bridge = self.start("dl_hideout")
        self.assertEqual(bridge.weather_map, "dl_hideout")
        self.assertNotIn("map dl_hideout", console.requests)

    def test_stage_weather_updates_carry_the_stage_map_and_start_tick_zero(self):
        controller, console, bridge = self.start("dl_midtown")
        bridge.weather_map = ""  # a reconnected bridge that forgot the map
        self.assertTrue(controller.set_native_weather(WeatherSettings(), 3456))
        self.assertEqual(bridge.weather[-1], ("dl_midtown", 0))

    def test_replay_weather_keeps_the_replay_map_and_start_tick(self):
        bridge = WeatherBridge("replay")
        controller, _ = stage_controller(stage=None, bridge=bridge)
        controller._replay_header = {"map_name": "start"}
        self.assertTrue(controller.set_native_weather(WeatherSettings(), 3456))
        self.assertEqual(bridge.weather[-1], ("start", 3456))


if __name__ == "__main__":
    unittest.main()
