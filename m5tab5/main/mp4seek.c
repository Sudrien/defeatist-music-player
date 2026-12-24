/*
 * mp4seek.c -- see mp4seek.h for why this parses the tables itself.
 *
 * Every length here comes off a card, so the rules covertag.c already
 * states apply unchanged: cap before allocating, check each length
 * against what is left rather than against the total, and treat a
 * declared count as a claim rather than a fact.
 *
 * SPDX-License-Identifier: MIT
 */

#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_log.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#include "mp4seek.h"
#include "duration.h"
#include "storage_io.h"

static const char *TAG = "tab5_mp4sk";

static bool read_at(FILE *f, int64_t off, void *buf, size_t len)
{
    if (off < 0) return false;
    return storage_io_read_at(f, off, buf, len, STORAGE_IO_PLAYBACK);
}

static long file_size(FILE *f)
{
    if (fseek(f, 0, SEEK_END) != 0) return -1;
    return ftell(f);
}

static inline uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static inline uint64_t be64(const uint8_t *p)
{
    return ((uint64_t)be32(p) << 32) | be32(p + 4);
}

static void *big_alloc(size_t n)
{
#ifdef ESP_PLATFORM
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return malloc(n);
#endif
}

static const uint32_t k_sf_rates[16] = {
    96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050,
    16000, 12000, 11025,  8000,  7350,     0,     0,     0
};

/* ------------------------------------------------------------------ */
/* Box walking                                                         */
/* ------------------------------------------------------------------ */

/*
 * Find a child box by type within [start, end). Returns the offset of
 * its PAYLOAD and fills its length.
 *
 * `skip` is what `meta` needs and nothing else does: four bytes of
 * version and flags before its children. Walking it like a plain
 * container puts every child type four bytes out -- the trap covertag.c
 * already documents from the other side of the same file format.
 */
static long find_box(FILE *f, long start, long end, const char *type,
                     long *len_out, int skip)
{
    long pos = start + skip;
    while (pos + 8 <= end) {
        uint8_t h[16];
        if (!read_at(f, pos, h, 8)) return -1;
        uint64_t sz = be32(h);
        int hdr = 8;
        if (sz == 1) {
            if (!read_at(f, pos + 8, h + 8, 8)) return -1;
            sz = be64(h + 8);
            hdr = 16;
        } else if (sz == 0) {
            sz = (uint64_t)(end - pos);
        }
        if (sz < (uint64_t)hdr || pos + (long)sz > end) return -1;

        if (memcmp(h + 4, type, 4) == 0) {
            if (len_out) *len_out = (long)sz - hdr;
            return pos + hdr;
        }
        pos += (long)sz;
    }
    return -1;
}

/*
 * 10009: a box inside an audio sample entry, whose header is not one size.
 * It is 36 bytes with the box's own 8, and in a QuickTime file 16 or 36 more
 * for versions 1 and 2; there the box may also be inside a `wave`. An MP4
 * can say version 1 and add nothing, so 36 is tried as well.
 */
static long entry_box(FILE *f, long entry, long entry_end, const char *type,
                      long *len_out)
{
    uint8_t v[2];
    if (!read_at(f, entry + 16, v, 2)) return -1;
    const long more = v[0] ? 0 : v[1] == 1 ? 16 : v[1] == 2 ? 36 : 0;
    for (long at = entry + 36 + more;; at = entry + 36) {
        const long b = find_box(f, at, entry_end, type, len_out, 0);
        if (b >= 0) return b;
        long len = 0;
        const long wave = find_box(f, at, entry_end, "wave", &len, 0);
        if (wave >= 0) {
            const long in = find_box(f, wave, wave + len, type, len_out, 0);
            if (in >= 0) return in;
        }
        if (at == entry + 36) return -1;
    }
}

/* ------------------------------------------------------------------ */
/* esds                                                                */
/* ------------------------------------------------------------------ */

/*
 * The AudioSpecificConfig, from the descriptor chain inside esds:
 * ES_Descriptor (0x03) -> DecoderConfigDescriptor (0x04) ->
 * DecoderSpecificInfo (0x05). Descriptor lengths are the same
 * seven-bits-per-byte encoding ID3v2 uses, for the same reason.
 *
 * The config itself is five bits of object type, four of sampling
 * frequency index, four of channel configuration -- which is exactly
 * the three fields an ADTS header needs, which is why this remux is
 * fifteen lines rather than a transcode.
 */
