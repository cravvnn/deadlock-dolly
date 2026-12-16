"""Bounded Players conversion, preserving the scalar display/alpha transform."""
import math
import struct

CHUNK_PIXELS = 65536
_F16_SRGB_LUT = None


def _opaque_lut(np):
    """Build the 64 KiB float16-bit-pattern -> sRGB uint8 LUT once per process.

    Exact bit-for-bit parity with ``player_layer._preview_channel(float(x))``
    for every finite IEEE-754 binary16 value when ``alpha == 1.0``.
    """
    global _F16_SRGB_LUT
    if _F16_SRGB_LUT is not None:
        return _F16_SRGB_LUT
    from .player_layer import _preview_channel
    u16 = np.arange(65536, dtype='<u2')
    f16 = u16.view('<f2').astype(np.float64)
    lut = np.zeros(65536, dtype=np.uint8)
    finite_pos = np.isfinite(f16) & (f16 > 0.0)
    vals = f16[finite_pos]
    mapped = vals / (1.0 + vals)
    low = mapped <= .0031308
    mapped[low] *= 12.92
    mapped[~low] = 1.055 * np.power(mapped[~low], 1 / 2.4) - .055
    mapped = np.clip(mapped, 0.0, 1.0) * 255.0
    rounded = np.rint(mapped).astype(np.uint8)
    near = np.abs(mapped - (np.floor(mapped) + .5)) < 1e-10
    for idx in np.nonzero(near)[0]:
        rounded[idx] = _preview_channel(float(vals[idx]))
    lut[finite_pos] = rounded
    lut.setflags(write=False)
    _F16_SRGB_LUT = lut
    return lut


def convert_rgba(pixels, *, cancelled=lambda: False):
    from .player_layer import _preview_channel
    if len(pixels) % 8:
        raise ValueError('Truncated Players pixels.')
    try:
        import numpy as np
    except ImportError:
        np = None  # Source-only installs retain the dependency-free path.
    output = bytearray(len(pixels) // 2)
    out_arr = np.frombuffer(output, dtype=np.uint8).reshape(-1, 4) if np is not None else None
    lut = _opaque_lut(np) if np is not None else None
    try:
        for start in range(0, len(pixels), CHUNK_PIXELS * 8):
            if cancelled():
                raise InterruptedError('Players processing cancelled.')
            data = memoryview(pixels)[start:start + CHUNK_PIXELS * 8]
            offset = start // 2
            if np is None:
                for i, rgba in enumerate(struct.iter_unpack('<4e', data)):
                    a = rgba[3]
                    if not math.isfinite(a) or not 0 <= a <= 1:
                        raise ValueError('Invalid Players alpha.')
                    if a:
                        if not all(math.isfinite(x) for x in rgba[:3]):
                            raise ValueError('Invalid Players color.')
                        output[offset+i*4:offset+i*4+4] = bytes(
                            [*(_preview_channel(x/a) for x in rgba[:3]), round(a*255)])
                continue
            raw_u16 = np.frombuffer(data, dtype='<u2').reshape(-1, 4)
            alpha_u16 = raw_u16[:, 3]
            # IEEE-754 binary16 in [0, 1] is 0x0000..0x3C00 or -0.0 (0x8000).
            if np.any((alpha_u16 > 0x3C00) & (alpha_u16 != 0x8000)):
                raise ValueError('Invalid Players alpha.')
            pix_start = start // 8
            pix_end = pix_start + len(raw_u16)
            chunk_out = out_arr[pix_start:pix_end]
            opaque = alpha_u16 == 0x3C00
            if np.any(opaque):
                rgb_u16 = raw_u16[opaque, :3]
                if np.any((rgb_u16 & 0x7C00) == 0x7C00):
                    raise ValueError('Invalid Players color.')
                chunk_out[opaque, :3] = lut[rgb_u16]
                chunk_out[opaque, 3] = 255
            semi = (alpha_u16 > 0) & (alpha_u16 < 0x3C00)
            if np.any(semi):
                semi_u16 = raw_u16[semi]
                if np.any((semi_u16[:, :3] & 0x7C00) == 0x7C00):
                    raise ValueError('Invalid Players color.')
                semi_f64 = semi_u16.view('<f2').astype(np.float64)
                alpha_vis = semi_f64[:, 3]
                original = semi_f64[:, :3] / alpha_vis[:, None]
                mapped = np.maximum(original, 0.0)
                mapped /= 1.0 + mapped
                low = mapped <= .0031308
                mapped[low] *= 12.92
                mapped[~low] = 1.055 * np.power(mapped[~low], 1 / 2.4) - .055
                mapped = np.clip(mapped, 0.0, 1.0) * 255.0
                rounded = np.rint(mapped).astype(np.uint8)
                # SIMD pow and scalar pow can differ by a few ulps. Resolve rounding
                # boundaries with the original scalar expression, including ties-to-even.
                near = np.abs(mapped - (np.floor(mapped) + .5)) < 1e-10
                for row, channel in zip(*np.nonzero(near)):
                    rounded[row, channel] = _preview_channel(float(original[row, channel]))
                chunk_out[semi, :3] = rounded
                chunk_out[semi, 3] = np.rint(alpha_vis * 255.0).astype(np.uint8)
    finally:
        del out_arr
    return output
