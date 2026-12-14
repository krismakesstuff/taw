#include "CamTakes.h"

#if TAW_VIDEO
JUCE_BEGIN_IGNORE_WARNINGS_MSVC (4244 4996)
extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}
JUCE_END_IGNORE_WARNINGS_MSVC
#endif

#include <cmath>

namespace taw
{
//==============================================================================
juce::File camFolder (const juce::File& sessionFolder) { return sessionFolder.getChildFile ("cams"); }

juce::File camSidecarFile (const juce::File& sessionFolder, const juce::String& audioPath)
{
    const auto name = audioPath.fromLastOccurrenceOf ("/", false, false).fromLastOccurrenceOf ("\\", false, false);
    return camFolder (sessionFolder).getChildFile (juce::File::createFileWithoutCheckingPath (name).getFileNameWithoutExtension() + ".json");
}

CamSidecar readCamSidecar (const juce::File& f)
{
    CamSidecar s;

    if (! f.existsAsFile())
        return s;

    const auto json = juce::JSON::parse (f);

    if (json.getDynamicObject() == nullptr || json["video"].toString().isEmpty())
        return s;

    s.audio = json["audio"].toString();
    s.video = json["video"].toString();
    s.at = (double) json.getProperty ("at", 0.0);
    s.nudge = (double) json.getProperty ("nudge", 0.0);
    s.camera = json["camera"].toString();
    s.late = (double) json.getProperty ("late", 0.1);
    s.ok = true;
    return s;
}

bool writeCamSidecar (const juce::File& f, const CamSidecar& s)
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("audio", s.audio);
    o->setProperty ("video", s.video);
    o->setProperty ("at", s.at);
    o->setProperty ("nudge", s.nudge);
    o->setProperty ("camera", s.camera);
    o->setProperty ("late", s.late);
    f.getParentDirectory().createDirectory();
    return f.replaceWithText (juce::JSON::toString (juce::var (o)));
}

double camAt (juce::int64 audioStartTicks, double inputLatencySeconds, juce::int64 videoFirstTicks, double lateSeconds)
{
    const auto audio0 = juce::Time::highResolutionTicksToSeconds (audioStartTicks) - inputLatencySeconds;
    const auto video0 = juce::Time::highResolutionTicksToSeconds (videoFirstTicks) - lateSeconds;
    return audio0 - video0;
}

//==============================================================================
#if TAW_VIDEO
struct CamRecorder::Impl final : juce::Thread
{
    struct Slot
    {
        AVFrame* frame = nullptr;
        juce::int64 ticks = 0;
    };

    Impl (CamRecorder& o, Settings s) : Thread ("taw cam rec"), owner (o), settings (s) {}

    ~Impl() override
    {
        stopThread (10000);
        closeFile();

        for (auto& s : ring)
            av_frame_free (&s.frame);

        sws_freeContext (scaler);
    }

    // The camera's thread: the first frame sets the size and makes the ring.
    void push (const juce::Image& image, juce::int64 ticks)
    {
        if (stopping.load() || failed.load())
            return;

        if (ring.empty())
        {
            int fw = image.getWidth(), fh = image.getHeight();

            if (settings.maxHeight > 0 && fh > settings.maxHeight)
            {
                fw = juce::roundToInt ((double) fw * settings.maxHeight / fh);
                fh = settings.maxHeight;
            }

            fw &= ~1;
            fh &= ~1;

            if (fw <= 0 || fh <= 0)
                return;

            ring.resize ((size_t) juce::jmax (2, settings.ring));

            for (auto& s : ring)
            {
                s.frame = av_frame_alloc();
                s.frame->format = AV_PIX_FMT_YUV420P;
                s.frame->width = fw;
                s.frame->height = fh;

                if (av_frame_get_buffer (s.frame, 0) < 0)
                {
                    fail ("out of memory for the camera's frames");
                    return;
                }
            }

            owner.w = fw;
            owner.h = fh;
            owner.first = ticks;
            startThread (juce::Thread::Priority::low);
        }

        const auto head = written.load(), tail = taken.load();

        if (head - tail >= (juce::int64) ring.size())
        {
            ++owner.droppedFrames; // the encoder is behind: this frame goes
            return;
        }

        auto& slot = ring[(size_t) (head % (juce::int64) ring.size())];
        const juce::Image::BitmapData in (image, juce::Image::BitmapData::readOnly);
        const auto format = image.getFormat() == juce::Image::RGB ? AV_PIX_FMT_BGR24 : AV_PIX_FMT_BGRA; // JUCE's pixels are B, G, R (A) in memory
        auto* const was = scaler;
        scaler = sws_getCachedContext (scaler, image.getWidth(), image.getHeight(), format, slot.frame->width, slot.frame->height,
                                       AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);

        if (scaler == nullptr)
            return;

        // HD as BT.709, the rest as BT.601, as the encoder's stream says. Set once per context:
        // setting it again rebuilds the scaler's tables.
        if (scaler != was || ! colourSet)
        {
            const auto space = slot.frame->height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601;
            sws_setColorspaceDetails (scaler, sws_getCoefficients (SWS_CS_DEFAULT), 1, sws_getCoefficients (space), 0, 0, 1 << 16, 1 << 16);
            colourSet = true;
        }
        const uint8_t* src[4] = { in.data, nullptr, nullptr, nullptr };
        const int stride[4] = { in.lineStride, 0, 0, 0 };
        sws_scale (scaler, src, stride, 0, image.getHeight(), slot.frame->data, slot.frame->linesize);
        slot.ticks = ticks;
        written.store (head + 1);
        notify();
    }