static bool parse_asc(const uint8_t *p, size_t n, mp4_t *m)
{
    size_t at = 4;                              /* version and flags */
    int want = 0x03;

    while (at < n) {
        const uint8_t tag = p[at++];
        uint32_t len = 0;
        for (int i = 0; i < 4 && at < n; i++) {
            const uint8_t b = p[at++];
            len = (len << 7) | (b & 0x7F);
            if (!(b & 0x80)) break;
        }
        if (at + len > n) return false;

        if (tag == 0x03 && want == 0x03) {
            /* ES_ID, then flags whose bits say which optional fields
             * follow. Skipping them by the wrong count lands in the
             * middle of the next descriptor. */
            size_t skip = 2;
            if (at + 2 >= n) return false;
            const uint8_t flags = p[at + 2];
            skip = 3;
            if (flags & 0x80) skip += 2;        /* streamDependenceFlag */
            if (flags & 0x40) {                 /* URL_Flag */
                if (at + skip >= n) return false;
                skip += 1 + p[at + skip];
            }
            if (flags & 0x20) skip += 2;        /* OCRstreamFlag */
            at += skip;
            want = 0x04;
            continue;
        }
        if (tag == 0x04 && want == 0x04) {
            /* 0x6B is MPEG-1 audio and 0x69 MPEG-2: MP3 (or MP2), whose
             * frames carry their own headers and need no config. 6153. */
            if (at < n && (p[at] == 0x6B || p[at] == 0x69)) {
                m->mp3 = true;
                return true;
            }
            at += 13;                           /* object type, stream
                                                 * type, buffer size,
                                                 * bitrates */
            want = 0x05;
            continue;
        }
        if (tag == 0x05 && want == 0x05) {
            if (len < 2) return false;
            const uint8_t b0 = p[at], b1 = p[at + 1];
            uint8_t aot = (uint8_t)(b0 >> 3);
            uint8_t sf = (uint8_t)(((b0 & 0x07) << 1) | (b1 >> 7));
            uint8_t ch = (uint8_t)((b1 >> 3) & 0x0F);

            /* An escape value means the rate is stated explicitly in 24
             * bits, which ADTS has no way to carry. Refuse rather than
             * write a header that says something else. */
            if (sf >= 13) return false;
            if (aot == 0 || aot > 4) {
                /* HE-AAC (5) and PS (29) signal the BASE object type in
                 * ADTS and let the decoder detect the extension, which
                 * is what implicit signalling means. Anything else --
                 * scalable, ER, USAC -- this does not write a header
                 * for. */
                if (aot != 5 && aot != 29) return false;
                aot = 2;
            }
            if (ch == 0 || ch > 2) return false;    /* the player is stereo */

            m->profile = (uint8_t)(aot - 1);
            m->sf_index = sf;
            m->chan_cfg = ch;
            m->sample_rate = k_sf_rates[sf];
            m->channels = ch;
            return m->sample_rate != 0;
        }
        at += len;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Sample tables                                                       */
/* ------------------------------------------------------------------ */

/*
 * stsc maps chunks to samples in runs, stco says where each chunk is,
 * and stsz how big each sample is. Expanding the three into one offset
 * per sample is the whole of what makes a seek a lookup, and it is done
 * once at open.
 *
 * A file states its own counts, and the counts are what get allocated
 * against, so each is checked against what the box can actually hold
 * before anything is reserved.
 */
static bool build_tables(FILE *f, long stbl, long stbl_end, mp4_t *m,
                         const char **why)
{
    long len;
    uint8_t hdr[16];

/* Every refusal names itself. See the note above mp4_probe(). */
#define TFAIL(r) do { *why = (r); return false; } while (0)

    /* --- stsz --------------------------------------------------- */
    long stsz = find_box(f, stbl, stbl_end, "stsz", &len, 0);
    if (stsz < 0 || len < 12) TFAIL("no usable stsz box");
    if (!read_at(f, stsz, hdr, 12)) TFAIL("stsz header would not read");
    const uint32_t uniform = be32(hdr + 4);
    const uint32_t count = be32(hdr + 8);
    if (!count || count > MP4_MAX_SAMPLES) {
        TFAIL("sample count is outside what is held here");
    }
    if (!uniform && (long)(12 + 4 * (uint64_t)count) > len) {
        TFAIL("stsz is too short for the sample count it states");
    }

    m->count = count;
    m->uniform = uniform;
    m->max_size = uniform;
    if (!uniform) {
        /* In blocks, because one read per sample is twelve thousand
         * reads on a five-minute track, and ten hours are 6 MB. */
        enum { BLOCK = 4096 };
        uint8_t *buf = big_alloc(BLOCK * 4);
        m->size16 = big_alloc((size_t)count * sizeof(uint16_t));
        bool ok = buf && m->size16;
        if (!ok) *why = "no memory for the sample table";
        for (uint32_t done = 0; ok && done < count;) {
            const uint32_t n = (count - done > BLOCK) ? BLOCK : (count - done);
            if (!read_at(f, stsz + 12 + 4 * (long)done, buf, (size_t)n * 4)) {
                *why = "stsz entries would not read";
                ok = false;
                break;
            }
            for (uint32_t i = 0; i < n && ok; i++) {
                const uint32_t v = be32(buf + 4 * i);
                if (v > m->max_size) m->max_size = v;
                if (v > UINT16_MAX && !m->size32) {     /* they do not all fit */
                    m->size32 = big_alloc((size_t)count * sizeof(uint32_t));
                    if (!m->size32) {
                        *why = "no memory for the sample table";
                        ok = false;
                        break;
                    }
                    for (uint32_t k = 0; k < done + i; k++) m->size32[k] = m->size16[k];
                    free(m->size16);
                    m->size16 = NULL;
                }
                if (m->size32) m->size32[done + i] = v;
                else m->size16[done + i] = (uint16_t)v;
            }
            done += n;
        }
        free(buf);
        if (!ok) return false;
    }

    /* --- stco / co64 -------------------------------------------- */
    bool co64 = false;
    long stco = find_box(f, stbl, stbl_end, "stco", &len, 0);
    if (stco < 0) {
        stco = find_box(f, stbl, stbl_end, "co64", &len, 0);
        co64 = true;
    }
    if (stco < 0 || len < 8) TFAIL("no usable stco or co64 box");
    if (!read_at(f, stco, hdr, 8)) TFAIL("chunk offset header would not read");
    const uint32_t chunks = be32(hdr + 4);
    if (!chunks || (long)(8 + (co64 ? 8 : 4) * (uint64_t)chunks) > len) {
        TFAIL("chunk offset box is too short for the count it states");
    }

    /* Both the struct's from here: mp4_free() has them, whatever fails. */
    int64_t *const chunk_off = m->chunk_off = big_alloc((size_t)chunks * sizeof(int64_t));
    m->chunk_first = big_alloc((size_t)chunks * sizeof(uint32_t));
    if (!chunk_off || !m->chunk_first) TFAIL("no memory for the chunk offsets");
    memset(m->chunk_first, 0, (size_t)chunks * sizeof(uint32_t));
    bool ok = true;
    {
        uint8_t buf[1024];
        uint32_t done = 0;
        const int w = co64 ? 8 : 4;
        while (done < chunks && ok) {
            const uint32_t n = (chunks - done > 128) ? 128 : (chunks - done);
            if (!read_at(f, stco + 8 + (long)done * w, buf, (size_t)n * w)) {
                *why = "chunk offsets would not read";
                ok = false;
                break;
            }
            for (uint32_t i = 0; i < n; i++) {
                const uint64_t v = co64 ? be64(buf + 8 * i) : be32(buf + 4 * i);
                /*
                 * co64 says what it says and it is kept. The 4 GB
                 * refusal that stood here was justified by FAT32's file
                 * size limit, which exFAT does not share.
                 *
                 * INT64_MAX is still checked, because the offset is
                 * signed from here on and a negative one would seek
                 * backwards through every bound below. Only a
                 * malformed file reaches it.
                 */
                if (v > (uint64_t)INT64_MAX) {
                    *why = "a chunk offset is not a position in a file";
                    ok = false;
                    break;
                }
                chunk_off[done + i] = (int64_t)v;
            }
            done += n;
        }
    }

    /* --- stsc, expanded ----------------------------------------- */
    long stsc = ok ? find_box(f, stbl, stbl_end, "stsc", &len, 0) : -1;
    if (ok && (stsc < 0 || len < 8)) {
        *why = "no usable stsc box";
        ok = false;
    }
    uint32_t runs = 0;
    if (ok) {
        if (!read_at(f, stsc, hdr, 8)) {
            *why = "stsc header would not read";
            ok = false;
        } else {
            runs = be32(hdr + 4);
            if (!runs || (long)(8 + 12 * (uint64_t)runs) > len) {
                *why = "stsc is too short for the run count it states";
                ok = false;
            }
        }
    }

    if (ok) {
        uint32_t sample = 0;
        uint32_t first = 0, per = 0;
        bool have = false;

        for (uint32_t r = 0; r < runs && ok; r++) {
            uint8_t e[12];
            if (!read_at(f, stsc + 8 + 12 * (long)r, e, 12)) {
                *why = "an stsc run would not read";
                ok = false;
                break;
            }
            const uint32_t nfirst = be32(e);          /* 1-based chunk */
            const uint32_t nper = be32(e + 4);
            if (!nfirst || nfirst > chunks || nfirst < first || !nper) {
                *why = "an stsc run names a chunk that is not there";
                ok = false;
                break;
            }

            if (have) {
                for (uint32_t c = first; c < nfirst && sample < m->count; c++) {
                    m->chunk_first[c - 1] = sample;
                    m->chunks = c;
                    sample = per < m->count - sample ? sample + per : m->count;
                }
            }
            first = nfirst;
            per = nper;
            have = true;
        }
        /* The last run covers every remaining chunk, which is why it
         * cannot be written by the loop above. */
        if (ok && have) {
            for (uint32_t c = first; c <= chunks && sample < m->count; c++) {
                m->chunk_first[c - 1] = sample;
                m->chunks = c;
                sample = per < m->count - sample ? sample + per : m->count;
            }
        }
        if (sample != m->count) {
            ESP_LOGI(TAG, "sample tables disagree: %u placed of %u",
                     (unsigned)sample, (unsigned)m->count);
            *why = "the sample tables disagree with each other";
            ok = false;
        }
    }

    if (!ok) {
        /* Every path that cleared ok set a reason first, so this stays
         * NULL only if a new one is added without one. */
        if (!*why) *why = "the chunk and run tables would not expand";
        return false;
    }

    /* --- stts --------------------------------------------------- */
    long stts = find_box(f, stbl, stbl_end, "stts", &len, 0);
    if (stts < 0 || len < 8) TFAIL("no usable stts box");
    if (!read_at(f, stts, hdr, 8)) TFAIL("stts header would not read");
    const uint32_t entries = be32(hdr + 4);
    if (!entries || entries > 4096 ||
        (long)(8 + 8 * (uint64_t)entries) > len) {
        TFAIL("stts run count is outside what is held here");
    }

    m->stts_count = malloc((size_t)entries * sizeof(uint32_t));
    m->stts_delta = malloc((size_t)entries * sizeof(uint32_t));
    if (!m->stts_count || !m->stts_delta) TFAIL("no memory for the stts runs");
    for (uint32_t i = 0; i < entries; i++) {
        uint8_t e[8];
        if (!read_at(f, stts + 8 + 8 * (long)i, e, 8)) TFAIL("an stts run would not read");
        m->stts_count[i] = be32(e);
        m->stts_delta[i] = be32(e + 4);
    }
    m->stts_n = (int)entries;
    return true;

#undef TFAIL
}

uint32_t mp4_sample_size(const mp4_t *m, uint32_t i)
{
    return m->size16 ? m->size16[i] : m->size32 ? m->size32[i] : m->uniform;
}

int64_t mp4_sample_offset(mp4_t *m, uint32_t i)
{
#define ENDS(c) ((c) + 1 < m->chunks ? m->chunk_first[(c) + 1] : m->count)
    uint32_t c = m->at_chunk;
    if (i < m->at_sample || i >= ENDS(c) || !m->at_off) {
        if (c + 1 < m->chunks && i == m->chunk_first[c + 1]) {
            c++;                        /* read on into the next one */
        } else {
            uint32_t lo = 0, hi = m->chunks;
            while (hi - lo > 1) {
                const uint32_t mid = lo + (hi - lo) / 2;
                if (m->chunk_first[mid] <= i) lo = mid;
                else hi = mid;
            }
            c = lo;
        }
        m->at_chunk = c;
        m->at_sample = m->chunk_first[c];
        m->at_off = m->chunk_off[c];
    }
#undef ENDS
    while (m->at_sample < i) m->at_off += mp4_sample_size(m, m->at_sample++);
    return m->at_off;
}

/* ------------------------------------------------------------------ */
/* Probe                                                               */
/* ------------------------------------------------------------------ */

/*
 * EVERY REFUSAL NAMES ITSELF.
 *
 * A dozen paths out of here used to be a bare `goto out`, and one of
 * them logged. The failure is not an error -- an unseekable MP4 falls
 * back to the M4A parser and plays -- but it is the difference between
 * a file that cannot be seeked and a file this code has a bug about,
 * and nothing on the outside could tell those apart. File 16, the
 * fragmented MP4, printed "0 samples is outside what is held here" and
 * looked diagnosed; it was the one path that happened to log, and it
 * was not even the reason (a fragmented file has its tables in moof
 * boxes, so the empty stsz is a symptom).
 *
 * One string, set at the point of refusal and logged once at the
 * bottom, rather than a log call at each site: the sites are in the
 * middle of a parse where the interesting thing is which check failed,
 * not what was in the buffer, and a single format string is a lot less
 * flash than fourteen.
 */
static bool probe_trak(FILE *f, long trak, long trak_end, mp4_t *m)
{
    memset(m, 0, sizeof(*m));
    bool ok = false;
    const char *why = NULL;
    char whybuf[56];
    bool enc = false;
    long len;

#define FAIL(r) do { why = (r); goto out; } while (0)

    const long mdia = find_box(f, trak, trak_end, "mdia", &len, 0);
    if (mdia < 0) FAIL("no mdia box in trak");
    const long mdia_end = mdia + len;

    const long mdhd = find_box(f, mdia, mdia_end, "mdhd", &len, 0);
    if (mdhd < 0 || len < 24) FAIL("no usable mdhd box");
    {
        uint8_t b[32];
        if (!read_at(f, mdhd, b, (len < 32 ? (size_t)len : 32))) {
            FAIL("mdhd would not read");
        }
        if (b[0] == 1) {
            if (len < 36) FAIL("v1 mdhd is too short");
            uint8_t b1[36];
            if (!read_at(f, mdhd, b1, 36)) FAIL("v1 mdhd would not read");
            m->timescale = be32(b1 + 20);
            m->duration = be64(b1 + 24);
        } else {
            m->timescale = be32(b + 12);
            m->duration = be32(b + 16);
        }
    }
    if (!m->timescale) FAIL("mdhd states a zero timescale");

    const long minf = find_box(f, mdia, mdia_end, "minf", &len, 0);
    if (minf < 0) FAIL("no minf box in mdia");
    const long minf_end = minf + len;
    const long stbl = find_box(f, minf, minf_end, "stbl", &len, 0);
    if (stbl < 0) FAIL("no stbl box in minf");
    const long stbl_end = stbl + len;

    /* stsd: four bytes of version/flags, four of entry count, then the
     * sample entries. The entry itself is a box, so the esds inside it
     * is found by walking from a fixed offset into it: 8 bytes of box
     * header plus 28 of audio sample entry. */
    const long stsd = find_box(f, stbl, stbl_end, "stsd", &len, 0);
    if (stsd < 0 || len < 16) FAIL("no usable stsd box");
    {
        uint8_t b[16];
        if (!read_at(f, stsd + 8, b, 8)) FAIL("stsd sample entry would not read");
        const bool is_alac = (memcmp(b + 4, "alac", 4) == 0);
        const bool is_opus = (memcmp(b + 4, "Opus", 4) == 0);
        if (!is_alac && !is_opus && memcmp(b + 4, "mp4a", 4) != 0) {
            /*
             * An encryption wrapper is not "a container this code does
             * not read". The file will not play by any route, and the
             * caller is told so here rather than finding out one frame
             * into the decode.
             *
             * 'drms' is FairPlay, 'enca' is ISO Common Encryption, and
             * 'aavd' is Audible's. All three replace the sample entry
             * rather than sitting inside it, which is why this is the
             * check that catches them and why the fourcc is worth
             * printing for the ones that are none of the above.
             */
            if (memcmp(b + 4, "drms", 4) == 0 ||
                memcmp(b + 4, "enca", 4) == 0 ||
                memcmp(b + 4, "aavd", 4) == 0) {
                enc = true;
                snprintf(whybuf, sizeof(whybuf),
                         "sample entry is '%c%c%c%c'; the audio is encrypted",
                         b[4], b[5], b[6], b[7]);
                FAIL(whybuf);
            }
            snprintf(whybuf, sizeof(whybuf),
                     "sample entry is '%c%c%c%c', not mp4a, alac or Opus",
                     b[4], b[5], b[6], b[7]);
            FAIL(whybuf);
        }
        if (is_alac) {
            /*
             * ALAC. No AudioSpecificConfig and nothing to synthesise --
             * what the decoder needs is the magic cookie, which lives
             * in an `alac` box inside the sample entry, after the
             * 8-byte box header and the 28-byte audio sample entry.
             *
             * The whole atom is kept. Espressif's header says
             * `codec_spec_info` is the magic cookie and stops there,
             * and "magic cookie" means the atom in some writings and
             * the 24-byte ALACSpecificConfig inside it in others.
             * decoder.c tries both rather than this guessing.
             */
            const long entry = stsd + 8;
            const long entry_end = entry + (long)be32(b);
            long cookie_len = 0;
            const long cookie = entry_box(f, entry, entry_end, "alac", &cookie_len);
            /* find_box() returns the PAYLOAD, so the atom starts eight
             * bytes earlier: four of size and the type. Both forms are
             * wanted -- the atom to offer first, the config inside it
             * to offer second -- so the header is read back in and the
             * offset to the config is stated rather than assumed. */
            if (cookie < 8 || cookie_len < 24 || cookie_len > 128) {
                FAIL("alac entry has no usable magic cookie");
            }
            m->cookie_len = (uint32_t)cookie_len + 8;
            m->cookie = malloc(m->cookie_len);
            if (!m->cookie) FAIL("no memory for the alac magic cookie");
            if (!read_at(f, cookie - 8, m->cookie, m->cookie_len)) {
                FAIL("alac magic cookie would not read");
            }
            /* 8 of box header, 4 of version and flags, then the
             * 24-byte ALACSpecificConfig: frame length, bit depth,
             * channels, average bit rate, sample rate. */
            m->cookie_cfg_off = 12;
            m->alac = true;

            /* The sample entry states these and there is no esds to
             * read them from. Bytes 16..23 of the entry: channel count,
             * sample size, then the 16.16 sample rate. */
            uint8_t se[36];
            if (read_at(f, entry, se, sizeof(se))) {
                m->channels = se[8 + 16 + 1];
                m->sample_rate = ((uint32_t)se[8 + 24] << 8) | se[8 + 25];
            }
        }
        const long entry = stsd + 8;
        const long entry_end = entry + (long)be32(b);
        long esds_len;
        if (m->alac) goto have_config;   /* the cookie is the config */

        if (is_opus) {
            /*
             * dOps is OpusHead with the magic dropped and the byte order
             * turned round: version 0, channels, pre-skip (BE16), input
             * rate (BE32), gain (BE16), mapping family, and for a family
             * other than 0 a stream count, a coupled count and one map
             * byte per channel. OpusHead is "OpusHead", version 1, then
             * the same fields little-endian.
             */
            long dops_len = 0;
            const long dops = entry_box(f, entry, entry_end, "dOps", &dops_len);
            if (dops < 0 || dops_len < 11 || dops_len > 64) {
                FAIL("no usable dOps box in the Opus entry");
            }
            uint8_t o[64];
            if (!read_at(f, dops, o, (size_t)dops_len)) FAIL("dOps would not read");
            const uint8_t ch = o[1];
            const uint8_t family = o[10];
            if (ch < 1 || ch > 2) FAIL("Opus with more than two channels");
            const size_t table = family ? (size_t)2 + ch : 0;
            if ((size_t)dops_len < 11 + table) FAIL("dOps is short of its map");

            m->opus_head_len = (uint32_t)(19 + table);
            m->opus_head = malloc(m->opus_head_len);
            if (!m->opus_head) FAIL("no memory for OpusHead");
            uint8_t *h = m->opus_head;
            memcpy(h, "OpusHead", 8);
            h[8] = 1;
            h[9] = ch;
            h[10] = o[3]; h[11] = o[2];                             /* pre-skip */
            h[12] = o[7]; h[13] = o[6]; h[14] = o[5]; h[15] = o[4]; /* rate */
            h[16] = o[9]; h[17] = o[8];                             /* gain */
            h[18] = family;
            if (table) memcpy(h + 19, o + 11, table);

            m->opus = true;
            m->channels = ch;
            m->sample_rate = 48000;     /* what Opus decodes to, always */
            goto have_config;
        }
        const long esds = entry_box(f, entry, entry_end, "esds", &esds_len);
        if (esds < 0 || esds_len < 8 || esds_len > 512) {
            FAIL("no usable esds box in the mp4a entry");
        }

        uint8_t desc[512];
        if (!read_at(f, esds, desc, (size_t)esds_len)) FAIL("esds would not read");
        if (!parse_asc(desc, (size_t)esds_len, m)) {
            FAIL("no usable AudioSpecificConfig in esds");
        }
        if (m->mp3) {
            /* The sample entry states them, as for ALAC: channel count
             * at 16 and the 16.16 rate at 24, after the 8-byte header.
             * minimp3 reports both again from the first frame, which is
             * what the player uses; these are for the log. */
            uint8_t se[36];
            if (read_at(f, entry, se, sizeof(se))) {
                m->channels = se[8 + 16 + 1];
                m->sample_rate = ((uint32_t)se[8 + 24] << 8) | se[8 + 25];
            }
        }
    }

have_config:

    if (!build_tables(f, stbl, stbl_end, m, &why)) goto out;
    ok = true;

out:
#undef FAIL
    if (ok) {
        m->ok = true;
        m->pos = -1;
        m->stts_e = 0;
        m->stts_left = m->stts_n ? m->stts_count[0] : 0;
        ESP_LOGI(TAG, "mp4: %s %" PRIu32 " Hz, %u ch, %" PRIu32 " samples, "
                      "%" PRIu32 " s, seekable",
                 m->alac ? "alac" : m->opus ? "opus"
                 : m->mp3 ? "mp3" : "aac",
                 m->sample_rate, (unsigned)m->channels, m->count,
                 mp4_duration_sec(m));
    } else {
        /* INFO, not a warning. Landing here is the ordinary outcome for
         * every MP4 this path is not for, and the caller has a fallback
         * that plays the file. */
        ESP_LOGI(TAG, "no sample table: %s; leaving it to the M4A parser",
                 why ? why : "no reason recorded");
        mp4_free(m);
        /* After the free, because it zeroes the struct and this is the
         * one field whose whole purpose is to outlive the failure. */
        m->encrypted = enc;
    }
    return ok;
}

/*
 * 10004: WHICH TRACK, IN A FILE WITH MORE THAN ONE.
 *
 * This read the first `trak` and gave up if it was not audio, so a film,
 * whose first is nearly always the picture, went to the M4A parser, and
 * where there is none (cardputerzero/) did not play. Now every audio
 * track is looked at, and those this file can read are kept in m->tracks.
 * audiotrack_auto() picks one of them, unless the caller names another.
 */

/* `needle` in `hay`, whatever the case; ASCII. */
static bool has_word(const char *hay, const char *needle)
{
    const size_t n = strlen(needle);
    for (; *hay; hay++) if (!strncasecmp(hay, needle, n)) return true;
    return false;
}

/* A box's text, without a letter cut in half at the end. */
static bool read_text(FILE *f, long at, long len, char *out, size_t cap)
{
    out[0] = '\0';
    if (at < 0 || len <= 0) return false;
    const size_t n = (size_t)len < cap - 1 ? (size_t)len : cap - 1;
    if (!read_at(f, at, out, n)) { out[0] = '\0'; return false; }
    out[n] = '\0';
    if ((size_t)len > n) {
        size_t e = n;
        while (e > 0 && ((uint8_t)out[e - 1] & 0xC0) == 0x80) e--;
        if (e > 0 && ((uint8_t)out[e - 1] & 0x80)) e--;
        out[e] = '\0';
    }
    return out[0] != '\0';
}

/* The language, name and flags. True if the track is audio. */
static bool describe(FILE *f, long trak, long trak_end, audiotrack_t *t)
{
    uint8_t b[24];
    long len = 0, mlen = 0;
    memset(t, 0, sizeof(*t));

    const long mdia = find_box(f, trak, trak_end, "mdia", &mlen, 0);
    if (mdia < 0) return false;
    const long mdia_end = mdia + mlen;
    long at = find_box(f, mdia, mdia_end, "hdlr", &len, 0);
    if (at < 0 || len < 12 || !read_at(f, at, b, 12) ||
        memcmp(b + 8, "soun", 4) != 0) return false;

    /* ffmpeg's .mp4 has the title here. Elsewhere it is who wrote the file
     * ("SoundHandler", "Core Media Audio"), and QuickTime's starts with
     * its length. */
    if (len > 24 && read_at(f, at + 24, b, 1)) {
        const int by = b[0] < 0x20 ? 1 : 0;
        read_text(f, at + 24 + by, len - 24 - by, t->name, sizeof(t->name));
        if (has_word(t->name, "handler") || has_word(t->name, "core media")) {
            memset(t->name, 0, sizeof(t->name));
        }
    }

    /* Bit 0 of the flags: enabled. The number is after two times, which
     * version 1 has in 64 bits. */
    at = find_box(f, trak, trak_end, "tkhd", &len, 0);
    if (at < 0 || len < 24 || !read_at(f, at, b, 24)) return false;
    t->enabled = b[3] & 1;
    t->id = be32(b + (b[0] == 1 ? 20 : 12));

    /* Three letters in five bits each, from 0x60. "und" is not one, and
     * QuickTime's own numbers, under 0x400, are not letters. */
    at = find_box(f, mdia, mdia_end, "mdhd", &len, 0);
    if (at >= 0 && len >= 22 && read_at(f, at, b, 1)) {
        const long off = b[0] == 1 ? 32 : 20;
        if (len >= off + 2 && read_at(f, at + off, b, 2)) {
            const unsigned v = (unsigned)(b[0] << 8 | b[1]) & 0x7FFF;
            bool good = v >= 0x400;
            for (int i = 0; i < 3; i++) {
                const unsigned c = (v >> (10 - 5 * i)) & 31;
                if (c < 1 || c > 26) good = false;
                t->lang[i] = (char)(0x60 + c);
            }
            if (!good || !strcmp(t->lang, "und")) memset(t->lang, 0, sizeof(t->lang));
        }
    }
    if (!t->lang[0]) {                  /* or "ja-JP", where it is written out */
        char tag[12];
        at = find_box(f, mdia, mdia_end, "elng", &len, 0);
        if (at >= 0 && read_text(f, at + 4, len - 4, tag, sizeof(tag))) {
            tag[strcspn(tag, "-_")] = '\0';
            const audiotrack_lang_t *l = audiotrack_lang(tag);
            if (l) memcpy(t->lang, l->code, sizeof(t->lang));
            else if (strlen(tag) == 3 && strcasecmp(tag, "und")) memcpy(t->lang, tag, 4);
        }
    }

    /* The title, and whether it is beside the point: DASH's word for that
     * if a `kind` has it, else the title's own. */
    const long udta = find_box(f, trak, trak_end, "udta", &mlen, 0);
    if (udta >= 0) {
        const long udta_end = udta + mlen;
        at = find_box(f, udta, udta_end, "name", &len, 0);
        if (at >= 0 && len > 0 && read_at(f, at, b, 1) && b[0]) {
            read_text(f, at, len, t->name, sizeof(t->name));
        }
        at = find_box(f, udta, udta_end, "kind", &len, 0);
        if (at >= 0 && len > 4) {       /* a scheme, a 0, and the word */
            char k[96];
            const size_t n = (size_t)(len - 4) < sizeof(k) - 1 ? (size_t)(len - 4) : sizeof(k) - 1;
            if (read_at(f, at + 4, k, n)) {
                k[n] = '\0';
                const size_t s = strlen(k) + 1;
                if (s < n && (!strcmp(k + s, "commentary") ||
                              !strcmp(k + s, "description"))) t->aside = true;
            }
        }
    }
    if (has_word(t->name, "commentary") ||
        has_word(t->name, "audio description") ||
        has_word(t->name, "descriptive")) t->aside = true;
    return true;
}

/* Whether probe_trak() has a way to read it, short of its tables. */
static bool readable(FILE *f, long trak, long trak_end, audiotrack_t *t, mp4_t *m)
{
    long len = 0;
    long at = find_box(f, trak, trak_end, "mdia", &len, 0);
    static const char *const down[] = { "minf", "stbl", "stsd" };
    for (int i = 0; i < 3 && at >= 0; i++) at = find_box(f, at, at + len, down[i], &len, 0);
    uint8_t b[36];
    if (at < 0 || len < 8 + 36 || !read_at(f, at + 8, b, 36)) return false;
    t->channels = b[8 + 17];
    if (!memcmp(b + 4, "alac", 4)) return true;
    if (!memcmp(b + 4, "Opus", 4)) return t->channels <= 2;
    if (memcmp(b + 4, "mp4a", 4) != 0) return false;

    /* AC-3 and DTS can be `mp4a` too; the esds says. */
    const long entry = at + 8, entry_end = entry + (long)be32(b);
    at = entry_box(f, entry, entry_end, "esds", &len);
    if (at < 0 || len < 8 || len > 512) return false;
    uint8_t *desc = malloc((size_t)len);
    if (!desc) return false;
    m->mp3 = false;
    m->channels = 0;
    const bool ok = read_at(f, at, desc, (size_t)len) && parse_asc(desc, (size_t)len, m);
    free(desc);
    if (ok && m->channels) t->channels = m->channels;
    return ok;
}

bool mp4_probe(FILE *f, mp4_t *m)
{
    return mp4_probe_track(f, m, 0);
}

bool mp4_probe_track(FILE *f, mp4_t *m, uint32_t want)
{
    if (!f || !m) return false;

    const long saved = ftell(f);
    memset(m, 0, sizeof(*m));
    bool ok = false;

    const long end = file_size(f);
    long len = 0;
    const long moov = end < 16 ? -1 : find_box(f, 0, end, "moov", &len, 0);
    if (moov < 0) {
        ESP_LOGI(TAG, "no moov box; leaving it to the M4A parser");
        if (saved >= 0) fseek(f, saved, SEEK_SET);
        return false;
    }
    const long moov_end = moov + len;

    /* On the heap: the list is a few hundred bytes. */
    struct found {
        audiotrack_t t[AUDIOTRACK_MAX];
        long at[AUDIOTRACK_MAX], end[AUDIOTRACK_MAX];
        mp4_t scratch;
    } *s = big_alloc(sizeof(*s));
    if (s) memset(s, 0, sizeof(*s));
    long first = -1, first_end = 0;     /* the one to fail on, if all do */
    bool audio = false;
    int n = 0;
    for (long at = moov; s && n < AUDIOTRACK_MAX;) {
        const long trak = find_box(f, at, moov_end, "trak", &len, 0);
        if (trak < 0) break;
        at = trak + len;
        const bool is = describe(f, trak, at, &s->t[n]);
        if (first < 0 || (is && !audio)) { first = trak; first_end = at; }
        audio = audio || is;
        if (!is || !readable(f, trak, at, &s->t[n], &s->scratch)) continue;
        s->at[n] = trak;
        s->end[n++] = at;
    }

    /* The one asked for, else the one the file would have, else -- its
     * tables would not read -- the next best. */
    const int found = n;
    while (!ok && n > 0) {
        int i = audiotrack_auto(s->t, n);
        for (int k = 0; want && k < n; k++) if (s->t[k].id == want) i = k;
        ok = probe_trak(f, s->at[i], s->end[i], m);
        if (ok) {
            m->track_id = s->t[i].id;
            m->auto_id = s->t[audiotrack_auto(s->t, n)].id;
            m->n_tracks = n;
            memcpy(m->tracks, s->t, sizeof(m->tracks));
            break;
        }
        n--;
        memmove(&s->t[i], &s->t[i + 1], (size_t)(n - i) * sizeof(s->t[0]));
        memmove(&s->at[i], &s->at[i + 1], (size_t)(n - i) * sizeof(s->at[0]));
        memmove(&s->end[i], &s->end[i + 1], (size_t)(n - i) * sizeof(s->end[0]));
    }
    if (!found) {
        if (first >= 0) ok = probe_trak(f, first, first_end, m);
        else ESP_LOGI(TAG, "no trak box in moov; leaving it to the M4A parser");
    }
    free(s);

    for (int i = 0; ok && m->n_tracks > 1 && i < m->n_tracks; i++) {
        const audiotrack_t *t = &m->tracks[i];
        (void)t;                        /* texttest's log says nothing */
        ESP_LOGI(TAG, "audio track %" PRIu32 ": %s, %u ch%s%s%s", t->id,
                 t->lang[0] ? t->lang : "no language", (unsigned)t->channels,
                 t->enabled ? "" : ", not enabled", t->aside ? ", an aside" : "",
                 t->id == m->track_id ? "  <- this" : "");
    }
    if (saved >= 0) fseek(f, saved, SEEK_SET);
    return ok;
}

static uint64_t stts_step(mp4_t *m);

/* ------------------------------------------------------------------ */
/* Chapters (10010)                                                    */
/* ------------------------------------------------------------------ */

/* Add one, if it is after the last. A title on one line, with no letter
 * cut in half; `n` bytes of UTF-8. */
static void chapter_add(chapters_t *t, uint64_t ms, const uint8_t *s, size_t n)
{
    if (t->n >= CHAPTERS_MAX || ms > INT32_MAX) return;
    if (t->n && ms <= t->c[t->n - 1].ms) return;
    chapter_t *c = &t->c[t->n++];
    c->ms = (uint32_t)ms;
    size_t k = 0;
    while (k < n && s[k] && k + 1 < sizeof(c->title)) {
        c->title[k] = (char)(s[k] < 0x20 ? ' ' : s[k]);
        k++;
    }
    if (k < n && s[k]) {                        /* cut */
        while (k > 0 && (s[k] & 0xC0) == 0x80) k--;
    }
    c->title[k] = '\0';
}

/* UTF-16 to UTF-8, as much as fits. Returns the bytes. */
static size_t utf16_to_8(const uint8_t *s, size_t n, bool le, uint8_t *out, size_t cap)
{
    size_t w = 0;
    for (size_t i = 0; i + 1 < n; i += 2) {
        uint32_t c = le ? (uint32_t)(s[i] | s[i + 1] << 8) : (uint32_t)(s[i] << 8 | s[i + 1]);
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
            const uint32_t d = le ? (uint32_t)(s[i + 2] | s[i + 3] << 8) : (uint32_t)(s[i + 2] << 8 | s[i + 3]);
            if (d >= 0xDC00 && d < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
                i += 2;
            }
        }
        if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        const size_t k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (w + k > cap) break;
        static const uint8_t lead[] = { 0, 0, 0xC0, 0xE0, 0xF0 };
        for (size_t j = k; j-- > 1; c >>= 6) out[w + j] = (uint8_t)(0x80 | (c & 0x3F));
        out[w] = (uint8_t)(lead[k] | c);
        w += k;
    }
    return w;
}

/* The trak numbered `id`. */
static long find_trak(FILE *f, long moov, long moov_end, uint32_t id, long *end)
{
    for (long at = moov;;) {
        long len = 0, l = 0;
        const long trak = find_box(f, at, moov_end, "trak", &len, 0);
        if (trak < 0) return -1;
        at = trak + len;
        uint8_t b[24];
        const long tk = find_box(f, trak, at, "tkhd", &l, 0);
        if (tk < 0 || l < 24 || !read_at(f, tk, b, 24)) continue;
        if (be32(b + (b[0] == 1 ? 20 : 12)) != id) continue;
        *end = at;
        return trak;
    }
}

/* One text track: each sample is a chapter, its time the start. */
static void chapters_of_trak(FILE *f, long trak, long trak_end, chapters_t *t)
{
    uint8_t b[24];
    long len = 0;
    const long mdia = find_box(f, trak, trak_end, "mdia", &len, 0);
    if (mdia < 0) return;
    const long mdia_end = mdia + len;
    long at = find_box(f, mdia, mdia_end, "hdlr", &len, 0);
    /* The other track a book names is its pictures, one a chapter. */
    if (at < 0 || len < 12 || !read_at(f, at, b, 12) ||
        (memcmp(b + 8, "text", 4) && memcmp(b + 8, "sbtl", 4))) return;
    at = find_box(f, mdia, mdia_end, "mdhd", &len, 0);
    if (at < 0 || len < 24 || !read_at(f, at, b, 24)) return;
    const uint32_t scale = be32(b + (b[0] == 1 ? 20 : 12));
    if (!scale) return;
    at = find_box(f, mdia, mdia_end, "minf", &len, 0);
    if (at >= 0) at = find_box(f, at, at + len, "stbl", &len, 0);
    if (at < 0) return;

    mp4_t *x = calloc(1, sizeof(*x));
    if (!x) return;
    const char *why = NULL;
    if (build_tables(f, at, at + len, x, &why)) {
        x->stts_left = x->stts_n ? x->stts_count[0] : 0;
        for (uint32_t i = 0; i < x->count && t->n < CHAPTERS_MAX; i++) {
            const uint64_t ms = x->t_cur * 1000 / scale;
            uint8_t s[2 + 4 * CHAPTER_TITLE_MAX], u[2 * CHAPTER_TITLE_MAX];
            const uint32_t sz = mp4_sample_size(x, i);
            const int64_t off = mp4_sample_offset(x, i);
            stts_step(x);
            size_t n = sz < sizeof(s) ? sz : sizeof(s);
            if (n < 2 || off > LONG_MAX || !read_at(f, (long)off, s, n)) n = 0;
            /* Two bytes of length; then the text, and boxes about it. */
            size_t l = n ? (size_t)(s[0] << 8 | s[1]) : 0;
            const uint8_t *p = s + 2;
            if (l > n - 2 && n) l = n - 2;
            if (l >= 2 && ((p[0] == 0xFE && p[1] == 0xFF) || (p[0] == 0xFF && p[1] == 0xFE))) {
                l = utf16_to_8(p + 2, l - 2, p[0] == 0xFF, u, sizeof(u));
                p = u;
            }
            chapter_add(t, ms, p, l);
        }
    } else {
        ESP_LOGI(TAG, "chapters: %s", why ? why : "no reason recorded");
    }
    mp4_free(x);
    free(x);
}

/* Nero's: a count, then for each 100 ns units in 64 bits and a title with
 * its length in a byte. Version 1 has four bytes more before the count. */
static void chapters_of_chpl(FILE *f, long moov, long moov_end, chapters_t *t)
{
    long len = 0;
    long at = find_box(f, moov, moov_end, "udta", &len, 0);
    if (at >= 0) at = find_box(f, at, at + len, "chpl", &len, 0);
    uint8_t b[9 + 255];
    if (at < 0 || len < 9 || !read_at(f, at, b, 9)) return;
    const long end = at + len;
    const int n = b[b[0] ? 8 : 4];
    at += b[0] ? 9 : 5;
    for (int i = 0; i < n && at + 9 <= end; i++) {
        if (!read_at(f, at, b, 9)) return;
        const uint64_t ms = be64(b) / 10000;
        const uint8_t l = b[8];
        if (at + 9 + l > end || (l && !read_at(f, at + 9, b, l))) return;
        chapter_add(t, ms, b, l);
        at += 9 + l;
    }
}

chapters_t *mp4_chapters(FILE *f, mp4_t *m)
{
    if (!f || !m || !m->ok) return NULL;
    m->pos = -1;
    const long end = file_size(f);
    long len = 0;
    const long moov = end < 16 ? -1 : find_box(f, 0, end, "moov", &len, 0);
    if (moov < 0) return NULL;
    const long moov_end = moov + len;
    chapters_t *t = big_alloc(sizeof(*t));
    if (!t) return NULL;
    memset(t, 0, sizeof(*t));

    long trak_end = 0;
    const long trak = find_trak(f, moov, moov_end, m->track_id, &trak_end);
    long chap = trak < 0 ? -1 : find_box(f, trak, trak_end, "tref", &len, 0);
    if (chap >= 0) chap = find_box(f, chap, chap + len, "chap", &len, 0);
    for (long i = 0; chap >= 0 && i + 4 <= len && i < 16 && t->n < 2; i += 4) {
        uint8_t b[4];
        long to_end = 0;
        if (!read_at(f, chap + i, b, 4)) break;
        const long to = find_trak(f, moov, moov_end, be32(b), &to_end);
        t->n = 0;
        if (to >= 0) chapters_of_trak(f, to, to_end, t);
    }
    if (t->n < 2) {
        t->n = 0;
        chapters_of_chpl(f, moov, moov_end, t);
    }
    if (t->n < 2) {
        free(t);
        return NULL;
    }
    ESP_LOGI(TAG, "%d chapters", t->n);
    return t;
}

void mp4_free(mp4_t *m)
{
    if (!m) return;
    free(m->size16);
    free(m->size32);
    free(m->chunk_off);
    free(m->chunk_first);
    free(m->stts_count);
    free(m->stts_delta);
    free(m->cookie);
    free(m->opus_head);
    memset(m, 0, sizeof(*m));
}

uint32_t mp4_duration_sec(const mp4_t *m)
{
    if (!m || !m->timescale || !m->duration) return 0;
    return (uint32_t)ROUND_DIV((uint64_t)m->duration, (uint64_t)m->timescale);
}

/* ------------------------------------------------------------------ */
/* Position                                                            */
/* ------------------------------------------------------------------ */

uint32_t mp4_seek_cs(mp4_t *m, uint32_t sec)
{
    if (!m || !m->ok) return 0;

    const uint64_t want = (uint64_t)sec * m->timescale;
    uint64_t t = 0;
    uint32_t idx = 0;

    int e = 0;
    uint32_t left = 0;
    for (e = 0; e < m->stts_n && idx < m->count; e++) {
        const uint64_t span = (uint64_t)m->stts_count[e] * m->stts_delta[e];
        if (m->stts_delta[e] && t + span > want) {
            const uint64_t into = (want - t) / m->stts_delta[e];
            idx += (uint32_t)into;
            t += into * m->stts_delta[e];
            left = m->stts_count[e] - (uint32_t)into;
            break;
        }
        t += span;
        idx += m->stts_count[e];
    }
    if (idx >= m->count) idx = m->count - 1;

    m->cur = idx;
    /* Where the stts walk stands, for the Ogg granule positions; and a
     * new Ogg stream, because the parser behind it is reopened. A seek
     * past the last run leaves the walk at its end, which only the
     * last sample's granule ever reads. */
    m->t_cur = t;
    m->stts_e = e;
    m->stts_left = left;
    m->ogg_hdr_sent = false;
    m->ogg_seq = 0;
    /* The reader is not where the table says any more, so the next read
     * seeks. Without this a seek backwards would be read as a
     * contiguous run and simply carry on from where it was. */
    m->pos = -1;
    return (uint32_t)((t * 100) / m->timescale);
}

/* ------------------------------------------------------------------ */
/* Reading                                                             */
/* ------------------------------------------------------------------ */

#define ADTS_HDR    7

static void adts_header(const mp4_t *m, uint8_t *h, uint32_t payload)
{
    const uint32_t total = payload + ADTS_HDR;
    h[0] = 0xFF;
    h[1] = 0xF1;                                /* MPEG-4, no CRC */
    h[2] = (uint8_t)((m->profile << 6) | (m->sf_index << 2) |
                     ((m->chan_cfg >> 2) & 0x01));
    h[3] = (uint8_t)(((m->chan_cfg & 0x03) << 6) | ((total >> 11) & 0x03));
    h[4] = (uint8_t)((total >> 3) & 0xFF);
    /* Buffer fullness 0x7FF is "variable", which is the truth about a
     * remuxed stream and is also what cbrseek.c reads as a refusal to
     * treat it as CBR. Both are correct: this stream's byte rate is not
     * a line and nothing should pretend it is. */
    h[5] = (uint8_t)(((total & 0x07) << 5) | 0x1F);
    h[6] = 0xFC;
}

/*
 * ONE READ PER CONTIGUOUS RUN, NOT ONE PER SAMPLE.
 *
 * The first version read each sample separately, on the reasoning that
 * a normally-muxed file keeps them in order so the stdio buffer would
 * absorb it. The board says otherwise: a sixty-second track logged 2585
 * reads for 962 KB, held the arbiter for 1545 ms, and produced
 * `decoder_read blocked 959 ms` -- against 43 reads for the same audio
 * as Ogg. Two and a half thousand lease acquisitions is the cost, and
 * it is paid on the decode loop.
 *
 * So the run of samples that will fit in `cap` is measured first, read
 * in one call, and then spread out in place to make room for the
 * headers. The spread is safe in ascending order because each sample's
 * destination is at most 7*N bytes before where it was read to, and
 * every earlier sample moves further back than the one after it.
 */
/* ------------------------------------------------------------------ */
/* Opus, as Ogg pages                                                  */
/* ------------------------------------------------------------------ */

/*
 * Ogg's CRC: polynomial 0x04C11DB7, not reflected, initial value 0, no
 * final xor -- not the zlib CRC, and not esp_rom_crc32_be(), whose
 * conventions differ. Bitwise rather than a 1 KB table: an Opus stream
 * is a few KB a second and flash is the scarcer thing here.
 */
static uint32_t ogg_crc(uint32_t crc, const uint8_t *p, size_t n)
{
    while (n--) {
        crc ^= (uint32_t)*p++ << 24;
        for (int i = 0; i < 8; i++) {
            crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
        }
    }
    return crc;
}

/* A page header for one packet of `len` bytes: 27 fixed, then the
 * lacing values -- 255 for every full 255 bytes, then the remainder,
 * which may be 0 and is what ends the packet on this page. */
static size_t ogg_hdr_bytes(uint32_t len)
{
    return 27 + len / 255 + 1;
}

static void ogg_page_header(uint8_t *h, uint8_t flags, uint64_t granule,
                            uint32_t seq, uint32_t len)
{
    memcpy(h, "OggS", 4);
    h[4] = 0;
    h[5] = flags;
    for (int i = 0; i < 8; i++) h[6 + i] = (uint8_t)(granule >> (8 * i));
    memcpy(h + 14, "mp4o", 4);                  /* serial: any constant */
    for (int i = 0; i < 4; i++) h[18 + i] = (uint8_t)(seq >> (8 * i));
    memset(h + 22, 0, 4);                       /* CRC, filled after */
    const uint32_t segs = len / 255 + 1;
    h[26] = (uint8_t)segs;
    for (uint32_t i = 0; i + 1 < segs; i++) h[27 + i] = 255;
    h[27 + segs - 1] = (uint8_t)(len % 255);
}

static void ogg_page_crc(uint8_t *page, size_t total)
{
    const uint32_t c = ogg_crc(0, page, total);
    for (int i = 0; i < 4; i++) page[22 + i] = (uint8_t)(c >> (8 * i));
}

/* One whole page around `len` bytes at `body`, written at `dst`. */
static size_t ogg_put(uint8_t *dst, uint8_t flags, uint64_t granule,
                      uint32_t seq, const void *body, uint32_t len)
{
    const size_t h = ogg_hdr_bytes(len);
    ogg_page_header(dst, flags, granule, seq, len);
    memcpy(dst + h, body, len);
    ogg_page_crc(dst, h + len);
    return h + len;
}

/* The time at the END of sample `cur`, advancing the stts walk. */
static uint64_t stts_step(mp4_t *m)
{
    while (!m->stts_left && m->stts_e + 1 < m->stts_n) {
        m->stts_e++;
        m->stts_left = m->stts_count[m->stts_e];
    }
    if (m->stts_e < m->stts_n) {
        m->t_cur += m->stts_delta[m->stts_e];
        if (m->stts_left) m->stts_left--;
    }
    return m->t_cur;
}

/*
 * The Opus counterpart to the ADTS loop in mp4_read(): one Ogg page per
 * sample, a contiguous run read in one call and spread out in place.
 * The spread is safe for the reason given there -- every page's header
 * is laid down before the payload that follows it is moved -- with
 * header sizes that vary by packet, which is why they are summed first.
 *
 * The CRC is taken after the move, over the page as it will be read.
 */
static size_t mp4_read_ogg(FILE *f, mp4_t *m, uint8_t *dst, size_t cap)
{
    size_t out = 0;

    if (!m->ogg_hdr_sent) {
        static const uint8_t tags[] = { 'O', 'p', 'u', 's', 'T', 'a', 'g', 's',
                                        3, 0, 0, 0, 'm', 'p', '4',
                                        0, 0, 0, 0 };
        if (ogg_hdr_bytes(m->opus_head_len) + m->opus_head_len +
            ogg_hdr_bytes(sizeof(tags)) + sizeof(tags) > cap) {
            return 0;
        }
        out += ogg_put(dst, 0x02, 0, m->ogg_seq++, m->opus_head, m->opus_head_len);
        out += ogg_put(dst + out, 0x00, 0, m->ogg_seq++, tags, sizeof(tags));
        m->ogg_hdr_sent = true;
    }

    /* Packets over 255 * 254 bytes would need more lacing than one page
     * holds. Opus's own limit is a few KB, so such a sample is damage,
     * skipped like the ADTS path skips an absurd one. */
    while (m->cur < m->count &&
           (!mp4_sample_size(m, m->cur) || mp4_sample_size(m, m->cur) >= 255u * 254u)) {
        m->cur++;
        stts_step(m);
    }
    if (m->cur >= m->count) return out;

    uint32_t n = 0;
    size_t payload = 0, head = 0;
    const int64_t at = mp4_sample_offset(m, m->cur);
    int64_t expect = at;
    while (m->cur + n < m->count) {
        const uint32_t sz = mp4_sample_size(m, m->cur + n);
        if (!sz || sz >= 255u * 254u) break;
        if (mp4_sample_offset(m, m->cur + n) != expect) break;
        const size_t h = ogg_hdr_bytes(sz);
        if (out + head + h + payload + sz > cap) break;
        payload += sz;
        head += h;
        expect += sz;
        n++;
    }
    if (!n) return out;

    if (m->pos != at) {
        if (at > (int64_t)LONG_MAX || fseek(f, (long)at, SEEK_SET) != 0) {
            return out;
        }
        m->pos = at;
    }
    uint8_t *base = dst + out;
    if (storage_io_fread(base + head, payload, f, STORAGE_IO_PLAYBACK) != payload) {
        m->pos = -1;
        return out;
    }
    m->pos += (int64_t)payload;

    size_t src = head, w = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t sz = mp4_sample_size(m, m->cur + i);
        const size_t h = ogg_hdr_bytes(sz);
        const uint64_t end = stts_step(m);
        const uint64_t granule = m->timescale == 48000
            ? end : end * 48000 / m->timescale;
        const uint8_t flags = (m->cur + i + 1 == m->count) ? 0x04 : 0x00;
        /* Payload, then the header in front of it: the header's bytes
         * are all below where the payload came from, so neither write
         * reaches a packet that has not been moved yet. */
        memmove(base + w + h, base + src, sz);
        ogg_page_header(base + w, flags, granule, m->ogg_seq++, sz);
        ogg_page_crc(base + w, h + sz);
        w += h + sz;
        src += sz;
    }
    m->cur += n;
    return out + w;
}

