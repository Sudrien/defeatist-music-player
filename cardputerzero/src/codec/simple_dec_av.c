/*
 * simple_dec_av.c -- esp_audio_simple_dec_*() on libavcodec, so that
 * ../m5tab5/main/decoder.c runs here as it is, its seeking included.
 *
 * libavcodec decodes; the framing is here. libavformat is not used,
 * because it pulls from a file and this interface is pushed: decoder.c
 * owns the file, and after a seek it sends a header it made itself and
 * then bytes from the middle.
 *
 * WHAT THE CALLER RELIES ON
 *
 *  - decoder.c reads `consumed == len` at the end of the file as "that
 *    was all", without asking again. So while anything is still to come
 *    out, the last byte of the input is reported as not consumed, even
 *    when it has been taken (`last_taken`).
 *  - Output larger than the buffer is given over several calls, so
 *    BUFF_NOT_ENOUGH is only for a buffer smaller than one frame of PCM.
 *  - 24-bit PCM is packed, three bytes a sample. Nothing but a WAV says
 *    32, since decoder.c can only tell what 32 means from a WAV header.
 *
 * Not here: ESP_AUDIO_SIMPLE_DEC_TYPE_M4A, the parser that decoder.c
 * falls back to when mp4seek.c cannot map an MP4 -- a fragmented one.
 *
 * SPDX-License-Identifier: MIT
 */
#include "esp_audio_simple_dec.h"
#include "esp_alac_dec.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/log.h>

#include "esp_log.h"
#include "simple_dec_av.h"
#include "tsdemux.h"

static const char *TAG = "simple_dec";

/* Packets in a row that decode to nothing but errors before the stream
 * is given up on. A seek can cost one or two. */
#define BAD_PACKETS_MAX 64

/* An Ogg packet larger than this is not audio and not a cover. */
#define OGG_PACKET_MAX  (64u * 1024 * 1024)

typedef struct {
    uint8_t *p;
    size_t n, cap;
} buf_t;

typedef struct {
    esp_audio_simple_dec_type_t type;
    bool frame_mode;

    buf_t in;                   /* taken and not yet parsed */
    size_t in_pos;
    uint64_t skip;              /* input to drop: metadata nobody here reads */
    bool last_taken;            /* see the top of the file */
    bool flushed;

    AVCodecContext *c;
    AVCodecParserContext *parser;
    AVPacket *pkt;
    AVFrame *fr;
    int bad;

    buf_t out;                  /* PCM, interleaved */
    size_t out_pos;
    uint32_t rate;
    uint32_t ch;
    uint32_t bits;              /* as get_info() says it */

    bool header_done;           /* FLAC, WAV */

    struct {
        bool riff;              /* its header has been read */
        uint16_t tag;
        uint16_t bits;
        uint16_t align;
        uint64_t left;          /* of the data chunk */
    } wav;

    struct {
        bool have;
        uint32_t serial;
        enum { OGG_VORBIS, OGG_OPUS, OGG_FLAC } codec;
        int headers;            /* header packets still to come; -1: FLAC, by content */
        buf_t part;             /* a packet being put together */
        bool in_part;
        buf_t ident;            /* Vorbis' first header, until its third */
        uint32_t pre_skip;
        bool pos_known;
        int64_t pos;            /* granule at the end of the last page */
        bool ended;
    } ogg;
    simple_dec_av_comments_t comments;  /* a station's Ogg: simple_dec_av.h */
    void *comments_ctx;

    tsdemux_t ts;
    buf_t es;                   /* what the transport stream carried */
} dec_t;

/* ------------------------------------------------------------------ */

static bool buf_add(buf_t *b, const void *src, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->n + n) cap *= 2;
        uint8_t *p = realloc(b->p, cap);
        if (!p) return false;
        b->p = p;
        b->cap = cap;
    }
    if (src && n) memcpy(b->p + b->n, src, n);
    b->n += n;
    return true;
}

static void buf_free(buf_t *b)
{
    free(b->p);
    memset(b, 0, sizeof *b);
}

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static const uint8_t *in_at(const dec_t *d) { return d->in.p + d->in_pos; }
static size_t in_left(const dec_t *d) { return d->in.n - d->in_pos; }

static size_t frame_bytes(const dec_t *d) { return (size_t)d->ch * (d->bits / 8); }

/* ------------------------------------------------------------------ */
/* libavcodec                                                          */
/* ------------------------------------------------------------------ */

