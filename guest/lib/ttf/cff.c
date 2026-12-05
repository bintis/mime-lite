/*
 * CFF v1.0 table parser and Type 2 CharString outline walker.
 *
 * Parses CFF INDEX/DICT structures (including CID-keyed FDArray/FDSelect) and
 * executes Type 2 CharStrings, emitting cubic curves subdivided into quadratic
 * segments through MimeTtfSink so all TTF rasterizers and outline consumers
 * handle OpenType CFF (.otf) fonts seamlessly.
 */
#include "ttf_internal.h"

#define CFF_MAX_STACK 64
#define CFF_MAX_CALL_DEPTH 16
#define CFF_MAX_STEPS 16384
#define CFF_MAX_POINTS 65536

static bool in_bounds(MimeTtfTable t, uint64_t off, uint64_t len)
{
    return off <= t.size && len <= t.size - off;
}

static uint32_t read_be(const uint8_t *p, uint32_t n)
{
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; i++)
        v = (v << 8) | p[i];
    return v;
}

/* Returns the byte offset immediately after the CFF INDEX at `off`, or 0 on error. */
static uint32_t index_end(MimeTtfTable cff, uint32_t off, uint16_t *count_out)
{
    if (!in_bounds(cff, off, 2))
        return 0;
    uint16_t count = (uint16_t)read_be(cff.data + off, 2);
    if (count_out)
        *count_out = count;
    if (count == 0)
        return off + 2;
    if (!in_bounds(cff, off, 3))
        return 0;
    uint8_t off_size = cff.data[off + 2];
    if (off_size < 1 || off_size > 4)
        return 0;
    uint64_t offs_bytes = (uint64_t)(count + 1u) * off_size;
    if (!in_bounds(cff, off + 3u, offs_bytes))
        return 0;
    uint32_t last = read_be(cff.data + off + 3u + (uint64_t)count * off_size, off_size);
    if (last < 1)
        return 0;
    uint64_t data_base = (uint64_t)off + 3u + offs_bytes - 1u;
    uint64_t end = data_base + last;
    if (end > cff.size)
        return 0;
    return (uint32_t)end;
}

/* Fetches item `idx` from the CFF INDEX at `off`. */
static bool index_get(MimeTtfTable cff, uint32_t off, uint32_t idx, MimeTtfTable *out)
{
    if (!in_bounds(cff, off, 2))
        return false;
    uint16_t count = (uint16_t)read_be(cff.data + off, 2);
    if (idx >= count || !in_bounds(cff, off, 3))
        return false;
    uint8_t off_size = cff.data[off + 2];
    if (off_size < 1 || off_size > 4)
        return false;
    uint64_t offs_bytes = (uint64_t)(count + 1u) * off_size;
    if (!in_bounds(cff, off + 3u, offs_bytes))
        return false;
    uint32_t a = read_be(cff.data + off + 3u + (uint64_t)idx * off_size, off_size);
    uint32_t b = read_be(cff.data + off + 3u + (uint64_t)(idx + 1u) * off_size, off_size);
    if (a < 1 || b < a)
        return false;
    uint64_t data_base = (uint64_t)off + 3u + offs_bytes - 1u;
    uint64_t start = data_base + a;
    uint64_t len = b - a;
    if (!in_bounds(cff, start, len))
        return false;
    out->data = cff.data + start;
    out->size = (uint32_t)len;
    return true;
}

static int32_t subr_bias(MimeTtfTable cff, uint32_t off)
{
    if (!off || !in_bounds(cff, off, 2))
        return 0;
    uint16_t count = (uint16_t)read_be(cff.data + off, 2);
    if (count < 1240)
        return 107;
    if (count < 33900)
        return 1131;
    return 32768;
}

typedef struct DictVals {
    uint32_t charstrings_off;
    uint32_t private_size;
    uint32_t private_off;
    uint32_t subrs_off;
    uint32_t fdarray_off;
    uint32_t fdselect_off;
} DictVals;