size_t mp4_read(FILE *f, mp4_t *m, uint8_t *dst, size_t cap)
{
    if (!f || !m || !m->ok || !dst) return 0;
    if (m->opus) return mp4_read_ogg(f, m, dst, cap);

    /* Skip anything absurd before measuring, so the run below is made
     * of samples that will actually be emitted. */
    while (m->cur < m->count &&
           (!mp4_sample_size(m, m->cur) || mp4_sample_size(m, m->cur) > 0x20000)) {
        m->cur++;
    }
    if (m->cur >= m->count) return 0;

    /* How many contiguous samples fit, headers included. */
    uint32_t n = 0;
    size_t payload = 0;
    const int64_t at = mp4_sample_offset(m, m->cur);
    int64_t expect = at;
    while (m->cur + n < m->count) {
        const uint32_t sz = mp4_sample_size(m, m->cur + n);
        if (!sz || sz > 0x20000) break;
        if (mp4_sample_offset(m, m->cur + n) != expect) break;         /* a gap */
        if (payload + sz + (size_t)(n + 1) * ADTS_HDR > cap) break;
        payload += sz;
        expect += sz;
        n++;
    }
    if (!n) return 0;

    if (m->pos != at) {
        /* Not storage_io_read_at(): the read that follows is a whole
         * contiguous run and is done separately. The range check is the
         * same one, and for the same reason -- a truncated offset reads
         * the wrong bytes and calls them audio. */
        if (at > (int64_t)LONG_MAX || fseek(f, (long)at, SEEK_SET) != 0) {
            return 0;
        }
        m->pos = at;
    }

    /* Read the whole run into the tail of the output, where the headers
     * are not yet in the way. */
    const size_t head = (size_t)n * ADTS_HDR;
    if (storage_io_fread(dst + head, payload, f, STORAGE_IO_PLAYBACK)
            != payload) {
        m->pos = -1;
        return 0;
    }
    m->pos += (int64_t)payload;

    size_t src = head, out = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t sz = mp4_sample_size(m, m->cur + i);
        adts_header(m, dst + out, sz);
        memmove(dst + out + ADTS_HDR, dst + src, sz);
        out += ADTS_HDR + sz;
        src += sz;
    }
    m->cur += n;
    return out;
}

