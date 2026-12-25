#!/usr/bin/env python3
"""Generate device/samsung/w737/hardware/codec2/w737_venus_vectors.h.

The Venus probe needs a few valid AVC, HEVC and VP9 pictures. They are written here bit by bit from the
codec specifications (H.264 7.3/9.2, H.265 7.3/9.3, VP9 bitstream specification 6/9), so no encoder and
no third-party media is involved. Every picture is one flat colour, which makes the decoded pixels exact:

  AVC   the first macroblock is I_PCM, every other one is Intra16x16 DC without residual, so the colour
        spreads over the picture; the picture after it is a P slice of skipped macroblocks
  HEVC  the first coding unit is PCM, every other one is intra DC without residual
  VP9   key frames without residual; the first block uses V_PRED (127), H_PRED (129) or DC_PRED (128),
        whose out-of-frame neighbours have fixed values, and DC_PRED copies that value everywhere

Usage: gen-venus-vectors.py            write the header
       gen-venus-vectors.py --check    fail if the header differs from the generated one
       gen-venus-vectors.py --dump DIR write elementary streams that a reference decoder can read
"""

import struct
import sys
from pathlib import Path

HEADER = Path(__file__).resolve().parents[2] / "device/samsung/w737/hardware/codec2/w737_venus_vectors.h"


class Bits:
    def __init__(self):
        self.bits = []

    def u(self, value, n):
        assert 0 <= value < (1 << n)
        self.bits += [(value >> i) & 1 for i in range(n - 1, -1, -1)]

    def ue(self, value):
        n = (value + 1).bit_length()
        self.u(value + 1, 2 * n - 1)

    def se(self, value):
        self.ue(2 * value - 1 if value > 0 else -2 * value)

    def align(self, bit=0):
        while len(self.bits) % 8:
            self.bits.append(bit)

    def trailing(self):
        self.bits.append(1)
        self.align()

    def data(self):
        assert len(self.bits) % 8 == 0
        return bytes(int("".join(map(str, self.bits[i:i + 8])), 2) for i in range(0, len(self.bits), 8))


def nal(header, rbsp):
    """Annex B start code, NAL header and payload with emulation prevention (same rule in both codecs)."""
    out = bytearray(b"\x00\x00\x00\x01" + header)
    zeros = 0
    for byte in rbsp:
        if zeros >= 2 and byte <= 3:
            out.append(3)
            zeros = 0
        out.append(byte)
        zeros = zeros + 1 if byte == 0 else 0
    return bytes(out)


# ---- H.264 Constrained Baseline ----

def avc_parameter_sets(width, height):
    mb_w, mb_h = (width + 15) // 16, (height + 15) // 16
    s = Bits()
    s.u(66, 8)  # profile_idc
    s.u(0b11000000, 8)  # constraint_set0 and 1: Constrained Baseline
    s.u(30, 8)  # level_idc 3.0
    s.ue(0)  # seq_parameter_set_id
    s.ue(0)  # log2_max_frame_num_minus4
    s.ue(2)  # pic_order_cnt_type: output order is decoding order
    s.ue(1)  # max_num_ref_frames
    s.u(0, 1)  # gaps_in_frame_num_value_allowed_flag
    s.ue(mb_w - 1)
    s.ue(mb_h - 1)
    s.u(1, 1)  # frame_mbs_only_flag
    s.u(1, 1)  # direct_8x8_inference_flag
    crop_x, crop_y = (mb_w * 16 - width) // 2, (mb_h * 16 - height) // 2
    s.u(1 if crop_x or crop_y else 0, 1)
    if crop_x or crop_y:
        for v in (0, crop_x, 0, crop_y):
            s.ue(v)
    s.u(0, 1)  # vui_parameters_present_flag
    s.trailing()
    p = Bits()
    p.ue(0)  # pic_parameter_set_id
    p.ue(0)  # seq_parameter_set_id
    p.u(0, 1)  # entropy_coding_mode_flag: CAVLC
    p.u(0, 1)  # bottom_field_pic_order_in_frame_present_flag
    p.ue(0)  # num_slice_groups_minus1
    p.ue(0)  # num_ref_idx_l0_default_active_minus1
    p.ue(0)
    p.u(0, 1)  # weighted_pred_flag
    p.u(0, 2)
    p.se(0)  # pic_init_qp_minus26
    p.se(0)
    p.se(0)  # chroma_qp_index_offset
    p.u(0, 1)  # deblocking_filter_control_present_flag
    p.u(0, 1)  # constrained_intra_pred_flag
    p.u(0, 1)  # redundant_pic_cnt_present_flag
    p.trailing()
    return nal(b"\x67", s.data()) + nal(b"\x68", p.data())