static esp_audio_err_t av_open(dec_t *d, enum AVCodecID id, const uint8_t *extra,
                               size_t extra_n, int rate, int ch, bool parse)
{
    const AVCodec *codec = avcodec_find_decoder(id);
    if (!codec) {
        ESP_LOGE(TAG, "this libavcodec has no %s decoder", avcodec_get_name(id));
        return ESP_AUDIO_ERR_NOT_SUPPORT;
    }
    d->c = avcodec_alloc_context3(codec);
    d->pkt = av_packet_alloc();
    d->fr = av_frame_alloc();
    if (!d->c || !d->pkt || !d->fr) return ESP_AUDIO_ERR_MEM_LACK;
    if (extra_n) {
        d->c->extradata = av_mallocz(extra_n + AV_INPUT_BUFFER_PADDING_SIZE);
        if (!d->c->extradata) return ESP_AUDIO_ERR_MEM_LACK;
        memcpy(d->c->extradata, extra, extra_n);
        d->c->extradata_size = (int)extra_n;
    }
    if (rate) d->c->sample_rate = rate;
    if (ch) av_channel_layout_default(&d->c->ch_layout, ch);
    d->c->thread_count = 1;     /* audio: more threads only add delay */
    if (avcodec_open2(d->c, codec, NULL) < 0) {
        ESP_LOGE(TAG, "libavcodec would not open its %s decoder", avcodec_get_name(id));
        return ESP_AUDIO_ERR_NOT_SUPPORT;
    }
    if (parse && !(d->parser = av_parser_init(id))) {
        ESP_LOGE(TAG, "this libavcodec has no %s parser", avcodec_get_name(id));
        return ESP_AUDIO_ERR_NOT_SUPPORT;
    }
    return ESP_AUDIO_ERR_OK;
}

static int16_t f_to_16(float v)
{
    v *= 32768.0f;
    if (!(v > -32768.0f)) return -32768;        /* and NaN */
    if (v >= 32767.0f) return 32767;
    return (int16_t)lrintf(v);
}

/* The decoded frame onto the end of `out`. */
static esp_audio_err_t take_frame(dec_t *d)
{
    const AVFrame *f = d->fr;
    const int ch = f->ch_layout.nb_channels;
    const enum AVSampleFormat fmt = av_get_packed_sample_fmt(f->format);
    const bool planar = av_sample_fmt_is_planar(f->format);
    if (ch < 1 || ch > 255 || f->nb_samples < 0) return ESP_AUDIO_ERR_FAIL;

    /* 32 from libavcodec is 17 to 32 bits at the top of the word. */
    const uint32_t bits = fmt == AV_SAMPLE_FMT_S32 ? 24 : 16;
    if (d->out.n && (bits != d->bits || (uint32_t)ch != d->ch)) {
        ESP_LOGE(TAG, "the format changed inside a packet");
        return ESP_AUDIO_ERR_FAIL;
    }
    d->rate = (uint32_t)f->sample_rate;
    d->ch = (uint32_t)ch;
    d->bits = bits;

    const size_t count = (size_t)f->nb_samples * (size_t)ch;
    const size_t at = d->out.n;
    if (!buf_add(&d->out, NULL, count * (bits / 8))) return ESP_AUDIO_ERR_MEM_LACK;
    uint8_t *o = d->out.p + at;

    for (size_t i = 0; i < count; i++) {
        const uint8_t *src = planar ? f->extended_data[i % (size_t)ch] : f->extended_data[0];
        const size_t k = planar ? i / (size_t)ch : i;
        if (fmt == AV_SAMPLE_FMT_S32) {
            const int32_t v = ((const int32_t *)src)[k];
            *o++ = (uint8_t)(v >> 8);
            *o++ = (uint8_t)(v >> 16);
            *o++ = (uint8_t)(v >> 24);
            continue;
        }
        int16_t v;
        switch (fmt) {
        case AV_SAMPLE_FMT_S16: v = ((const int16_t *)src)[k]; break;
        case AV_SAMPLE_FMT_FLT: v = f_to_16(((const float *)src)[k]); break;
        default:
            ESP_LOGE(TAG, "libavcodec gave %s samples", av_get_sample_fmt_name(f->format));
            return ESP_AUDIO_ERR_FAIL;
        }
        memcpy(o, &v, sizeof v);
        o += sizeof v;
    }
    return ESP_AUDIO_ERR_OK;
}

/* One packet through the decoder; NULL drains it. A packet that will not
 * decode is dropped, until BAD_PACKETS_MAX in a row. */
