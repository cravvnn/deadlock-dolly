"""Bounded Players conversion, preserving the scalar display/alpha transform."""
import math
import struct

CHUNK_PIXELS = 65536
_F16_SRGB_LUT = None


def edge_aa_rgba16f(rgba_f32):
    """Zero-extra-pass morphological edge anti-aliasing on linear premultiplied RGBA.

    Smooths 1-bit non-MSAA diagonal and sloped silhouette stairsteps on ``(H, W, 4)``
    linear float32 premultiplied frames while:
    - keeping pure horizontal/vertical straight edges pixel-exact (0 blur),
    - preserving 1-px perforated holes/slits (e.g. revolver trigger guards),
    - preserving 1-px thin strands (e.g. cables/barrels),
    - extending premultiplied linear HDR (>1.0) surface color cleanly with zero dark halo.
    """
    import numpy as np

    arr = np.asarray(rgba_f32, dtype=np.float32)
    if arr.ndim != 3 or arr.shape[2] != 4:
        raise ValueError("edge_aa_rgba16f expects an (H, W, 4) array.")
    h, w, _ = arr.shape
    if h < 3 or w < 3:
        return arr.copy()

    alpha = np.clip(np.where(np.isfinite(arr[:, :, 3]), arr[:, :, 3], 0.0), 0.0, 1.0)
    mask = alpha > 0.5
    if not np.any(mask) or np.all(mask):
        return arr.copy()

    # 4-connected mask neighbors (false-padded outside frame borders).
    up = np.zeros_like(mask); up[1:, :] = mask[:-1, :]
    dn = np.zeros_like(mask); dn[:-1, :] = mask[1:, :]
    lt = np.zeros_like(mask); lt[:, 1:] = mask[:, :-1]
    rt = np.zeros_like(mask); rt[:, :-1] = mask[:, 1:]

    # Strict L-corners: exactly 1 vertical + 1 horizontal opposite-side neighbor.
    # Excludes 1-px slits ((lt & rt) or (up & dn)) and 1-px pinholes/strands.
    outer_l = (~mask) & (alpha < 0.02) & (up ^ dn) & (lt ^ rt)
    inner_l = mask & (alpha > 0.98) & ((~up) ^ (~dn)) & ((~lt) ^ (~rt))

    # 1-step slope-run continuation adjacent to an L-corner along shallow edges.
    def _dilate4(b):
        d = np.zeros_like(b)
        d[1:, :] |= b[:-1, :]
        d[:-1, :] |= b[1:, :]
        d[:, 1:] |= b[:, :-1]
        d[:, :-1] |= b[:, 1:]
        return d

    n_opaque = up.astype(np.uint8) + dn.astype(np.uint8) + lt.astype(np.uint8) + rt.astype(np.uint8)
    n_trans = 4 - n_opaque
    outer_run = (~mask) & (alpha < 0.02) & (n_opaque == 1) & _dilate4(outer_l)
    inner_run = mask & (alpha > 0.98) & (n_trans == 1) & _dilate4(inner_l)

    if not (np.any(outer_l) or np.any(inner_l)):
        return arr.copy()

    # Straight linear HDR color for opaque pixels (sanitized).
    rgb = np.where(np.isfinite(arr[:, :, :3]), np.maximum(arr[:, :, :3], 0.0), 0.0)
    straight = np.zeros_like(rgb)
    straight[mask] = rgb[mask] / np.maximum(alpha[mask, None], np.float32(1e-5))

    # Weighted straight linear HDR RGB of opaque 4-neighbors for outer edge extension.
    n_rgb = np.zeros_like(rgb)
    n_rgb[1:, :] += np.where(mask[:-1, :, None], straight[:-1, :], 0.0)
    n_rgb[:-1, :] += np.where(mask[1:, :, None], straight[1:, :], 0.0)
    n_rgb[:, 1:] += np.where(mask[:, :-1, None], straight[:, :-1], 0.0)
    n_rgb[:, :-1] += np.where(mask[:, 1:, None], straight[:, 1:], 0.0)
    n_rgb /= np.maximum(n_opaque[:, :, None].astype(np.float32), np.float32(1.0))

    out = arr.copy()
    # Apply smooth sub-pixel coverage (diagonal: 0.35/0.68; shallow slope: 0.16 -> 0.40 -> 0.64 -> 0.85).
    out_a = alpha.copy()
    # Outer L-corner adjacent to an outer run gets slightly higher coverage (shallow step midpoint).
    outer_l_shallow = outer_l & _dilate4(outer_run)
    outer_l_diag = outer_l & (~outer_l_shallow)
    out_a[outer_l_diag] = 0.35
    out_a[outer_l_shallow] = 0.40
    out_a[outer_run] = 0.16

    inner_l_shallow = inner_l & _dilate4(inner_run)
    inner_l_diag = inner_l & (~inner_l_shallow)
    out_a[inner_l_diag] = 0.68
    out_a[inner_l_shallow] = 0.64
    out_a[inner_run] = 0.85

    outer_any = outer_l | outer_run
    inner_any = inner_l | inner_run
    if np.any(outer_any):
        out[outer_any, :3] = n_rgb[outer_any] * out_a[outer_any, None]
        out[outer_any, 3] = out_a[outer_any]
    if np.any(inner_any):
        out[inner_any, :3] = straight[inner_any] * out_a[inner_any, None]
        out[inner_any, 3] = out_a[inner_any]
    return out


def apply_edge_aa_bytes(width: int, height: int, pixels) -> bytes:
    """Apply morphological edge AA to raw little-endian RGBA16F bytes."""
    import numpy as np

    expected = int(width) * int(height) * 8
    if len(pixels) != expected:
        raise ValueError("Truncated Players pixels.")
    arr16 = np.frombuffer(pixels, dtype="<f2").reshape(int(height), int(width), 4)
    # Validate alpha/color finiteness before filtering so invalid frames still fail cleanly.
    raw_u16 = np.frombuffer(pixels, dtype="<u2").reshape(-1, 4)
    alpha_u16 = raw_u16[:, 3]
    if np.any((alpha_u16 > 0x3C00) & (alpha_u16 != 0x8000)):
        raise ValueError("Invalid Players alpha.")
    vis = (alpha_u16 > 0) & (alpha_u16 <= 0x3C00)
    if np.any(vis) and np.any((raw_u16[vis, :3] & 0x7C00) == 0x7C00):
        raise ValueError("Invalid Players color.")
    smoothed = edge_aa_rgba16f(arr16.astype(np.float32))
    return smoothed.astype("<f2").tobytes()


def _opaque_lut(np):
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
        np = None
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
                near = np.abs(mapped - (np.floor(mapped) + .5)) < 1e-10
                for row, channel in zip(*np.nonzero(near)):
                    rounded[row, channel] = _preview_channel(float(original[row, channel]))
                chunk_out[semi, :3] = rounded
                chunk_out[semi, 3] = np.rint(alpha_vis * 255.0).astype(np.uint8)
    finally:
        del out_arr
    return output
