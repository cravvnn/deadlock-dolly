"""Bounded Players conversion, preserving the scalar display/alpha transform."""
import math
import struct

CHUNK_PIXELS = 65536
_F16_SRGB_LUT = None


def _count_opaque_neighbors_at(mask, ys, xs, h: int, w: int, np):
    """Count opaque 4-neighbors at sparse 1D coordinate arrays (ys, xs)."""
    cnt = np.zeros(ys.size, dtype=np.uint8)
    m = ys > 0
    if np.any(m):
        cnt[m] += mask[ys[m] - 1, xs[m]]
    m = ys + 1 < h
    if np.any(m):
        cnt[m] += mask[ys[m] + 1, xs[m]]
    m = xs > 0
    if np.any(m):
        cnt[m] += mask[ys[m], xs[m] - 1]
    m = xs + 1 < w
    if np.any(m):
        cnt[m] += mask[ys[m], xs[m] + 1]
    return cnt


def _sparse_neighbors4_unique(ys, xs, h: int, w: int, np):
    """Return unique in-bounds 4-neighbor (ny, nx) coordinates for sparse (ys, xs)."""
    parts_y = []
    parts_x = []
    m = ys > 0
    if np.any(m):
        parts_y.append(ys[m] - 1); parts_x.append(xs[m])
    m = ys + 1 < h
    if np.any(m):
        parts_y.append(ys[m] + 1); parts_x.append(xs[m])
    m = xs > 0
    if np.any(m):
        parts_y.append(ys[m]); parts_x.append(xs[m] - 1)
    m = xs + 1 < w
    if np.any(m):
        parts_y.append(ys[m]); parts_x.append(xs[m] + 1)
    if not parts_y:
        empty = np.empty(0, dtype=np.intp)
        return empty, empty
    cy = np.concatenate(parts_y)
    cx = np.concatenate(parts_x)
    flat = np.unique(cy * w + cx)
    return flat // w, flat % w


def _has_neighbor_in_flat(ys, xs, flat_sorted, h: int, w: int, np):
    """Return bool mask over (ys, xs) where any in-bounds 4-neighbor is in sorted *flat_sorted*."""
    n = ys.size
    if n == 0 or flat_sorted.size == 0:
        return np.zeros(n, dtype=bool)
    hit = np.zeros(n, dtype=bool)
    for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
        ny = ys + dy
        nx = xs + dx
        inb = (~hit) & (ny >= 0) & (ny < h) & (nx >= 0) & (nx < w)
        if not np.any(inb):
            continue
        idx = np.flatnonzero(inb)
        cand = ny[idx] * w + nx[idx]
        pos = np.searchsorted(flat_sorted, cand)
        ok = (pos < flat_sorted.size)
        if np.any(ok):
            idx_ok = idx[ok]
            pos_ok = pos[ok]
            cand_ok = cand[ok]
            hit[idx_ok[flat_sorted[pos_ok] == cand_ok]] = True
    return hit


