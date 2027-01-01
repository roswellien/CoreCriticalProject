"""Test-only synthetic BWMESH6 builders for Thor socket unit tests."""
import struct


def synthetic_thor_bwmesh6(lod_index, *, extra_lhand=False, weapon_counts=(234, 2817), tag=0.0):
    """Build a minimal valid or mutated Thor BWMESH6 payload for tests."""
    batch_count = 17 if lod_index == 0 else 7
    weapon_batches = (15, 16) if lod_index == 0 else (5, 6)
    lhand_batches = {4, *weapon_batches}
    if extra_lhand:
        lhand_batches.add(0)
    blob = bytearray(struct.pack("<8sI", b"BWMESH6\x00", batch_count))
    for idx in range(batch_count):
        name = b"lhand" if idx in lhand_batches else b"torso"
        blob.extend(name.ljust(32, b"\x00") + name.ljust(32, b"\x00"))
        for frame_idx in range(3):
            offset_x = tag if frame_idx == 0 and idx == 0 else 0.0
            blob.extend(b"".ljust(32, b"\x00") + struct.pack("<3f", offset_x, 0.0, 0.0))
        if idx == weapon_batches[0]:
            vcount = weapon_counts[0]
        elif idx == weapon_batches[1]:
            vcount = weapon_counts[1]
        else:
            vcount = 3
        blob.extend(struct.pack("<II", vcount, 0xFFFFFFFF))
        blob.extend(b"\x00" * (vcount * 32))
    return bytes(blob)
