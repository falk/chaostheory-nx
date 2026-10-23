// The Bink films (D:\Default\Videos\*.bik: the intros, the menus' backgrounds and portraits, every mission's loading
// film) played by FFmpeg's decoders in place of sc3.xbe's Bink library (the BINK* sections, 0x441C00..0x456A2C), which
// decodes with the console's x86 code and plays its sound through DirectSound. The game calls the library's exports,
// all stdcall; each is replaced here (the addresses from the callers, 0x12E7F opening a film, 0x14655 drawing one):
//   0x4420B0 BinkSetIOSize(size)                       0x4420C0 BinkSetSoundTrack(count, track ids)
//   0x442300 BinkOpen(name, flags)                     0x444DE0 BinkClose(bink)
//   0x4444A0 BinkDoFrame(bink)                         0x444A80 BinkNextFrame(bink)
//   0x443C20 BinkWait(bink)                            0x444C20 BinkGoto(bink, frame, flags)
//   0x444F10 BinkDX8SurfaceType(surface)               0x444460 BinkCopyToBuffer(bink, dest, pitch, height, x, y, flags)
//   0x4440B0 BinkGetRealtime(bink, realtime, frames)   0x443EE0 BinkGetSummary(bink, summary)
//   0x4442D0 BinkSetMixBins(bink, track, bins, count)  0x444280 BinkSetVolume(bink, track, volume)
// The game reads the BINK structure's first fields (Width, Height, Frames, FrameNum); the rest stays zero.
//
// The file is read here, not by libavformat: linking that brings libnx's socket layer, with which Ryujinx crashes as
// the title opens its first file. A Bink file is a header, the audio tracks' rates, flags and ids, an index of frame
// offsets (bit 0 a key frame), then each frame: per audio track a 32 bit size and its packet, the rest the picture.
// A film's thread reads and decodes ahead: pictures queue for BinkDoFrame as BGRA, sound goes resampled to the mixer's rate into
// a ring per track, which the mixer adds to its output (film::Mix) once the first picture shows. The game's surround
// setup asks for four tracks (front pair, centre, sub, back pair), the stereo one for its language's pair; on a stereo
// output the centre and back fold into the front.
#if defined(CT_IMAGE_SC3) && !defined(CT_NO_FILMS)
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
}

#include "audio/output.h"
#include "core/log.h"
#include "cpu/x86_ops.h"
#include "gpu/texture.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace sound {
void Start();  // src/sound/mixer.cpp: the output, which DirectSound's setup starts otherwise
}  // namespace sound

namespace {

using Clock = std::chrono::steady_clock;

// BINK, as far as the game reads it
constexpr uint32_t kBinkBytes = 0x400;
constexpr uint32_t kWidth = 0x00, kHeight = 0x04, kFrames = 0x08, kFrameNum = 0x0C, kLastFrameNum = 0x10;
constexpr uint32_t kFrameRate = 0x14, kFrameRateDiv = 0x18, kOpenFlags = 0x20;
constexpr uint32_t kSndTrack = 0x4000;  // BINKSNDTRACK: the tracks BinkSetSoundTrack chose

// the file's audio track flags
constexpr uint16_t kAudioStereo = 0x2000, kAudioDct = 0x1000;
constexpr uint32_t kMaxTracks = 16;

// what BinkDX8SurfaceType hands the game for BinkCopyToBuffer's flags: the pixel layout, and whether the texture is
// swizzled (the library itself copies rows only, our own code)
enum Layout : uint32_t { kBgra = 3, kBgrx = 4, k565 = 10, k1555 = 8, k4444 = 7, kYuy2 = 13 };
constexpr uint32_t kSwizzledBit = 0x40;

constexpr size_t kQueuedPictures = 4;
constexpr size_t kRingSeconds = 4;

enum Speaker { kFront, kCentre, kSub, kBack };

struct Track {
    uint32_t index = 0;  // in the file's track list
    uint32_t id = 0;
    Speaker speaker = kFront;
    AVCodecContext* dec = nullptr;
    SwrContext* swr = nullptr;
    int channels = 2;
    std::vector<float> ring;  // interleaved frames at audio::kRate, `channels` each
    size_t head = 0, size = 0;
    float volume = 1.0f;
    uint64_t decoded = 0, mixed = 0;  // frames, for the log at close
};

struct Entry {
    uint32_t pos, size;
    bool key;
};

// a decoded picture, already as B, G, R, A rows (on the film's thread, so the game's only copies it)
struct Picture {
    int width = 0, height = 0;
    std::vector<uint8_t> bgra;
};
using PicturePtr = std::shared_ptr<const Picture>;

struct Film {
    uint32_t guest = 0;
    std::string path;
    FILE* file = nullptr;
    uint32_t tag = 0, width = 0, height = 0, video_flags = 0;
    uint32_t audio_tracks = 0;
    std::vector<Entry> index;
    AVCodecContext* vdec = nullptr;
    std::vector<Track> tracks;
    uint32_t frames = 0, rate = 2997, div = 100;