static bool parse_dict(MimeTtfTable dict, DictVals *v)
{
    int32_t stack[CFF_MAX_STACK];
    int sp = 0;
    uint32_t pos = 0;
    while (pos < dict.size) {
        uint8_t b0 = dict.data[pos++];
        if (b0 == 28) {
            if (pos + 2 > dict.size)
                return false;
            int16_t val = (int16_t)((dict.data[pos] << 8) | dict.data[pos + 1]);
            pos += 2;
            if (sp < CFF_MAX_STACK)
                stack[sp++] = val;
        } else if (b0 == 29) {
            if (pos + 4 > dict.size)
                return false;
            int32_t val = (int32_t)read_be(dict.data + pos, 4);
            pos += 4;
            if (sp < CFF_MAX_STACK)
                stack[sp++] = val;
        } else if (b0 == 30) {
            /* BCD real number: consume nibbles until 0xF terminator. */
            while (pos < dict.size) {
                uint8_t byte = dict.data[pos++];
                if ((byte >> 4) == 0xF || (byte & 0xF) == 0xF)
                    break;
            }
            if (sp < CFF_MAX_STACK)
                stack[sp++] = 0;
        } else if (b0 >= 32 && b0 <= 246) {
            if (sp < CFF_MAX_STACK)
                stack[sp++] = (int32_t)b0 - 139;
        } else if (b0 >= 247 && b0 <= 250) {
            if (pos >= dict.size)
                return false;
            uint8_t b1 = dict.data[pos++];
            if (sp < CFF_MAX_STACK)
                stack[sp++] = ((int32_t)b0 - 247) * 256 + (int32_t)b1 + 108;
        } else if (b0 >= 251 && b0 <= 254) {
            if (pos >= dict.size)
                return false;
            uint8_t b1 = dict.data[pos++];
            if (sp < CFF_MAX_STACK)
                stack[sp++] = -((int32_t)b0 - 251) * 256 - (int32_t)b1 - 108;
        } else if (b0 == 12) {
            if (pos >= dict.size)
                return false;
            uint8_t op = dict.data[pos++];
            if (op == 36 && sp >= 1 && stack[0] > 0)
                v->fdarray_off = (uint32_t)stack[0];
            else if (op == 37 && sp >= 1 && stack[0] > 0)
                v->fdselect_off = (uint32_t)stack[0];
            sp = 0;
        } else if (b0 <= 21) {
            if (b0 == 17 && sp >= 1 && stack[0] > 0)
                v->charstrings_off = (uint32_t)stack[0];
            else if (b0 == 18 && sp >= 2 && stack[0] >= 0 && stack[1] > 0) {
                v->private_size = (uint32_t)stack[0];
                v->private_off = (uint32_t)stack[1];
            } else if (b0 == 19 && sp >= 1 && stack[0] > 0)
                v->subrs_off = (uint32_t)stack[0];
            sp = 0;
        } else {
            return false;
        }
    }
    return true;
}

static uint32_t parse_private_subrs(MimeTtfTable cff, uint32_t priv_off, uint32_t priv_size)
{
    if (!priv_off || !priv_size || !in_bounds(cff, priv_off, priv_size))
        return 0;
    MimeTtfTable priv = {cff.data + priv_off, priv_size};
    DictVals pv = {0};
    if (!parse_dict(priv, &pv) || !pv.subrs_off)
        return 0;
    uint64_t abs_off = (uint64_t)priv_off + pv.subrs_off;
    if (abs_off >= cff.size || !index_end(cff, (uint32_t)abs_off, nullptr))
        return 0;
    return (uint32_t)abs_off;
}