    void fail (const juce::String& why)
    {
        {
            const juce::ScopedLock sl (errorLock);
            if (problem.isEmpty())
                problem = why;
        }
        failed = true;
    }

    bool openFile()
    {
        const auto path = owner.file.getFullPathName().toRawUTF8();
        owner.file.getParentDirectory().createDirectory();

        if (avformat_alloc_output_context2 (&out, nullptr, "matroska", path) < 0 || out == nullptr)
            return fail ("can't make an MKV"), false;

        const AVCodec* h264 = avcodec_find_encoder_by_name ("libx264");

        if (h264 == nullptr)
            return fail ("no H.264 encoder in this FFmpeg"), false;

        const auto& f = *ring.front().frame;
        codec = avcodec_alloc_context3 (h264);
        codec->width = f.width;
        codec->height = f.height;
        codec->pix_fmt = AV_PIX_FMT_YUV420P;
        codec->time_base = { 1, 1000 }; // milliseconds: each frame keeps its own time
        codec->framerate = { settings.fps, 1 };
        codec->gop_size = juce::jmax (1, settings.fps); // a keyframe a second: a seek decodes a second at most
        codec->max_b_frames = 0;                        // cheap decoding, no reordering
        codec->thread_count = 2;
        codec->rc_max_rate = (int64_t) settings.maxrateKbps * 1000;
        codec->rc_buffer_size = (int) (settings.maxrateKbps * 2000);
        codec->color_range = AVCOL_RANGE_MPEG;

        if (f.height >= 720)
        {
            codec->colorspace = AVCOL_SPC_BT709;
            codec->color_primaries = AVCOL_PRI_BT709;
            codec->color_trc = AVCOL_TRC_BT709;
        }
        else
        {
            codec->colorspace = AVCOL_SPC_SMPTE170M;
        }

        if ((out->oformat->flags & AVFMT_GLOBALHEADER) != 0)
            codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

        AVDictionary* x264 = nullptr;
        av_dict_set (&x264, "preset", settings.preset.toRawUTF8(), 0);
        av_dict_set (&x264, "crf", juce::String (settings.crf).toRawUTF8(), 0);
        av_dict_set (&x264, "tune", "zerolatency", 0); // no lookahead: little memory, frames out at once
        const bool opened = avcodec_open2 (codec, h264, &x264) >= 0;
        av_dict_free (&x264);

        if (! opened)
            return fail ("the H.264 encoder wouldn't start"), false;

        stream = avformat_new_stream (out, nullptr);

        if (stream == nullptr || avcodec_parameters_from_context (stream->codecpar, codec) < 0)
            return fail ("can't make an MKV"), false;

        stream->time_base = { 1, 1000 };

        if (avio_open (&out->pb, path, AVIO_FLAG_WRITE) < 0)
            return fail ("can't write " + owner.file.getFullPathName()), false;

        // Clusters of a second, written as they're made: a file never finished plays up to there.
        AVDictionary* mkv = nullptr;
        av_dict_set (&mkv, "cluster_time_limit", "1000", 0);
        av_dict_set (&mkv, "flush_packets", "1", 0);
        const bool header = avformat_write_header (out, &mkv) >= 0;
        av_dict_free (&mkv);

        if (! header)
            return fail ("can't write " + owner.file.getFullPathName()), false;

        headerWritten = true;
        packet = av_packet_alloc();
        return true;
    }

