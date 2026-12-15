/* fakecard.c -- an ALSA playback plugin for tools/unplug-test.sh: takes
 * sound in real time and writes it to $FAKECARD_OUT, as 32-bit stereo,
 * until $FAKECARD_GONE exists, then gives what an unplugged USB card does
 * -- poll at once with POLLERR|POLLNVAL, everything else -ENODEV. After
 * lothesome-audio-analyzer's fakeusb.c, which captures.
 *
 * SPDX-License-Identifier: MIT
 */
#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    snd_pcm_ioplug_t io;
    int tfd;
    int running;
    struct timespec t0;
    snd_pcm_uframes_t last;     /* frames played, at the last look */
    snd_pcm_uframes_t written;
    FILE *out;
} card_t;

static int gone(void)
{
    const char *p = getenv("FAKECARD_GONE");
    return p && access(p, F_OK) == 0;
}

static void timer(card_t *c, long ns)
{
    const struct itimerspec t = { { 0, ns }, { 0, ns } };
    timerfd_settime(c->tfd, 0, &t, NULL);
}

static int c_prepare(snd_pcm_ioplug_t *io)
{
    card_t *c = io->private_data;
    c->last = c->written = 0;
    c->running = 0;
    timer(c, 2000000);
    return gone() ? -ENODEV : 0;
}

static int c_start(snd_pcm_ioplug_t *io)
{
    card_t *c = io->private_data;
    if (gone()) return -ENODEV;
    clock_gettime(CLOCK_MONOTONIC, &c->t0);
    c->running = 1;
    return 0;
}

static int c_stop(snd_pcm_ioplug_t *io)
{
    card_t *c = io->private_data;
    c->running = 0;
    return gone() ? -ENODEV : 0;
}

static snd_pcm_sframes_t c_pointer(snd_pcm_ioplug_t *io)
{
    card_t *c = io->private_data;
    if (gone()) return -ENODEV;
    if (c->running) {
        struct timespec n;
        clock_gettime(CLOCK_MONOTONIC, &n);
        const double s = (double)(n.tv_sec - c->t0.tv_sec) + (double)(n.tv_nsec - c->t0.tv_nsec) / 1e9;
        snd_pcm_uframes_t at = (snd_pcm_uframes_t)(s * io->rate);
        if (at > c->written) at = c->written;
        c->last = at;
    }
    return (snd_pcm_sframes_t)(c->last % io->buffer_size);
}

static snd_pcm_sframes_t c_transfer(snd_pcm_ioplug_t *io, const snd_pcm_channel_area_t *a,
                                    snd_pcm_uframes_t off, snd_pcm_uframes_t n)
{
    card_t *c = io->private_data;
    if (gone()) return -ENODEV;
    if (c->out) {
        fwrite((const char *)a[0].addr + (a[0].first + a[0].step * off) / 8, 8, n, c->out);
        fflush(c->out);
    }
    c->written += n;
    return (snd_pcm_sframes_t)n;
}

static int c_revents(snd_pcm_ioplug_t *io, struct pollfd *p, unsigned n, unsigned short *r)
{
    card_t *c = io->private_data;
    (void)p; (void)n;
    if (gone()) { *r = POLLERR | POLLNVAL; return 0; }
    uint64_t ticks;
    if (read(c->tfd, &ticks, sizeof ticks) < 0) { }
    (void)c_pointer(io);
    const snd_pcm_uframes_t room = io->buffer_size - (c->written - c->last);
    *r = room >= io->period_size ? POLLOUT : 0;
    return 0;
}

static int c_close(snd_pcm_ioplug_t *io)
{
    card_t *c = io->private_data;
    close(c->tfd);
    if (c->out) fclose(c->out);
    free(c);
    return 0;
}

static const snd_pcm_ioplug_callback_t k_cb = {
    .prepare = c_prepare, .start = c_start, .stop = c_stop, .pointer = c_pointer,
    .transfer = c_transfer, .poll_revents = c_revents, .close = c_close,
};

SND_PCM_PLUGIN_DEFINE_FUNC(fakecard)
{
    (void)root; (void)conf;
    if (stream != SND_PCM_STREAM_PLAYBACK || gone()) return -ENODEV;
    card_t *c = calloc(1, sizeof *c);
    if (!c) return -ENOMEM;
    c->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    const char *out = getenv("FAKECARD_OUT");
    if (out) c->out = fopen(out, "ab");
    c->io.version = SND_PCM_IOPLUG_VERSION;
    c->io.name = "fakecard";
    c->io.callback = &k_cb;
    c->io.private_data = c;
    c->io.poll_fd = c->tfd;
    c->io.poll_events = POLLIN;
    const int e = snd_pcm_ioplug_create(&c->io, name, stream, mode);
    if (e < 0) return e;
    const unsigned acc[] = { SND_PCM_ACCESS_RW_INTERLEAVED }, fmt[] = { SND_PCM_FORMAT_S32_LE };
    const unsigned rates[] = { 44100, 48000 };
    snd_pcm_ioplug_set_param_list(&c->io, SND_PCM_IOPLUG_HW_ACCESS, 1, acc);
    snd_pcm_ioplug_set_param_list(&c->io, SND_PCM_IOPLUG_HW_FORMAT, 1, fmt);
    snd_pcm_ioplug_set_param_minmax(&c->io, SND_PCM_IOPLUG_HW_CHANNELS, 2, 2);
    snd_pcm_ioplug_set_param_list(&c->io, SND_PCM_IOPLUG_HW_RATE, 2, rates);
    snd_pcm_ioplug_set_param_minmax(&c->io, SND_PCM_IOPLUG_HW_PERIOD_BYTES, 960, 96000);
    snd_pcm_ioplug_set_param_minmax(&c->io, SND_PCM_IOPLUG_HW_PERIODS, 2, 16);
    *pcmp = c->io.pcm;
    return 0;
}
SND_PCM_PLUGIN_SYMBOL(fakecard);