def avc_idr(width, height, yuv, idr_pic_id):
    mb_w, mb_h = (width + 15) // 16, (height + 15) // 16
    s = Bits()
    s.ue(0)  # first_mb_in_slice
    s.ue(7)  # slice_type: I, all slices of the picture
    s.ue(0)  # pic_parameter_set_id
    s.u(0, 4)  # frame_num
    s.ue(idr_pic_id)
    s.u(0, 1)  # no_output_of_prior_pics_flag
    s.u(0, 1)  # long_term_reference_flag
    s.se(0)  # slice_qp_delta
    total = {}  # total_coeff seen by the neighbours: 16 for I_PCM, 0 otherwise
    for y in range(mb_h):
        for x in range(mb_w):
            if (x, y) == (0, 0):
                s.ue(25)  # mb_type: I_PCM
                s.align()
                for value, count in zip(yuv, (256, 64, 64)):
                    for _ in range(count):
                        s.u(value, 8)
                total[x, y] = 16
                continue
            s.ue(3)  # mb_type: Intra16x16, DC prediction, no luma AC and no chroma residual
            s.ue(0)  # intra_chroma_pred_mode: DC
            s.se(0)  # mb_qp_delta
            left, top = total.get((x - 1, y)), total.get((x, y - 1))
            if left is not None and top is not None:
                nc = (left + top + 1) >> 1
            else:
                nc = left if left is not None else top
            # coeff_token for "no coefficients" (Table 9-5)
            if nc < 2:
                s.u(1, 1)
            elif nc < 4:
                s.u(3, 2)
            elif nc < 8:
                s.u(15, 4)
            else:
                s.u(3, 6)
            total[x, y] = 0
    s.trailing()
    return nal(b"\x65", s.data())