    bool encode (AVFrame* f)
    {
        if (avcodec_send_frame (codec, f) < 0)
            return false;

        for (;;)
        {
            const int r = avcodec_receive_packet (codec, packet);

            if (r == AVERROR (EAGAIN) || r == AVERROR_EOF)
                return true;

            if (r < 0)
                return false;

            av_packet_rescale_ts (packet, codec->time_base, stream->time_base);
            packet->stream_index = stream->index;

            if (av_interleaved_write_frame (out, packet) < 0)
                return false;
        }
    }

    void closeFile()
    {
        if (out != nullptr)
        {
            if (headerWritten)
                av_write_trailer (out);

            if (out->pb != nullptr)
                avio_closep (&out->pb);

            avformat_free_context (out);
            out = nullptr;
        }

        av_packet_free (&packet);
        avcodec_free_context (&codec);
    }

    void run() override
    {
        if (! openFile())
        {
            done = true;
            return;
        }

        int64_t lastPts = -1;

        for (;;)
        {
            const auto head = written.load(), tail = taken.load();

            if (tail == head)
            {
                if (stopping.load())
                    break;

                wait (20);
                continue;
            }

            auto& slot = ring[(size_t) (tail % (juce::int64) ring.size())];
            auto pts = (int64_t) std::llround (juce::Time::highResolutionTicksToSeconds (slot.ticks - owner.first.load()) * 1000.0);
            pts = std::max (pts, lastPts + 1); // two frames in one millisecond: still in order
            lastPts = pts;
            slot.frame->pts = pts;
            const bool ok = encode (slot.frame);
            taken.store (tail + 1);

            if (! ok)
            {
                fail ("couldn't write the cam");
                break;
            }

            ++owner.encoded;
        }

        if (! failed.load())
            encode (nullptr);

        closeFile();
        done = true;
    }

    CamRecorder& owner;
    Settings settings;
    std::vector<Slot> ring;
    std::atomic<juce::int64> written { 0 }, taken { 0 };
    std::atomic<bool> stopping { false }, failed { false }, done { false };
    SwsContext* scaler = nullptr; // the camera's thread
    bool colourSet = false;
    AVFormatContext* out = nullptr;
    AVCodecContext* codec = nullptr;
    AVStream* stream = nullptr;
    AVPacket* packet = nullptr;
    bool headerWritten = false;
    juce::CriticalSection errorLock;
    juce::String problem;
};

CamRecorder::CamRecorder (const juce::File& out, Settings s) : file (out)
{
    juce::String why;

    if (videoAvailable (why))
        impl = std::make_unique<Impl> (*this, s);
}

CamRecorder::~CamRecorder()
{
    stop();
    impl.reset();
}

void CamRecorder::push (const juce::Image& image, juce::int64 ticks)
{
    if (impl != nullptr)
        impl->push (image, ticks);
}

void CamRecorder::stop()
{
    if (impl != nullptr)
    {
        impl->stopping = true;
        impl->notify();
    }
}

bool CamRecorder::finished() const
{
    // Never had a frame (its thread never started), or the file's done.
    return impl == nullptr || first.load() < 0 || impl->done.load();
}

void CamRecorder::waitUntilFinished()
{
    stop();

    if (impl != nullptr)
        impl->stopThread (10000);
}

juce::String CamRecorder::error() const
{
    if (impl == nullptr)
    {
        juce::String why;
        videoAvailable (why);
        return why;
    }

    const juce::ScopedLock sl (impl->errorLock);
    return impl->problem;
}
#else
struct CamRecorder::Impl {};
CamRecorder::CamRecorder (const juce::File& out, Settings) : file (out) {}
CamRecorder::~CamRecorder() = default;
void CamRecorder::push (const juce::Image&, juce::int64) {}
void CamRecorder::stop() {}
bool CamRecorder::finished() const { return true; }
void CamRecorder::waitUntilFinished() {}
juce::String CamRecorder::error() const { return "take cams aren't built for this platform yet"; }
#endif

//==============================================================================
const CamSegment* CamTrack::at (juce::int64 pos) const
{
    auto it = std::upper_bound (segments.begin(), segments.end(), pos, [] (juce::int64 p, const CamSegment& s) { return p < s.from; });

    if (it == segments.begin())
        return nullptr;

    --it;
    return pos < it->to ? &*it : nullptr;
}