    std::mutex m;
    std::condition_variable cv;
    std::deque<PicturePtr> queue;
    PicturePtr shown;
    bool stop = false, rewind = false, playing = false;
    bool held = false;  // BinkDoFrame came before the picture's time: the picture and the frame number stay
    int64_t seek_to = -1;    // a frame BinkGoto asked for (0 based), until the film's thread takes it up
    uint32_t next_read = 0;  // the frame the thread reads next
    uint32_t drop_to = 0;    // after a seek: read from the key frame before, the pictures dropped up to this frame
    uint32_t frame_num = 1;
    Clock::time_point start;
    uint64_t since_start = 0;  // pictures shown since start
    std::thread worker;
};

std::mutex g_films_lock;  // the list, for the mixer
std::vector<Film*> g_films;
std::vector<uint32_t> g_next_tracks = {0};

Film* Find(uint32_t guest) {
    std::lock_guard<std::mutex> lock(g_films_lock);
    for (Film* f : g_films)
        if (f->guest == guest) return f;
    return nullptr;
}

bool Read32(FILE* f, uint32_t& v) {
    uint8_t b[4];
    if (std::fread(b, 1, 4, f) != 4) return false;
    v = uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
    return true;
}

void PutAudio(Track& t, const float* in, size_t frames) {
    size_t cap = t.ring.size() / size_t(t.channels);
    for (size_t i = 0; i < frames; i++) {
        if (t.size == cap) {  // full: the oldest goes
            t.head = (t.head + 1) % cap;
            t.size--;
        }
        size_t at = (t.head + t.size) % cap;
        std::memcpy(&t.ring[at * size_t(t.channels)], in + i * size_t(t.channels), sizeof(float) * size_t(t.channels));
        t.size++;
    }
}

void DecodeAudio(Film& f, Track& t, AVPacket* pkt, AVFrame* fr, std::vector<float>& out) {
    if (avcodec_send_packet(t.dec, pkt) < 0) return;
    while (avcodec_receive_frame(t.dec, fr) == 0) {
        int max = swr_get_out_samples(t.swr, fr->nb_samples);
        out.resize(size_t(std::max(max, 0)) * size_t(t.channels));
        uint8_t* dst = reinterpret_cast<uint8_t*>(out.data());
        int n = swr_convert(t.swr, &dst, max, const_cast<const uint8_t**>(fr->extended_data), fr->nb_samples);
        if (n > 0) {
            std::lock_guard<std::mutex> lock(f.m);
            PutAudio(t, out.data(), size_t(n));
            t.decoded += uint64_t(n);
        }
        av_frame_unref(fr);
    }
}

// one row of the picture as B, G, R, A bytes: BT.601 with the video range, as the Bink decoder gives it
void RowBgra(const AVFrame* p, int y, uint8_t* out) {
    const uint8_t* yr = p->data[0] + size_t(y) * p->linesize[0];
    const uint8_t* ur = p->data[1] + size_t(y / 2) * p->linesize[1];
    const uint8_t* vr = p->data[2] + size_t(y / 2) * p->linesize[2];
    const uint8_t* ar = p->format == AV_PIX_FMT_YUVA420P ? p->data[3] + size_t(y) * p->linesize[3] : nullptr;
    for (int x = 0; x < p->width; x++) {
        int c = 298 * (yr[x] - 16), d = ur[x / 2] - 128, e = vr[x / 2] - 128;
        out[x * 4 + 0] = uint8_t(std::clamp((c + 516 * d + 128) >> 8, 0, 255));
        out[x * 4 + 1] = uint8_t(std::clamp((c - 100 * d - 208 * e + 128) >> 8, 0, 255));
        out[x * 4 + 2] = uint8_t(std::clamp((c + 409 * e + 128) >> 8, 0, 255));
        out[x * 4 + 3] = ar ? ar[x] : 0xFF;
    }
}

PicturePtr Convert(const AVFrame* fr) {
    auto p = std::make_shared<Picture>();
    p->width = fr->width, p->height = fr->height;
    if (fr->format != AV_PIX_FMT_YUV420P && fr->format != AV_PIX_FMT_YUVA420P) return p;
    p->bgra.resize(size_t(p->width) * size_t(p->height) * 4);
    for (int y = 0; y < p->height; y++) RowBgra(fr, y, p->bgra.data() + size_t(y) * size_t(p->width) * 4);
    return p;
}

void Flush(Film& f) {
    f.queue.clear();
    for (Track& t : f.tracks) t.head = t.size = 0;
}

// one frame of the file: its audio packets to the tracks played, its picture to the queue (unless dropped)
void ReadFrame(Film& f, uint32_t n, bool keep, AVPacket* pkt, AVFrame* fr, std::vector<float>& pcm) {
    const Entry& e = f.index[n];
    if (std::fseek(f.file, long(e.pos), SEEK_SET) != 0) return;
    uint32_t remain = e.size;
    for (uint32_t i = 0; i < f.audio_tracks; i++) {
        uint32_t size;
        if (remain < 4 || !Read32(f.file, size) || size > remain - 4) return;
        remain -= 4 + size;
        Track* t = nullptr;
        for (Track& x : f.tracks)
            if (x.index == i) t = &x;
        if (!t || size < 4 || !keep) {
            std::fseek(f.file, long(size), SEEK_CUR);
            continue;
        }
        if (av_new_packet(pkt, int(size)) < 0) return;
        if (std::fread(pkt->data, 1, size, f.file) != size) {
            av_packet_unref(pkt);
            return;
        }
        DecodeAudio(f, *t, pkt, fr, pcm);
        av_packet_unref(pkt);
    }
    if (av_new_packet(pkt, int(remain)) < 0) return;
    if (std::fread(pkt->data, 1, remain, f.file) != remain) {
        av_packet_unref(pkt);
        return;
    }
    pkt->pts = n;
    if (e.key) pkt->flags |= AV_PKT_FLAG_KEY;
    if (avcodec_send_packet(f.vdec, pkt) == 0) {
        while (avcodec_receive_frame(f.vdec, fr) == 0) {
            PicturePtr p = keep ? Convert(fr) : nullptr;
            std::lock_guard<std::mutex> lock(f.m);
            if (p) {
                f.queue.push_back(std::move(p));
                f.cv.notify_all();
            }
            av_frame_unref(fr);
        }
    }
    av_packet_unref(pkt);
}

void Worker(Film* f) {
    kernel::PlaceHostThread("film");
    AVPacket* pkt = av_packet_alloc();
    AVFrame* fr = av_frame_alloc();
    std::vector<float> pcm;
    for (;;) {
        uint32_t n;
        bool keep;
        {
            std::unique_lock<std::mutex> lock(f->m);
            f->cv.wait(lock, [&] {
                return f->stop || f->rewind || f->seek_to >= 0 || (f->next_read < f->frames && f->queue.size() < kQueuedPictures);
            });
            if (f->stop) break;
            if (f->rewind || f->seek_to >= 0) {
                uint32_t to = f->rewind ? 0 : uint32_t(f->seek_to);
                f->rewind = false;
                f->seek_to = -1;
                Flush(*f);
                // decoding starts again at the key frame before
                uint32_t k = to;
                while (k > 0 && !f->index[k].key) k--;
                f->next_read = k;
                f->drop_to = to;
                lock.unlock();
                avcodec_flush_buffers(f->vdec);
                for (Track& t : f->tracks) avcodec_flush_buffers(t.dec);
                continue;
            }
            n = f->next_read++;
            keep = n >= f->drop_to;
        }
        ReadFrame(*f, n, keep, pkt, fr, pcm);
    }
    av_frame_free(&fr);
    av_packet_free(&pkt);
}

void Destroy(Film* f) {
    {
        std::lock_guard<std::mutex> lock(f->m);
        f->stop = true;
    }
    f->cv.notify_all();
    if (f->worker.joinable()) f->worker.join();
    Flush(*f);
    f->shown.reset();
    for (Track& t : f->tracks) {
        avcodec_free_context(&t.dec);
        swr_free(&t.swr);
    }
    avcodec_free_context(&f->vdec);
    if (f->file) std::fclose(f->file);
    delete f;
}

void SetExtradata(AVCodecContext* c, uint32_t v) {
    c->extradata = static_cast<uint8_t*>(av_mallocz(4 + AV_INPUT_BUFFER_PADDING_SIZE));
    c->extradata_size = 4;
    std::memcpy(c->extradata, &v, 4);
}

// the header and the frame index; false for a file that is not Bink
bool ReadHeader(Film& f) {
    uint32_t size, largest, skip, num, den;
    if (!Read32(f.file, f.tag) || (f.tag & 0xFFFFFF) != 0x4B4942) return false;  // "BIK"
    if (!Read32(f.file, size) || !Read32(f.file, f.frames) || !Read32(f.file, largest) || !Read32(f.file, skip) ||
        !Read32(f.file, f.width) || !Read32(f.file, f.height) || !Read32(f.file, num) || !Read32(f.file, den) ||
        !Read32(f.file, f.video_flags) || !Read32(f.file, f.audio_tracks))
        return false;
    uint32_t file_size = size + 8;
    if (!f.frames || f.frames > 1000000 || f.audio_tracks > kMaxTracks || !num || !den) return false;
    f.rate = num, f.div = den;
    std::fseek(f.file, long(4 * f.audio_tracks), SEEK_CUR);  // each track's largest decoded size
    std::vector<std::pair<uint16_t, uint16_t>> audio(f.audio_tracks);
    for (auto& [rate, flags] : audio) {
        uint32_t v;
        if (!Read32(f.file, v)) return false;
        rate = uint16_t(v), flags = uint16_t(v >> 16);
    }
    std::vector<uint32_t> ids(f.audio_tracks);
    for (uint32_t& id : ids)
        if (!Read32(f.file, id)) return false;
    uint32_t next;
    if (!Read32(f.file, next)) return false;
    f.index.resize(f.frames);
    for (uint32_t i = 0; i < f.frames; i++) {
        uint32_t pos = next & ~1u;
        bool key = next & 1;
        if (i + 1 == f.frames) next = file_size;
        else if (!Read32(f.file, next)) return false;
        if ((next & ~1u) <= pos) return false;
        f.index[i] = {pos, (next & ~1u) - pos, key};
    }

    const AVCodec* vc = avcodec_find_decoder(AV_CODEC_ID_BINKVIDEO);
    f.vdec = avcodec_alloc_context3(vc);
    f.vdec->codec_tag = f.tag;
    f.vdec->width = int(f.width);
    f.vdec->height = int(f.height);
    f.vdec->thread_count = 1;
    SetExtradata(f.vdec, f.video_flags);
    if (!vc || avcodec_open2(f.vdec, vc, nullptr) < 0) return false;

    // the sound: the tracks asked for, else the first
    std::vector<uint32_t> want = (kernel::R32(f.guest + kOpenFlags) & kSndTrack) ? g_next_tracks : std::vector<uint32_t>{ids.empty() ? 0 : ids[0]};
    for (uint32_t id : want) {
        auto it = std::find(ids.begin(), ids.end(), id);
        if (it == ids.end()) continue;
        uint32_t i = uint32_t(it - ids.begin());
        auto [rate, flags] = audio[i];
        const AVCodec* ac = avcodec_find_decoder(flags & kAudioDct ? AV_CODEC_ID_BINKAUDIO_DCT : AV_CODEC_ID_BINKAUDIO_RDFT);
        Track t;
        t.index = i;
        t.id = id;
        int ch = flags & kAudioStereo ? 2 : 1;
        t.channels = ch;
        t.speaker = ch == 2 ? (f.tracks.empty() ? kFront : kBack) : rate < 8000 ? kSub : kCentre;
        t.dec = avcodec_alloc_context3(ac);
        t.dec->sample_rate = rate;
        av_channel_layout_default(&t.dec->ch_layout, ch);
        SetExtradata(t.dec, f.tag);
        AVChannelLayout layout;
        av_channel_layout_default(&layout, ch);
        if (!ac || avcodec_open2(t.dec, ac, nullptr) < 0 ||
            swr_alloc_set_opts2(&t.swr, &layout, AV_SAMPLE_FMT_FLT, int(audio::kRate), &t.dec->ch_layout, t.dec->sample_fmt,
                                t.dec->sample_rate, 0, nullptr) < 0 ||
            swr_init(t.swr) < 0) {
            LOGW("film: %s, sound track %u does not decode", f.path.c_str(), id);
            avcodec_free_context(&t.dec);
            swr_free(&t.swr);
            continue;
        }
        t.ring.assign(size_t(audio::kRate) * kRingSeconds * size_t(ch), 0.0f);
        f.tracks.push_back(std::move(t));
    }
    return true;
}

Film* Open(const char* name, uint32_t flags) {
    static const bool quiet = (av_log_set_level(AV_LOG_ERROR), true);
    (void)quiet;
    if (kernel::g_on_open) kernel::g_on_open(name);
    std::string xbox = name;
    if (kernel::g_redirect_file)
        if (const char* other = kernel::g_redirect_file(name)) xbox = other;
    std::string host = kernel::ResolvePath(xbox, 0);
    FILE* file = host.empty() ? nullptr : std::fopen(host.c_str(), "rb");
    if (!file) {
        LOGW("film: %s not found", xbox.c_str());
        return nullptr;
    }
    // a frame is read whole in a few calls: a large buffer, else Horizon's stdio asks the SD card for 1 KB at a time
    std::setvbuf(file, nullptr, _IOFBF, 256 * 1024);
    auto f = std::make_unique<Film>();
    f->path = xbox;
    f->file = file;
    f->guest = mem::AllocSystem(kBinkBytes);
    std::memset(kernel::HostPtr(f->guest), 0, kBinkBytes);
    kernel::W32(f->guest + kOpenFlags, flags);
    if (!ReadHeader(*f)) {
        LOGW("film: %s is no Bink film this plays", xbox.c_str());
        mem::FreeSystem(f->guest);
        Destroy(f.release());
        return nullptr;
    }
    kernel::W32(f->guest + kWidth, f->width);
    kernel::W32(f->guest + kHeight, f->height);
    kernel::W32(f->guest + kFrames, f->frames);
    kernel::W32(f->guest + kFrameNum, 1);
    kernel::W32(f->guest + kFrameRate, f->rate);
    kernel::W32(f->guest + kFrameRateDiv, f->div);
    LOGI("film: %s, %ux%u, %u frames at %.2f, %zu of %u sound tracks", xbox.c_str(), f->width, f->height, f->frames,
         double(f->rate) / f->div, f->tracks.size(), f->audio_tracks);
    // the sound plays through the mixer's output, up before DirectSound when a film plays first (a mission's loading
    // film straight after a relaunch)
    if (!f->tracks.empty()) sound::Start();
    Film* p = f.release();
    p->worker = std::thread(Worker, p);
    std::lock_guard<std::mutex> lock(g_films_lock);
    g_films.push_back(p);
    return p;
}

void Close(uint32_t guest) {
    Film* f = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_films_lock);
        auto it = std::find_if(g_films.begin(), g_films.end(), [&](Film* x) { return x->guest == guest; });
        if (it == g_films.end()) return;
        f = *it;
        g_films.erase(it);
    }
    double decoded = 0, mixed = 0;
    for (const Track& t : f->tracks) decoded = std::max(decoded, double(t.decoded)), mixed = std::max(mixed, double(t.mixed));
    LOGI("film: %s closed at frame %u of %u, sound %.1f s decoded, %.1f s played", f->path.c_str(), f->frame_num, f->frames,
         decoded / audio::kRate, mixed / audio::kRate);
    Destroy(f);
    mem::FreeSystem(guest);
}