size_t mp4_read_raw(FILE *f, mp4_t *m, uint8_t *dst, size_t cap)
{
    if (!f || !m || !m->ok || !dst) return 0;
    while (m->cur < m->count &&
           (!mp4_sample_size(m, m->cur) || mp4_sample_size(m, m->cur) > 0x20000)) {
        m->cur++;
    }
    if (m->cur >= m->count) return 0;

    uint32_t n = 0;
    size_t bytes = 0;
    const int64_t at = mp4_sample_offset(m, m->cur);
    int64_t expect = at;
    while (m->cur + n < m->count) {
        const uint32_t sz = mp4_sample_size(m, m->cur + n);
        if (!sz || sz > 0x20000) break;
        if (mp4_sample_offset(m, m->cur + n) != expect) break;
        if (bytes + sz > cap) break;
        bytes += sz;
        expect += sz;
        n++;
    }
    if (!n) return 0;

    if (m->pos != at) {
        if (at > (int64_t)LONG_MAX || fseek(f, (long)at, SEEK_SET) != 0) return 0;
        m->pos = at;
    }
    if (storage_io_fread(dst, bytes, f, STORAGE_IO_PLAYBACK) != bytes) {
        m->pos = -1;
        return 0;
    }
    m->pos += (int64_t)bytes;
    m->cur += n;
    return bytes;
}

uint32_t mp4_read_frame(FILE *f, mp4_t *m, uint8_t *dst, size_t cap)
{
    if (!f || !m || !m->ok || !dst) return 0;
    if (m->cur >= m->count) return 0;

    const uint32_t sz = mp4_sample_size(m, m->cur);
    if (!sz || sz > cap) {
        /* Not a short read: a sample that does not fit is a buffer
         * sized from a table that disagrees with this one, and handing
         * over half a frame to a frame decoder is worse than stopping. */
        if (sz > cap) {
            ESP_LOGE(TAG, "sample %" PRIu32 " is %" PRIu32 " B, buffer is %u",
                     m->cur, sz, (unsigned)cap);
        }
        return 0;
    }

    const long off = (long)mp4_sample_offset(m, m->cur);
    if (m->pos != off && fseek(f, off, SEEK_SET) != 0) return 0;
    if (storage_io_fread(dst, sz, f, STORAGE_IO_PLAYBACK) != sz) {
        m->pos = -1;
        return 0;
    }

    m->pos = off + (long)sz;
    m->cur++;
    return sz;
}