bool mime_ttf_cff_init(MimeTtfFont *font)
{
    MimeTtfTable cff = font->cff;
    if (!in_bounds(cff, 0, 4))
        return false;
    uint8_t major = cff.data[0];
    uint8_t hdr_size = cff.data[2];
    if (major != 1 || hdr_size < 4 || hdr_size >= cff.size)
        return false;

    uint32_t pos = index_end(cff, hdr_size, nullptr); /* Name INDEX */
    if (!pos)
        return false;
    uint32_t top_dict_index = pos;
    pos = index_end(cff, pos, nullptr); /* Top DICT INDEX */
    if (!pos)
        return false;
    pos = index_end(cff, pos, nullptr); /* String INDEX */
    if (!pos)
        return false;
    uint32_t gsubrs_off = pos;
    if (!index_end(cff, gsubrs_off, nullptr)) /* Global Subr INDEX */
        return false;

    MimeTtfTable top_dict;
    if (!index_get(cff, top_dict_index, 0, &top_dict))
        return false;

    DictVals dv = {0};
    if (!parse_dict(top_dict, &dv) || !dv.charstrings_off)
        return false;
    uint16_t cs_count = 0;
    if (!index_end(cff, dv.charstrings_off, &cs_count) || cs_count == 0)
        return false;

    font->cff_charstrings_off = dv.charstrings_off;
    font->cff_gsubrs_off = gsubrs_off;
    font->cff_lsubrs_off = parse_private_subrs(cff, dv.private_off, dv.private_size);
    font->cff_fdarray_off = dv.fdarray_off;
    font->cff_fdselect_off = dv.fdselect_off;
    return true;
}

static uint32_t cid_local_subrs(const MimeTtfFont *font, uint16_t glyph)
{
    if (!font->cff_fdarray_off || !font->cff_fdselect_off)
        return font->cff_lsubrs_off;
    MimeTtfTable cff = font->cff;
    uint32_t fds = font->cff_fdselect_off;
    if (!in_bounds(cff, fds, 1))
        return font->cff_lsubrs_off;
    uint8_t fmt = cff.data[fds];
    uint32_t fd_idx = 0xFFFFFFFFu;
    if (fmt == 0) {
        if (in_bounds(cff, fds + 1u + glyph, 1))
            fd_idx = cff.data[fds + 1u + glyph];
    } else if (fmt == 3) {
        if (in_bounds(cff, fds + 1u, 2)) {
            uint16_t n_ranges = (uint16_t)read_be(cff.data + fds + 1u, 2);
            uint32_t rbase = fds + 3u;
            if (in_bounds(cff, rbase, (uint64_t)n_ranges * 3u + 2u)) {
                for (uint16_t i = 0; i < n_ranges; i++) {
                    uint16_t first = (uint16_t)read_be(cff.data + rbase + i * 3u, 2);
                    uint16_t next = (uint16_t)read_be(cff.data + rbase + (i + 1u) * 3u, 2);
                    if (glyph >= first && glyph < next) {
                        fd_idx = cff.data[rbase + i * 3u + 2u];
                        break;
                    }
                }
            }
        }
    }
    if (fd_idx == 0xFFFFFFFFu)
        return font->cff_lsubrs_off;
    MimeTtfTable fdict;
    if (!index_get(cff, font->cff_fdarray_off, fd_idx, &fdict))
        return font->cff_lsubrs_off;
    DictVals fv = {0};
    if (!parse_dict(fdict, &fv))
        return font->cff_lsubrs_off;
    return parse_private_subrs(cff, fv.private_off, fv.private_size);
}

typedef struct CffCtx {
    const MimeTtfFont *font;
    const MimeTtfSink *sink;
    uint32_t lsubrs_off;
    float stack[CFF_MAX_STACK];
    float transient[32];
    int sp;
    float x, y;
    bool open;
    bool have_width;
    int stem_count;
    uint32_t steps;
    uint32_t points;
} CffCtx;

static float fabsf_local(float v) { return v < 0 ? -v : v; }

static void emit_pt(CffCtx *c, float x, float y, bool on)
{
    if (c->points >= CFF_MAX_POINTS)
        return;
    c->points++;
    c->sink->point(c->sink->ctx, x, y, on);
}