std::chrono::nanoseconds Period(const Film& f, uint64_t n) {
    return std::chrono::nanoseconds(int64_t(n * 1'000'000'000ull * f.div / f.rate));
}

// a picture counts as due half a film frame early: a game drawing at 30 Hz steps a 29.97 Hz film within microseconds
// of each picture's time, where the frame time's jitter alone would hold some pictures and hurry others
Clock::time_point Due(const Film& f) { return f.start + Period(f, f.since_start) - Period(f, 1) / 2; }

// the next picture: waits for the film's thread, a little, when it has not decoded it yet. A game that steps its film
// every frame without BinkWait (the loading screen's) would play it at its frame rate: the picture stays until its time
void DoFrame(Film& f) {
    std::unique_lock<std::mutex> lock(f.m);
    if (f.playing) {
        auto now = Clock::now(), due = Due(f);
        if (now < due) {
            f.held = true;
            return;
        }
        // far behind (the game held the film up): on from here, rather than racing through the pictures missed
        if (now > due + std::chrono::milliseconds(500)) f.start = now - Period(f, f.since_start);
    }
    // a rewind or seek not taken up by the film's thread yet: the pictures queued are from before it
    auto ready = [&] { return !f.rewind && f.seek_to < 0 && !f.queue.empty(); };
    f.cv.wait_for(lock, std::chrono::milliseconds(250), [&] { return ready() || (f.next_read >= f.frames && !f.rewind); });
    if (!ready()) {
        // late: the frame number stays with the picture shown (at the film's end there is none to wait for)
        if (f.next_read < f.frames || f.rewind || f.seek_to >= 0) f.held = true;
        return;
    }
    f.shown = std::move(f.queue.front());
    f.queue.pop_front();
    f.cv.notify_all();
    if (!f.playing) {
        f.playing = true;
        f.start = Clock::now();
        f.since_start = 0;
    }
    f.since_start++;
}

void NextFrame(Film& f) {
    std::lock_guard<std::mutex> lock(f.m);
    if (f.held) {
        f.held = false;
        return;
    }
    kernel::W32(f.guest + kLastFrameNum, f.frame_num);
    if (++f.frame_num > f.frames) {  // round to the first, as the library does for a film that loops
        f.frame_num = 1;
        f.rewind = true;
        f.cv.notify_all();
    }
    kernel::W32(f.guest + kFrameNum, f.frame_num);
}

// nonzero while the picture shown is to stay up
uint32_t Wait(Film& f) {
    std::lock_guard<std::mutex> lock(f.m);
    if (!f.playing) return 0;
    auto due = Due(f);
    auto now = Clock::now();
    // far behind (the game held the film up): on from here, rather than hurrying to catch up
    if (now > due + std::chrono::milliseconds(500)) {
        f.start = now - Period(f, f.since_start);
        return 0;
    }
    return now < due ? 1 : 0;
}

void Goto(Film& f, uint32_t frame) {
    std::lock_guard<std::mutex> lock(f.m);
    frame = std::clamp<uint32_t>(frame, 1, f.frames);
    f.frame_num = frame;
    if (frame == 1) f.rewind = true;
    else f.seek_to = int64_t(frame - 1);
    f.playing = false;
    f.held = false;
    f.cv.notify_all();
    kernel::W32(f.guest + kFrameNum, frame);
}

// the size of the texture BinkDX8SurfaceType looked at, which the game copies into next (a swizzled one's from its
// format word: log2 width and height at bits 20 and 24)
thread_local uint32_t t_surface_w = 0, t_surface_h = 0;

uint32_t SurfaceType(uint32_t surface) {
    uint32_t word = surface ? kernel::R32(surface + 12) : 0x1200;
    uint32_t format = word >> 8 & 0xFF;
    t_surface_w = 1u << (word >> 20 & 0xF), t_surface_h = 1u << (word >> 24 & 0xF);
    uint32_t t;
    switch (format) {
        case 0x06: t = kBgra | kSwizzledBit; break;
        case 0x07: t = kBgrx | kSwizzledBit; break;
        case 0x12: t = kBgra; break;
        case 0x1E: t = kBgrx; break;
        case 0x05: t = k565 | kSwizzledBit; break;
        case 0x11: t = k565; break;
        case 0x02: t = k1555 | kSwizzledBit; break;
        case 0x10: t = k1555; break;
        case 0x04: t = k4444 | kSwizzledBit; break;
        case 0x1D: t = k4444; break;
        case 0x24: t = kYuy2; break;
        default: t = kBgra; break;
    }
    LOG_FIRST(8, "film: texture format %02X, copied as %u", format, t);
    return t;
}


// a B, G, R, A row in the texture's layout
void Pack(const uint8_t* in, int n, uint32_t layout, uint8_t* out) {
    for (int x = 0; x < n; x++) {
        uint32_t b = in[x * 4], g = in[x * 4 + 1], r = in[x * 4 + 2], a = in[x * 4 + 3];
        uint16_t v;
        switch (layout) {
            case k565: v = uint16_t((r >> 3) << 11 | (g >> 2) << 5 | b >> 3); break;
            case k1555: v = uint16_t((a >= 128) << 15 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3); break;
            case k4444: v = uint16_t((a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | b >> 4); break;
            default: std::memcpy(out + x * 4, in + x * 4, 4); continue;
        }
        std::memcpy(out + x * 2, &v, 2);
    }
}

uint32_t CopyToBuffer(Film& f, uint32_t dest, uint32_t pitch, uint32_t height, uint32_t x, uint32_t y, uint32_t flags) {
    PicturePtr p;
    {
        std::lock_guard<std::mutex> lock(f.m);  // held only to take the picture: the mixer locks the film too
        p = f.shown;
    }
    if (!p || !dest || p->bgra.empty()) return 1;
    // the game locks the texture through the write combined view, which on Horizon may be pages of its own: the
    // contiguous view's are the ones the renderer reads
    if (dest >= mem::kWriteCombineBase) dest = mem::VirtualFromPhysical(dest - mem::kWriteCombineBase);
    uint32_t layout = flags & 0x3F;
    bool swizzled = flags & kSwizzledBit;
    if (layout == kBgrx) layout = kBgra;
    uint32_t bpp = layout == kBgra || layout == kYuy2 ? 4 : 2;  // YUY2: drawn as 32 bit, the format is rare
    if (layout == kYuy2) layout = kBgra;
    // a linear texture's rows end at its pitch; a swizzled one's copy stops at its size, below
    int w = swizzled ? p->width : std::min<int>(p->width, int(pitch / bpp) - int(x));
    int h = std::min<int>(p->height, int(height) - int(y));
    if (w <= 0 || h <= 0) return 1;
    uint8_t* base = static_cast<uint8_t*>(kernel::HostPtr(dest));
    static thread_local std::vector<uint8_t> row;
    row.resize(size_t(w) * bpp);
    // a swizzled texture: its size as BinkDX8SurfaceType found it, else from the pitch and the height asked for
    uint32_t tw = t_surface_w ? t_surface_w : pitch / bpp, th = t_surface_h ? t_surface_h : height, mx = 0, my = 0, mz = 0;
    if (swizzled) gpu::MortonMasks(tw, th, 1, mx, my, mz);
    for (int r = 0; r < h; r++) {
        const uint8_t* bgra = p->bgra.data() + size_t(r) * size_t(p->width) * 4;
        if (!swizzled) {
            uint8_t* to = base + size_t(y + uint32_t(r)) * pitch + size_t(x) * bpp;
            if (layout == kBgra) std::memcpy(to, bgra, size_t(w) * 4);
            else Pack(bgra, w, layout, to);
            continue;
        }
        Pack(bgra, w, layout, row.data());
        if (uint32_t(r) + y >= th) break;
        for (int c = 0; c < w && uint32_t(c) + x < tw; c++)
            std::memcpy(base + size_t(gpu::MortonDeposit(uint32_t(c) + x, mx) | gpu::MortonDeposit(uint32_t(r) + y, my)) * bpp, &row[size_t(c) * bpp], bpp);
    }
    return 0;
}

uint32_t Arg(X86Context& ctx, int i) { return kernel::R32(ctx.esp + 4 + 4 * uint32_t(i)); }
void Return(X86Context& ctx, uint32_t value, int args) {
    ctx.eax = value;
    ctx.esp += 4 + 4 * uint32_t(args);
}

}  // namespace

namespace film {
// the films' sound into the mixer's frames (audio::kChannels each), called by its output thread
void Mix(float* out, uint32_t frames) {
    std::lock_guard<std::mutex> lock(g_films_lock);
    if (g_films.empty()) return;
    for (Film* f : g_films) {
        std::lock_guard<std::mutex> fl(f->m);
        if (!f->playing) continue;
        for (Track& t : f->tracks) {
            size_t cap = t.ring.size() / size_t(t.channels);
            size_t n = std::min<size_t>(frames, t.size);
            for (size_t i = 0; i < n; i++) {
                const float* s = &t.ring[((t.head + i) % cap) * size_t(t.channels)];
                float l = s[0] * t.volume, r = (t.channels > 1 ? s[1] : s[0]) * t.volume;
                float* o = out + i * audio::kChannels;
                // to the speaker's own channel: a stereo output folds them as it folds the game's sound
                switch (t.speaker) {
                    case kFront: o[audio::FrontLeft] += l, o[audio::FrontRight] += r; break;
                    case kCentre: o[audio::Centre] += l; break;
                    case kSub: o[audio::Sub] += l; break;
                    case kBack: o[audio::BackLeft] += l, o[audio::BackRight] += r; break;
                }
            }
            t.head = (t.head + n) % cap;
            t.size -= n;
            t.mixed += n;
        }
    }
}
}  // namespace film

X86_FUNC(sub_004420B0) { Return(ctx, 1, 1); }  // BinkSetIOSize: the film is read as it plays
X86_FUNC(sub_004420C0) {                       // BinkSetSoundTrack
    uint32_t n = std::min(Arg(ctx, 0), kMaxTracks), ids = Arg(ctx, 1);
    g_next_tracks.clear();
    for (uint32_t i = 0; i < n; i++) g_next_tracks.push_back(kernel::R32(ids + 4 * i));
    Return(ctx, 0, 2);
}
X86_FUNC(sub_00442300) {  // BinkOpen
    uint32_t name = Arg(ctx, 0);
    Film* f = name ? Open(static_cast<const char*>(kernel::HostPtr(name)), Arg(ctx, 1)) : nullptr;
    Return(ctx, f ? f->guest : 0, 2);
}
X86_FUNC(sub_00444DE0) {  // BinkClose
    Close(Arg(ctx, 0));
    Return(ctx, 0, 1);
}
X86_FUNC(sub_004444A0) {  // BinkDoFrame
    if (Film* f = Find(Arg(ctx, 0))) DoFrame(*f);
    Return(ctx, 0, 1);
}
X86_FUNC(sub_00444A80) {  // BinkNextFrame
    if (Film* f = Find(Arg(ctx, 0))) NextFrame(*f);
    Return(ctx, 0, 1);
}
X86_FUNC(sub_00443C20) {  // BinkWait
    Film* f = Find(Arg(ctx, 0));
    // the loading screen's film loop spins on it inside the engine's critical section, which the loader then waits
    // on for the whole picture: not there. DoFrame holds the picture until its time, the loop pacing on the GPU
    uint32_t r = f && !kernel::CriticalSectionsHeld() ? Wait(*f) : 0;
    // the game spins on it: the other threads run meanwhile
    if (r) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Return(ctx, r, 1);
}
X86_FUNC(sub_00444C20) {  // BinkGoto
    if (Film* f = Find(Arg(ctx, 0))) Goto(*f, Arg(ctx, 1));
    Return(ctx, 0, 3);
}
X86_FUNC(sub_00444F10) { Return(ctx, SurfaceType(Arg(ctx, 0)), 1); }  // BinkDX8SurfaceType
X86_FUNC(sub_00444460) {                                             // BinkCopyToBuffer
    Film* f = Find(Arg(ctx, 0));
    uint32_t r = f ? CopyToBuffer(*f, Arg(ctx, 1), Arg(ctx, 2), Arg(ctx, 3), Arg(ctx, 4), Arg(ctx, 5), Arg(ctx, 6)) : 1;
    Return(ctx, r, 7);
}
X86_FUNC(sub_004440B0) {  // BinkGetRealtime: a read buffer always full
    uint32_t bink = Arg(ctx, 0), rt = Arg(ctx, 1);
    if (rt) {
        std::memset(kernel::HostPtr(rt), 0, 0x34);
        if (Film* f = Find(bink)) {
            kernel::W32(rt + 0x00, f->frame_num);
            kernel::W32(rt + 0x04, f->rate);
            kernel::W32(rt + 0x08, f->div);
            kernel::W32(rt + 0x0C, f->frames);
        }
        kernel::W32(rt + 0x2C, 1u << 20);  // ReadBufferSize
        kernel::W32(rt + 0x30, 1u << 20);  // ReadBufferUsed
    }
    Return(ctx, 0, 3);
}
X86_FUNC(sub_00443EE0) {  // BinkGetSummary
    if (uint32_t s = Arg(ctx, 1)) std::memset(kernel::HostPtr(s), 0, 0x7C);
    Return(ctx, 0, 2);
}
X86_FUNC(sub_004442D0) { Return(ctx, 0, 4); }  // BinkSetMixBins: the tracks' speakers are known from their order
X86_FUNC(sub_00444280) {                       // BinkSetVolume: 32768 the film's own level
    if (Film* f = Find(Arg(ctx, 0))) {
        std::lock_guard<std::mutex> lock(f->m);
        uint32_t track = Arg(ctx, 1);
        float v = float(Arg(ctx, 2)) / 32768.0f;
        bool any = false;
        for (Track& t : f->tracks)
            if (t.id == track) t.volume = v, any = true;
        if (!any)
            for (Track& t : f->tracks) t.volume = v;
    }
    Return(ctx, 0, 3);
}
#endif  // CT_IMAGE_SC3