static esp_audio_err_t decode(dec_t *d, const uint8_t *p, size_t n)
{
    if (!d->c) return ESP_AUDIO_ERR_OK;
    int r;
    if (p) {
        if (n > INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE) return ESP_AUDIO_ERR_FAIL;
        /* Copied: libavcodec reads past the end, into zeros it asks for. */
        if (av_new_packet(d->pkt, (int)n) < 0) return ESP_AUDIO_ERR_MEM_LACK;
        memcpy(d->pkt->data, p, n);
        r = avcodec_send_packet(d->c, d->pkt);
        av_packet_unref(d->pkt);
    } else {
        r = avcodec_send_packet(d->c, NULL);
    }
    while (r >= 0 && (r = avcodec_receive_frame(d->c, d->fr)) >= 0) {
        const esp_audio_err_t e = take_frame(d);
        av_frame_unref(d->fr);
        if (e != ESP_AUDIO_ERR_OK) return e;
        d->bad = 0;
    }
    if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return ESP_AUDIO_ERR_OK;
    if (r == AVERROR(ENOMEM)) return ESP_AUDIO_ERR_MEM_LACK;
    if (++d->bad >= BAD_PACKETS_MAX) {
        ESP_LOGE(TAG, "%d packets in a row would not decode", d->bad);
        return ESP_AUDIO_ERR_FAIL;
    }
    ESP_LOGW(TAG, "a packet of %u B would not decode; skipped", (unsigned)n);
    return ESP_AUDIO_ERR_OK;
}

/*
 * A run of self-framing frames -- ADTS, FLAC, MPEG audio -- through
 * libavcodec's parser, until one packet has given PCM or the input is
 * gone. `*used` is how much of it went. n 0 flushes the parser.
 */