def _sparse_edge_coords(mask, trans_lo, opaque_hi, np):
    """Find sparse L-corner and 1-step slope-run coordinates without full-frame dilation arrays."""
    h, w = mask.shape
    # (up ^ dn) & (lt ^ rt) == ((~up) ^ (~dn)) & ((~lt) ^ (~rt)), shared by outer and inner L-corners.
    l_shape = np.zeros_like(mask)
    l_shape[1:, :] = mask[:-1, :]
    l_shape[:-1, :] ^= mask[1:, :]
    h_xor = np.zeros_like(mask)
    h_xor[:, 1:] = mask[:, :-1]
    h_xor[:, :-1] ^= mask[:, 1:]
    l_shape &= h_xor
    del h_xor

    ly, lx = np.nonzero(l_shape)
    del l_shape
    if ly.size == 0:
        return None

    is_outer = trans_lo[ly, lx]
    is_inner = opaque_hi[ly, lx]
    if not (np.any(is_outer) or np.any(is_inner)):
        return None

    ol_y, ol_x = ly[is_outer], lx[is_outer]
    il_y, il_x = ly[is_inner], lx[is_inner]

    # Outer 1-step slope-run continuation adjacent to outer L-corners (n_opaque == 1).
    if ol_y.size:
        ny, nx = _sparse_neighbors4_unique(ol_y, ol_x, h, w, np)
        keep = trans_lo[ny, nx]
        ny, nx = ny[keep], nx[keep]
        if ny.size:
            keep = _count_opaque_neighbors_at(mask, ny, nx, h, w, np) == 1
            or_y, or_x = ny[keep], nx[keep]
        else:
            or_y = or_x = np.empty(0, dtype=np.intp)
        or_flat = np.sort(or_y * w + or_x) if or_y.size else np.empty(0, dtype=np.intp)
        ol_shallow = _has_neighbor_in_flat(ol_y, ol_x, or_flat, h, w, np)
    else:
        or_y = or_x = np.empty(0, dtype=np.intp)
        ol_shallow = np.empty(0, dtype=bool)

    # Inner 1-step slope-run continuation adjacent to inner L-corners (n_trans == 1 <=> n_opaque == 3).
    if il_y.size:
        ny, nx = _sparse_neighbors4_unique(il_y, il_x, h, w, np)
        keep = opaque_hi[ny, nx]
        ny, nx = ny[keep], nx[keep]
        if ny.size:
            keep = _count_opaque_neighbors_at(mask, ny, nx, h, w, np) == 3
            ir_y, ir_x = ny[keep], nx[keep]
        else:
            ir_y = ir_x = np.empty(0, dtype=np.intp)
        ir_flat = np.sort(ir_y * w + ir_x) if ir_y.size else np.empty(0, dtype=np.intp)
        il_shallow = _has_neighbor_in_flat(il_y, il_x, ir_flat, h, w, np)
    else:
        ir_y = ir_x = np.empty(0, dtype=np.intp)
        il_shallow = np.empty(0, dtype=bool)

    return ol_y, ol_x, ol_shallow, or_y, or_x, il_y, il_x, il_shallow, ir_y, ir_x


def _sparse_apply_edge_aa(src_arr, out_arr, mask, coords, *, to_f16: bool, np) -> None:
    """Update only silhouette coordinates in ``out_arr`` using sparse coordinate indexing."""
    ol_y, ol_x, ol_shallow, or_y, or_x, il_y, il_x, il_shallow, ir_y, ir_x = coords
    h, w = mask.shape

    if ol_y.size or or_y.size:
        oy = np.concatenate((ol_y, or_y)) if or_y.size else ol_y
        ox = np.concatenate((ol_x, or_x)) if or_y.size else ol_x
        out_a = np.empty(oy.size, dtype=np.float32)
        n_ol = ol_y.size
        if n_ol:
            out_a[:n_ol] = np.where(ol_shallow, np.float32(0.40), np.float32(0.35))
        if or_y.size:
            out_a[n_ol:] = np.float32(0.16)

        sum_rgb = np.zeros((oy.size, 3), dtype=np.float32)
        cnt = np.zeros(oy.size, dtype=np.float32)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            ny = oy + dy
            nx = ox + dx
            inb = (ny >= 0) & (ny < h) & (nx >= 0) & (nx < w)
            if not np.any(inb):
                continue
            idx = np.flatnonzero(inb)
            ny_i = ny[idx]
            nx_i = nx[idx]
            m_hit = mask[ny_i, nx_i]
            if not np.any(m_hit):
                continue
            idx = idx[m_hit]
            pix = src_arr[ny_i[m_hit], nx_i[m_hit]].astype(np.float32, copy=False)
            rgb = np.where(np.isfinite(pix[:, :3]), np.maximum(pix[:, :3], np.float32(0.0)), np.float32(0.0))
            a_n = np.clip(np.where(np.isfinite(pix[:, 3]), pix[:, 3], np.float32(0.0)), np.float32(0.0), np.float32(1.0))
            sum_rgb[idx] += rgb / np.maximum(a_n[:, None], np.float32(1e-5))
            cnt[idx] += np.float32(1.0)

        n_rgb = sum_rgb / np.maximum(cnt[:, None], np.float32(1.0))
        res_rgb = n_rgb * out_a[:, None]
        if to_f16:
            out_arr[oy, ox, :3] = res_rgb.astype("<f2")
            out_arr[oy, ox, 3] = out_a.astype("<f2")
        else:
            out_arr[oy, ox, :3] = res_rgb
            out_arr[oy, ox, 3] = out_a

    if il_y.size or ir_y.size:
        iy = np.concatenate((il_y, ir_y)) if ir_y.size else il_y
        ix = np.concatenate((il_x, ir_x)) if ir_y.size else il_x
        out_a = np.empty(iy.size, dtype=np.float32)
        n_il = il_y.size
        if n_il:
            out_a[:n_il] = np.where(il_shallow, np.float32(0.64), np.float32(0.68))
        if ir_y.size:
            out_a[n_il:] = np.float32(0.85)

        pix = src_arr[iy, ix].astype(np.float32, copy=False)
        rgb = np.where(np.isfinite(pix[:, :3]), np.maximum(pix[:, :3], np.float32(0.0)), np.float32(0.0))
        a_i = np.clip(np.where(np.isfinite(pix[:, 3]), pix[:, 3], np.float32(0.0)), np.float32(0.0), np.float32(1.0))
        straight = rgb / np.maximum(a_i[:, None], np.float32(1e-5))
        res_rgb = straight * out_a[:, None]
        if to_f16:
            out_arr[iy, ix, :3] = res_rgb.astype("<f2")
            out_arr[iy, ix, 3] = out_a.astype("<f2")
        else:
            out_arr[iy, ix, :3] = res_rgb
            out_arr[iy, ix, 3] = out_a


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

    raw_a = arr[:, :, 3]
    alpha = np.clip(np.where(np.isfinite(raw_a), raw_a, np.float32(0.0)), np.float32(0.0), np.float32(1.0))
    mask = alpha > np.float32(0.5)
    if not np.any(mask) or np.all(mask):
        return arr.copy()

    coords = _sparse_edge_coords(
        mask,
        (~mask) & (alpha < np.float32(0.02)),
        mask & (alpha > np.float32(0.98)),
        np,
    )
    if coords is None:
        return arr.copy()

    out = arr.copy()
    _sparse_apply_edge_aa(arr, out, mask, coords, to_f16=False, np=np)
    return out


