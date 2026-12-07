#!/usr/bin/env python3
"""Run production host/codec.c under ASan/UBSan across enabled, disabled, and no-FFmpeg builds."""
from pathlib import Path
import json
import os
import struct
import subprocess
import sys

REPO = Path(__file__).resolve().parents[2]


def run(cmd, **kwargs):
    return subprocess.run(cmd, check=True, **kwargs)


def generate_media_fixtures(out: Path):
    """Generate deterministic H.264 (with B-frames + resolution change) and AAC (raw, ADTS, 5.1) bitstreams + references."""
    fix = out / "fixtures"
    fix.mkdir(parents=True, exist_ok=True)

    # 1. H.264 Part A: 64x64, 10 frames with B-frames (bf=2), Annex-B, 30fps
    h264_a = fix / "vid_64x64.h264"
    h264_a_mp4 = fix / "vid_64x64.mp4"
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-f", "lavfi", "-i", "testsrc2=size=64x64:rate=30:duration=0.4",
        "-frames:v", "10",
        "-c:v", "libx264", "-profile:v", "main", "-bf", "2", "-g", "10",
        "-pix_fmt", "yuv420p", "-x264-params", "b-pyramid=none:scenecut=0",
        str(h264_a_mp4),
    ])
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(h264_a_mp4), "-c:v", "copy", "-bsf:v", "h264_mp4toannexb", "-f", "h264",
        str(h264_a),
    ])

    # 2. H.264 Part B: 96x64, 6 frames, Annex-B (for dynamic mid-stream resolution change!)
    h264_b = fix / "vid_96x64.h264"
    h264_b_mp4 = fix / "vid_96x64.mp4"
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-f", "lavfi", "-i", "smptebars=size=96x64:rate=30:duration=0.25",
        "-frames:v", "6",
        "-c:v", "libx264", "-profile:v", "baseline", "-g", "6",
        "-pix_fmt", "yuv420p",
        str(h264_b_mp4),
    ])
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(h264_b_mp4), "-c:v", "copy", "-bsf:v", "h264_mp4toannexb", "-f", "h264",
        str(h264_b),
    ])

    # Extract per-packet payloads + PTS (in 100ns units) from MP4s using ffprobe + ffmpeg
    def extract_packets_annexb(mp4_path: Path):
        probe = run([
            "ffprobe", "-v", "error", "-select_streams", "v:0",
            "-show_packets", "-show_data", "-of", "json", str(mp4_path),
        ], capture_output=True, text=True)
        # Simpler & exact: parse Annex-B access units or extract from mp4 using avcC->Annex-B
        # Let's parse MP4 packets using ffprobe for PTS/duration/size and convert avcC to Annex-B with ffmpeg!
        # Even cleaner: remux to .ts or parse Annex-B AUDs!
        info = json.loads(probe.stdout)["packets"]
        # Use ffmpeg to write raw annex-b with AUDs so each packet boundary is clean, OR just split using mp4 extradata + 4-byte length prefix
        ext = run([
            "ffprobe", "-v", "error", "-select_streams", "v:0",
            "-show_entries", "stream=extradata", "-of", "json", str(mp4_path),
        ], capture_output=True, text=True)
        return info, json.loads(ext.stdout)["streams"][0]

    # Decode reference NV12 for Part A and Part B via ffmpeg CLI
    ref_a_nv12 = fix / "ref_a.nv12"
    ref_b_nv12 = fix / "ref_b.nv12"
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(h264_a_mp4), "-f", "rawvideo", "-pix_fmt", "nv12", str(ref_a_nv12),
    ])
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(h264_b_mp4), "-f", "rawvideo", "-pix_fmt", "nv12", str(ref_b_nv12),
    ])

    # 3. AAC Stereo 48kHz (ADTS) - 440Hz sine wave, 0.5s
    aac_stereo = fix / "aud_stereo_48k.aac"
    ref_stereo_f32 = fix / "ref_stereo_48k.f32"
    ref_stereo_s16 = fix / "ref_stereo_48k.s16"
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=0.35",
        "-ac", "2", "-c:a", "aac", "-b:a", "128k", "-f", "adts", str(aac_stereo),
    ])
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(aac_stereo), "-f", "f32le", "-ac", "2", "-ar", "48000", str(ref_stereo_f32),
    ])
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(aac_stereo), "-f", "s16le", "-ac", "2", "-ar", "48000", str(ref_stereo_s16),
    ])

    # 4. AAC 5.1 (6-channel) 48kHz (ADTS)
    aac_51 = fix / "aud_51_48k.aac"
    ref_51_f32 = fix / "ref_51_48k.f32"
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-f", "lavfi", "-i", "sine=frequency=523:sample_rate=48000:duration=0.25",
        "-ac", "6", "-c:a", "aac", "-b:a", "256k", "-f", "adts", str(aac_51),
    ])
    run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(aac_51), "-f", "f32le", "-ac", "6", "-ar", "48000", str(ref_51_f32),
    ])

    # Split ADTS files into exact frames
    def split_adts(path: Path):
        data = path.read_bytes()
        frames = []
        off = 0
        while off + 7 <= len(data):
            assert data[off] == 0xFF and (data[off + 1] & 0xF0) == 0xF0, f"bad adts sync at {off}"
            flen = ((data[off + 3] & 0x03) << 11) | (data[off + 4] << 3) | ((data[off + 5] & 0xE0) >> 5)
            assert flen >= 7 and off + flen <= len(data)
            frames.append(data[off:off + flen])
            off += flen
        return frames

    # Split H.264 Annex-B into access units (using ffmpeg/libavformat via a tiny helper or MP4 NALUs!)
    # Extract MP4 packets directly with a small C/python helper using libavformat? Even easier: MP4 has exact mdat+stsz+stts+ctts, OR we can extract raw Annex-B access units by splitting on SPS/PPS/IDR/non-IDR slice NALUs!
    def split_h264_annexb_aus(data: bytes):
        # Find all 00 00 01 / 00 00 00 01 start codes
        starts = []
        i = 0
        n = len(data)
        while i + 3 < n:
            if data[i] == 0 and data[i + 1] == 0:
                if data[i + 2] == 1:
                    starts.append((i, 3))
                    i += 3
                    continue
                if i + 4 < n and data[i + 2] == 0 and data[i + 3] == 1:
                    starts.append((i, 4))
                    i += 4
                    continue
            i += 1
        nals = []
        for idx, (pos, sc_len) in enumerate(starts):
            end = starts[idx + 1][0] if idx + 1 < len(starts) else n
            nal_type = data[pos + sc_len] & 0x1F
            nals.append((nal_type, data[pos:end]))
        # Group SPS(7)/PPS(8)/SEI(6) with the following slice(1 or 5) into one Access Unit
        aus = []
        cur = bytearray()
        has_slice = False
        for ntype, chunk in nals:
            is_slice = ntype in (1, 5)
            if has_slice and (ntype in (6, 7, 8, 9) or is_slice):
                aus.append(bytes(cur))
                cur = bytearray()
                has_slice = False
            cur.extend(chunk)
            if is_slice:
                has_slice = True
        if cur:
            aus.append(bytes(cur))
        return aus

    aus_a = split_h264_annexb_aus(h264_a.read_bytes())
    aus_b = split_h264_annexb_aus(h264_b.read_bytes())
    assert len(aus_a) == 10, f"expected 10 AUs in vid_64x64, got {len(aus_a)}"
    assert len(aus_b) == 6, f"expected 6 AUs in vid_96x64, got {len(aus_b)}"

    # Get exact decode-order PTS from ffprobe for vid_64x64.mp4 (shows B-frame non-monotonic PTS!)
    probe_a = json.loads(run([
        "ffprobe", "-v", "error", "-select_streams", "v:0",
        "-show_entries", "packet=pts_time,duration_time", "-of", "json", str(h264_a_mp4),
    ], capture_output=True, text=True).stdout)["packets"]
    pts_a = [int(round(float(p["pts_time"]) * 10_000_000)) for p in probe_a]
    dur_a = [int(round(float(p["duration_time"]) * 10_000_000)) for p in probe_a]

    probe_b = json.loads(run([
        "ffprobe", "-v", "error", "-select_streams", "v:0",
        "-show_entries", "packet=pts_time,duration_time", "-of", "json", str(h264_b_mp4),
    ], capture_output=True, text=True).stdout)["packets"]
    pts_b = [int(round(float(p["pts_time"]) * 10_000_000)) + 10_000_000 for p in probe_b]
    dur_b = [int(round(float(p["duration_time"]) * 10_000_000)) for p in probe_b]

    # Verify Part A actually has B-frame reordering (non-monotonic decode-order PTS!)
    assert pts_a != sorted(pts_a), f"Part A must have B-frame reordering, got pts_a={pts_a}"

    adts_stereo = split_adts(aac_stereo)
    adts_51 = split_adts(aac_51)

    # Also build raw AAC (strip 7-byte ADTS header) + 2-byte AudioSpecificConfig for 48kHz stereo LC:
    # audioObjectType=2 (AAC-LC, 5 bits: 00010), samplingFreqIndex=3 (48000, 4 bits: 0011), channelConfig=2 (4 bits: 0010), 000 -> 0x11 0x90
    raw_aac_asc = bytes([0x11, 0x90])
    raw_aac_frames = [f[7:] for f in adts_stereo]

    # Write a compact binary bundle file for C test harness
    bundle = {
        "aus_a": aus_a, "pts_a": pts_a, "dur_a": dur_a, "ref_a_nv12": ref_a_nv12.read_bytes(),
        "aus_b": aus_b, "pts_b": pts_b, "dur_b": dur_b, "ref_b_nv12": ref_b_nv12.read_bytes(),
        "adts_stereo": adts_stereo, "ref_stereo_f32": ref_stereo_f32.read_bytes(), "ref_stereo_s16": ref_stereo_s16.read_bytes(),
        "raw_aac_asc": raw_aac_asc, "raw_aac_frames": raw_aac_frames,
        "adts_51": adts_51, "ref_51_f32": ref_51_f32.read_bytes(),
    }

    # Emit C header with embedded fixtures (used by BOTH host ASan test AND guest compat test!)
    hdr = out / "batch15_fixtures.h"
    with hdr.open("w") as f:
        f.write("/* Auto-generated deterministic H.264 (B-frame + res change) & AAC (raw/ADTS/5.1) test fixtures. */\n")
        f.write("#ifndef BATCH15_FIXTURES_H\n#define BATCH15_FIXTURES_H\n#include <stdint.h>\n\n")

        def emit_bytes(name, b: bytes):
            f.write(f"static const uint8_t {name}[{len(b)}] = {{\n")
            for i in range(0, len(b), 16):
                f.write("    " + ", ".join(f"0x{x:02x}" for x in b[i:i + 16]) + ",\n")
            f.write("};\n")

        def emit_packets(prefix, pkts, pts_list=None, dur_list=None):
            blob = b"".join(pkts)
            emit_bytes(f"{prefix}_blob", blob)
            offs = []
            cur = 0
            for p in pkts:
                offs.append((cur, len(p)))
                cur += len(p)
            f.write(f"static const uint32_t {prefix}_off[{len(pkts)}] = {{ " + ", ".join(str(o) for o, _ in offs) + " };\n")
            f.write(f"static const uint32_t {prefix}_len[{len(pkts)}] = {{ " + ", ".join(str(l) for _, l in offs) + " };\n")
            if pts_list is not None:
                f.write(f"static const int64_t {prefix}_pts[{len(pts_list)}] = {{ " + ", ".join(f"{x}LL" for x in pts_list) + " };\n")
            if dur_list is not None:
                f.write(f"static const int64_t {prefix}_dur[{len(dur_list)}] = {{ " + ", ".join(f"{x}LL" for x in dur_list) + " };\n")
            f.write(f"#define {prefix.upper()}_COUNT {len(pkts)}u\n\n")

        emit_packets("h264_a", aus_a, pts_a, dur_a)
        emit_packets("h264_b", aus_b, pts_b, dur_b)
        emit_bytes("ref_a_nv12", bundle["ref_a_nv12"])
        emit_bytes("ref_b_nv12", bundle["ref_b_nv12"])
        emit_packets("adts_stereo", adts_stereo)
        emit_bytes("raw_aac_asc", raw_aac_asc)
        emit_packets("raw_aac_stereo", raw_aac_frames)
        emit_packets("adts_51", adts_51)
        # Emit reference audio checksums & exact length (plus raw buffers for host test)
        f.write(f"#define REF_STEREO_F32_BYTES {len(bundle['ref_stereo_f32'])}u\n")
        f.write(f"#define REF_STEREO_S16_BYTES {len(bundle['ref_stereo_s16'])}u\n")
        f.write(f"#define REF_51_F32_BYTES {len(bundle['ref_51_f32'])}u\n")
        f.write("#ifdef BATCH15_INCLUDE_AUDIO_REFS\n")
        emit_bytes("ref_stereo_f32", bundle["ref_stereo_f32"])
        emit_bytes("ref_stereo_s16", bundle["ref_stereo_s16"])
        emit_bytes("ref_51_f32", bundle["ref_51_f32"])
        f.write("#endif\n")
        f.write("#endif\n")
    return hdr