def avc_skip(width, height, frame_num):
    s = Bits()
    s.ue(0)
    s.ue(5)  # slice_type: P, all slices of the picture
    s.ue(0)
    s.u(frame_num, 4)
    s.u(0, 1)  # num_ref_idx_active_override_flag
    s.u(0, 1)  # ref_pic_list_modification_flag_l0
    s.u(0, 1)  # adaptive_ref_pic_marking_mode_flag
    s.se(0)  # slice_qp_delta
    s.ue(((width + 15) // 16) * ((height + 15) // 16))  # mb_skip_run
    s.trailing()
    return nal(b"\x61", s.data())


# ---- H.265 Main ----

RANGE_LPS = [
    (128, 176, 208, 240), (128, 167, 197, 227), (128, 158, 187, 216), (123, 150, 178, 205),
    (116, 142, 169, 195), (111, 135, 160, 185), (105, 128, 152, 175), (100, 122, 144, 166),
    (95, 116, 137, 158), (90, 110, 130, 150), (85, 104, 123, 142), (81, 99, 117, 135),
    (77, 94, 111, 128), (73, 89, 105, 122), (69, 85, 100, 116), (66, 80, 95, 110),
    (62, 76, 90, 104), (59, 72, 86, 99), (56, 69, 81, 94), (53, 65, 77, 89),
    (51, 62, 73, 85), (48, 59, 69, 80), (46, 56, 66, 76), (43, 53, 63, 72),
    (41, 50, 59, 69), (39, 48, 56, 65), (37, 45, 54, 62), (35, 43, 51, 59),
    (33, 41, 48, 56), (32, 39, 46, 53), (30, 37, 43, 50), (29, 35, 41, 48),
    (27, 33, 39, 45), (26, 31, 37, 43), (24, 30, 35, 41), (23, 28, 33, 39),
    (22, 27, 32, 37), (21, 26, 30, 35), (20, 24, 29, 33), (19, 23, 27, 31),
    (18, 22, 26, 30), (17, 21, 25, 28), (16, 20, 23, 27), (15, 19, 22, 25),
    (14, 18, 21, 24), (14, 17, 20, 23), (13, 16, 19, 22), (12, 15, 18, 21),
    (12, 14, 17, 20), (11, 14, 16, 19), (11, 13, 15, 18), (10, 12, 15, 17),
    (10, 12, 14, 16), (9, 11, 13, 15), (9, 11, 12, 14), (8, 10, 12, 14),
    (8, 9, 11, 13), (7, 9, 11, 12), (7, 9, 10, 12), (7, 8, 10, 11),
    (6, 8, 9, 11), (6, 7, 9, 10), (6, 7, 8, 9), (2, 2, 2, 2)]
NEXT_LPS = [
    0, 0, 1, 2, 2, 4, 4, 5, 6, 7, 8, 9, 9, 11, 11, 12, 13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22,
    23, 24, 24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33, 33, 33, 34, 34, 35, 35, 35, 36, 36,
    36, 37, 37, 37, 38, 38, 63]


class Cabac:
    """CABAC encoder, H.265 9.3.4.x (the arithmetic coder is the one of H.264)."""

    def __init__(self, bits, qp):
        self.out, self.qp, self.ctx = bits, qp, {}
        self.restart()

    def restart(self):
        self.low, self.range, self.first, self.outstanding = 0, 510, True, 0

    def _put(self, bit):
        if self.first:
            self.first = False
        else:
            self.out.u(bit, 1)
        while self.outstanding:
            self.out.u(1 - bit, 1)
            self.outstanding -= 1

    def _renorm(self):
        while self.range < 256:
            self._shift()
            self.range <<= 1

    def _shift(self):
        if self.low < 256:
            self._put(0)
        elif self.low >= 512:
            self.low -= 512
            self._put(1)
        else:
            self.low -= 256
            self.outstanding += 1
        self.low <<= 1

    def bin(self, name, init, value):
        if name not in self.ctx:
            pre = min(126, max(1, (((init >> 4) * 5 - 45) * self.qp >> 4) + ((init & 15) << 3) - 16))
            self.ctx[name] = [pre - 64, 1] if pre > 63 else [63 - pre, 0]
        state, mps = self.ctx[name]
        lps = RANGE_LPS[state][(self.range >> 6) & 3]
        self.range -= lps
        if value != mps:
            self.low += self.range
            self.range = lps
            if state == 0:
                mps = 1 - mps
            self.ctx[name] = [NEXT_LPS[state], mps]
        else:
            self.ctx[name] = [min(state + 1, 62), mps]
        self._renorm()

    def bypass(self, value):
        self.low <<= 1
        if value:
            self.low += self.range
        if self.low >= 1024:
            self._put(1)
            self.low -= 1024
        elif self.low < 512:
            self._put(0)
        else:
            self.low -= 512
            self.outstanding += 1

    def terminate(self, value):
        self.range -= 2
        if not value:
            self._renorm()
            return
        self.low += self.range  # flush; the last bit written is the stop bit of the slice or PCM data
        self.range = 2
        self._renorm()
        self._put((self.low >> 9) & 1)
        self.out.u(((self.low >> 7) & 3) | 1, 2)


def hevc_profile_tier_level(b):
    b.u(0, 2)  # general_profile_space
    b.u(0, 1)  # general_tier_flag
    b.u(1, 5)  # general_profile_idc: Main
    b.u(0x60000000, 32)  # compatible with Main and Main 10
    b.u(0b1001, 4)  # progressive source, frame only constraint
    b.u(0, 43)
    b.u(0, 1)
    b.u(93, 8)  # general_level_idc 3.1


def hevc_parameter_sets(width, height):
    assert width % 16 == 0 and height % 16 == 0
    v = Bits()
    v.u(0, 4)  # vps_video_parameter_set_id
    v.u(3, 2)  # base layer internal and available
    v.u(0, 6)
    v.u(0, 3)
    v.u(1, 1)  # vps_temporal_id_nesting_flag
    v.u(0xFFFF, 16)
    hevc_profile_tier_level(v)
    v.u(1, 1)  # vps_sub_layer_ordering_info_present_flag
    v.ue(0)  # max_dec_pic_buffering_minus1
    v.ue(0)  # max_num_reorder_pics
    v.ue(0)
    v.u(0, 6)
    v.ue(0)
    v.u(0, 1)  # vps_timing_info_present_flag
    v.u(0, 1)
    v.trailing()
    s = Bits()
    s.u(0, 4)
    s.u(0, 3)
    s.u(1, 1)
    hevc_profile_tier_level(s)
    s.ue(0)  # sps_seq_parameter_set_id
    s.ue(1)  # chroma_format_idc 4:2:0
    s.ue(width)
    s.ue(height)
    s.u(0, 1)  # conformance_window_flag
    s.ue(0)
    s.ue(0)  # 8 bit
    s.ue(4)  # log2_max_pic_order_cnt_lsb_minus4
    s.u(1, 1)
    s.ue(0)
    s.ue(0)
    s.ue(0)
    s.ue(0)  # smallest coding block 8x8
    s.ue(1)  # coding tree block 16x16
    s.ue(0)  # smallest transform 4x4
    s.ue(2)  # largest transform 16x16
    s.ue(0)
    s.ue(0)
    s.u(0, 1)  # scaling_list_enabled_flag
    s.u(0, 1)  # amp_enabled_flag
    s.u(0, 1)  # sample_adaptive_offset_enabled_flag
    s.u(1, 1)  # pcm_enabled_flag
    s.u(7, 4)
    s.u(7, 4)
    s.ue(1)  # PCM coding blocks are 16x16
    s.ue(0)
    s.u(1, 1)  # pcm_loop_filter_disabled_flag
    s.ue(0)  # num_short_term_ref_pic_sets
    s.u(0, 1)
    s.u(0, 1)
    s.u(0, 1)
    s.u(0, 1)  # vui_parameters_present_flag
    s.u(0, 1)
    s.trailing()
    p = Bits()
    p.ue(0)
    p.ue(0)
    p.u(0, 1)
    p.u(0, 1)
    p.u(0, 3)
    p.u(0, 1)
    p.u(0, 1)
    p.ue(0)
    p.ue(0)
    p.se(0)  # init_qp_minus26
    p.u(0, 1)
    p.u(0, 1)
    p.u(0, 1)  # cu_qp_delta_enabled_flag
    p.se(0)
    p.se(0)
    for _ in range(6):
        p.u(0, 1)  # chroma QP offsets, weighted prediction (2), transquant bypass, tiles, entropy sync
    for _ in range(4):
        p.u(0, 1)  # loop filter across slices, deblocking control, scaling lists, list modification
    p.ue(0)  # log2_parallel_merge_level_minus2
    p.u(0, 1)
    p.u(0, 1)
    p.trailing()
    return nal(b"\x40\x01", v.data()) + nal(b"\x42\x01", s.data()) + nal(b"\x44\x01", p.data())


def hevc_idr(width, height, yuv):
    b = Bits()
    b.u(1, 1)  # first_slice_segment_in_pic_flag
    b.u(0, 1)  # no_output_of_prior_pics_flag
    b.ue(0)
    b.ue(2)  # slice_type: I
    b.se(0)  # slice_qp_delta
    b.trailing()  # byte_alignment()
    cabac = Cabac(b, 26)
    blocks = (width // 16) * (height // 16)
    for i in range(blocks):
        cabac.bin("split_cu_flag", 139, 0)
        cabac.terminate(1 if i == 0 else 0)  # pcm_flag
        if i == 0:
            b.align()
            for value, count in zip(yuv, (256, 64, 64)):
                for _ in range(count):
                    b.u(value, 8)
            cabac.restart()
        else:
            cabac.bin("prev_intra_luma_pred_flag", 184, 1)
            cabac.bypass(1)  # mpm_idx 1: all neighbours are DC, so the list is planar, DC, vertical
            cabac.bypass(0)
            cabac.bin("intra_chroma_pred_mode", 63, 0)  # same mode as luma
            cabac.bin("cbf_chroma", 94, 0)
            cabac.bin("cbf_chroma", 94, 0)
            cabac.bin("cbf_luma", 141, 0)
        cabac.terminate(1 if i == blocks - 1 else 0)  # end_of_slice_segment_flag
    b.align()
    return nal(b"\x28\x01", b.data())  # IDR_N_LP


# ---- VP9 Profile 0 ----

DC, V, H = 0, 1, 2
# Paths through the intra mode tree and the default key frame probabilities (above and left mode, luma mode)
VP9_MODE_PATH = {DC: [(0, 0)], V: [(0, 1), (1, 1), (2, 0)], H: [(0, 1), (1, 1), (2, 1), (3, 0), (4, 0)]}
VP9_Y_PROBS = {(DC, DC): (137, 30, 42, 148, 151), (DC, V): (92, 45, 102, 136, 116), (DC, H): (73, 32, 19, 187, 222),
               (V, DC): (63, 36, 126, 146, 123), (H, DC): (82, 26, 26, 171, 208)}
VP9_UV_PROBS = {DC: (144, 11, 54, 157, 195), V: (118, 15, 123, 148, 131), H: (113, 12, 23, 188, 226)}
VP9_VALUE = {DC: 128, V: 127, H: 129}


class BoolCoder:
    def __init__(self):
        self.low, self.range, self.bits = 0, 255, 0
        self.put(128, 0)  # marker bit

    def put(self, prob, bit):
        split = 1 + (((self.range - 1) * prob) >> 8)
        if bit:
            self.low += split
            self.range -= split
        else:
            self.range = split
        while self.range < 128:
            self.range <<= 1
            self.low <<= 1
            self.bits += 1

    def literal(self, value, n):
        for i in range(n - 1, -1, -1):
            self.put(128, (value >> i) & 1)

    def data(self):
        # low holds 8 + bits bits; pad to whole bytes and keep the end from looking like a superframe index
        total = 8 + self.bits
        pad = -total % 8
        out = (self.low << pad).to_bytes((total + pad) // 8, "big") + b"\x00"
        return out


def vp9_key_frame(width, height, y_mode, uv_mode, show=1):
    assert width % 64 == 0 and height % 64 == 0
    c = BoolCoder()  # compressed header
    c.literal(3, 2)  # tx_mode: ALLOW_32X32
    c.literal(0, 1)
    for _ in range(4):
        c.literal(0, 1)  # keep the default coefficient probabilities
    for _ in range(3):
        c.put(252, 0)  # keep the default skip probabilities
    compressed = c.data()
    t = BoolCoder()  # the only tile
    modes, cols, rows = {}, width // 64, height // 64
    for row in range(rows):
        for col in range(cols):
            t.put(174, 0)  # PARTITION_NONE, 64x64
            t.put((192, 128, 64)[(col > 0) + (row > 0)], 1)  # skip
            first = (row, col) == (0, 0)
            mode, uv = (y_mode, uv_mode) if first else (DC, DC)
            above, left = modes.get((row - 1, col), DC), modes.get((row, col - 1), DC)
            for node, bit in VP9_MODE_PATH[mode]:
                t.put(VP9_Y_PROBS[above, left][node], bit)
            for node, bit in VP9_MODE_PATH[uv]:
                t.put(VP9_UV_PROBS[mode][node], bit)
            modes[row, col] = mode
    h = Bits()
    h.u(2, 2)  # frame_marker
    h.u(0, 2)  # profile 0
    h.u(0, 1)  # show_existing_frame
    h.u(0, 1)  # frame_type: key
    h.u(show, 1)
    h.u(1, 1)  # error_resilient_mode
    h.u(0x498342, 24)  # sync code
    h.u(1, 3)  # color_space: BT.601
    h.u(0, 1)  # color_range: studio
    h.u(width - 1, 16)
    h.u(height - 1, 16)
    h.u(0, 1)  # render_and_frame_size_different
    h.u(0, 2)  # frame_context_idx
    h.u(0, 6)  # loop_filter_level: off
    h.u(0, 3)
    h.u(0, 1)  # loop_filter_delta_enabled
    h.u(60, 8)  # base_q_idx (0 would select lossless mode)
    h.u(0, 3)  # no quantizer deltas
    h.u(0, 1)  # segmentation_enabled
    max_log2 = 1
    while (cols >> max_log2) >= 4:
        max_log2 += 1
    if max_log2 > 1:
        h.u(0, 1)  # increment_tile_cols_log2
    h.u(0, 1)  # tile_rows_log2
    h.u(len(compressed), 16)
    h.align()
    return h.data() + compressed + t.data()


VP9_SHOW_EXISTING_0 = bytes([0b10001000])


def vp9_superframe(frames):
    marker = bytes([0xC0 | (1 << 3) | (len(frames) - 1)])  # two bytes per size
    return b"".join(frames) + marker + b"".join(struct.pack("<H", len(f)) for f in frames) + marker


def build():
    """name -> list of (data, width, height, (y, u, v), shown pictures, key)"""
    red, green, blue = (81, 90, 240), (145, 54, 34), (41, 240, 110)
    sd, hd = (320, 240), (640, 360)
    avc = [
        (avc_parameter_sets(*sd) + avc_idr(*sd, red, 0), *sd, red, 1, 1),
        (avc_skip(*sd, 1), *sd, red, 1, 0),
        (avc_parameter_sets(*sd) + avc_idr(*sd, green, 1), *sd, green, 1, 1),
        (avc_skip(*sd, 1), *sd, green, 1, 0),
        (avc_parameter_sets(*hd) + avc_idr(*hd, blue, 0), *hd, blue, 1, 1),
        (avc_skip(*hd, 1), *hd, blue, 1, 0),
    ]
    hevc = [(hevc_parameter_sets(*sd) + hevc_idr(*sd, c), *sd, c, 1, 1) for c in (red, green)]

    def vp9(size, y, uv, show=1):
        colour = (VP9_VALUE[y], VP9_VALUE[uv], VP9_VALUE[uv])
        return (vp9_key_frame(*size, y, uv, show), *size, colour, show, 1)

    small, large = (320, 256), (640, 384)
    vp9_frames = [vp9(small, V, H), vp9(small, H, V), vp9(large, V, DC), vp9(large, H, DC)]
    hidden = vp9_key_frame(*small, H, H, 0)
    vp9_super = [(vp9_superframe([hidden, VP9_SHOW_EXISTING_0]), *small, (129, 129, 129), 1, 1)]
    return {"Avc": avc, "Hevc": hevc, "Vp9": vp9_frames, "Vp9Superframe": vp9_super}


def render(vectors):
    out = [
        "// SPDX-License-Identifier: Apache-2.0",
        "// Generated by tools/phase2a/gen-venus-vectors.py; do not edit. Synthetic flat-colour pictures for the",
        "// Venus probe, written bit by bit from the codec specifications (no encoder, no third-party media).",
        "#pragma once",
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        "namespace w737::codec2 {",
        "",
        "// One access unit and the picture it decodes to.",
        "struct VectorChunk {",
        "    const uint8_t* data;",
        "    size_t size;",
        "    uint32_t width;   // visible size",
        "    uint32_t height;",
        "    uint8_t y;",
        "    uint8_t u;",
        "    uint8_t v;",
        "    uint8_t shown;    // pictures that come out",
        "    bool key;",
        "};",
        "",
    ]
    tables = []
    for name, chunks in vectors.items():
        rows = []
        for i, (data, w, h, (y, u, v), shown, key) in enumerate(chunks):
            array = f"k{name}Data{i}"
            out.append(f"inline constexpr uint8_t {array}[] = {{")
            for k in range(0, len(data), 24):
                out.append("    " + ",".join(str(b) for b in data[k:k + 24]) + ",")
            out.append("};")
            rows.append(f"    {{{array}, sizeof({array}), {w}, {h}, {y}, {u}, {v}, {shown}, "
                        f"{'true' if key else 'false'}}},")
        tables += [f"inline constexpr VectorChunk k{name}Vectors[] = {{", *rows, "};", ""]
    return "\n".join(out + [""] + tables + ["}  // namespace w737::codec2", ""])


def dump(vectors, directory):
    directory.mkdir(parents=True, exist_ok=True)
    for name, chunks in vectors.items():
        if name in ("Avc", "Hevc"):
            (directory / f"{name}.{'h264' if name == 'Avc' else 'hevc'}").write_bytes(b"".join(c[0] for c in chunks))
            continue
        ivf = struct.pack("<4sHH4sHHIIII", b"DKIF", 0, 32, b"VP90", chunks[0][1], chunks[0][2], 30, 1, len(chunks), 0)
        for i, chunk in enumerate(chunks):
            ivf += struct.pack("<IQ", len(chunk[0]), i) + chunk[0]
        (directory / f"{name}.ivf").write_bytes(ivf)


def main():
    vectors = build()
    text = render(vectors)
    if len(sys.argv) == 3 and sys.argv[1] == "--dump":
        dump(vectors, Path(sys.argv[2]))
    elif sys.argv[1:] == ["--check"]:
        if HEADER.read_text(encoding="utf-8") != text:
            raise SystemExit(f"{HEADER} is out of date: run {Path(__file__).name}")
        print("gen-venus-vectors: OK")
    elif len(sys.argv) == 1:
        HEADER.write_text(text, encoding="utf-8", newline="\n")
        print(f"{HEADER.name}: {len(text)} bytes, {sum(len(c[0]) for v in vectors.values() for c in v)} vector bytes")
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