const CamSegment* CamTrack::after (juce::int64 pos) const
{
    auto it = std::upper_bound (segments.begin(), segments.end(), pos, [] (juce::int64 p, const CamSegment& s) { return p < s.from; });
    return it != segments.end() ? &*it : nullptr;
}

const CamTrack* CamMap::track (const juce::String& uid) const
{
    for (const auto& t : tracks)
        if (t.uid == uid)
            return &t;

    return nullptr;
}

//==============================================================================
juce::String renderCams (const std::vector<CamSegment>& segments, juce::int64 from, juce::int64 to, double sampleRate, const juce::File& out,
                         const std::function<bool()>& stop)
{
    if (segments.empty() || to <= from || sampleRate <= 0.0)
        return "no cam in the range";

    // One decoder per video, each opened once.
    std::map<juce::String, std::unique_ptr<VideoDecoder>> decoders;
    auto decoderFor = [&] (const juce::File& f) -> VideoDecoder*
    {
        auto& d = decoders[f.getFullPathName()];

        if (d == nullptr)
        {
            d = std::make_unique<VideoDecoder>();
            juce::String error;

            if (! d->open (f, error, 1))
                return nullptr;
        }

        return d->isOpen() ? d.get() : nullptr;
    };

    auto* firstDecoder = decoderFor (segments.front().video);

    if (firstDecoder == nullptr || firstDecoder->info().width <= 0)
        return "can't read " + segments.front().video.getFileName();

    const int w = firstDecoder->info().width & ~1, h = firstDecoder->info().height & ~1;
    CamRecorder::Settings settings;
    settings.maxrateKbps = h <= 360 ? 1500 : h >= 1080 ? 6000 : 3000;
    juce::String problem;

    {
        CamRecorder rec (out, settings);
        const juce::Image black (juce::Image::ARGB, w, h, true, juce::SoftwareImageType());
        juce::Image picture;
        constexpr int fps = 30;
        const auto tps = juce::Time::getHighResolutionTicksPerSecond();
        const auto frames = (juce::int64) std::ceil ((double) (to - from) / sampleRate * fps);
        int pushed = 0;
        size_t at = 0;

        for (juce::int64 n = 0; n < frames; ++n)
        {
            if (stop != nullptr && stop())
            {
                problem = "stopped";
                break;
            }

            const auto pos = from + (juce::int64) std::llround ((double) n * sampleRate / fps);

            while (at < segments.size() && segments[at].to <= pos)
                ++at;

            const juce::Image* frame = &black;

            if (at < segments.size() && segments[at].from <= pos)
                if (auto* d = decoderFor (segments[at].video); d != nullptr && d->seek (segments[at].seconds (pos, sampleRate)) >= 0)
                {
                    d->render (picture, w, h);
                    frame = &picture;
                }

            rec.push (*frame, n * tps / fps);
            ++pushed;

            // The encoder keeps up: nothing dropped.
            while (rec.frames() + rec.dropped() < pushed - 20 && rec.error().isEmpty() && ! rec.finished())
                juce::Thread::sleep (1);
        }

        rec.waitUntilFinished();

        if (problem.isEmpty())
            problem = rec.error();

        if (problem.isEmpty() && rec.frames() == 0)
            problem = "no frames";
    }

    if (problem.isNotEmpty())
        out.deleteFile();

    return problem;
}

//==============================================================================
namespace
{
struct GridChoice
{
    int columns = 1, rows = 1, cellW = 0, cellH = 0, captionH = 0;
    double pictureArea = -1.0;
};

GridChoice chooseGrid (int n, int w, int h, int captionMin, double aspect, int gap)
{
    GridChoice best;

    for (int c = 1; c <= n; ++c)
    {
        const int r = (n + c - 1) / c;
        const int cellW = (w - gap * (c - 1)) / c, cellH = (h - gap * (r - 1)) / r;

        if (cellW <= 0 || cellH <= 0)
            continue;

        const int captionH = captionMin > 0 ? juce::jmin (cellH / 2, juce::jmax (cellH / 5, captionMin)) : 0;
        const double pw = juce::jmin ((double) cellW, (double) (cellH - captionH) * aspect);
        const double area = pw * (pw / aspect);
        const int empty = c * r - n, bestEmpty = best.columns * best.rows - n;

        if (area > best.pictureArea + 0.5 || (std::abs (area - best.pictureArea) <= 0.5 && empty < bestEmpty))
            best = { c, r, cellW, cellH, captionH, area };
    }

    return best;
}
} // namespace

int camGridColumns (int n, int w, int h, int captionMin, double aspect, int gap)
{
    return n > 0 ? chooseGrid (n, w, h, captionMin, aspect, gap).columns : 0;
}

