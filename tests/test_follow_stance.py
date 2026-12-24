"""Concrete stance pivots share the regular Follow transaction and restoration."""
import unittest
from dolly.follow_camera import (
    BOUNDS, ENABLED, FOLLOW_AIM, MODE_HERO_CHASE, MODE_PLAYER_VIEW, PREFIX,
    FollowSettings, FollowTransaction,
)

class FollowStance(unittest.TestCase):
    def rig(self):
        values = {PREFIX + n: float((lo + hi) / 2) for n, (lo, hi) in BOUNDS.items()}
        values.update({ENABLED: 0., FOLLOW_AIM: 0., PREFIX + 'fov': 90., PREFIX + 'ads_fov': 45.})
        for axis, standing, crouching in zip('xyz', (13., -11., 86.), (-7., 2., 55.)):
            values[PREFIX + 'pivot_' + axis + '_offset'] = standing
            values[PREFIX + 'pivot_' + axis + '_offset_crouching'] = crouching
        return values

    def test_default_stock_rig_keeps_overrides_disabled_and_tracks_player_view(self):
        values = self.rig(); original = dict(values)
        default = FollowSettings()
        self.assertEqual(default.mode, MODE_PLAYER_VIEW)
        self.assertFalse(default.custom_offsets)
        transaction = FollowTransaction(values.__getitem__, values.__setitem__)
        transaction.apply(default)
        self.assertEqual(values[ENABLED], 0.)
        self.assertEqual(values[FOLLOW_AIM], 1.)
        expected_stock = dict(original, **{FOLLOW_AIM: 1.})
        self.assertEqual(values, expected_stock)
        # Switching to custom overrides then back to stock hero rig restores native cvars live.
        transaction.apply(FollowSettings(distance=205, shoulder=-17, height=12,
                                         mode=MODE_HERO_CHASE, custom_offsets=True))
        self.assertEqual(values[ENABLED], 1.)
        self.assertEqual(values[FOLLOW_AIM], 1.)
        self.assertEqual(values[PREFIX + 'x_offset'], -205.)
        transaction.apply(FollowSettings(mode=MODE_PLAYER_VIEW, custom_offsets=False))
        self.assertEqual(values[ENABLED], 0.)
        self.assertEqual(values[FOLLOW_AIM], 1.)
        self.assertEqual(values, expected_stock)
        transaction.restore()
        self.assertEqual(values, original)
        self.assertFalse(transaction.originals)

    def test_same_pivot_on_update_and_exact_restore(self):
        values = self.rig(); original = dict(values)
        transaction = FollowTransaction(values.__getitem__, values.__setitem__)
        transaction.apply(FollowSettings(distance=205, shoulder=-17, height=12, custom_offsets=True))
        for axis, expected in zip('xyz', (13., -11., 86.)):
            self.assertEqual(values[PREFIX + 'pivot_' + axis + '_offset'], expected)
            self.assertEqual(values[PREFIX + 'pivot_' + axis + '_offset_crouching'], expected)
        # A repeated Apply uses the current standing pivot, retaining the first snapshot.
        values[PREFIX + 'pivot_z_offset'] = 110.
        transaction.apply(FollowSettings(height=20, custom_offsets=True))
        self.assertEqual(values[PREFIX + 'pivot_z_offset_crouching'], 110.)
        self.assertEqual(transaction.originals, original)
        for suffix in ('ads_x_offset', 'ads_y_offset', 'ads_z_offset', 'x_worst_case_offset', 'y_worst_case_offset', 'z_worst_case_offset'):
            self.assertEqual(values[PREFIX + suffix], original[PREFIX + suffix])
        transaction.restore()
        self.assertEqual(values, original)
        self.assertFalse(transaction.originals)

    def test_failed_stance_write_keeps_restore_retry(self):
        values = self.rig(); original = dict(values)
        broken = PREFIX + 'pivot_y_offset_crouching'; block = True; attempts = []
        def write(name, value):
            attempts.append((name, value))
            if block and name == broken:
                raise OSError('controlled stance write failure')
            values[name] = value
        transaction = FollowTransaction(values.__getitem__, write)
        with self.assertRaisesRegex(RuntimeError, 'original settings still need restoration'):
            transaction.apply(FollowSettings(custom_offsets=True))
        self.assertIn(broken, [name for name, value in attempts])
        self.assertEqual(transaction.originals, original)
        self.assertFalse(transaction.restoring)  # Only true inside restore callbacks.
        self.assertEqual(values[ENABLED], 0)
        block = False
        transaction.restore()
        self.assertEqual(values, original)
        self.assertFalse(transaction.originals)
        self.assertFalse(transaction.restoring)

    def test_steady_crouch_locks_pivot_on_stock_rig_and_restores_cleanly(self):
        from dolly import editor_wire, hud_presets
        values = self.rig(); original = dict(values)
        transaction = FollowTransaction(values.__getitem__, values.__setitem__)
        steady = FollowSettings(mode=MODE_PLAYER_VIEW, custom_offsets=False, steady_crouch=True)
        transaction.apply(steady)
        # Overrides enable to hold standing pivot while keeping stock x/y/z offsets unchanged.
        self.assertEqual(values[ENABLED], 1.)
        self.assertEqual(values[FOLLOW_AIM], 1.)
        for axis in 'xyz':
            self.assertEqual(values[PREFIX + axis + '_offset'], original[PREFIX + axis + '_offset'])
            self.assertEqual(values[PREFIX + 'pivot_' + axis + '_offset_crouching'],
                             original[PREFIX + 'pivot_' + axis + '_offset'])
        # Switching steady off returns cleanly to pure stock rig (ENABLED=0).
        transaction.apply(FollowSettings(mode=MODE_PLAYER_VIEW, custom_offsets=False, steady_crouch=False))
        self.assertEqual(values[ENABLED], 0.)
        for axis in 'xyz':
            self.assertEqual(values[PREFIX + 'pivot_' + axis + '_offset_crouching'],
                             original[PREFIX + 'pivot_' + axis + '_offset_crouching'])
        transaction.restore()
        self.assertEqual(values, original)
        # Wire packing preserves steady_crouch bit 3 alongside HUD preset bits 2 and 4..11.
        hp = hud_presets.HudPresets(follows_camera_kind=True, follow="clean_killfeed", pov="pov_full")
        raw = editor_wire.pack_follow(2, steady, available=True, active=True, hud_presets=hp)
        _magic, _seq, _abi, _flags, reserved, *_rest = editor_wire.FOLLOW_CONFIG.unpack(raw)
        self.assertEqual(reserved & 8, 8)
        self.assertEqual(hud_presets.HudPresets.unpack_follow_reserved(reserved), hp)

if __name__ == '__main__':
    unittest.main()
