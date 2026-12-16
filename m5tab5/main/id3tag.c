/*
 * id3tag.c -- an MP3's ID3v2 tag: its picture and its text.
 *
 * Moved here from albumart.c in 9028, unchanged, so that a build with no
 * panel has it too: cardputerzero/ reads tags with it and covertag.c. The
 * declarations are still albumart.h's.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

#include "feckless_image.h"     /* img_sniff() */

#include "albumart.h"
#include "storage_io.h"

static const char *TAG = "tab5_art";

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

/* v2.4 frame sizes are syncsafe; v2.3 are plain big-endian. Getting
 * this backwards walks straight off the end of the first frame. */
/* 5266: an ID3v2.2 frame size -- 24 bits, plain. */
static uint32_t be24(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

static uint32_t syncsafe32(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) |
           ((uint32_t)(p[2] & 0x7F) << 7)  |  (uint32_t)(p[3] & 0x7F);
}

/*
 * Find the first APIC frame holding a JPEG and return a malloc'd copy of
 * the image bytes. Caller frees.
 *
 * APIC payload: encoding byte, MIME string (NUL-terminated latin1),
 * picture type byte, description (NUL-terminated, two NULs for the
 * UTF-16 encodings), then the image.
 */
/*
 * Is this something albumart_show() can decode?
 *
 * Exported because every container's picture block ends in the same
 * question, and each of them answering it separately is how one of them
 * ends up accepting a BMP and failing further downstream, where the
 * error message is about the decoder rather than about the file.
 */
bool albumart_is_supported_image(const uint8_t *p, size_t len)
{
    return img_sniff(p, len) != IMG_NONE;     /* 6138; 8069: feckless_image.h */
}