def apply_edge_aa_bytes(width: int, height: int, pixels) -> bytes:
    """Apply morphological edge AA to raw little-endian RGBA16F bytes (sparse f16-native pass)."""
    import numpy as np

    w, h = int(width), int(height)
    expected = w * h * 8
    if len(pixels) != expected:
        raise ValueError("Truncated Players pixels.")
    if w <= 0 or h <= 0:
        return b""
    raw_u16 = np.frombuffer(pixels, dtype="<u2").reshape(h, w, 4)
    alpha_u16 = raw_u16[:, :, 3]
    # Validate alpha/color finiteness before filtering so invalid frames still fail cleanly.
    if np.any((alpha_u16 > 0x3C00) & (alpha_u16 != 0x8000)):
        raise ValueError("Invalid Players alpha.")
    if raw_u16.size and int((raw_u16[:, :, :3] & np.uint16(0x7FFF)).max()) >= 0x7C00:
        vis = (alpha_u16 > 0) & (alpha_u16 <= 0x3C00)
        if np.any(vis) and np.any((raw_u16[vis, :3] & 0x7C00) == 0x7C00):
            raise ValueError("Invalid Players color.")
    if h < 3 or w < 3:
        return bytes(pixels)

    # IEEE-754 binary16 exact thresholds in [0, 1]: 0.5 == 0x3800, <0.02 == <0x251F, >0.98 == >0x3BD7.
    mask = (alpha_u16 > 0x3800) & (alpha_u16 <= 0x3C00)
    if not np.any(mask) or np.all(mask):
        return bytes(pixels)

    trans_lo = (alpha_u16 < 0x251F) | (alpha_u16 == 0x8000)
    opaque_hi = (alpha_u16 > 0x3BD7) & (alpha_u16 <= 0x3C00)
    coords = _sparse_edge_coords(mask, trans_lo, opaque_hi, np)
    if coords is None:
        return bytes(pixels)

    arr16 = raw_u16.view("<f2")
    out16 = arr16.copy()
    _sparse_apply_edge_aa(arr16, out16, mask, coords, to_f16=True, np=np)
    return out16.tobytes()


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