std::vector<CamCell> camGrid (int n, juce::Rectangle<int> within, int captionMin, double aspect, int gap)
{
    std::vector<CamCell> cells;

    if (n <= 0 || within.isEmpty())
        return cells;

    const auto g = chooseGrid (n, within.getWidth(), within.getHeight(), captionMin, aspect, gap);

    if (g.pictureArea < 0.0)
        return cells;

    // The cells, centred in the area as a block; the last row's centred on its own.
    const int usedW = g.columns * g.cellW + gap * (g.columns - 1), usedH = g.rows * g.cellH + gap * (g.rows - 1);
    const int x0 = within.getX() + (within.getWidth() - usedW) / 2, y0 = within.getY() + (within.getHeight() - usedH) / 2;

    for (int i = 0; i < n; ++i)
    {
        const int row = i / g.columns, column = i % g.columns;
        const int inRow = row == g.rows - 1 ? n - g.columns * (g.rows - 1) : g.columns;
        const int rowShift = (g.columns - inRow) * (g.cellW + gap) / 2;
        CamCell c;
        c.row = row;
        c.column = column;
        c.cell = { x0 + rowShift + column * (g.cellW + gap), y0 + row * (g.cellH + gap), g.cellW, g.cellH };
        c.area = c.cell.withTrimmedBottom (g.captionH);
        c.caption = c.cell.withTop (c.area.getBottom());
        auto pw = (double) c.area.getWidth(), ph = pw / aspect;

        if (ph > c.area.getHeight())
        {
            ph = c.area.getHeight();
            pw = ph * aspect;
        }

        // The picture sits at the bottom of its area, on top of its words.
        const auto pic = juce::Rectangle<double> (pw, ph).withCentre (c.area.toDouble().getCentre());
        c.picture = (g.captionH > 0 ? pic.withY (c.area.getBottom() - ph) : pic).toNearestInt().getIntersection (c.area);
        cells.push_back (c);
    }

    return cells;
}

//==============================================================================
struct CamPool::Slot
{
    juce::String uid;
    std::mutex busy; // one thread at a time decodes it

    // Under the pool's lock.
    int wantW = 0, wantH = 0;
    juce::int64 warmAt = -1;

    // The decoding thread's (under busy).
    std::unique_ptr<VideoDecoder> decoder = std::make_unique<VideoDecoder>(), ahead = std::make_unique<VideoDecoder>();
    juce::File decoderFile, aheadFile, failedFile;
    juce::int64 lastFrame = -2;
    juce::File lastFile;
    int lastW = 0, lastH = 0;
    juce::Image back;

    // Under shownLock.
    mutable std::mutex shownLock;
    juce::Image shown;
    juce::File shownVideo;
    juce::int64 shownFrame = -1;
    int serial = -1;
};

struct CamPool::Worker final : juce::Thread
{
    Worker (CamPool& p, int n) : Thread ("taw cams " + juce::String (n)), pool (p) {}
    ~Worker() override { stopThread (3000); }

    void run() override
    {
        while (! threadShouldExit())
            if (! pool.step())
                wait (3);
    }

    CamPool& pool;
};

CamPool::CamPool (std::function<juce::int64()> heard, int threads) : clock (std::move (heard))
{
    for (int i = 0; i < threads; ++i)
    {
        workers.push_back (std::make_unique<Worker> (*this, i + 1));
        workers.back()->startThread (juce::Thread::Priority::low); // the audio comes first
    }
}

CamPool::~CamPool() { workers.clear(); }

void CamPool::setMap (std::shared_ptr<const CamMap> m)
{
    const std::lock_guard<std::mutex> l (lock);
    map = std::move (m);
}

void CamPool::setWants (std::vector<Want> wants)
{
    const std::lock_guard<std::mutex> l (lock);
    std::map<juce::String, std::shared_ptr<Slot>> kept;

    for (const auto& w : wants)
    {
        auto it = slots.find (w.uid);
        auto s = it != slots.end() ? it->second : std::make_shared<Slot>();
        s->uid = w.uid;
        s->wantW = w.w;
        s->wantH = w.h;
        s->warmAt = w.warmAt;
        kept[w.uid] = s;
    }

    slots = std::move (kept); // a slot let go while a thread decodes it goes when the thread's done
}

std::shared_ptr<CamPool::Slot> CamPool::find (const juce::String& uid) const
{
    const std::lock_guard<std::mutex> l (lock);
    const auto it = slots.find (uid);
    return it != slots.end() ? it->second : nullptr;
}

