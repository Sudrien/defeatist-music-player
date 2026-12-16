/* SPDX-License-Identifier: MIT */
#include "track_info.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <strings.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include "cuedir.h"
#include "folderart.h"
}

namespace app {
namespace {

/* src: chosen. No cover is larger, and a decoder is not asked to try. */
constexpr size_t kMaxFile = 32 * 1024 * 1024;
constexpr int64_t kMaxPixels = 64 * 1000 * 1000;

/* By its first bytes, whatever its name or its tag says. */
AVCodecID picture_kind(const uint8_t* p, size_t n) {
    const auto is = [&](const char* s, size_t len, size_t at = 0) { return n >= at + len && !std::memcmp(p + at, s, len); };
    if (is("\xFF\xD8", 2)) return AV_CODEC_ID_MJPEG;
    if (is("\x89PNG", 4)) return AV_CODEC_ID_PNG;
    if (is("GIF8", 4)) return AV_CODEC_ID_GIF;
    if (is("RIFF", 4) && is("WEBP", 4, 8)) return AV_CODEC_ID_WEBP;
    if (is("BM", 2)) return AV_CODEC_ID_BMP;
    if (is("\xFF\x0A", 2) || is("\0\0\0\x0CJXL ", 8)) return AV_CODEC_ID_JPEGXL;
    return AV_CODEC_ID_NONE;
}

bool draw(const uint8_t* data, size_t n, TrackInfo& out) {
    const AVCodec* codec = avcodec_find_decoder(picture_kind(data, n));
    if (!codec || n > kMaxFile) return false;
    std::unique_ptr<AVCodecContext, void (*)(AVCodecContext*)> c(avcodec_alloc_context3(codec), [](AVCodecContext* x) { avcodec_free_context(&x); });
    std::unique_ptr<AVPacket, void (*)(AVPacket*)> p(av_packet_alloc(), [](AVPacket* x) { av_packet_free(&x); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> f(av_frame_alloc(), [](AVFrame* x) { av_frame_free(&x); });
    if (!c || !p || !f) return false;
    c->max_pixels = kMaxPixels;
    c->thread_count = 1;
    if (avcodec_open2(c.get(), codec, nullptr) < 0 || av_new_packet(p.get(), static_cast<int>(n)) < 0) return false;
    std::memcpy(p->data, data, n);
    if (avcodec_send_packet(c.get(), p.get()) < 0) return false;
    avcodec_send_packet(c.get(), nullptr);
    if (avcodec_receive_frame(c.get(), f.get()) < 0 || f->width <= 0 || f->height <= 0) return false;

    constexpr int side = TrackInfoReader::kSide;
    const int longer = std::max(f->width, f->height);
    const int w = std::max<int>(1, static_cast<int>(int64_t{f->width} * side / longer));
    const int h = std::max<int>(1, static_cast<int>(int64_t{f->height} * side / longer));
    SwsContext* s = sws_getContext(f->width, f->height, static_cast<AVPixelFormat>(f->format), w, h, AV_PIX_FMT_BGR0,
                                   longer > side ? SWS_AREA : SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!s) return false;
    /* With room after: swscale writes whole vectors. */
    const int stride = w * 4;
    std::vector<uint8_t> px(static_cast<size_t>(stride) * static_cast<size_t>(h) + 64);
    uint8_t* to[4] = {px.data()};
    const int strides[4] = {stride};
    const bool ok = sws_scale(s, f->data, f->linesize, 0, f->height, to, strides) == h;
    sws_freeContext(s);
    if (!ok) return false;
    px.resize(static_cast<size_t>(stride) * static_cast<size_t>(h));
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;      /* LVGL draws over it by this */
    out.w = w;
    out.h = h;
    out.bgrx = std::move(px);
    return true;
}

bool draw_file(const std::string& path, TrackInfo& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> b;
    uint8_t part[65536];
    for (size_t n; b.size() <= kMaxFile && (n = std::fread(part, 1, sizeof part, f)) > 0;) b.insert(b.end(), part, part + n);
    std::fclose(f);
    return draw(b.data(), b.size(), out);
}

/* An episode's own picture, then folderart.h's names in its order, by
 * any case, as the Tab5's card has it. */
bool draw_beside(const std::string& path, TrackInfo& out) {
    for (const char* ext : {"jpg", "png"}) {
        char own[1024];
        if (folderart_own_path(path.c_str(), ext, own, sizeof own) && draw_file(own, out)) return true;
    }
    const std::string dir = path.substr(0, path.rfind('/') + 1);
    std::vector<std::string> names;
    if (DIR* d = opendir(dir.c_str())) {
        while (const dirent* e = readdir(d)) names.push_back(e->d_name);
        closedir(d);
    }
    for (const char* want : FOLDERART_NAMES) {
        for (const auto& n : names) if (!strcasecmp(n.c_str(), want) && draw_file(dir + n, out)) return true;
    }
    return false;
}

std::string tag(const AVDictionary* d, const char* key) {
    const AVDictionaryEntry* e = av_dict_get(d, key, nullptr, 0);
    return e && e->value ? e->value : "";
}

void read(TrackInfo& t) {
    char real[1024];
    const char* file = cuedir_file_of(t.path.c_str(), real, sizeof real);
    const std::string audio = file ? file : t.path;
    AVFormatContext* f = nullptr;
    bool drawn = false;
    if (avformat_open_input(&f, ("file:" + audio).c_str(), nullptr, nullptr) == 0) {
        const auto take = [&](const AVDictionary* d) {
            if (const std::string v = tag(d, "title"); !v.empty()) t.title = v;
            if (const std::string v = tag(d, "artist"); !v.empty()) t.artist = v;
            if (const std::string v = tag(d, "album"); !v.empty()) t.album = v;
        };
        take(f->metadata);
        const AVStream* art = nullptr;
        for (unsigned i = 0; i < f->nb_streams; i++) {
            const AVStream* s = f->streams[i];
            if (!(s->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
                if (s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) take(s->metadata);     /* Ogg's are here */
            } else if (!art || (tag(s->metadata, "comment") == "Cover (front)" && tag(art->metadata, "comment") != "Cover (front)")) {
                art = s;
            }
        }
        if (art && art->attached_pic.size > 0) drawn = draw(art->attached_pic.data, static_cast<size_t>(art->attached_pic.size), t);
        avformat_close_input(&f);
    }
    if (audio != t.path) {          /* the sheet's word for a track of it */
        char title[256] = "", artist[256] = "", album[256] = "";
        if (cuedir_tags(t.path.c_str(), title, artist, album, sizeof title)) {
            if (title[0]) t.title = title;
            if (artist[0]) t.artist = artist;
            if (album[0]) t.album = album;
        }
    }
    if (!drawn) draw_beside(audio, t);
}

} // namespace

TrackInfo info_from_name(const std::string& path) {
    TrackInfo t;
    t.path = path;
    t.title = path.substr(path.rfind('/') + 1);
    if (const size_t dot = t.title.rfind('.'); dot != std::string::npos && dot) {
        t.kind = t.title.substr(dot + 1, 5);
        if (const size_t cue = t.kind.find('#'); cue != std::string::npos) t.kind.resize(cue);
        for (char& c : t.kind) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        t.title.resize(dot);
    }
    return t;
}

TrackInfoReader::TrackInfoReader() : thread_([this] { run(); }) {}

TrackInfoReader::~TrackInfoReader() {
    {
        std::lock_guard<std::mutex> l(m_);
        quit_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void TrackInfoReader::want(const std::string& path) {
    {
        std::lock_guard<std::mutex> l(m_);
        wanted_ = path;
        ready_ = false;
    }
    cv_.notify_all();
}

bool TrackInfoReader::take(TrackInfo& out) {
    std::lock_guard<std::mutex> l(m_);
    if (!ready_) return false;
    out = std::move(info_);
    ready_ = false;
    return true;
}

void TrackInfoReader::run() {
    av_log_set_level(AV_LOG_QUIET);
    std::unique_lock<std::mutex> l(m_);
    for (;;) {
        cv_.wait(l, [this] { return quit_ || !wanted_.empty(); });
        if (quit_) return;
        TrackInfo t = info_from_name(wanted_);
        wanted_.clear();
        l.unlock();
        read(t);
        l.lock();
        if (!wanted_.empty()) continue;
        info_ = std::move(t);
        ready_ = true;
    }
}

} // namespace app