esp_err_t albumart_extract_at(FILE *f, storage_io_class_t cls, long base,
                              uint8_t **out, size_t *out_len)
{
    uint8_t hdr[10];

    *out = NULL;
    *out_len = 0;

    fseek(f, base, SEEK_SET);
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || memcmp(hdr, "ID3", 3) != 0) {
        return ESP_ERR_NOT_FOUND;
    }

    const int ver = hdr[3];
    /* 5266: v2.2 is read -- its PIC frame is APIC with a 3-byte id, a
     * 3-byte size and a 3-letter image format where APIC has a MIME
     * type. Below that there is nothing: v2.0 and v2.1 were never
     * published. Its 0x40 is compression, not an extended header, and no
     * tagger wrote it; refused, and said. */
    const bool v22 = (ver == 2);
    if (ver < 2 || (v22 && (hdr[5] & 0x40))) {
        /*
         * Raised from LOGD because the refusal is invisible otherwise:
         * the player prints "no cover art in this file
         * (ESP_ERR_NOT_SUPPORTED)" and that code covers two unrelated
         * causes -- a picture in a format this device cannot draw
         * (warned about below, with its MIME type) and this, a tag this
         * reader does not know. Reading the first as the second sends
         * someone looking for a converter for a file that has nothing to
         * convert.
         */
        ESP_LOGI(TAG, "ID3v2.%d tag%s: no cover read", ver, v22 ? ", compressed" : "");
        return ESP_ERR_NOT_SUPPORTED;
    }
    ESP_LOGD(TAG, "ID3v2.%d tag", ver);
    if (!v22 && (hdr[5] & 0x40)) {
        /* Extended header: skip it. Its own size field is syncsafe in
         * v2.4 and plain in v2.3, same trap as frame sizes. */
        uint8_t ext[4];
        if (fread(ext, 1, 4, f) != 4) return ESP_ERR_INVALID_SIZE;
        const uint32_t esz = (ver >= 4) ? syncsafe32(ext) : be32(ext);
        fseek(f, (long)esz - ((ver >= 4) ? 4 : 0), SEEK_CUR);
    }

    const long tag_end = base + 10 + (long)syncsafe32(&hdr[6]);
    const size_t fhl = v22 ? 6 : 10;                /* 5266 */

    while (ftell(f) + (long)fhl <= tag_end) {
        uint8_t fh[10];
        if (fread(fh, 1, fhl, f) != fhl) break;
        if (fh[0] == 0) break;                      /* padding */

        const uint32_t fsz = v22 ? be24(&fh[3])
                           : (ver >= 4) ? syncsafe32(&fh[4]) : be32(&fh[4]);
        if (fsz == 0 || ftell(f) + (long)fsz > tag_end) break;

        if (memcmp(fh, v22 ? "PIC" : "APIC", v22 ? 3 : 4) != 0) {
            fseek(f, (long)fsz, SEEK_CUR);
            continue;
        }

        uint8_t *frame = malloc(fsz);
        if (!frame) return ESP_ERR_NO_MEM;
        /* The APIC frame is the cover itself -- the one read in this file
         * big enough to matter, and the half-megabyte that used to sit in
         * front of the decoder's next refill. The ten-byte header reads
         * around it are left alone: a lease costs two semaphore
         * operations and those reads are shorter than that. */
        if (storage_io_fread(frame, fsz, f, cls) != fsz) {
            free(frame);
            return ESP_ERR_INVALID_SIZE;
        }

        size_t i = 0;
        const uint8_t enc = frame[i++];
        const char *mime = (const char *)&frame[i];
        char fmt[4] = "";
        if (v22) {
            /* 5266: "JPG" or "PNG", three bytes and no NUL. For the log;
             * the image's own magic decides, as for APIC. */
            if (fsz < 5) { free(frame); return ESP_ERR_INVALID_SIZE; }
            memcpy(fmt, &frame[i], 3);
            mime = fmt;
            i += 3;
        } else {
            while (i < fsz && frame[i]) i++;
            i++;                                    /* MIME NUL */
        }
        if (i >= fsz) { free(frame); return ESP_ERR_INVALID_SIZE; }
        i++;                                        /* picture type */

        /* Description. Encodings 1 and 2 are UTF-16 and terminate with
         * two NUL bytes on an even boundary. */
        if (enc == 1 || enc == 2) {
            while (i + 1 < fsz && !(frame[i] == 0 && frame[i + 1] == 0)) i += 2;
            i += 2;
        } else {
            while (i < fsz && frame[i]) i++;
            i++;
        }
        if (i >= fsz) { free(frame); return ESP_ERR_INVALID_SIZE; }

        const size_t img_len = fsz - i;
        if (!albumart_is_supported_image(&frame[i], img_len)) {
            ESP_LOGW(TAG, "APIC is %s, which is not JPEG, PNG, JPEG XL or GIF", mime);
            free(frame);
            return ESP_ERR_NOT_SUPPORTED;
        }

        uint8_t *img = malloc(img_len);
        if (!img) { free(frame); return ESP_ERR_NO_MEM; }
        memcpy(img, &frame[i], img_len);

        /* Logged before the free, not after. `mime` points into frame[],
         * so the old order read freed memory to print it -- which usually
         * still showed the right string, because nothing had reused the
         * block yet, and would have started printing something else the
         * moment anything did. */
        ESP_LOGI(TAG, "cover art: %s, %u bytes", mime, (unsigned)img_len);
        free(frame);

        *out = img;
        *out_len = img_len;
        return ESP_OK;
    }

    return ESP_ERR_NOT_FOUND;
}

/* An ID3v2 tag at the front of the file, which is where an MP3 keeps it. */
esp_err_t albumart_extract(FILE *f, storage_io_class_t cls,
                           uint8_t **out, size_t *out_len)
{
    return albumart_extract_at(f, cls, 0, out, out_len);
}

/*
 * Append one codepoint to a UTF-8 buffer, if it fits whole.
 *
 * "If it fits whole" is the point: a 3 byte character with 2 bytes of
 * room left has to be dropped rather than half-written, or the tag ends
 * in a truncated sequence and gfx.c draws a replacement box for it. The
 * old code could not have this bug because every character was one byte.
 *
 * Returns the number of bytes written, 0 if it did not fit.
 */