static void close_contour(CffCtx *c)
{
    if (c->open) {
        c->sink->end(c->sink->ctx);
        c->open = false;
    }
}

static void move_to(CffCtx *c, float dx, float dy)
{
    close_contour(c);
    c->x += dx;
    c->y += dy;
    c->open = true;
    emit_pt(c, c->x, c->y, true);
}

static void line_to(CffCtx *c, float dx, float dy)
{
    if (!c->open) {
        c->open = true;
        emit_pt(c, c->x, c->y, true);
    }
    c->x += dx;
    c->y += dy;
    emit_pt(c, c->x, c->y, true);
}

/* Converts a cubic Bezier into quadratic segments via recursive de Casteljau subdivision. */
static void emit_cubic(CffCtx *c, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3,
                       int depth)
{
    /* Max distance between cubic and its midpoint-quadratic approximation is |P0 - 3P1 + 3P2 - P3| / (12*sqrt(3)). */
    float ex = fabsf_local(x0 - 3.0f * x1 + 3.0f * x2 - x3);
    float ey = fabsf_local(y0 - 3.0f * y1 + 3.0f * y2 - y3);
    if (depth < 3 && (ex + ey) > 12.0f) {
        float x01 = (x0 + x1) * 0.5f, y01 = (y0 + y1) * 0.5f;
        float x12 = (x1 + x2) * 0.5f, y12 = (y1 + y2) * 0.5f;
        float x23 = (x2 + x3) * 0.5f, y23 = (y2 + y3) * 0.5f;
        float x012 = (x01 + x12) * 0.5f, y012 = (y01 + y12) * 0.5f;
        float x123 = (x12 + x23) * 0.5f, y123 = (y12 + y23) * 0.5f;
        float mx = (x012 + x123) * 0.5f, my = (y012 + y123) * 0.5f;
        emit_cubic(c, x0, y0, x01, y01, x012, y012, mx, my, depth + 1);
        emit_cubic(c, mx, my, x123, y123, x23, y23, x3, y3, depth + 1);
        return;
    }
    float qx = (3.0f * (x1 + x2) - (x0 + x3)) * 0.25f;
    float qy = (3.0f * (y1 + y2) - (y0 + y3)) * 0.25f;
    emit_pt(c, qx, qy, false);
    emit_pt(c, x3, y3, true);
}

static void curve_to(CffCtx *c, float dx1, float dy1, float dx2, float dy2, float dx3, float dy3)
{
    if (!c->open) {
        c->open = true;
        emit_pt(c, c->x, c->y, true);
    }
    float x0 = c->x, y0 = c->y;
    float x1 = x0 + dx1, y1 = y0 + dy1;
    float x2 = x1 + dx2, y2 = y1 + dy2;
    float x3 = x2 + dx3, y3 = y2 + dy3;
    if (c->sink->cubic) {
        if (c->points <= CFF_MAX_POINTS - 3) {
            c->points += 3;
            c->sink->cubic(c->sink->ctx, x1, y1, x2, y2, x3, y3);
        }
    } else {
        emit_cubic(c, x0, y0, x1, y1, x2, y2, x3, y3, 0);
    }
    c->x = x3;
    c->y = y3;
}