HOST_TEST_C = r'''
#define BATCH15_INCLUDE_AUDIO_REFS 1
#include "batch15_fixtures.h"

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec.h"
#include <mime/codec.h>

/* Minimal mock MimeVm backed by a flat guest RAM array. */
#define MOCK_RAM_SIZE (32u << 20)
static uint8_t g_ram[MOCK_RAM_SIZE];

void *mime_vm_phys(MimeVm *vm, uint64_t pa, size_t len)
{
    (void)vm;
    if (pa >= MOCK_RAM_SIZE || len > MOCK_RAM_SIZE - pa)
        return nullptr;
    return g_ram + pa;
}

static uint64_t hc(uint64_t op, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t *val)
{
    uint64_t regs[8] = {MIME_HC_CODEC, op, a2, a3, a4, a5, 0, 0};
    return mime_codec_hcall(nullptr, regs, val);
}

static uint64_t send_packet(uint64_t handle, const uint8_t *data, size_t len, int64_t pts, int64_t dur,
                            uint64_t flags, uint64_t pa_base, uint64_t *commit_val)
{
    uint64_t val = 0;
    size_t off = 0;
    bool first = true;
    while (off < len || first) {
        size_t n = len - off;
        if (n > 4096)
            n = 4096;
        if (n)
            memcpy(g_ram + pa_base, data + off, n);
        uint64_t st = hc(MIME_CODEC_OP_SEND_CHUNK, handle, pa_base, n, first ? 1 : 0, &val);
        first = false;
        if (st != MIME_HC_STATUS_OK)
            return st;
        off += n;
    }
    return hc(MIME_CODEC_OP_SEND_COMMIT, handle, (uint64_t)pts, (uint64_t)dur, flags, commit_val);
}

static uint64_t recv_frame(uint64_t handle, MimeCodecFrameInfo *info, uint8_t *out, size_t out_cap, uint64_t pa_base,
                           uint64_t *rc_out)
{
    uint64_t rc = 0;
    uint64_t st = hc(MIME_CODEC_OP_RECV, handle, pa_base, 0, 0, &rc);
    *rc_out = rc;
    if (st != MIME_HC_STATUS_OK || rc != MIME_CODEC_RECV_READY)
        return st;
    memcpy(info, g_ram + pa_base, sizeof(*info));
    assert(info->data_size <= out_cap);
    size_t off = 0;
    while (off < info->data_size) {
        size_t n = info->data_size - off;
        if (n > 65536)
            n = 65536;
        uint64_t got = 0;
        st = hc(MIME_CODEC_OP_READ_CHUNK, handle, off, pa_base, n, &got);
        assert(st == MIME_HC_STATUS_OK && got > 0 && got <= n);
        memcpy(out + off, g_ram + pa_base, (size_t)got);
        off += (size_t)got;
    }
    return MIME_HC_STATUS_OK;
}

typedef struct WorkerArg {
    uint32_t tid;
} WorkerArg;

static void *parallel_worker(void *arg)
{
    WorkerArg *wa = (WorkerArg *)arg;
    uint64_t pa = (uint64_t)(1u + wa->tid) * (1u << 20);
    uint8_t *frame_buf = malloc(256 * 1024);
    assert(frame_buf);

    for (int iter = 0; iter < 4; iter++) {
        /* Alternate H.264 and AAC across threads */
        if ((wa->tid + (uint32_t)iter) % 2 == 0) {
            MimeCodecConfig cfg = {.codec_id = MIME_CODEC_ID_H264, .width = 64, .height = 64};
            memcpy(g_ram + pa, &cfg, sizeof(cfg));
            uint64_t h = 0;
            assert(hc(MIME_CODEC_OP_OPEN, pa, sizeof(cfg), 0, 0, &h) == MIME_HC_STATUS_OK && h > 0);
            uint32_t frames = 0;
            int64_t last_pts = -1;
            for (uint32_t i = 0; i < H264_A_COUNT; i++) {
                uint64_t cv = 0;
                assert(send_packet(h, h264_a_blob + h264_a_off[i], h264_a_len[i], h264_a_pts[i], h264_a_dur[i],
                                   MIME_CODEC_SEND_HAS_PTS, pa, &cv) == MIME_HC_STATUS_OK);
                for (;;) {
                    MimeCodecFrameInfo info = {};
                    uint64_t rc = 0;
                    assert(recv_frame(h, &info, frame_buf, 256 * 1024, pa, &rc) == MIME_HC_STATUS_OK);
                    if (rc != MIME_CODEC_RECV_READY)
                        break;
                    assert(info.width == 64 && info.height == 64 && info.data_size == 64 * 96);
                    assert((info.flags & MIME_CODEC_FRAME_HAS_PTS) && info.pts > last_pts);
                    last_pts = info.pts;
                    assert(memcmp(frame_buf, ref_a_nv12 + (size_t)frames * 64 * 96, 64 * 96) == 0);
                    frames++;
                }
            }
            uint64_t dv = 0;
            assert(hc(MIME_CODEC_OP_DRAIN, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
            for (;;) {
                MimeCodecFrameInfo info = {};
                uint64_t rc = 0;
                assert(recv_frame(h, &info, frame_buf, 256 * 1024, pa, &rc) == MIME_HC_STATUS_OK);
                if (rc == MIME_CODEC_RECV_EOF)
                    break;
                assert(rc == MIME_CODEC_RECV_READY);
                assert(memcmp(frame_buf, ref_a_nv12 + (size_t)frames * 64 * 96, 64 * 96) == 0);
                frames++;
            }
            assert(frames == H264_A_COUNT);
            assert(hc(MIME_CODEC_OP_CLOSE, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
        } else {
            MimeCodecConfig cfg = {.codec_id = MIME_CODEC_ID_AAC,
                                   .sample_rate = 48000,
                                   .channels = 2,
                                   .out_format = MIME_CODEC_OUT_AUDIO_FLOAT};
            memcpy(g_ram + pa, &cfg, sizeof(cfg));
            uint64_t h = 0;
            assert(hc(MIME_CODEC_OP_OPEN, pa, sizeof(cfg), 0, 0, &h) == MIME_HC_STATUS_OK && h > 0);
            size_t total = 0;
            for (uint32_t i = 0; i < ADTS_STEREO_COUNT; i++) {
                uint64_t cv = 0;
                assert(send_packet(h, adts_stereo_blob + adts_stereo_off[i], adts_stereo_len[i],
                                   (int64_t)i * 213333LL, 213333LL, MIME_CODEC_SEND_HAS_PTS, pa, &cv) ==
                       MIME_HC_STATUS_OK);
                for (;;) {
                    MimeCodecFrameInfo info = {};
                    uint64_t rc = 0;
                    assert(recv_frame(h, &info, frame_buf, 256 * 1024, pa, &rc) == MIME_HC_STATUS_OK);
                    if (rc != MIME_CODEC_RECV_READY)
                        break;
                    assert(info.sample_rate == 48000 && info.channels == 2);
                    assert(total + info.data_size <= sizeof(ref_stereo_f32));
                    assert(memcmp(frame_buf, ref_stereo_f32 + total, info.data_size) == 0);
                    total += info.data_size;
                }
            }
            assert(total == sizeof(ref_stereo_f32));
            uint64_t dv = 0;
            assert(hc(MIME_CODEC_OP_CLOSE, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
        }
    }
    free(frame_buf);
    return nullptr;
}

int main(int argc, char **argv)
{
    bool expect_unsupported = (argc > 1 && strcmp(argv[1], "--expect-unsupported") == 0);

    uint64_t caps = 0;
    uint64_t st = hc(MIME_CODEC_OP_QUERY_CAPS, 0, 0, 0, 0, &caps);
    if (expect_unsupported) {
        assert(st == MIME_HC_STATUS_UNSUPPORTED && caps == 0);
        MimeCodecConfig cfg = {.codec_id = MIME_CODEC_ID_H264, .width = 64, .height = 64};
        memcpy(g_ram, &cfg, sizeof(cfg));
        uint64_t h = 0;
        assert(hc(MIME_CODEC_OP_OPEN, 0, sizeof(cfg), 0, 0, &h) == MIME_HC_STATUS_UNSUPPORTED && h == 0);
        mime_codec_close_all();
        puts("HOST ASAN PASS (unsupported mode)");
        return 0;
    }

    assert(st == MIME_HC_STATUS_OK);
    assert((caps & (MIME_CODEC_CAP_H264 | MIME_CODEC_CAP_AAC)) == (MIME_CODEC_CAP_H264 | MIME_CODEC_CAP_AAC));

    /* 1. H.264 B-frame decode + resolution change 64x64 -> 96x64 + I420 switch + drain + post-drain reuse + flush */
    uint8_t *buf = malloc(512 * 1024);
    assert(buf);
    {
        MimeCodecConfig cfg = {.codec_id = MIME_CODEC_ID_H264, .width = 64, .height = 64};
        memcpy(g_ram, &cfg, sizeof(cfg));
        uint64_t h = 0;
        assert(hc(MIME_CODEC_OP_OPEN, 0, sizeof(cfg), 0, 0, &h) == MIME_HC_STATUS_OK && h == 1);

        uint32_t out_a = 0;
        int64_t prev_pts = -1;
        for (uint32_t i = 0; i < H264_A_COUNT; i++) {
            uint64_t cv = 0;
            assert(send_packet(h, h264_a_blob + h264_a_off[i], h264_a_len[i], h264_a_pts[i], h264_a_dur[i],
                               MIME_CODEC_SEND_HAS_PTS, 0, &cv) == MIME_HC_STATUS_OK);
            for (;;) {
                MimeCodecFrameInfo info = {};
                uint64_t rc = 0;
                assert(recv_frame(h, &info, buf, 512 * 1024, 0, &rc) == MIME_HC_STATUS_OK);
                if (rc != MIME_CODEC_RECV_READY)
                    break;
                assert(info.width == 64 && info.height == 64 && info.stride == 64);
                assert((info.flags & MIME_CODEC_FRAME_HAS_PTS) && info.pts > prev_pts);
                if (out_a == 0)
                    assert(info.flags & MIME_CODEC_FRAME_KEYFRAME);
                prev_pts = info.pts;
                assert(memcmp(buf, ref_a_nv12 + (size_t)out_a * 64 * 96, 64 * 96) == 0);
                out_a++;
            }
        }
        /* Feed Part B (96x64) right after Part A to test mid-stream resolution change! */
        uint32_t out_b = 0;
        bool saw_format_change = false;
        for (uint32_t i = 0; i < H264_B_COUNT; i++) {
            uint64_t cv = 0;
            assert(send_packet(h, h264_b_blob + h264_b_off[i], h264_b_len[i], h264_b_pts[i], h264_b_dur[i],
                               MIME_CODEC_SEND_HAS_PTS, 0, &cv) == MIME_HC_STATUS_OK);
            for (;;) {
                MimeCodecFrameInfo info = {};
                uint64_t rc = 0;
                assert(recv_frame(h, &info, buf, 512 * 1024, 0, &rc) == MIME_HC_STATUS_OK);
                if (rc != MIME_CODEC_RECV_READY)
                    break;
                if (info.width == 64) {
                    assert(memcmp(buf, ref_a_nv12 + (size_t)out_a * 64 * 96, 64 * 96) == 0);
                    out_a++;
                } else {
                    assert(info.width == 96 && info.height == 64 && info.data_size == 96 * 96);
                    if (info.format_changed)
                        saw_format_change = true;
                    assert(memcmp(buf, ref_b_nv12 + (size_t)out_b * 96 * 96, 96 * 96) == 0);
                    out_b++;
                }
            }
        }
        uint64_t dv = 0;
        assert(hc(MIME_CODEC_OP_DRAIN, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
        for (;;) {
            MimeCodecFrameInfo info = {};
            uint64_t rc = 0;
            assert(recv_frame(h, &info, buf, 512 * 1024, 0, &rc) == MIME_HC_STATUS_OK);
            if (rc == MIME_CODEC_RECV_EOF)
                break;
            assert(rc == MIME_CODEC_RECV_READY);
            if (info.width == 64) {
                assert(memcmp(buf, ref_a_nv12 + (size_t)out_a * 64 * 96, 64 * 96) == 0);
                out_a++;
            } else {
                assert(info.width == 96 && info.height == 64);
                if (info.format_changed)
                    saw_format_change = true;
                assert(memcmp(buf, ref_b_nv12 + (size_t)out_b * 96 * 96, 96 * 96) == 0);
                out_b++;
            }
        }
        assert(out_a == H264_A_COUNT && out_b == H264_B_COUNT && saw_format_change);

        /* Test dynamic output format switch on pending frame (NV12 -> I420) after post-drain auto-reset! */
        uint64_t cv = 0;
        assert(send_packet(h, h264_b_blob + h264_b_off[0], h264_b_len[0], 0, 333333, MIME_CODEC_SEND_HAS_PTS, 0, &cv) ==
               MIME_HC_STATUS_OK);
        assert(hc(MIME_CODEC_OP_DRAIN, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
        MimeCodecFrameInfo info = {};
        uint64_t rc = 0;
        assert(recv_frame(h, &info, buf, 512 * 1024, 0, &rc) == MIME_HC_STATUS_OK && rc == MIME_CODEC_RECV_READY);
        uint64_t new_len = 0;
        assert(hc(MIME_CODEC_OP_SET_OUTPUT, h, MIME_CODEC_OUT_VIDEO_I420, 0, 0, &new_len) == MIME_HC_STATUS_OK);
        assert(new_len == 96 * 96);
        uint64_t got = 0;
        assert(hc(MIME_CODEC_OP_READ_CHUNK, h, 0, 0, new_len, &got) == MIME_HC_STATUS_OK && got == new_len);
        /* Verify Y plane of I420 is byte-for-byte identical to Y plane of NV12! */
        assert(memcmp(g_ram, ref_b_nv12, 96 * 64) == 0);

        /* Test FLUSH + corrupt packet resilience */
        assert(hc(MIME_CODEC_OP_FLUSH, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
        static const uint8_t garbage[32] = {0xFF, 0xFE, 0x01, 0x02, 0xAA, 0xBB, 0xCC, 0xDD};
        (void)send_packet(h, garbage, sizeof(garbage), 0, 0, 0, 0, &cv);
        assert(hc(MIME_CODEC_OP_FLUSH, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
        assert(hc(MIME_CODEC_OP_CLOSE, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
    }

    /* 2. AAC stereo raw ASC (PCM16 + dynamic Float switch) & 5.1 ADTS exact sample match */
    {
        uint8_t cfg_buf[sizeof(MimeCodecConfig) + sizeof(raw_aac_asc)];
        MimeCodecConfig cfg = {.codec_id = MIME_CODEC_ID_AAC,
                               .sample_rate = 48000,
                               .channels = 2,
                               .out_format = MIME_CODEC_OUT_DEFAULT,
                               .extradata_len = sizeof(raw_aac_asc)};
        memcpy(cfg_buf, &cfg, sizeof(cfg));
        memcpy(cfg_buf + sizeof(cfg), raw_aac_asc, sizeof(raw_aac_asc));
        memcpy(g_ram, cfg_buf, sizeof(cfg_buf));
        uint64_t h = 0;
        assert(hc(MIME_CODEC_OP_OPEN, 0, sizeof(cfg_buf), 0, 0, &h) == MIME_HC_STATUS_OK && h > 0);

        size_t total_s16 = 0;
        for (uint32_t i = 0; i < RAW_AAC_STEREO_COUNT; i++) {
            uint64_t cv = 0;
            assert(send_packet(h, raw_aac_stereo_blob + raw_aac_stereo_off[i], raw_aac_stereo_len[i],
                               (int64_t)i * 213333LL, 0, MIME_CODEC_SEND_HAS_PTS, 0, &cv) == MIME_HC_STATUS_OK);
            MimeCodecFrameInfo info = {};
            uint64_t rc = 0;
            assert(recv_frame(h, &info, buf, 512 * 1024, 0, &rc) == MIME_HC_STATUS_OK && rc == MIME_CODEC_RECV_READY);
            assert(info.sample_rate == 48000 && info.channels == 2 && info.duration == 213333LL);
            assert(memcmp(buf, ref_stereo_s16 + total_s16, info.data_size) == 0);
            /* On frame 0, verify dynamic switch to Float32 re-converts the pending frame cleanly! */
            if (i == 0) {
                uint64_t flen = 0;
                assert(hc(MIME_CODEC_OP_SET_OUTPUT, h, MIME_CODEC_OUT_AUDIO_FLOAT, 0, 0, &flen) == MIME_HC_STATUS_OK);
                assert(flen == info.data_size * 2u);
                uint64_t got = 0;
                assert(hc(MIME_CODEC_OP_READ_CHUNK, h, 0, 0, flen, &got) == MIME_HC_STATUS_OK && got == flen);
                assert(memcmp(g_ram, ref_stereo_f32, flen) == 0);
                /* Switch back to S16 */
                assert(hc(MIME_CODEC_OP_SET_OUTPUT, h, MIME_CODEC_OUT_DEFAULT, 0, 0, &flen) == MIME_HC_STATUS_OK);
            }
            total_s16 += info.data_size;
        }
        assert(total_s16 == sizeof(ref_stereo_s16));
        uint64_t dv = 0;
        assert(hc(MIME_CODEC_OP_CLOSE, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
    }

    /* 3. AAC 5.1 (6-channel) ADTS exact match */
    {
        MimeCodecConfig cfg = {.codec_id = MIME_CODEC_ID_AAC,
                               .sample_rate = 48000,
                               .channels = 6,
                               .out_format = MIME_CODEC_OUT_AUDIO_FLOAT};
        memcpy(g_ram, &cfg, sizeof(cfg));
        uint64_t h = 0;
        assert(hc(MIME_CODEC_OP_OPEN, 0, sizeof(cfg), 0, 0, &h) == MIME_HC_STATUS_OK && h > 0);
        size_t total_51 = 0;
        for (uint32_t i = 0; i < ADTS_51_COUNT; i++) {
            uint64_t cv = 0;
            assert(send_packet(h, adts_51_blob + adts_51_off[i], adts_51_len[i], (int64_t)i * 213333LL, 0,
                               MIME_CODEC_SEND_HAS_PTS, 0, &cv) == MIME_HC_STATUS_OK);
            MimeCodecFrameInfo info = {};
            uint64_t rc = 0;
            assert(recv_frame(h, &info, buf, 512 * 1024, 0, &rc) == MIME_HC_STATUS_OK && rc == MIME_CODEC_RECV_READY);
            assert(info.sample_rate == 48000 && info.channels == 6);
            assert(memcmp(buf, ref_51_f32 + total_51, info.data_size) == 0);
            total_51 += info.data_size;
        }
        assert(total_51 == sizeof(ref_51_f32));
        uint64_t dv = 0;
        assert(hc(MIME_CODEC_OP_CLOSE, h, 0, 0, 0, &dv) == MIME_HC_STATUS_OK);
    }

    /* 4. Bounds & negative tests: invalid handles, bad PA, oversize packet, 64-slot exhaustion & close_all */
    {
        uint64_t v = 0;
        assert(hc(MIME_CODEC_OP_CLOSE, 0, 0, 0, 0, &v) == MIME_HC_STATUS_INVALID);
        assert(hc(MIME_CODEC_OP_CLOSE, 65, 0, 0, 0, &v) == MIME_HC_STATUS_INVALID);
        assert(hc(MIME_CODEC_OP_CLOSE, 1, 0, 0, 0, &v) == MIME_HC_STATUS_NOT_FOUND);
        assert(hc(MIME_CODEC_OP_OPEN, 0, 4, 0, 0, &v) == MIME_HC_STATUS_INVALID);
        assert(hc(MIME_CODEC_OP_OPEN, MOCK_RAM_SIZE - 4, sizeof(MimeCodecConfig), 0, 0, &v) == MIME_HC_STATUS_INVALID);

        uint64_t handles[MIME_CODEC_MAX_SLOTS];
        MimeCodecConfig cfg = {.codec_id = MIME_CODEC_ID_AAC, .sample_rate = 48000, .channels = 2};
        memcpy(g_ram, &cfg, sizeof(cfg));
        for (uint32_t i = 0; i < MIME_CODEC_MAX_SLOTS; i++) {
            assert(hc(MIME_CODEC_OP_OPEN, 0, sizeof(cfg), 0, 0, &handles[i]) == MIME_HC_STATUS_OK);
            assert(handles[i] >= 1 && handles[i] <= MIME_CODEC_MAX_SLOTS);
        }
        /* 65th must fail with NO_MEMORY */
        assert(hc(MIME_CODEC_OP_OPEN, 0, sizeof(cfg), 0, 0, &v) == MIME_HC_STATUS_NO_MEMORY);
        /* Oversize packet must fail with NO_MEMORY */
        assert(hc(MIME_CODEC_OP_SEND_CHUNK, handles[0], 0, MIME_CODEC_MAX_PACKET + 1u, 1, &v) ==
               MIME_HC_STATUS_NO_MEMORY);
        /* mime_codec_close_all() must reclaim all 64 slots cleanly (verified by LSan!) */
        mime_codec_close_all();
        assert(hc(MIME_CODEC_OP_OPEN, 0, sizeof(cfg), 0, 0, &v) == MIME_HC_STATUS_OK && v == 1);
        assert(hc(MIME_CODEC_OP_CLOSE, v, 0, 0, 0, &v) == MIME_HC_STATUS_OK);
    }

    /* 5. Parallel 8-thread stress test under ASan/UBSan */
    {
        pthread_t threads[8];
        WorkerArg args[8];
        for (uint32_t i = 0; i < 8; i++) {
            args[i].tid = i;
            assert(pthread_create(&threads[i], nullptr, parallel_worker, &args[i]) == 0);
        }
        for (uint32_t i = 0; i < 8; i++)
            assert(pthread_join(threads[i], nullptr) == 0);
    }

    free(buf);
    mime_codec_close_all();
    puts("REGRESSION PASS: host/codec.c ASan/UBSan (H.264 B-frames + res-change + I420 + AAC raw/ADTS/5.1 + dynamic format + 64-slot + 8-thread parallel)");
    return 0;
}
'''


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: batch15-codec-host.py OUTPUT_DIRECTORY")
    out = Path(sys.argv[1]).resolve()
    out.mkdir(parents=True, exist_ok=True)

    generate_media_fixtures(out)
    test_c = out / "batch15-codec-host.c"
    test_c.write_text(HOST_TEST_C)

    ffmpeg_cflags = subprocess.check_output(
        ["pkg-config", "--cflags", "libavcodec", "libavutil", "libswresample", "libswscale"],
        text=True,
    ).split()

    common = [
        "clang", "-std=c23", "-O1", "-g",
        "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        f"-I{REPO / 'include'}", f"-I{REPO / 'host'}", f"-I{out}",
    ]

    # Build 1: MIME_HAS_FFMPEG=1 (lazy dlopen, zero FFmpeg link flags!)
    bin_on = out / "batch15-codec-host-on"
    run(common + ["-DMIME_HAS_FFMPEG=1"] + ffmpeg_cflags + [
        str(REPO / "host/codec.c"), str(test_c), "-ldl", "-lpthread", "-lm", "-o", str(bin_on),
    ])

    # Build 2: MIME_HAS_FFMPEG=0 (no-FFmpeg compile-time fallback)
    bin_off = out / "batch15-codec-host-off"
    run(common + [
        str(REPO / "host/codec.c"), str(test_c), "-lpthread", "-lm", "-o", str(bin_off),
    ])

    env = os.environ.copy()
    env["ASAN_OPTIONS"] = "detect_leaks=1:halt_on_error=1"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"

    print("=== Running ASan/UBSan: FFmpeg enabled (lazy dlopen) ===", flush=True)
    run([str(bin_on)], env=env)

    print("=== Running ASan/UBSan: runtime MIME_DISABLE_FFMPEG=1 ===", flush=True)
    env_dis = env.copy()
    env_dis["MIME_DISABLE_FFMPEG"] = "1"
    run([str(bin_on), "--expect-unsupported"], env=env_dis)

    print("=== Running ASan/UBSan: compile-time MIME_HAS_FFMPEG=0 ===", flush=True)
    run([str(bin_off), "--expect-unsupported"], env=env)

    print("ALL BATCH15 HOST ASAN/UBSAN CHECKS PASSED!", flush=True)


if __name__ == "__main__":
    main()