static size_t utf8_put(char *out, size_t o, size_t out_len, uint32_t cp)
{
    /* Anything past the BMP is outside the font's subset by a wide
     * margin -- emoji in a TIT2 frame, usually -- so it becomes U+FFFD
     * here rather than costing four bytes to render as a box anyway. */
    if (cp > 0xFFFF) cp = 0xFFFD;

    size_t n = (cp < 0x80) ? 1 : (cp < 0x800) ? 2 : 3;
    if (o + n + 1 > out_len) return 0;

    if (n == 1) {
        out[o] = (char)cp;
    } else if (n == 2) {
        out[o]     = (char)(0xC0 | (cp >> 6));
        out[o + 1] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[o]     = (char)(0xE0 | (cp >> 12));
        out[o + 1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[o + 2] = (char)(0x80 | (cp & 0x3F));
    }
    return n;
}

/*
 * Copy an ID3 text frame body into a UTF-8 buffer.
 *
 * The first byte is the encoding: 0 latin1, 1 UTF-16 with BOM, 2 UTF-16BE,
 * 3 UTF-8. This used to flatten all four to ASCII and replace everything
 * above 0x7F with '?', because the font was ASCII. The font is now
 * ark12, which has Latin-1 Supplement and Latin Extended-A, so the
 * flattening is gone and each encoding is converted properly instead.
 *
 * Note that encoding 0 is Latin-1, not ASCII and not UTF-8: byte 0xE9 in
 * a v2.3 frame means 'é' and has to be widened to two bytes, not copied.
 * Getting this backwards is the classic ID3 mojibake, and it is silent --
 * the tag looks fine to anything that also gets it backwards.
 *
 * Surrogate pairs in UTF-16 are decoded rather than dropped so that a
 * tag containing an emoji yields one replacement box rather than two.
 */
static void id3_text_to_utf8(const uint8_t *body, size_t len, char *out, size_t out_len)
{
    if (len < 1 || out_len < 1) { if (out_len) out[0] = 0; return; }

    const uint8_t enc = body[0];
    size_t i = 1, o = 0;

    if (enc == 1 || enc == 2) {
        bool le = (enc == 1);
        if (enc == 1 && i + 1 < len) {
            if (body[i] == 0xFF && body[i + 1] == 0xFE) { le = true;  i += 2; }
            else if (body[i] == 0xFE && body[i + 1] == 0xFF) { le = false; i += 2; }
        }
        for (; i + 1 < len; i += 2) {
            uint32_t u = le ? ((uint32_t)body[i + 1] << 8 | body[i])
                            : ((uint32_t)body[i] << 8 | body[i + 1]);
            if (u == 0) break;

            if (u >= 0xD800 && u <= 0xDBFF && i + 3 < len) {
                const uint32_t lo = le ? ((uint32_t)body[i + 3] << 8 | body[i + 2])
                                       : ((uint32_t)body[i + 2] << 8 | body[i + 3]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    i += 2;
                }
            }
            if (u >= 0xD800 && u <= 0xDFFF) u = 0xFFFD;  /* unpaired */
            if (u < 0x20) continue;                      /* control codes */

            const size_t n = utf8_put(out, o, out_len, u);
            if (!n) break;
            o += n;
        }
    } else if (enc == 3) {
        /* Already UTF-8. Copied through rather than decoded and
         * re-encoded, but stopped at a character boundary: a byte-wise
         * memcpy into a 64 byte field is how the last character of a
         * long title becomes a box. */
        for (; i < len; ) {
            const uint8_t b = body[i];
            if (b == 0) break;
            size_t n = (b < 0x80) ? 1 : ((b & 0xE0) == 0xC0) ? 2
                     : ((b & 0xF0) == 0xE0) ? 3 : ((b & 0xF8) == 0xF0) ? 4 : 1;
            if (i + n > len) break;
            if (o + n + 1 > out_len) break;
            memcpy(&out[o], &body[i], n);
            o += n;
            i += n;
        }
    } else {
        /* Latin-1. Every byte is its own codepoint, by definition. */
        for (; i < len; i++) {
            const uint8_t c = body[i];
            if (c == 0) break;
            if (c < 0x20) continue;
            const size_t n = utf8_put(out, o, out_len, c);
            if (!n) break;
            o += n;
        }
    }
    out[o] = 0;
}

esp_err_t id3_read_tags_at(FILE *f, long base, id3_tags_t *out)
{
    return id3_read_tags_ext(f, base, out, NULL);
}

esp_err_t id3_read_tags_ext(FILE *f, long base, id3_tags_t *out,
                            tag_extra_t *extra)
{
    uint8_t hdr[10];

    memset(out, 0, sizeof(*out));
    if (extra) memset(extra, 0, sizeof(*extra));

    fseek(f, base, SEEK_SET);
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || memcmp(hdr, "ID3", 3) != 0) {
        return ESP_ERR_NOT_FOUND;
    }

    const int ver = hdr[3];
    /*
     * 5266: v2.2 is read. It names its frames in three characters (TT2,
     * TP1, TAL) where v2.3 uses four (TIT2, TPE1, TALB), with a 6-byte
     * frame header and a plain 24-bit size; each id is mapped to its v2.3
     * name below and the walk is otherwise the same. It was refused, with
     * a line per file, until a USB drive's first index printed 155 of
     * them and left those files untitled in the library.
     *
     * v2.2's 0x40 flag is compression, which no tagger wrote: refused,
     * as is anything before v2.2, which was never published.
     */
    const bool v22 = (ver == 2);
    if (ver < 2 || (v22 && (hdr[5] & 0x40))) {
        ESP_LOGI(TAG, "ID3v2.%d tag%s: not read", ver, v22 ? ", compressed" : "");
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (!v22 && (hdr[5] & 0x40)) {
        uint8_t ext[4];
        if (fread(ext, 1, 4, f) != 4) return ESP_ERR_INVALID_SIZE;
        const uint32_t esz = (ver >= 4) ? syncsafe32(ext) : be32(ext);
        fseek(f, (long)esz - ((ver >= 4) ? 4 : 0), SEEK_CUR);
    }

    const long tag_end = base + 10 + (long)syncsafe32(&hdr[6]);
    int found = 0;

    /* 5266: v2.2's ids, as the v2.3 ids the comparisons below know. TYE
     * is v2.3's TYER and not TDRC -- a year. */
    static const char v22_ids[][2][5] = {
        { "TT2", "TIT2" }, { "TP1", "TPE1" }, { "TAL", "TALB" }, { "TCO", "TCON" },
        { "TYE", "TYER" }, { "TP2", "TPE2" }, { "TRK", "TRCK" }, { "TPA", "TPOS" },
    };
    const size_t fhl = v22 ? 6 : 10;

    /* 5262: with extra, eight frames are wanted and the walk is the tag. */
    while (ftell(f) + (long)fhl <= tag_end && (extra || found < 3)) {
        uint8_t fh[10];
        if (fread(fh, 1, fhl, f) != fhl) break;
        if (fh[0] == 0) break;                      /* padding */

        const uint32_t fsz = v22 ? be24(&fh[3])
                           : (ver >= 4) ? syncsafe32(&fh[4]) : be32(&fh[4]);
        if (fsz == 0 || ftell(f) + (long)fsz > tag_end) break;
        if (v22) {
            /* The id rewritten in place; one v2.3 never uses stands for
             * a frame this reader does not want. */
            const char *as = "XXXX";
            for (size_t k = 0; k < sizeof(v22_ids) / sizeof(v22_ids[0]); k++)
                if (!memcmp(fh, v22_ids[k][0], 3)) { as = v22_ids[k][1]; break; }
            memcpy(fh, as, 4);
        }

        char *dst = NULL;
        size_t dst_len = 0;
        if      (!memcmp(fh, "TIT2", 4)) { dst = out->title;  dst_len = sizeof(out->title);  }
        else if (!memcmp(fh, "TPE1", 4)) { dst = out->artist; dst_len = sizeof(out->artist); }
        else if (!memcmp(fh, "TALB", 4)) { dst = out->album;  dst_len = sizeof(out->album);  }
        /* 5262. TDRC is v2.4's date and TYER v2.3's year; either fills
         * date, and a TDRC does not lose to a TYER after it. TPE2 is the
         * band -- what every tagger writes album artist into. */
        else if (extra && !memcmp(fh, "TCON", 4)) { dst = extra->genre;       dst_len = sizeof(extra->genre); }
        else if (extra && !memcmp(fh, "TDRC", 4)) { dst = extra->date;        dst_len = sizeof(extra->date); }
        else if (extra && !memcmp(fh, "TYER", 4) && !extra->date[0])
                                                  { dst = extra->date;        dst_len = sizeof(extra->date); }
        else if (extra && !memcmp(fh, "TPE2", 4)) { dst = extra->albumartist; dst_len = sizeof(extra->albumartist); }
        else if (extra && !memcmp(fh, "TRCK", 4)) { dst = extra->track;       dst_len = sizeof(extra->track); }
        else if (extra && !memcmp(fh, "TPOS", 4)) { dst = extra->disc;        dst_len = sizeof(extra->disc); }

        if (!dst) {
            fseek(f, (long)fsz, SEEK_CUR);
            continue;
        }

        /* Frames are small; anything absurd is a corrupt size field, and
         * malloc'ing it would be the corruption's idea rather than ours. */
        if (fsz > 512) { fseek(f, (long)fsz, SEEK_CUR); continue; }

        uint8_t body[512];
        if (fread(body, 1, fsz, f) != fsz) break;
        id3_text_to_utf8(body, fsz, dst, dst_len);
        found++;
    }
    if (extra) tag_genre_fix(extra->genre, sizeof(extra->genre));

    return found ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t id3_read_tags(FILE *f, id3_tags_t *out)
{
    return id3_read_tags_at(f, 0, out);
}