juce::Image CamPool::picture (const juce::String& uid) const
{
    if (const auto s = find (uid))
    {
        const std::lock_guard<std::mutex> l (s->shownLock);
        return s->shown;
    }

    return {};
}

int CamPool::serial (const juce::String& uid) const
{
    if (const auto s = find (uid))
    {
        const std::lock_guard<std::mutex> l (s->shownLock);
        return s->serial;
    }

    return -1;
}

juce::File CamPool::shownVideo (const juce::String& uid) const
{
    if (const auto s = find (uid))
    {
        const std::lock_guard<std::mutex> l (s->shownLock);
        return s->shownVideo;
    }

    return {};
}

juce::int64 CamPool::shownFrame (const juce::String& uid) const
{
    if (const auto s = find (uid))
    {
        const std::lock_guard<std::mutex> l (s->shownLock);
        return s->shownFrame;
    }

    return -1;
}

// A turn: the next tile no other thread is on, brought up to the clock.
bool CamPool::step()
{
    std::vector<std::shared_ptr<Slot>> all;
    std::shared_ptr<const CamMap> m;

    {
        const std::lock_guard<std::mutex> l (lock);
        m = map;

        for (const auto& [uid, s] : slots)
            all.push_back (s);
    }

    if (m == nullptr || all.empty())
        return false;

    bool changed = false;
    const auto first = nextSlot.fetch_add (1);

    for (size_t i = 0; i < all.size(); ++i)
    {
        auto& s = *all[(first + i) % all.size()];
        std::unique_lock<std::mutex> busy (s.busy, std::try_to_lock);

        if (busy.owns_lock())
            changed = work (s, *m) || changed;
    }

    return changed;
}

bool CamPool::work (Slot& s, const CamMap& m)
{
    int w, h;
    juce::int64 warmAt;

    {
        const std::lock_guard<std::mutex> l (lock);
        w = s.wantW;
        h = s.wantH;
        warmAt = s.warmAt;
    }

    const auto* track = m.track (s.uid);

    if (track == nullptr || w <= 0 || h <= 0)
        return false;

    const auto t = warmAt >= 0 ? warmAt : clock();
    const auto* seg = track->at (t);
    bool changed = false;

    if (seg != nullptr)
    {
        // Its video: the one open, the one opened ahead, or open it now.
        if (seg->video != s.decoderFile)
        {
            if (seg->video == s.aheadFile && s.ahead->isOpen())
            {
                std::swap (s.decoder, s.ahead);
                std::swap (s.decoderFile, s.aheadFile);
            }
            else if (seg->video != s.failedFile)
            {
                juce::String error;
                s.decoderFile = seg->video;
                ++openCount;

                if (! s.decoder->open (seg->video, error, 1))
                {
                    s.failedFile = seg->video; // not tried every turn
                    s.decoderFile = {};
                }
            }
        }

        if (s.decoderFile == seg->video && s.decoder->isOpen())
        {
            const auto frame = s.decoder->seek (seg->seconds (t, m.sampleRate));

            if (frame != s.lastFrame || seg->video != s.lastFile || w != s.lastW || h != s.lastH)
            {
                if (frame >= 0)
                    s.decoder->render (s.back, w, h);

                {
                    const std::lock_guard<std::mutex> l (s.shownLock);

                    // Before the camera's first frame or after its last: black (the take is
                    // longer than its video).
                    if (frame >= 0)
                        std::swap (s.shown, s.back);
                    else
                        s.shown = {};

                    s.shownVideo = seg->video;
                    s.shownFrame = frame;
                    ++s.serial;
                }

                s.lastFrame = frame;
                s.lastFile = seg->video;
                s.lastW = w;
                s.lastH = h;
                changed = true;
            }
        }
    }

    // Ahead of a change of video within a second: the next one opened and on its first frame,
    // so the change is on time.
    if (warmAt < 0)
    {
        const auto* next = track->after (t);

        if (next != nullptr && next->from - t < (juce::int64) m.sampleRate && next->video != s.decoderFile && next->video != s.aheadFile
            && next->video != s.failedFile)
        {
            juce::String error;
            s.aheadFile = next->video;
            ++openCount;

            if (s.ahead->open (next->video, error, 1))
                s.ahead->seek (next->seconds (next->from, m.sampleRate));
            else
                s.aheadFile = {};
        }
    }

    return changed;
}
} // namespace taw