static bool run_charstring(CffCtx *c, MimeTtfTable cs, int depth)
{
    if (depth >= CFF_MAX_CALL_DEPTH)
        return false;
    uint32_t pos = 0;
    while (pos < cs.size) {
        if (++c->steps > CFF_MAX_STEPS)
            return false;
        uint8_t b0 = cs.data[pos++];
        if (b0 == 28) {
            if (pos + 2 > cs.size)
                return false;
            int16_t v = (int16_t)((cs.data[pos] << 8) | cs.data[pos + 1]);
            pos += 2;
            if (c->sp < CFF_MAX_STACK)
                c->stack[c->sp++] = (float)v;
            continue;
        }
        if (b0 >= 32 && b0 <= 246) {
            if (c->sp < CFF_MAX_STACK)
                c->stack[c->sp++] = (float)((int32_t)b0 - 139);
            continue;
        }
        if (b0 >= 247 && b0 <= 250) {
            if (pos >= cs.size)
                return false;
            uint8_t b1 = cs.data[pos++];
            if (c->sp < CFF_MAX_STACK)
                c->stack[c->sp++] = (float)(((int32_t)b0 - 247) * 256 + (int32_t)b1 + 108);
            continue;
        }
        if (b0 >= 251 && b0 <= 254) {
            if (pos >= cs.size)
                return false;
            uint8_t b1 = cs.data[pos++];
            if (c->sp < CFF_MAX_STACK)
                c->stack[c->sp++] = (float)(-((int32_t)b0 - 251) * 256 - (int32_t)b1 - 108);
            continue;
        }
        if (b0 == 255) {
            if (pos + 4 > cs.size)
                return false;
            int32_t fixed = (int32_t)read_be(cs.data + pos, 4);
            pos += 4;
            if (c->sp < CFF_MAX_STACK)
                c->stack[c->sp++] = (float)fixed / 65536.0f;
            continue;
        }

        switch (b0) {
        case 1:  /* hstem */
        case 3:  /* vstem */
        case 18: /* hstemhm */
        case 23: /* vstemhm */
            if (!c->have_width && (c->sp & 1))
                c->have_width = true;
            c->stem_count += c->sp / 2;
            c->sp = 0;
            break;

        case 19: /* hintmask */
        case 20: /* cntrmask */ {
            if (!c->have_width && (c->sp & 1))
                c->have_width = true;
            c->stem_count += c->sp / 2;
            c->sp = 0;
            uint32_t mask_bytes = (uint32_t)((c->stem_count + 7) / 8);
            if (pos + mask_bytes > cs.size)
                return false;
            pos += mask_bytes;
            break;
        }

        case 4: /* vmoveto */ {
            int i = (!c->have_width && c->sp > 1) ? 1 : 0;
            c->have_width = true;
            if (i < c->sp)
                move_to(c, 0.0f, c->stack[i]);
            c->sp = 0;
            break;
        }
        case 22: /* hmoveto */ {
            int i = (!c->have_width && c->sp > 1) ? 1 : 0;
            c->have_width = true;
            if (i < c->sp)
                move_to(c, c->stack[i], 0.0f);
            c->sp = 0;
            break;
        }
        case 21: /* rmoveto */ {
            int i = (!c->have_width && c->sp > 2) ? 1 : 0;
            c->have_width = true;
            if (i + 1 < c->sp)
                move_to(c, c->stack[i], c->stack[i + 1]);
            c->sp = 0;
            break;
        }

        case 5: /* rlineto */
            for (int i = 0; i + 1 < c->sp; i += 2)
                line_to(c, c->stack[i], c->stack[i + 1]);
            c->sp = 0;
            break;

        case 6: /* hlineto */
        case 7: /* vlineto */ {
            bool horiz = (b0 == 6);
            for (int i = 0; i < c->sp; i++, horiz = !horiz)
                line_to(c, horiz ? c->stack[i] : 0.0f, horiz ? 0.0f : c->stack[i]);
            c->sp = 0;
            break;
        }

        case 8: /* rrcurveto */
            for (int i = 0; i + 5 < c->sp; i += 6)
                curve_to(c, c->stack[i], c->stack[i + 1], c->stack[i + 2], c->stack[i + 3], c->stack[i + 4],
                         c->stack[i + 5]);
            c->sp = 0;
            break;

        case 24: /* rcurveline */ {
            int i = 0;
            for (; i + 7 < c->sp; i += 6)
                curve_to(c, c->stack[i], c->stack[i + 1], c->stack[i + 2], c->stack[i + 3], c->stack[i + 4],
                         c->stack[i + 5]);
            if (i + 1 < c->sp)
                line_to(c, c->stack[i], c->stack[i + 1]);
            c->sp = 0;
            break;
        }

        case 25: /* rlinecurve */ {
            int i = 0;
            for (; i + 7 < c->sp; i += 2)
                line_to(c, c->stack[i], c->stack[i + 1]);
            if (i + 5 < c->sp)
                curve_to(c, c->stack[i], c->stack[i + 1], c->stack[i + 2], c->stack[i + 3], c->stack[i + 4],
                         c->stack[i + 5]);
            c->sp = 0;
            break;
        }

        case 26: /* vvcurveto */ {
            int i = 0;
            float dx1 = 0.0f;
            if (c->sp & 1)
                dx1 = c->stack[i++];
            for (; i + 3 < c->sp; i += 4) {
                curve_to(c, dx1, c->stack[i], c->stack[i + 1], c->stack[i + 2], 0.0f, c->stack[i + 3]);
                dx1 = 0.0f;
            }
            c->sp = 0;
            break;
        }

        case 27: /* hhcurveto */ {
            int i = 0;
            float dy1 = 0.0f;
            if (c->sp & 1)
                dy1 = c->stack[i++];
            for (; i + 3 < c->sp; i += 4) {
                curve_to(c, c->stack[i], dy1, c->stack[i + 1], c->stack[i + 2], c->stack[i + 3], 0.0f);
                dy1 = 0.0f;
            }
            c->sp = 0;
            break;
        }

        case 30: /* vhcurveto */
        case 31: /* hvcurveto */ {
            bool horiz = (b0 == 31);
            int i = 0;
            while (i + 3 < c->sp) {
                int rem = c->sp - i;
                float extra = (rem == 5) ? c->stack[i + 4] : 0.0f;
                if (horiz)
                    curve_to(c, c->stack[i], 0.0f, c->stack[i + 1], c->stack[i + 2], extra, c->stack[i + 3]);
                else
                    curve_to(c, 0.0f, c->stack[i], c->stack[i + 1], c->stack[i + 2], c->stack[i + 3], extra);
                i += (rem == 5) ? 5 : 4;
                horiz = !horiz;
            }
            c->sp = 0;
            break;
        }

        case 10: /* callsubr */
        case 29: /* callgsubr */ {
            if (c->sp < 1)
                return false;
            int32_t num = (int32_t)c->stack[--c->sp];
            uint32_t subrs_off = (b0 == 10) ? c->lsubrs_off : c->font->cff_gsubrs_off;
            int32_t idx = num + subr_bias(c->font->cff, subrs_off);
            if (idx < 0)
                return false;
            MimeTtfTable subr;
            if (!index_get(c->font->cff, subrs_off, (uint32_t)idx, &subr))
                return false;
            if (!run_charstring(c, subr, depth + 1))
                return false;
            break;
        }

        case 11: /* return */
            return true;

        case 14: /* endchar */
            c->have_width = true;
            close_contour(c);
            c->sp = 0;
            return true;

        case 12: {
            if (pos >= cs.size)
                return false;
            uint8_t op = cs.data[pos++];
            switch (op) {
            case 34: /* hflex */
                if (c->sp >= 7) {
                    curve_to(c, c->stack[0], 0.0f, c->stack[1], c->stack[2], c->stack[3], 0.0f);
                    curve_to(c, c->stack[4], 0.0f, c->stack[5], -c->stack[2], c->stack[6], 0.0f);
                }
                c->sp = 0;
                break;
            case 35: /* flex */
                if (c->sp >= 13) {
                    curve_to(c, c->stack[0], c->stack[1], c->stack[2], c->stack[3], c->stack[4], c->stack[5]);
                    curve_to(c, c->stack[6], c->stack[7], c->stack[8], c->stack[9], c->stack[10], c->stack[11]);
                }
                c->sp = 0;
                break;
            case 36: /* hflex1 */
                if (c->sp >= 9) {
                    float dy_end = -(c->stack[1] + c->stack[3] + c->stack[7]);
                    curve_to(c, c->stack[0], c->stack[1], c->stack[2], c->stack[3], c->stack[4], 0.0f);
                    curve_to(c, c->stack[5], 0.0f, c->stack[6], c->stack[7], c->stack[8], dy_end);
                }
                c->sp = 0;
                break;
            case 37: /* flex1 */
                if (c->sp >= 11) {
                    float dx = c->stack[0] + c->stack[2] + c->stack[4] + c->stack[6] + c->stack[8];
                    float dy = c->stack[1] + c->stack[3] + c->stack[5] + c->stack[7] + c->stack[9];
                    float dx6 = fabsf_local(dx) > fabsf_local(dy) ? c->stack[10] : -dx;
                    float dy6 = fabsf_local(dx) > fabsf_local(dy) ? -dy : c->stack[10];
                    curve_to(c, c->stack[0], c->stack[1], c->stack[2], c->stack[3], c->stack[4], c->stack[5]);
                    curve_to(c, c->stack[6], c->stack[7], c->stack[8], c->stack[9], dx6, dy6);
                }
                c->sp = 0;
                break;
            case 9: /* abs */
                if (c->sp >= 1)
                    c->stack[c->sp - 1] = fabsf_local(c->stack[c->sp - 1]);
                break;
            case 10: /* add */
                if (c->sp >= 2) {
                    c->stack[c->sp - 2] += c->stack[c->sp - 1];
                    c->sp--;
                }
                break;
            case 11: /* sub */
                if (c->sp >= 2) {
                    c->stack[c->sp - 2] -= c->stack[c->sp - 1];
                    c->sp--;
                }
                break;
            case 12: /* div */
                if (c->sp >= 2) {
                    float d = c->stack[--c->sp];
                    c->stack[c->sp - 1] = (d != 0.0f) ? (c->stack[c->sp - 1] / d) : 0.0f;
                }
                break;
            case 14: /* neg */
                if (c->sp >= 1)
                    c->stack[c->sp - 1] = -c->stack[c->sp - 1];
                break;
            case 18: /* drop */
                if (c->sp >= 1)
                    c->sp--;
                break;
            case 20: /* put */
                if (c->sp >= 2) {
                    int idx = (int)c->stack[--c->sp];
                    float val = c->stack[--c->sp];
                    if (idx >= 0 && idx < 32)
                        c->transient[idx] = val;
                }
                break;
            case 21: /* get */
                if (c->sp >= 1) {
                    int idx = (int)c->stack[c->sp - 1];
                    c->stack[c->sp - 1] = (idx >= 0 && idx < 32) ? c->transient[idx] : 0.0f;
                }
                break;
            case 24: /* mul */
                if (c->sp >= 2) {
                    c->stack[c->sp - 2] *= c->stack[c->sp - 1];
                    c->sp--;
                }
                break;
            case 27: /* dup */
                if (c->sp >= 1 && c->sp < CFF_MAX_STACK) {
                    c->stack[c->sp] = c->stack[c->sp - 1];
                    c->sp++;
                }
                break;
            case 28: /* exch */
                if (c->sp >= 2) {
                    float t = c->stack[c->sp - 1];
                    c->stack[c->sp - 1] = c->stack[c->sp - 2];
                    c->stack[c->sp - 2] = t;
                }
                break;
            default:
                c->sp = 0;
                break;
            }
            break;
        }

        default:
            c->sp = 0;
            break;
        }
    }
    return true;
}

bool mime_ttf_cff_walk(const MimeTtfFont *font, uint16_t glyph, const MimeTtfSink *sink)
{
    if (!font || !font->has_cff || !sink)
        return false;
    MimeTtfTable cs;
    if (!index_get(font->cff, font->cff_charstrings_off, glyph, &cs))
        return false;
    CffCtx ctx = {0};
    ctx.font = font;
    ctx.sink = sink;
    ctx.lsubrs_off = cid_local_subrs(font, glyph);
    bool ok = run_charstring(&ctx, cs, 0);
    close_contour(&ctx);
    return ok;
}