static esp_audio_err_t parse(dec_t *d, const uint8_t *p, size_t n, size_t *used)
{
    *used = 0;
    do {
        uint8_t *pkt = NULL;
        int pkt_n = 0;
        const size_t left = n - *used;
        const int r = av_parser_parse2(d->parser, d->c, &pkt, &pkt_n,
                                       left ? p + *used : NULL,
                                       left > INT_MAX ? INT_MAX : (int)left,
                                       AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        if (r < 0) return ESP_AUDIO_ERR_FAIL;
        *used += (size_t)r;
        if (pkt_n > 0) {
            const esp_audio_err_t e = decode(d, pkt, (size_t)pkt_n);
            if (e != ESP_AUDIO_ERR_OK) return e;
        } else if (!left || !r) {
            break;
        }
        /* Not again with nothing left, unless flushing: to the parser an
         * empty buffer is the end of the stream. */
    } while (!d->out.n && (!n || *used < n));
    return ESP_AUDIO_ERR_OK;
}

/* ------------------------------------------------------------------ */
/* FLAC: "fLaC", metadata blocks, frames                                */
/* ------------------------------------------------------------------ */

#define FLAC_STREAMINFO 34

static esp_audio_err_t flac_step(dec_t *d)
{
    while (!d->header_done) {
        const size_t n = in_left(d);
        const uint8_t *p = in_at(d);
        if (!d->c) {
            /* The magic, and STREAMINFO, which is always the first block. */
            if (n < 8 + FLAC_STREAMINFO) return ESP_AUDIO_ERR_OK;
            if (memcmp(p, "fLaC", 4) != 0 || (p[4] & 0x7f) != 0 ||
                (be32(p + 4) & 0xffffff) != FLAC_STREAMINFO) {
                ESP_LOGE(TAG, "not a FLAC");
                return ESP_AUDIO_ERR_FAIL;
            }
            const esp_audio_err_t e = av_open(d, AV_CODEC_ID_FLAC, p + 8,
                                              FLAC_STREAMINFO, 0, 0, true);
            if (e != ESP_AUDIO_ERR_OK) return e;
            d->header_done = p[4] & 0x80;
            d->in_pos += 8 + FLAC_STREAMINFO;
            continue;
        }
        if (n < 4) return ESP_AUDIO_ERR_OK;
        d->header_done = p[0] & 0x80;
        d->skip = be32(p) & 0xffffff;
        d->in_pos += 4;
        const size_t now = d->skip < n - 4 ? (size_t)d->skip : n - 4;
        d->in_pos += now;
        d->skip -= now;
        if (d->skip) return ESP_AUDIO_ERR_OK;
    }
    if (!in_left(d)) return ESP_AUDIO_ERR_OK;
    size_t used;
    const esp_audio_err_t e = parse(d, in_at(d), in_left(d), &used);
    d->in_pos += used;
    return e;
}

static esp_audio_err_t adts_step(dec_t *d)
{
    if (!d->c) {
        const esp_audio_err_t e = av_open(d, AV_CODEC_ID_AAC, NULL, 0, 0, 0, true);
        if (e != ESP_AUDIO_ERR_OK) return e;
    }
    if (!in_left(d)) return ESP_AUDIO_ERR_OK;
    size_t used;
    const esp_audio_err_t e = parse(d, in_at(d), in_left(d), &used);
    d->in_pos += used;
    return e;
}

/* ------------------------------------------------------------------ */
/* WAV: integer PCM, and float for the caller to fold                   */
/* ------------------------------------------------------------------ */

static esp_audio_err_t wav_step(dec_t *d)
{
    if (!d->wav.riff) {
        if (in_left(d) < 12) return ESP_AUDIO_ERR_OK;
        const uint8_t *p = in_at(d);
        if ((memcmp(p, "RIFF", 4) != 0 && memcmp(p, "RF64", 4) != 0) ||
            memcmp(p + 8, "WAVE", 4) != 0) {
            ESP_LOGE(TAG, "not a WAV");
            return ESP_AUDIO_ERR_FAIL;
        }
        d->in_pos += 12;
        d->wav.riff = true;
    }
    while (!d->header_done) {
        const size_t n = in_left(d);
        const uint8_t *p = in_at(d);
        if (n < 8) return ESP_AUDIO_ERR_OK;
        const uint32_t size = le32(p + 4);
        if (memcmp(p, "data", 4) == 0) {
            if (!d->wav.align) {
                ESP_LOGE(TAG, "WAV: no format before the data");
                return ESP_AUDIO_ERR_FAIL;
            }
            /* 0 and all ones are a writer that never came back to fill
             * it in, or RF64: the data is the rest of the file. */
            d->wav.left = size && size != 0xffffffffu ? size : UINT64_MAX;
            d->in_pos += 8;
            d->header_done = true;
            break;
        }
        if (memcmp(p, "fmt ", 4) == 0) {
            if (size < 16 || size > 4096) return ESP_AUDIO_ERR_FAIL;
            if (n < 8 + (size_t)size) return ESP_AUDIO_ERR_OK;
            p += 8;
            d->wav.tag = (uint16_t)le16(p);
            d->ch = le16(p + 2);
            d->rate = le32(p + 4);
            d->wav.align = (uint16_t)le16(p + 12);
            d->wav.bits = (uint16_t)le16(p + 14);
            if (d->wav.tag == 0xfffe && size >= 26) d->wav.tag = (uint16_t)le16(p + 24);
            const uint32_t b = d->wav.bits;
            if (!((d->wav.tag == 1 && (b == 8 || b == 16 || b == 24 || b == 32)) ||
                  (d->wav.tag == 3 && b == 32)) ||
                !d->ch || d->ch > 255 || !d->rate || d->wav.align != d->ch * b / 8) {
                ESP_LOGE(TAG, "WAV: format %u at %u bits, %u channels, is not played",
                         (unsigned)d->wav.tag, (unsigned)b, (unsigned)d->ch);
                return ESP_AUDIO_ERR_NOT_SUPPORT;
            }
            d->bits = b == 8 ? 16 : b;
        }
        const uint64_t whole = (uint64_t)size + (size & 1);
        d->in_pos += 8;
        const size_t now = whole < n - 8 ? (size_t)whole : n - 8;
        d->in_pos += now;
        d->skip = whole - now;
        if (d->skip) return ESP_AUDIO_ERR_OK;
    }
    size_t n = in_left(d);
    if (n > d->wav.left) n = (size_t)d->wav.left;
    n -= n % d->wav.align;
    if (d->wav.left < d->wav.align) {       /* the chunks after it */
        d->in_pos = d->in.n;
        return ESP_AUDIO_ERR_OK;
    }
    if (d->wav.bits == 8) {
        if (!buf_add(&d->out, NULL, n * 2)) return ESP_AUDIO_ERR_MEM_LACK;
        for (size_t i = 0; i < n; i++) {
            const int16_t v = (int16_t)((in_at(d)[i] - 128) * 256);
            memcpy(d->out.p + i * 2, &v, 2);
        }
    } else if (!buf_add(&d->out, in_at(d), n)) {
        return ESP_AUDIO_ERR_MEM_LACK;
    }
    d->in_pos += n;
    d->wav.left -= n;
    return ESP_AUDIO_ERR_OK;
}

/* ------------------------------------------------------------------ */
/* Ogg                                                                  */
/* ------------------------------------------------------------------ */

/* Vorbis' first and third headers as libavcodec wants them: a count less
 * one, the sizes but the last in 255s, the headers. The comments between
 * are sent empty -- it does not read them, and a cover can make them
 * megabytes. */
static esp_audio_err_t vorbis_open(dec_t *d, const uint8_t *setup, size_t n)
{
    buf_t x = {0};
    const uint8_t two = 2, zero = 0, ident = (uint8_t)d->ogg.ident.n;
    const bool ok = buf_add(&x, &two, 1) && buf_add(&x, &ident, 1) &&
                    buf_add(&x, &zero, 1) &&
                    buf_add(&x, d->ogg.ident.p, d->ogg.ident.n) &&
                    buf_add(&x, setup, n);
    const esp_audio_err_t e = ok ? av_open(d, AV_CODEC_ID_VORBIS, x.p, x.n, 0, 0, false)
                                 : ESP_AUDIO_ERR_MEM_LACK;
    buf_free(&x);
    return e;
}

static esp_audio_err_t ogg_packet(dec_t *d, const uint8_t *p, size_t n)
{
    if (!n) return ESP_AUDIO_ERR_OK;
    switch (d->ogg.codec) {
    case OGG_VORBIS:
        if (!d->ogg.headers) return decode(d, p, n);
        if (--d->ogg.headers == 2) {
            return n < 255 && buf_add(&d->ogg.ident, p, n) ? ESP_AUDIO_ERR_OK
                                                          : ESP_AUDIO_ERR_FAIL;
        }
        if (d->ogg.headers && d->comments && n > 7) d->comments(p + 7, n - 7, d->comments_ctx);
        return d->ogg.headers ? ESP_AUDIO_ERR_OK : vorbis_open(d, p, n);
    case OGG_OPUS:
        if (!d->ogg.headers) return decode(d, p, n);
        if (--d->ogg.headers) {
            if (n < 19) return ESP_AUDIO_ERR_FAIL;
            d->ogg.pre_skip = le16(p + 10);
            return av_open(d, AV_CODEC_ID_OPUS, p, n, 48000, p[9], false);
        }
        if (d->comments && n > 8) d->comments(p + 8, n - 8, d->comments_ctx);
        return ESP_AUDIO_ERR_OK;
    case OGG_FLAC:
        if (!d->c) {
            if (n < 17 + FLAC_STREAMINFO) return ESP_AUDIO_ERR_FAIL;
            return av_open(d, AV_CODEC_ID_FLAC, p + 17, FLAC_STREAMINFO, 0, 0, false);
        }
        if (d->comments && n > 4 && (p[0] & 0x7f) == 4) d->comments(p + 4, n - 4, d->comments_ctx);
        return p[0] == 0xff ? decode(d, p, n) : ESP_AUDIO_ERR_OK;
    }
    return ESP_AUDIO_ERR_FAIL;
}

static void drop_front(dec_t *d, int64_t frames)
{
    const size_t n = (size_t)frames * frame_bytes(d);
    memmove(d->out.p, d->out.p + n, d->out.n - n);
    d->out.n -= n;
}

/*
 * A page's granule against what it decoded to: the sample position at
 * its end. It is how Opus' pre-skip is told from a seek into the middle
 * (a page that starts at 0), and how a file says where its last packet
 * stops being music.
 */
static void ogg_trim(dec_t *d, int64_t granule, bool eos)
{
    if (granule < 0 || !d->c || !d->out.n) return;
    int64_t n = (int64_t)(d->out.n / frame_bytes(d));
    const bool first = !d->ogg.pos_known;
    int64_t start = d->ogg.pos;
    if (first) {
        start = granule - n;
        if (start < 0) {
            /* More than the page says there is. One page for the whole
             * file: the end is surplus. Otherwise it is the start. */
            if (!eos) {
                drop_front(d, -start);
                n += start;
            }
            start = 0;
        }
    }
    if (eos && start + n > granule) {
        const int64_t keep = granule > start ? granule - start : 0;
        d->out.n = (size_t)keep * frame_bytes(d);
        n = keep;
    }
    if (first && start < (int64_t)d->ogg.pre_skip) {
        const int64_t skip = (int64_t)d->ogg.pre_skip - start;
        drop_front(d, skip < n ? skip : n);
        /* The rest of it, if the page was shorter, is the next page's. */
        if (skip > n) {
            d->ogg.pos = granule;
            return;
        }
    }
    d->ogg.pos_known = true;
    d->ogg.pos = granule;
}

/* Ready for the next stream in a chain. */
static void ogg_again(dec_t *d)
{
    avcodec_free_context(&d->c);
    av_packet_free(&d->pkt);
    av_frame_free(&d->fr);
    buf_free(&d->ogg.part);
    buf_free(&d->ogg.ident);
    memset(&d->ogg, 0, sizeof d->ogg);
}

/* One page. */
static esp_audio_err_t ogg_step(dec_t *d)
{
    if (d->ogg.ended && d->comments) ogg_again(d);
    if (d->ogg.ended) {                 /* a chained stream: not played */
        d->in_pos = d->in.n;
        return ESP_AUDIO_ERR_OK;
    }
    for (;;) {
        /* To the next "OggS". */
        while (in_left(d) >= 4 && memcmp(in_at(d), "OggS", 4) != 0) d->in_pos++;
        const size_t n = in_left(d);
        const uint8_t *p = in_at(d);
        if (n < 27 || n < 27u + p[26]) return ESP_AUDIO_ERR_OK;
        const uint8_t *lace = p + 27;
        const int segs = p[26];
        size_t body = 0;
        for (int i = 0; i < segs; i++) body += lace[i];
        const size_t whole = 27u + (size_t)segs + body;
        if (n < whole) return ESP_AUDIO_ERR_OK;

        const uint8_t flags = p[5];
        const uint32_t serial = le32(p + 14);
        const int64_t granule = (int64_t)((uint64_t)le32(p + 6) | (uint64_t)le32(p + 10) << 32);
        const uint8_t *q = lace + segs;
        d->in_pos += whole;

        if (d->ogg.have && d->comments && serial != d->ogg.serial && (flags & 2)) ogg_again(d);
        if (!d->ogg.have) {
            if (!(flags & 2)) continue;
            if (body >= 30 && memcmp(q, "\x01vorbis", 7) == 0) {
                d->ogg.codec = OGG_VORBIS;
                d->ogg.headers = 3;
            } else if (body >= 19 && memcmp(q, "OpusHead", 8) == 0) {
                d->ogg.codec = OGG_OPUS;
                d->ogg.headers = 2;
            } else if (body >= 17 + FLAC_STREAMINFO && memcmp(q, "\x7f" "FLAC", 5) == 0) {
                d->ogg.codec = OGG_FLAC;
            } else {
                continue;
            }
            d->ogg.have = true;
            d->ogg.serial = serial;
        }
        if (serial != d->ogg.serial) continue;

        /* A page that goes on with a packet whose start was not seen (a
         * seek) loses that packet; one that does not go on with a packet
         * that was started loses the start. */
        bool lost = (flags & 1) && !d->ogg.in_part;
        if (!(flags & 1)) d->ogg.part.n = 0;
        d->ogg.in_part = false;

        for (int i = 0; i < segs; ) {
            size_t run = 0;
            int l;
            do { l = lace[i++]; run += (size_t)l; } while (l == 255 && i < segs);
            const bool ends = l < 255;
            if (!lost) {
                if (d->ogg.part.n + run > OGG_PACKET_MAX) return ESP_AUDIO_ERR_FAIL;
                if (!buf_add(&d->ogg.part, q, run)) return ESP_AUDIO_ERR_MEM_LACK;
            }
            q += run;
            if (!ends) {
                d->ogg.in_part = !lost;
                break;
            }
            if (!lost) {
                const esp_audio_err_t e = ogg_packet(d, d->ogg.part.p, d->ogg.part.n);
                if (e != ESP_AUDIO_ERR_OK) return e;
            }
            d->ogg.part.n = 0;
            lost = false;
        }
        ogg_trim(d, granule, flags & 4);
        if (flags & 4) d->ogg.ended = true;
        if (d->out.n || d->ogg.ended) return ESP_AUDIO_ERR_OK;
    }
}

/* ------------------------------------------------------------------ */
/* MPEG transport stream, through the player's own demuxer              */
/* ------------------------------------------------------------------ */

static esp_audio_err_t ts_step(dec_t *d)
{
    const size_t n = in_left(d);
    if (n) {
        const size_t at = d->es.n;
        if (!buf_add(&d->es, NULL, n + TSDEMUX_OUT_SLACK)) return ESP_AUDIO_ERR_MEM_LACK;
        const size_t got = tsdemux_feed(&d->ts, in_at(d), n, d->es.p + at);
        d->es.n = at + got;
        d->in_pos += n;
        if (d->ts.err != TSDEMUX_OK) {
            ESP_LOGE(TAG, "%s", tsdemux_err_name(d->ts.err));
            return ESP_AUDIO_ERR_NOT_SUPPORT;
        }
    }
    if (!d->es.n) return ESP_AUDIO_ERR_OK;
    if (!d->c) {
        const esp_audio_err_t e = av_open(d, d->ts.audio == TSDEMUX_MP3 ? AV_CODEC_ID_MP3
                                                                        : AV_CODEC_ID_AAC,
                                          NULL, 0, 0, 0, true);
        if (e != ESP_AUDIO_ERR_OK) return e;
    }
    size_t used;
    const esp_audio_err_t e = parse(d, d->es.p, d->es.n, &used);
    memmove(d->es.p, d->es.p + used, d->es.n - used);
    d->es.n -= used;
    return e;
}

/* ------------------------------------------------------------------ */

/* Forward by at least one packet, if there is the input for it. */
static esp_audio_err_t step(dec_t *d)
{
    if (d->skip) {
        const size_t now = d->skip < in_left(d) ? (size_t)d->skip : in_left(d);
        d->in_pos += now;
        d->skip -= now;
        if (d->skip) return ESP_AUDIO_ERR_OK;
    }
    switch (d->type) {
    case ESP_AUDIO_SIMPLE_DEC_TYPE_AAC:  return adts_step(d);
    case ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC: return flac_step(d);
    case ESP_AUDIO_SIMPLE_DEC_TYPE_WAV:  return wav_step(d);
    case ESP_AUDIO_SIMPLE_DEC_TYPE_OGG:  return ogg_step(d);
    case ESP_AUDIO_SIMPLE_DEC_TYPE_TS:   return ts_step(d);
    case ESP_AUDIO_SIMPLE_DEC_TYPE_ALAC: {
        const size_t n = in_left(d);
        const uint8_t *p = in_at(d);
        d->in_pos += n;
        return n ? decode(d, p, n) : ESP_AUDIO_ERR_OK;
    }
    default: return ESP_AUDIO_ERR_NOT_SUPPORT;
    }
}

/*
 * Ready for a stream again, after the end of one. decoder.c seeks in an
 * MP4's AAC without reopening, since what follows is frames like any
 * others -- and a track that has played out can still be dragged back.
 */
static esp_audio_err_t restart(dec_t *d)
{
    d->in.n = d->in_pos = 0;
    d->es.n = 0;
    d->last_taken = d->flushed = false;
    if (d->c) avcodec_flush_buffers(d->c);
    if (d->parser) {
        av_parser_close(d->parser);
        d->parser = av_parser_init(d->c->codec_id);
        if (!d->parser) return ESP_AUDIO_ERR_MEM_LACK;
    }
    return ESP_AUDIO_ERR_OK;
}

/* Until there is PCM or nothing more can be made of the input. */
static esp_audio_err_t run(dec_t *d)
{
    while (!d->out.n) {
        const size_t in_was = in_left(d), es_was = d->es.n;
        const esp_audio_err_t e = step(d);
        if (e != ESP_AUDIO_ERR_OK) return e;
        if (in_left(d) == in_was && d->es.n == es_was) break;
    }
    if (d->in_pos) {
        memmove(d->in.p, d->in.p + d->in_pos, in_left(d));
        d->in.n -= d->in_pos;
        d->in_pos = 0;
    }
    return ESP_AUDIO_ERR_OK;
}

esp_audio_err_t esp_audio_dec_register_default(void) { return ESP_AUDIO_ERR_OK; }

esp_audio_err_t esp_audio_simple_dec_register_default(void)
{
    /* A bad packet is counted and logged here. */
    av_log_set_level(AV_LOG_QUIET);
    return ESP_AUDIO_ERR_OK;
}

static _Thread_local simple_dec_av_comments_t s_comments;
static _Thread_local void *s_comments_ctx;

void simple_dec_av_live(simple_dec_av_comments_t comments, void *ctx)
{
    s_comments = comments;
    s_comments_ctx = ctx;
}

#define ALAC_CONFIG 24

static esp_audio_err_t alac_open(dec_t *d, const esp_audio_simple_dec_cfg_t *cfg)
{
    const esp_alac_dec_cfg_t *a = cfg->dec_cfg;
    if (!a || cfg->cfg_size < (int)sizeof *a || !a->codec_spec_info) return ESP_AUDIO_ERR_NOT_SUPPORT;
    const uint8_t *p = a->codec_spec_info;
    uint32_t n = a->spec_info_len;
    if (n >= 12 + ALAC_CONFIG && memcmp(p + 4, "alac", 4) == 0) {
        p += 12;
        n -= 12;
    }
    if (n < ALAC_CONFIG) return ESP_AUDIO_ERR_NOT_SUPPORT;
    /* libavcodec wants the atom: size, "alac", version, config. */
    uint8_t x[12 + ALAC_CONFIG] = { 0, 0, 0, sizeof x, 'a', 'l', 'a', 'c' };
    memcpy(x + 12, p, ALAC_CONFIG);
    return av_open(d, AV_CODEC_ID_ALAC, x, sizeof x, (int)be32(p + 20), p[9], false);
}

esp_audio_err_t esp_audio_simple_dec_open(esp_audio_simple_dec_cfg_t *cfg,
                                          esp_audio_simple_dec_handle_t *dec)
{
    if (!cfg || !dec) return ESP_AUDIO_ERR_FAIL;
    *dec = NULL;
    const bool alac = cfg->dec_type == ESP_AUDIO_SIMPLE_DEC_TYPE_ALAC;
    if (cfg->dec_type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE ||
        cfg->dec_type == ESP_AUDIO_SIMPLE_DEC_TYPE_M4A || alac != cfg->use_frame_dec) {
        return ESP_AUDIO_ERR_NOT_SUPPORT;
    }
    dec_t *d = calloc(1, sizeof *d);
    if (!d) return ESP_AUDIO_ERR_MEM_LACK;
    d->type = cfg->dec_type;
    d->frame_mode = cfg->use_frame_dec;
    d->comments = s_comments;
    d->comments_ctx = s_comments_ctx;
    tsdemux_init(&d->ts);
    if (alac) {
        const esp_audio_err_t e = alac_open(d, cfg);
        if (e != ESP_AUDIO_ERR_OK) {
            esp_audio_simple_dec_close(d);
            return e;
        }
    }
    *dec = d;
    return ESP_AUDIO_ERR_OK;
}

esp_audio_err_t esp_audio_simple_dec_process(esp_audio_simple_dec_handle_t dec,
                                             esp_audio_simple_dec_raw_t *raw,
                                             esp_audio_simple_dec_out_t *frame)
{
    dec_t *d = dec;
    raw->consumed = 0;
    frame->decoded_size = 0;
    frame->needed_size = 0;
    if (!d) return ESP_AUDIO_ERR_FAIL;

    if (d->out_pos >= d->out.n) {
        d->out.n = d->out_pos = 0;
        if (d->last_taken && !raw->eos) {
            const esp_audio_err_t e = restart(d);
            if (e != ESP_AUDIO_ERR_OK) return e;
        }

        /* A station's is used up before more is taken, so that what has
         * been read is what is about to be heard. */
        if (d->comments && in_left(d)) {
            const esp_audio_err_t e = run(d);
            if (e != ESP_AUDIO_ERR_OK) return e;
            if (d->out.n) goto give;
        }

        /* All of it but the last byte; that one too at the end, unsaid. */
        uint32_t take = raw->len;
        if (!d->frame_mode && take) take--;
        if (take && !d->last_taken) {
            if (!buf_add(&d->in, raw->buffer, take)) return ESP_AUDIO_ERR_MEM_LACK;
            raw->consumed = take;
        }
        if (!d->frame_mode && raw->eos && raw->len && !d->last_taken) {
            if (!buf_add(&d->in, raw->buffer + raw->len - 1, 1)) return ESP_AUDIO_ERR_MEM_LACK;
            d->last_taken = true;
        }
        esp_audio_err_t e = run(d);
        if (e != ESP_AUDIO_ERR_OK) return e;

        if (!d->out.n && raw->eos && !d->frame_mode) {
            /* What the parser was holding until it saw the next frame. */
            if (!d->flushed && d->parser) {
                size_t used;
                e = parse(d, NULL, 0, &used);
                if (e != ESP_AUDIO_ERR_OK) return e;
            }
            if (!d->out.n && !d->flushed) {
                d->flushed = true;
                e = decode(d, NULL, 0);
                if (e != ESP_AUDIO_ERR_OK) return e;
            }
            if (!d->out.n) {            /* and that was all */
                raw->consumed = raw->len;
                return restart(d);
            }
        }
        if (!d->out.n) return ESP_AUDIO_ERR_OK;
    }

give:;
    const size_t fb = frame_bytes(d);
    size_t n = d->out.n - d->out_pos;
    if (n > frame->len) n = frame->len - frame->len % fb;
    if (!n) {
        frame->needed_size = (uint32_t)fb;
        return ESP_AUDIO_ERR_BUFF_NOT_ENOUGH;
    }
    memcpy(frame->buffer, d->out.p + d->out_pos, n);
    d->out_pos += n;
    frame->decoded_size = (uint32_t)n;
    return ESP_AUDIO_ERR_OK;
}

esp_audio_err_t esp_audio_simple_dec_get_info(esp_audio_simple_dec_handle_t dec,
                                              esp_audio_simple_dec_info_t *info)
{
    const dec_t *d = dec;
    if (!d || !d->ch || !d->rate) return ESP_AUDIO_ERR_FAIL;
    info->sample_rate = d->rate;
    info->channel = (uint8_t)d->ch;
    info->bits_per_sample = (uint8_t)d->bits;
    /* esp_audio_codec's does not say (netdec.c), and it goes into the
     * sidecar, so this does not either. libavcodec's would be 128 for
     * whatever has none of its own. */
    info->bitrate = 0;
    return ESP_AUDIO_ERR_OK;
}

void esp_audio_simple_dec_close(esp_audio_simple_dec_handle_t dec)
{
    dec_t *d = dec;
    if (!d) return;
    if (d->parser) av_parser_close(d->parser);
    avcodec_free_context(&d->c);
    av_packet_free(&d->pkt);
    av_frame_free(&d->fr);
    buf_free(&d->in);
    buf_free(&d->out);
    buf_free(&d->es);
    buf_free(&d->ogg.part);
    buf_free(&d->ogg.ident);
    free(d);
}
