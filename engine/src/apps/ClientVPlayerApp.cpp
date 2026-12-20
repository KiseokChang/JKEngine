#include <apps/ClientVPlayerApp.h>
#include <text/JKImGuiFont.h>  // ImGui 한글 폰트 정본
#include <json/JKJson.h>  // JSON 이스케이프 정본(docs/106 §2-5)

#include <apps/ClientIdlePolicy.h>
#include <apps/JKScrubClock.h>
#include <agent/JKAgentJson.h>
#include <imgui_impl_jkwindow.h>
#include <imgui.h>
#include "theme/JKThemeImGui.h"
#include <JKTextAtlas.h>
#include <JKWindow.h>
#include <SDL.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/avutil.h>
#include <libavutil/error.h>
#include <libavutil/rational.h>
}

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>  // OpenStage existence gate (#94 — 아래 원문 좌표)
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace jk {

namespace {

// Root window paints the dark clear color so the surface never flashes white
// behind the ImGui player panel (docs/23 §11 app idiom).
class VPlayerRoot : public JKWindow {
public:
    explicit VPlayerRoot(const std::string& title) : JKWindow(title) {}
    void OnPaintClient(JKDC& dc) override {
        const JKRect client = GetClientRect();
        const auto& t = jk::theme::current();
        dc.SetColor(t.appClearBg.r, t.appClearBg.g, t.appClearBg.b, 255);
        dc.FillRect(client);
    }
};

void FormatTime(char* buf, size_t n, double t) {
    if (t < 0) t = 0;
    const int total = static_cast<int>(t);
    std::snprintf(buf, n, "%02d:%02d", total / 60, total % 60);
}

std::string AvErr(int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(err, buf, sizeof(buf));
    return buf;
}

// Sanctioned semantic-red for open/playback error text (docs/45 theme token
// path; dedup per review MINOR-3 — was copy-pasted at 4 call sites).
const ImVec4 kErrorRed(1.0f, 0.4f, 0.4f, 1.0f);

// JSON string escape for agent-query args (same shape as the palette's
// EscapeJson / the server's JsonEsc: quotes, backslashes, control bytes).
std::string EscapeJson(const std::string& in) {
    // [docs/106 §2-5 통합] 구현 = json/JKJson.cpp (EscapeStrict)
    return jk::json::EscapeStrict(in);
}

// Brief-specified filter, verbatim (filedlg treats it as display text; the
// dialog app parses the *.ext list out of it).
constexpr const char* kVideoFilter =
    "동영상 (*.mp4;*.mkv;*.avi;*.webm;*.mov)";

// Reverse-cadence carry cap in seconds (docs/50 §10 final review): after a
// UI stall the clock delta folds back in at most this much, so a 5 s freeze
// replays as ~7 frames of backward motion, not a burst.
constexpr double kReverseCarryMax = 0.25;

// One decoded video frame in a single contiguous NV12 buffer (Y plane at
// offset 0, stride w; interleaved UV plane at offset w*h, stride w) — 3/8
// the bytes of the old RGBA layout (12 bpp vs 32 bpp, ~12.4 MB at 4K), so
// both the sws conversion and the SDL_UpdateNVTexture upload cost 62% less
// (the suspected 27 Hz render bottleneck, docs/50 §7.4-① — later measured
// NOT the bottleneck, §9). Odd-dimension sources keep RGBA (NV12 needs
// even w/h) — nv12 flags which layout this buffer holds. pix is a pooled
// shared buffer: at 4K a fresh allocation per frame measured ~20 ms; the
// pool recycles released slots (docs/50 §7). Ownership follows the
// refcount — frames parked in videoQ/jogRing or held by the last UI
// upload keep their buffer alive.
struct VideoFrame {
    double pts = 0;
    int w = 0, h = 0;
    bool nv12 = true;
    std::shared_ptr<std::vector<uint8_t>> pix;
};
static inline size_t bytesFor(int w, int h) { return (size_t)w * (size_t)h * 3 / 2; }
static inline size_t FrameBytes(const VideoFrame& vf) {
    return vf.nv12 ? bytesFor(vf.w, vf.h) : (size_t)vf.w * (size_t)vf.h * 4;
}

} // namespace

// PlayerCore owns everything FFmpeg/SDL-audio: demux+decode runs on a worker
// thread, the UI thread only snapshots state, pulls timed-out video frames and
// pokes paused/seek/volume. Decoded audio is pushed into a byte ring that the
// SDL audio callback drains — framesPlayed there is the A/V master clock
// (research doc's audio-master-clock rule). The server never sees pixels/PCM.
struct ClientVPlayerApp::PlayerCore {
    AVFormatContext* fmt = nullptr;
    AVCodecContext* vctx = nullptr;
    AVCodecContext* actx = nullptr;
    SwsContext* sws = nullptr;
    SwrContext* swr = nullptr;
    AVRational videoTb{};
    AVRational audioTb{};                    // demuxer seek domain for audio-only files
    int videoStream = -1, audioStream = -1;
    int videoW = 0, videoH = 0;
    int audioRate = 0;                       // output rate == input rate (no resample)
    static constexpr int kAudioCh = 2;       // always mix down/up to stereo S16
    double duration = 0;
    // Presentation-time origin. Streams need not start at 0 (MPEG-TS starts
    // ~1.4 s; MP4 audio can lag video). Video pts are normalized by
    // ptsOrigin, and the audio clock (which counts consumed samples from the
    // first played sample, i.e. from the audio stream's own start) by
    // audioRef = the audio start in UI time. Clock, seek targets and the UI
    // slider all live in [0, duration].
    double ptsOrigin = 0;                    // file start_time, seconds
    double audioLead = 0;                    // audio stream start - ptsOrigin
    double audioRef = 0;                     // clock value at framesPlayed==0
    double devLatency = 0;                   // device buffer period (got.samples/rate):
                                             // copied samples become audible this much later
    double fps = 0;                          // video frame rate (0 = unknown), for ±1F stepping
    bool useWallClock = false;               // files without usable audio

    // Even-dimension sources render NV12 (half the upload bytes); odd ones
    // keep RGBA (NV12 needs even w/h) — decided at open, spec §4.
    bool nv12Out = false;
    std::string lastError;

    // --- Async open state machine (vplayer-stability T1, spec D1) ------------
    // OpenPath only arms the format context + spawns the EXISTING worker; the
    // demux/codec bring-up runs as the worker's first stage (OpenStage), so a
    // hostile file can stall the worker but never the UI thread. The UI polls
    // `phase` through SnapNow; everything OpenStage writes before the
    // Running transition happens-before the UI's observation of it (same `m`).
    enum class Phase { Opening, Running, Failed };
    Phase phase = Phase::Opening;
    std::string openPath_;                       // path the worker opens
    std::chrono::steady_clock::time_point openDeadline{}; // set pre-spawn (UI)
    std::atomic<bool> cancelOpen{false};         // interrupt_callback: abort now
    std::atomic<bool> openDeadlineActive{true};  // open-phase guard; disarmed
                                                 // once playback starts
    int eagainStreak = 0;                        // consecutive av_read_frame EAGAIN
    // Consecutive decode failures. Worker (audio) and the video decode thread
    // both bump it, so it must be atomic (DecodeFail takes m; the counter
    // bump itself stays lock-free).
    std::atomic<int> decodeFailStreak{0};        // consecutive decode failures

    std::mutex m;                            // decode/transport state
    std::condition_variable cv;
    std::mutex ringM;                        // audio ring only (SDL callback takes this)
    std::condition_variable cvRing;
    std::thread worker;
    bool workerDone = false;                 // worker set before its last cv notify
    std::atomic<bool> paused{false};         // atomic: ClockNow reads it under ringM
    bool ended = false, stop = false, wantSeek = false;
    bool jogSeek = false;                    // setter-owned: pending seek is a scrub (keyframe-only)
    std::atomic<bool> jogging{false};        // scrub drag in progress: worker skips audio decode
    double seekTarget = 0;
    double dropBeforePts = -1;               // frames older than this are stale (post-seek)
    // Audio twin of dropBeforePts. Worker-thread-only (written by the seek's
    // Ok stage, read by the worker's read loop — never the UI thread, so no
    // lock). The demuxer seek restarts BOTH tracks at the landing keyframe
    // (mp4 aligns every stream to the video keyframe's DTS), so after a
    // keyframe-clamped backward seek the first audio packets sit up to a
    // whole GOP below the clock target. Decoding them into the ring fills it
    // with content the clock has already passed and parks the demuxer on the
    // full ring BELOW the video clock gate — the decode-forward then never
    // reaches dropBeforePts, videoQ stays empty and the picture freezes on
    // the pre-seek frame (the jog fallback wedge: ±1F cannot revive, the
    // landing keyframe is the same). Dropped at the source instead; the
    // first packet at/above the target disarms the gate. This also removes
    // the latent A/V desync of keyframe-clamped seeks (landing-position
    // audio played over target-position video).
    double audioSkipBelow = -1;
    bool postSeekJump = false;               // gate-starved first frame may display (see PopVideoFrame)
    uint64_t seekGen = 0;                    // bumped on seek; in-flight audio pushes abort
    // Seek generation for the video gate loop (VideoLoop). Stage (a) bumps it
    // under m; the gate loop compares against the value it captured at
    // dequeue. wantSeek alone cannot abort a hold: the worker consumes
    // wantSeek at its loop top and a PARKED worker (ended) completes the
    // whole seek in a few ms, so the gate loop's 10 ms poll can miss the
    // window entirely and hold the pre-seek packet forever — the pinned
    // paused clock never advances the gate past it, the decode-forward never
    // runs and the picture freezes (the jog fallback wedge, which ±1F cannot
    // revive: its seek window is just as short). A generation survives that
    // race — stage (a) bumps it before stage (b)'s I/O and it never unwinds,
    // so the very next poll sees the change. Relaxed is enough: the gate
    // loop re-reads it every poll under m, and stage (a) writes it under m.
    std::atomic<uint64_t> vSeekSeq{0};

    // Failed-seek correction (T2, spec D3). Stage (a) snapshots the audio
    // clock + ring + stale-frame gates under the same locks it mutates them;
    // the wall-clock snapshot is taken in SeekCommon because THAT rebase runs
    // at request time on the UI thread. On a failed avformat_seek_file the
    // whole snapshot goes back (the demuxer never moved, so the restored
    // pipeline stays consistent) and seekError surfaces a one-shot notice.
    double undoAudioRef = 0;
    uint64_t undoFramesPlayed = 0;
    size_t undoRingR = 0, undoRingW = 0;
    double undoDropBeforePts = -1;
    bool undoPostSeekJump = false, undoEnded = false;
    double undoWallBase = 0, undoWallAccum = 0;
    std::chrono::steady_clock::time_point undoWallStart{};
    bool undoWallPlaying = false;
    // The snapshot must describe the last REAL position, never an
    // intermediate park (review MINOR-1): while a seek is between stage (a)
    // and its stage-(c) outcome, superseding requests (SeekCommon) and
    // chained stage-(a) passes skip the capture, so one snapshot survives
    // the whole supersede cascade and is consumed only by the cascade's
    // final Failed exit.
    bool seekInFlight = false;
    std::string seekError;                   // one-shot failed-seek notice (under m)
    std::chrono::steady_clock::time_point seekErrorAt{};

    // Pending decoded-frame cap. Must hold a decode burst: the clock gate
    // passes B-frame-reordered packets in clumps (3-4 frames decoded back to
    // back), and the display drop rule below keeps unexpired frames queued,
    // so the queue temporarily carries them. 6 slots ~ 200 ms at 30 fps /
    // ~120 ms at 50 fps (~75 MB at 4K NV12).
    static constexpr size_t kVideoQMaxFrames = 6;
    std::deque<VideoFrame> videoQ;

    // --- Jog frame-scrub history ring (spec 2026-09-15 §3.1) -------------
    // Retained decoded-frame suffix: the dial's instant-reverse window.
    // Contiguous decoded pixels — keyframe boundaries do NOT clear it (only
    // a seek does, stage (a)); GOP is a FALLBACK-path concept only. Trimmed
    // at push time to kJogRingMaxSecs / kJogRingMaxBytes; no backpressure —
    // the caps are the bound. The span cap yields to display protection
    // (never evict the frame under/just behind jogTargetPts); the byte cap
    // is absolute. m-protected (same domain as videoQ).
    static constexpr double kJogRingMaxSecs = 16.0;   // was 10.0 — spec 2026-09-24 §3.1
    static constexpr size_t kJogRingMaxBytes = (size_t)6144 * 1024 * 1024; // was 1.5GB — user-approved 2026-09-24: 4K now fills the full 16s span (6GB ≈ 4K NV12 ×16s) instead of ~4s
    std::deque<VideoFrame> jogRing;
    size_t jogRingBytes = 0;
    // Live jog dial target (UI time). -1 = no frame-scrub session. Written
    // by JogTo under m; read by the video thread's clock gate and JogFrame
    // (UI thread). (The fallback scrub seek — SeekCommon scrub branch —
    // feeds it too, armed with the UI switch: Task 3.)
    double jogTargetPts = -1;
    // Backward chain refill (Task 3, docs/50 §11): when the dial comes within
    // kRefillAheadSecs of the ring front, the video worker decodes the GOP
    // *before* the front and prepends it (ScrubChainExtend), so backward
    // scrubbing walks decoded frames instead of falling back to a keyframe
    // seek. kChainBackSecs is how far below the front the demuxer lands for
    // that decode — the landing rewind the decode must crawl forward through.
    // Both 2.0 s: the refill triggers while the dial is still ~2 s above the
    // front, so the extension is ready before the dial reaches it.
    static constexpr double kRefillAheadSecs = 2.0;
    static constexpr double kChainBackSecs = 2.0;
    // Chain-refill handshake (video thread -> worker -> video thread), all
    // under m. The demuxer (fmt) is worker-owned, so the backward seek runs
    // on the WORKER loop top — serialized with DoSeekStages by that loop, the
    // only place either seek can start, so fmt is never touched by two
    // threads at once. chainReq is armed by ScrubChainExtend (video thread);
    // the worker answers with DoChainSeekStage: drain vPktQ, flush codecs,
    // avformat_seek_file backward (m released — stage-(b) precedent), then
    // chainArmed (chainFail on a failed seek). NOT a user seek: vSeekSeq is
    // never bumped, the clock/audio domains never move, jogRing is never
    // cleared — a superseding user seek invalidates the refill purely via
    // the vSeekSeq/wantSeek aborts ScrubChainExtend checks per packet.
    bool chainReq = false, chainArmed = false, chainFail = false;
    // Anti-seek-spam guard: lo of the last chain attempt. A retry with the
    // front unmoved lands the SAME keyframe (the landing is position-based),
    // so a front that cannot move backward (no earlier keyframe — documented
    // cap behavior, the display just stalls at lo) must not re-seek every
    // 10 ms gate poll. Reset wherever the ring is rebuilt (user seek) or a
    // session ends, so a later attempt at the same lo gets a fresh chance.
    // (Task 3 fix: the prepend sink's trim now evicts from the BACK
    // (TrimRingBack), so cap pressure can no longer move the front up — an
    // unmoved front after an attempt means a genuine zero-extension, which is
    // exactly what this guard must block.)
    double chainTriedLo = -1;

    // Backward prefill (#101 T1, plan 2026-10-12): while a reverse jog
    // session is under way, the same chain-refill machinery above becomes a
    // PROACTIVE backfill — the ring front is kept kPrefillAheadSecs BELOW the
    // dial instead of the legacy 2 s panic lead, so a backward walk almost
    // never outruns the ring into the keyframe-seek wedge (the user verdict
    // "backward는 프레임 단위로 안되는 듯" = the on-demand refill meeting the
    // dial at the front). Each fill is ONE chain landing (the demuxer lands
    // deep below the front and decodes forward to the seam), so ~12 s arrive
    // per pass instead of one 2 s notch.
    //
    // Decoder-context policy (the plan's measured decision, option b): the
    // prefill reuses the SESSION's AVCodecContext on the video decode thread
    // during its idle — the gate-hold of a near-due packet, or the park
    // escape below (VideoLoop) when the queue is empty. A separate context
    // (option a) would double decoder memory at 4K and duplicate
    // open/flush/OOM lifecycle code for zero benefit: the pass's work IS a
    // session-path-shaped seek+decode (same landing semantics), the ring
    // stays a single writer, fmt stays worker-owned (the chain handshake
    // already serializes it at the loop top), and during any armed prefill
    // the transport is auto-PAUSED (a reverse session always pauses) — so
    // idle-time reuse cannot starve playback or session UI.
    //
    // Depth is discretionary (plan user-gate 2 — adjust kPrefillAheadSecs on
    // a verdict). prefillBack is m-protected, UI-armed per DIRECTION event
    // (arm: « toggle-on / a backward tick / a backward drag; disarm: forward
    // move, any seek, session end — SetJog(false) — and OpenPath, where a
    // fresh core starts inert).
    static constexpr double kPrefillAheadSecs = 10.0;
    bool prefillBack = false;
    // Pre-fill pass beacon (T2 fix r2, #108 post): true for the whole span of
    // a ScrubChainExtend pass decode loop (the video thread owns it — set at
    // the loop's entrance, cleared at its every exit). The UI's 400 ms legacy
    // release gate reads it to HOLD the session exit while a pass is still
    // filling (see the wheel block in BuildUi): releasing mid-pass closed the
    // session and the next tick re-entered with a fresh dial seed = the pass
    // frontier frame — the dial truth vanished between sessions (x107b's
    // landing err 9.003 lineage). Relaxed suffices: the UI's hold decision is
    // frame-late tolerant the same way its 16 ms gate already is.
    std::atomic<bool> passActive{false};

    // Pixel buffer pool for decoded frames (NV12, or RGBA for odd dims;
    // video-thread-only state): see the VideoFrame comment. Slots whose
    // refcount dropped to 1 (only the pool holds them) are recycled; the
    // cap bounds pathological bursts.
    std::vector<std::shared_ptr<std::vector<uint8_t>>> vPool;

    // --- Demux/decode split (docs/50 follow-up, 4K playback root fix) ----
    // The demux position runs up to the audio ring's 600 ms horizon ahead of
    // the presentation clock (audio-first refill), but a decoded 4K frame
    // is tens of MB (33 MB RGBA, ~12.4 MB NV12) — the old 3-frame videoQ
    // could never span that lead,
    // so every decoded frame was "future", the display starved ~90% of its
    // ticks and then collapsed several frames at once (freeze-then-jump), and
    // the T3 refill windows skipped mid-GOP video packets on top (dav1d
    // corruption). Video PACKETS, in contrast, are ~100 KB at 4K AV1 — so
    // the worker only ENQUEUES video packets into this bounded queue and a
    // dedicated decode thread drains it gated by the presentation clock:
    // decode just-in-time (packet order preserved — the reference chain
    // stays intact), convert, push to videoQ. At most a few decoded frames
    // exist at any moment, and no video packet is ever skipped.
    std::mutex vPktM;
    std::condition_variable vPktCv;
    std::deque<AVPacket*> vPktQ;             // owned packets (av_packet_ref'd)
    size_t vPktQBytes = 0;
    std::thread vthread;                     // video decode thread
    // ~16 MB ≈ 5 s of 4K AV1 packets. For A/V files the audio ring's own
    // backpressure parks the demuxer well before this; the bound exists for
    // video-only files (no ring to park on) so read-ahead cannot swallow the
    // whole file into memory.
    static constexpr size_t kVPktQMaxBytes = 16u * 1024 * 1024;
    // Decode clock gate lead, in seconds past ClockNow(). Small by design:
    // it is the queue-span headroom, and anything larger only adds display
    // latency (frames render when the clock reaches them).
    static constexpr double kVideoLead = 0.05;
    // Clump lead (docs/50 section 9 residual, task 5): with B-frame reordering
    // the gate passes a P packet once the P's OWN pts is within the lead, and
    // the lower-pts B packets attached behind it then cascade through
    // immediately (their pts already satisfies the condition) — decode output
    // arrives as a 3-frame clump whose tail B frames land ~1-2 frame intervals
    // AFTER their display time (measured push lateness: 480p +22-30 ms avg,
    // 4K +5-16 ms), so the display side drops them as expired. Widening the
    // gate lead by the clump width (P + its 2 attached B frames) lets the
    // whole clump through early enough that its tail arrives in the future,
    // where PopVideoFrame (task 4) keeps it queued until its turn. This
    // advances DECODE start only — display timing is still decided by the
    // PopVideoFrame clock gate, so A/V sync is untouched. Cost: ~2 frames of
    // extra decode-ahead (~67 ms @30 fps, ~40 ms @50 fps) and +2 frames in
    // the video pipeline/pool. Set from fps at open (clamped [1,240] there,
    // so always finite); the 30 fps seed covers streams whose fps stays
    // unknown.
    static constexpr double kClumpFrames = 2.0;
    double clumpLead = kClumpFrames / 30.0;
    // Frame-threaded decoders (dav1d with auto threads) emit a frame N
    // packets after N was sent — the decoder is a pipeline of depth D, and
    // throughput requires ~D packets in flight. Gating packets by a small
    // fixed lead leaves the pipeline starved (measured: dav1d fell to
    // 17 fps with a 120 ms runway vs 84 fps unthrottled). So the gate adds
    // the MEASURED pipeline delay (sent-packet pts minus received-frame
    // pts, EMA-smoothed; seeded from has_b_frames/fps at open). This both
    // saturates the decoder and keeps the emitted frames near-due — the
    // runway exists inside the decoder, not in decoded frames.
    double vPipeDelay = 0;
    // Seed only (see vPipeDelay): has_b_frames measured in OpenStage once
    // fps is known, in seconds.
    double vDecodeDelay = 0;
    // vctx is touched by the video thread (send/receive) and the worker
    // (DoSeekStages stage-(a) flush); this mutex serializes them. Held only
    // across the codec calls — never across an m acquisition (lock order:
    // m -> vdecM on the seek side; the video thread takes vdecM alone and
    // releases it before touching m, so no nesting inversion exists).
    std::mutex vdecM;

    // Audio byte ring (S16 stereo). One byte of slack distinguishes full/empty.
    uint8_t* ring = nullptr;
    size_t ringCap = 0, ringR = 0, ringW = 0;
    uint64_t framesPlayed = 0;               // master clock, in sample frames
    std::atomic<float> volume{0.8f};

    // --- Audio-first refill water marks (T3, spec 1b) --------------------
    // Derived from the opened stream's format in OpenStage (rate x stereo x
    // 2 bytes x ms — the same arithmetic as the ring capacity comment). The
    // T3 refill-window video-skip branch was removed with the demux/decode
    // split (video packets no longer delay the worker's audio decode, so
    // audio-first is structural), but the marks still document the ring's
    // intended depth and remain the reference for future pacing work.
    size_t audioLowWater = 0, audioHighWater = 0; // 200 / 600 ms in ring bytes

    // Lock-free diagnostics the SDL callback maintains (relaxed atomics
    // only — that thread must stay lock-light; ringM above is all it takes).
    std::atomic<uint64_t> underruns{0};     // silence-fill callbacks, cumulative
    std::atomic<bool> audioEof{false};      // no further audio will be produced:
                                            // demuxer EOF/read-error/decode-fail
                                            // park, or the refill dry cap (audio
                                            // stream ended before video) —
                                            // post-EOF silence is not starvation

    SDL_AudioDeviceID dev = 0;
    bool audioDeviceFailed = false;          // SDL open failed: silent playback (T3)

    // Wall-clock fallback (no audio) — UI-thread-only, no lock needed.
    std::chrono::steady_clock::time_point wallStart{};
    double wallAccum = 0, wallBase = 0;
    bool wallPlaying = true;

    ~PlayerCore() { Close(); }

    size_t RingUsedLocked() const { return (ringW + ringCap - ringR) % ringCap; }
    size_t RingFreeLocked() const { return ringCap - 1 - RingUsedLocked(); }

    static double WallSec(std::chrono::steady_clock::time_point tp) {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - tp).count();
    }

    double ClockNow() {
        if (useWallClock) {
            double t = wallBase + wallAccum + (wallPlaying ? WallSec(wallStart) : 0.0);
            if (duration > 0) t = std::min(t, duration);
            return t;
        }
        std::lock_guard<std::mutex> lk(ringM);
        if (!audioRate) return 0.0;
        double t = audioRef + (double)framesPlayed / audioRate;
        // framesPlayed counts samples *copied to* the device; they become
        // audible one device-buffer period later, so track the audible
        // position while playing. While paused the rebase already pins the
        // clock exactly on the seek target — subtracting here would make
        // paused frame-stepping drift one period per step.
        if (!paused.load(std::memory_order_relaxed)) t -= devLatency;
        // The audio stream can outlive the video by encoder tail padding
        // (AAC priming/padding); the clock must not display past the end.
        if (duration > 0) t = std::min(t, duration);
        return std::max(0.0, t);
    }

    struct Snap {
        bool opened = false, paused = false, ended = false;
        bool opening = false, openFailed = false; // async-open state (D1)
        double pos = 0, dur = 0;
        float vol = 0.8f;
        std::string error;                    // classified stop reason (T1)
        std::string seekError;                // one-shot failed-seek notice (T2)
        std::chrono::steady_clock::time_point seekErrorAt{};
        bool audioDeviceFailed = false;       // SDL open failed: silent playback (T3)
        double jogRingLo = -1;                // oldest retained jog-ring pts (-1 = empty)
    };

    Snap SnapNow() {
        std::lock_guard<std::mutex> lk(m);
        Snap s;
        s.opening = phase == Phase::Opening;
        s.openFailed = phase == Phase::Failed;
        s.opened = phase == Phase::Running && fmt != nullptr;
        s.paused = paused;
        s.ended = ended;
        // ClockNow reads OpenStage-written state (duration/useWallClock/...)
        // that is only safe after the m-ordered Running transition — during
        // Opening the worker is mid-write, so skip the clock entirely.
        if (s.opened) s.pos = ClockNow(); // lock order m -> ringM, consistent
        if (s.opened) s.dur = duration;   // same race as ClockNow (review MINOR-1)
        s.vol = volume.load(std::memory_order_relaxed);
        s.error = lastError;
        s.seekError = seekError;
        s.seekErrorAt = seekErrorAt;
        s.jogRingLo = jogRing.empty() ? -1.0 : jogRing.front().pts;
        // Written in OpenStage before the m-held Running transition, so
        // reading it under m is safe (same happens-before as duration).
        s.audioDeviceFailed = audioDeviceFailed;
        return s;
    }

    // True once OpenStage finished successfully (happens-before boundary for
    // the worker-written decode state the UI reads locklessly: videoW, fps...).
    bool IsRunning() {
        std::lock_guard<std::mutex> lk(m);
        return phase == Phase::Running;
    }

    void SetPaused(bool p) {
        {
            std::lock_guard<std::mutex> lk(m);
            if (paused == p) return;
            paused = p;
            if (useWallClock) {
                if (p) { wallAccum += WallSec(wallStart); wallPlaying = false; }
                else   { wallStart = std::chrono::steady_clock::now(); wallPlaying = true; }
            }
            cv.notify_all();
        }
        if (dev) SDL_PauseAudioDevice(dev, p ? 1 : 0);
    }

    void SetVolume(float v) { volume.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed); }

    // User A/V offset, seconds. Positive = audio later relative to video
    // (PotPlayer-style "음성 지연"). Applied ONLY as a display-gate shift in
    // SyncVideoTexture — the clock/seek domain stays pure, so scrubbing and
    // frame stepping never accumulate the offset.
    std::atomic<float> avDelay{0.0f};
    void SetAvDelay(float v) {
        avDelay.store(std::clamp(v, -1.0f, 1.0f), std::memory_order_relaxed);
    }

    // Seek() = precision (decode forward to the target). SeekScrub() = jog-dial
    // scrub (keyframe-only). Both write the flag together with the target
    // under m, so a pending seek always carries the flag of the LAST request —
    // scrub-then-release coalesces into one precision seek (latest-wins).
    void Seek(double t) { SeekCommon(t, false); }
    void SeekScrub(double t) { SeekCommon(t, true); }

    void SeekCommon(double t, bool scrub) {
        if (duration > 0) t = std::clamp(t, 0.0, duration);
        std::lock_guard<std::mutex> lk(m);
        wantSeek = true;
        seekTarget = t;
        jogSeek = scrub;
        // The fallback scrub seek (ring start crossed) ALSO feeds the jog
        // display: JogFrame shows each decoded frame as decode creeps toward
        // the target, so the fallback is frame-smooth too, not a keyframe pop.
        if (scrub) jogTargetPts = t;
        // Any seek (user precision, scrub fallback included) rebuilds the
        // ring from a new demux position — a prefill aimed at the old front
        // is meaningless the moment stage (a) clears it. Re-arming is the
        // callers' business and differs by leg (T1 fix r1, review I-1): a
        // wheel/drag session re-arms on the next backward tick/spin, a «
        // session re-arms in the shared pump's reverse cadence; a lone
        // precision seek stays disarmed until the next backward input.
        prefillBack = false;
        // A fresh request supersedes a failed-seek notice, and the wall-clock
        // rebase below happens HERE (request time, UI thread) — so the
        // pre-seek values for the failed-seek restore must be captured now,
        // before they are overwritten.
        seekError.clear();
        // While a seek is in flight the snapshot already holds the last real
        // position; re-capturing here would record the intermediate park of
        // the seek being superseded (review MINOR-1).
        if (!seekInFlight) {
            undoWallBase = wallBase;
            undoWallAccum = wallAccum;
            undoWallStart = wallStart;
            undoWallPlaying = wallPlaying;
        }
        if (useWallClock) {
            if (wallPlaying) { wallAccum += WallSec(wallStart); }
            wallBase = t;
            wallAccum = 0;
            wallStart = std::chrono::steady_clock::now();
            wallPlaying = !paused;
        }
        cv.notify_all();
        // RingPush parks on cvRing (never on cv) whenever the ring is full —
        // which while PAUSED is permanent: the SDL device is stopped, nothing
        // drains, so the predicate's ring-space escape never opens. A seek
        // that only notified cv left the worker parked there forever (the
        // clock/video froze at the pre-seek position; T4 e2e symptom ③).
        // Notify cvRing under ringM — the same shape Close/TryClose use — so
        // the parked worker wakes and re-evaluates a predicate that now also
        // sees wantSeek. Lock order m -> ringM (documented), and holding
        // ringM closes the check-vs-park window on the waiter side.
        {
            std::lock_guard<std::mutex> lk2(ringM);
            cvRing.notify_all();
        }
        // Same reasoning for the video side: the decode thread's clock-gate
        // hold must re-see wantSeek (it drops the held pre-seek packet), and
        // a demuxer parked on a full vPktQ must escape to run the seek.
        // Lock order m -> vPktM (same shape as the ring notify above).
        {
            std::lock_guard<std::mutex> lk2(vPktM);
            vPktCv.notify_all();
        }
    }

    // Jog dial target update (frame-scrub): zero-blocking. The UI thread
    // calls this every frame the dial moves; the video thread's clock gate
    // re-evaluates against it on its 10 ms poll — no notify needed.
    void JogTo(double t) {
        if (duration > 0) t = std::clamp(t, 0.0, duration);
        std::lock_guard<std::mutex> lk(m);
        jogTargetPts = t;
    }

    // UI thread: the frame to display for the live jog target — the newest
    // decoded frame at or before jogTargetPts. Nothing is popped: dialing
    // back re-displays history straight from the ring (the ring holds every
    // decoded frame, videoQ included — videoQ pushes also ring-push).
    bool JogFrame(VideoFrame& out) {
        std::lock_guard<std::mutex> lk(m);
        if (jogTargetPts < 0) return false;
        // Half-frame tolerance: the dial target is continuous time, decoded
        // pts are quantized — pick the frame the target lands on.
        const double eps = fps > 0.0 ? 0.5 / fps : 0.005;
        for (auto it = jogRing.rbegin(); it != jogRing.rend(); ++it) {
            if (it->pts <= jogTargetPts + eps) {
                out = *it; // shared_ptr copy — the frame stays for re-display
                return true;
            }
        }
        return false;
    }

    // Jog mode: while scrubbing (usually paused) the audio ring never drains,
    // so RingPush would park the worker mid-GOP and stall video decode. Skip
    // audio decode entirely — packets are still read + unref'd, keeping the
    // demuxer position in sync for the next seek.
    void SetJog(bool j) {
        jogging.store(j, std::memory_order_relaxed);
        if (!j) {
            std::lock_guard<std::mutex> lk(m);
            jogTargetPts = -1; // stale gate input must not outlive the session
            chainTriedLo = -1; // the next session gets a fresh refill chance
            prefillBack = false; // session exit stops the prefill (#101 T1)
        }
    }

    // Prefill arm/disarm (UI thread, #101 T1). Every direction change routes
    // here (see the members docs): a backward move arms, a forward move or
    // any seek disarms, and the pass machinery's per-packet aborts unwind an
    // in-flight fill promptly. No side effects — the flag only widens the
    // ScrubChainExtend window and deepens the next chain landing.
    void SetJogPrefill(bool on) {
        std::lock_guard<std::mutex> lk(m);
        prefillBack = on;
    }

    // Creep-display policy (#103 fix 1, user verdict 2026-10-12 "다시 GOP단위로
    // 움직이고 재생은 GOP안에서 순방향으로만 되는듯"): while the session's
    // decode front is BEHIND the dial target, JogFrame's "newest at/below the
    // dial" fallback shows the decode's frontier — the wedged fallback creep
    // walks the picture FORWARD through a GOP (the keyframe landing → forward
    // decode → target). When the TARGET is also BELOW the shown picture, that
    // motion is the opposite of what the user asked: hold the last displayed
    // frame instead, and surface a backfill status; the natural ahead-creep
    // (target above the shown, forward walk) displays as-is (원존).
    // m-protected snapshot for the UI thread.
    struct CreepState {
        bool holding = false; // display hold in force this frame
        double target = 0;    // session dial target (UI time)
        double frontier = -1; // decode front = the ring's newest pts
        double shownGap = 0;  // target distance below the shown frame
    };
    CreepState CreepAgainst(double shownPts) {
        std::lock_guard<std::mutex> lk(m);
        CreepState s;
        if (jogTargetPts < 0) return s;
        s.target = jogTargetPts;
        s.frontier = jogRing.empty() ? -1.0 : jogRing.back().pts;
        s.shownGap = shownPts - jogTargetPts;
        // Hold = the dial's truth is not served yet by the decode AND pulls
        // backward from the picture. 3-frame slacks: below them the walk's
        // normal ring hits / near-caught decode are not creep (a decode
        // within 3 frames of the dial IS the next hit).
        s.holding = jogTargetPts < shownPts - 3.0 / (fps > 0.0 ? fps : 30.0) &&
                    s.frontier >= 0.0 &&
                    s.frontier < jogTargetPts - 3.0 / (fps > 0.0 ? fps : 30.0);
        return s;
    }

    // Three-stage seek (T2, spec D3). Runs on the worker; takes and releases
    // `lk` itself. The point of the split: avformat_seek_file is blocking disk
    // I/O, and it used to run under `m` — freezing the UI thread's SnapNow
    // (and the jog knob) for the whole seek. Now only the cheap transport
    // mutations hold locks; the I/O runs with `m` RELEASED.
    //
    //   (a) under m/ringM — flush queues + codecs, snapshot the pre-seek
    //       state, park the clock at the target (dropBeforePts / seekGen).
    //   (b) m RELEASED   — avformat_seek_file (the disk I/O). SnapNow,
    //       SetPaused and a newer SeekCommon all proceed meanwhile.
    //   (c) m re-acquired — three outcomes:
    //         stop or a newer seek request arrived  -> Superseded: discard
    //             everything this seek did (the newer request's stage (a)
    //             re-flushes and re-rebases; it owns the pipeline).
    //         avformat_seek_file < 0                -> Failed: restore the
    //             stage-(a) snapshot (the demuxer never moved, so the restored
    //             clock/ring/gates are consistent with it again), surface a
    //             one-shot notice, and keep playing from the pre-seek
    //             position. No decode-forward fallback — this task is failure
    //             correction, not long-range scan.
    //         otherwise                             -> Ok: demux continues from
    //             the new position.
    //
    // Scrub seeks are keyframe-only: dropBeforePts = -1 keeps every decoded
    // frame, so the landing keyframe displays immediately and decode creeps
    // toward the target (the pop gate converges as videoQ drains). NOPTS
    // frames are already rejected by pts < 0 in DecodeVideoPacket, so -1.0 is
    // a safe "drop nothing" sentinel.
    enum class SeekResult { Ok, Failed, Superseded };

    SeekResult DoSeekStages(std::unique_lock<std::mutex>& lk) {
        // ---- Stage (a): under m — flush, snapshot, park the clock. ---------
        double t = seekTarget;
        if (duration > 0) t = std::clamp(t, 0.0, duration);
        // Capture the undo baseline only when no seek is in flight (review
        // MINOR-1): a chained stage (a) after a superseded seek would
        // otherwise snapshot the parked (never-rendered) clock of the seek
        // it supersedes, and a later failure would "restore" to that
        // phantom instead of the real position.
        const bool captureUndo = !seekInFlight;
        if (captureUndo) undoEnded = ended;
        // With a negative user A/V offset the display gate sits at
        // clock + avDelay (< t), so the first pushable frame (t - 0.05)
        // would exceed the gate and nothing pops until the clock crawls
        // |avDelay| forward — a frozen picture after every seek, forever
        // while paused. Extend the stale cutoff to cover the shifted gate
        // (positive offsets need nothing: the gate is in the future).
        if (captureUndo) {
            undoDropBeforePts = dropBeforePts;
            undoPostSeekJump = postSeekJump;
        }
        dropBeforePts = jogSeek
                            ? -1.0
                            : t - 0.05 +
                                  std::min(0.0, (double)avDelay.load(std::memory_order_relaxed));
        postSeekJump = true;
        // Invalidate the video gate loop's in-hand packet (see vSeekSeq): it
        // was dequeued before this flush and is pre-seek, even though the
        // queue drain below cannot see it.
        vSeekSeq.fetch_add(1, std::memory_order_relaxed);
        videoQ.clear();
        // The jog ring is pre-seek history: drop it so the ring rebuilds
        // from the landing position (dropBeforePts guard keeps stale
        // frames out of both queues at push time).
        jogRing.clear();
        jogRingBytes = 0;
        // The ring rebuilt from the landing position: a chain-refill attempt
        // against the old front says nothing about the new one (chainTriedLo
        // docs — the anti-spam guard must not block the post-seek front).
        chainTriedLo = -1;
        // vctx is decoded on the video decode thread now (demux/decode
        // split): serialize the flush against its send/receive. The hold is
        // bounded by one packet's decode (~20 ms); DecodeVideoPacket releases
        // vdecM before it takes m, so no lock-order inversion. Any packet the
        // video thread already popped but not yet decoded is dropped by its
        // own gate loop (it re-checks wantSeek) or by dropBeforePts at push
        // time — both post-flush, so no stale frame can enter videoQ.
        {
            std::lock_guard<std::mutex> lkDec(vdecM);
            if (vctx) avcodec_flush_buffers(vctx);
        }
        if (actx) avcodec_flush_buffers(actx);
        // Drain queued video packets: they belong to the pre-seek demux
        // position. The worker is the only enqueuer and it is inside the
        // seek, so everything in the queue right now is pre-seek; the next
        // enqueue comes from the post-seek read loop.
        {
            std::lock_guard<std::mutex> lkV(vPktM);
            while (!vPktQ.empty()) {
                av_packet_unref(vPktQ.front());
                av_packet_free(&vPktQ.front());
                vPktQ.pop_front();
            }
            vPktQBytes = 0;
            // Second generation bump (final-review hardening, docs/50 §8.2):
            // the bump earlier in stage (a) only invalidates packets dequeued
            // BEFORE it. A packet dequeued in the window between that bump
            // and this drain captured the NEW generation and would sail
            // through the gate loop (wantSeek is already consumed by then) —
            // a pre-seek frame entering the just-cleared videoQ. Bump again
            // under vPktM after the drain: every packet still in flight was
            // dequeued before this bump, so its captured generation is now
            // stale and the next gate poll aborts the hold. Nothing dequeues
            // after this point until post-seek packets arrive (the worker is
            // the only enqueuer and it is inside this seek).
            vSeekSeq.fetch_add(1, std::memory_order_relaxed);
            vPktCv.notify_all();
        }
        const bool seekVideo = fmt && videoStream >= 0;
        // Audio-only files must seek the demuxer too — skipping it used to
        // leave the demuxer at the old position with the clock parked at the
        // target, a guaranteed A/V desync (T2).
        const bool seekAudio = fmt && !seekVideo && audioStream >= 0;
        AVRational tb{};
        if (seekVideo) tb = videoTb;
        if (seekAudio) tb = audioTb;
        {
            std::lock_guard<std::mutex> lk2(ringM);
            ++seekGen;
            if (captureUndo) {
                undoAudioRef = audioRef;
                undoFramesPlayed = framesPlayed;
                undoRingR = ringR;
                undoRingW = ringW;
            }
            seekInFlight = true;
            ringR = ringW = 0;
            // The ring stays empty for the whole seek gap; that silence is
            // the seek, not starvation — gate the underrun counter for the
            // duration (the Ok path clears it; the Failed path restores the
            // pre-seek undoEnded verdict).
            audioEof.store(true, std::memory_order_relaxed);
            // Rebase the audio clock so ClockNow() == t at zero consumed
            // samples. Post-seek audio resumes at file time t + ptsOrigin,
            // not at the stream's original start, hence the rebase (a plain
            // seed would go negative when audio starts after ptsOrigin).
            if (audioRate) {
                const double f = (t - audioLead) * audioRate;
                framesPlayed = f > 0 ? (uint64_t)f : 0;
                audioRef = t - (double)framesPlayed / audioRate;
            }
            cvRing.notify_all();
        }

        // ---- Stage (b): m RELEASED — the blocking disk I/O. ----------------
        int r = 0;
        if (seekVideo || seekAudio) {
            const int64_t ts =
                (int64_t)((t + ptsOrigin) / av_q2d(tb));
            lk.unlock();
            // AVSEEK_FLAG_BACKWARD: land on a keyframe <= target. With
            // flags=0 mkv/webm demuxers can park mid-GOP and every following
            // frame fails to decode (h264 "co located POCs unavailable",
            // dav1d "Error parsing frame header") — video never recovers.
            // Backward landing + the dropBeforePts gate = standard
            // decode-forward-to-target; mp4's keyframe table made flags=0
            // work by accident.
            r = avformat_seek_file(fmt, seekVideo ? videoStream : audioStream,
                                   INT64_MIN, ts, ts, AVSEEK_FLAG_BACKWARD);
            lk.lock();
        }

        // ---- Stage (c): m re-acquired — commit, restore, or discard. -------
        if (stop || wantSeek) {
            // Deliberately NOT clearing seekInFlight (review MINOR-1): the
            // superseding request's stage (a) must skip its capture so the
            // snapshot keeps describing the last real position across the
            // whole supersede cascade. The cascade ends in exactly one Ok
            // or Failed exit, and both clear the flag.
            return SeekResult::Superseded;
        }

        if (r < 0) {
            // Failed seek: put the pipeline back the way stage (a) found it.
            // ringR/ringW are exact (the ring was empty the whole time — the
            // only producer is this worker, and it was inside the seek).
            double restoredClock = 0;
            {
                std::lock_guard<std::mutex> lk2(ringM);
                audioRef = undoAudioRef;
                framesPlayed = undoFramesPlayed;
                ringR = undoRingR;
                ringW = undoRingW;
                restoredClock = audioRef +
                    (audioRate ? (double)framesPlayed / audioRate : 0.0);
                cvRing.notify_all();
            }
            dropBeforePts = undoDropBeforePts;
            postSeekJump = undoPostSeekJump;
            ended = undoEnded;
            // Restore the callback's underrun-counting gate with it: the
            // pre-seek "no more audio" verdict is the restored truth.
            audioEof.store(undoEnded, std::memory_order_relaxed);
            if (useWallClock) {
                // Fold the snapshot into a position, then RE-PIN it against
                // the current paused state (review MINOR-2): a SetPaused
                // during the I/O window mutated wallAccum/wallPlaying under
                // m, so writing the old quadruple back verbatim could leave
                // ClockNow() advancing while paused (stale
                // undoWallPlaying=true + old wallStart).
                const double pos = undoWallBase + undoWallAccum +
                    (undoWallPlaying ? WallSec(undoWallStart) : 0.0);
                wallBase = 0;
                wallAccum = pos;
                wallStart = std::chrono::steady_clock::now();
                wallPlaying = !paused.load(std::memory_order_relaxed);
                restoredClock = pos;
            }
            seekError = "시크 불가 위치: " + AvErr(r);
            seekErrorAt = std::chrono::steady_clock::now();
            // Not touching lastError (review MINOR-4): it only displays on
            // `ended`, so a failed seek must not masquerade as the stop
            // reason of a later natural EOF — the 3 s seekError notice is
            // the whole failed-seek UI.
            seekInFlight = false;
            // One-shot diagnostic (same convention as the audio-device open
            // failure): a failed seek is invisible otherwise — the pipeline
            // keeps running from the restored position.
            std::fprintf(stderr,
                         "[vplayer] seek failed r=%d (%s); clock restored to "
                         "%.3fs\n", r, AvErr(r).c_str(), restoredClock);
            std::fflush(stderr);
            cv.notify_all();
            return SeekResult::Failed;
        }

        ended = false;
        audioEof.store(false, std::memory_order_relaxed); // audio flows again
        // Arm the stale-audio gate (see audioSkipBelow): everything below t
        // is demuxer landing rewind, not playable content. Only the Ok path
        // sets it — a failed seek restores the pre-seek demux position, whose
        // audio is exactly what the gate would (wrongly) drop.
        audioSkipBelow = t - 0.05;
        // -0.05 slack = dropBeforePts' landing tolerance (final-review
        // hardening, docs/50 §8.2): the demuxer lands on a keyframe <= t, so
        // the first audio packet can sit just below t; a bare `t` gate would
        // shave it. avDelay is deliberately NOT folded in — it is a
        // display-gate shift only, the audio clock domain stays pure.
        lastError.clear(); // a successful seek supersedes a stale stop reason
        seekError.clear();
        seekInFlight = false;
        return SeekResult::Ok;
    }

    // Backward chain-refill demuxer stage (Task 3, docs/50 §11). Runs on the
    // WORKER loop top — the same place DoSeekStages starts, so the two seek
    // paths are serialized by the loop and fmt is never touched concurrently.
    // Answer to the video thread's chainReq (ScrubChainExtend): move the
    // demuxer below the ring front WITHOUT the user-seek side effects — the
    // jog ring stays, vSeekSeq is not bumped, the clock/audio domains do not
    // move. lk is taken held (loop top) and released for the I/O, exactly the
    // DoSeekStages stage-(b) shape.
    void DoChainSeekStage(std::unique_lock<std::mutex>& lk) {
        // Re-validate at execution time under m: the request may be stale
        // (the session ended, a user seek just rebuilt the ring). The target
        // is recomputed from the CURRENT front, so a request that waited out
        // a superseding seek still aims at the live ring.
        double lo = 0.0;
        const bool valid = jogging.load(std::memory_order_relaxed) &&
                           jogTargetPts >= 0 && !wantSeek && !stop &&
                           !jogRing.empty() &&
                           (lo = jogRing.front().pts, lo > 0.05);
        if (!valid) {
            chainArmed = true; // release the waiting video thread (it aborts)
            chainFail = true;
            cv.notify_all();
            return;
        }
        // ---- m RELEASED — the blocking disk I/O first (stage-(b) shape). ---
        // The I/O runs BEFORE any flush/drain: on a failed seek nothing has
        // been touched (no queue drain, no codec flush, no in-hand packet
        // invalidated), so the quiet failure costs nothing. Between the seek
        // and the flush below nobody decodes — the video thread is parked in
        // ScrubChainExtend's armed wait, and the worker is here.
        // Landing depth (#101 T1): the legacy refill notches 2 s below the
        // front and re-seeks per GOP; the prefill takes the DEEPER of the
        // two bottoms — the 2 s floor (the pass always gains at least one
        // notch) and "kPrefillAheadSecs below the dial" (the plan's depth
        // target, which restores the runway back to exactly the window).
        // Either way ONE forward decode reaches the seam, so the whole span
        // the landing crossed arrives at the ring front in a single pass
        // instead of one 2 s notch per request. All frames below the front
        // that this decode passes are prepended; the seam guard at the old
        // front is discarded.
        double t = prefillBack
                       ? std::min(lo - kChainBackSecs,
                                  jogTargetPts - kPrefillAheadSecs)
                       : lo - kChainBackSecs;
        if (t < 0) t = 0; // the front is already near the file start
        const int64_t ts = (int64_t)((t + ptsOrigin) / av_q2d(videoTb));
        lk.unlock();
        // AVSEEK_FLAG_BACKWARD: land on a keyframe <= the chain target — the
        // same mid-GOP hazard SeekCommon's stage (b) documents (flags=0 can
        // park mkv/webm mid-GOP and every following frame fails to decode).
        // A failed seek is quiet here: the refill simply does not happen and
        // the display stalls at lo (documented cap behavior) — the video
        // thread's per-packet aborts unwind it, no fallback wedge.
        const int r = avformat_seek_file(fmt, videoStream,
                                         INT64_MIN, ts, ts,
                                         AVSEEK_FLAG_BACKWARD);
        lk.lock();
        if (r < 0) {
            // Arm with chainFail: the video thread unwinds quietly and keeps
            // its in-hand packet (the demuxer never moved, nothing was
            // flushed — a later attempt may still succeed).
            chainArmed = true;
            chainFail = true;
            cv.notify_all();
            return;
        }
        // Seek landed below the front. Flush the codecs + drop queued
        // packets: they belong to the pre-chain-seek demux position, and the
        // video thread decodes only post-armed packets. The video thread is
        // parked in the armed wait (m released, vdecM free) while this runs,
        // so the vdecM flush cannot invert against it (stage-(a) shape).
        {
            std::lock_guard<std::mutex> lkV(vPktM);
            while (!vPktQ.empty()) {
                av_packet_unref(vPktQ.front());
                av_packet_free(&vPktQ.front());
                vPktQ.pop_front();
            }
            vPktQBytes = 0;
            vPktCv.notify_all();
        }
        {
            std::lock_guard<std::mutex> lkDec(vdecM);
            if (vctx) avcodec_flush_buffers(vctx);
        }
        if (actx) avcodec_flush_buffers(actx);
        // The demuxer moved backward out of an EOF park (a jog can sit at the
        // file end when the refill arms): reading resumes below the front.
        // Only a quiet park clears — a read-error/decode-fail park (lastError
        // set) stays ended, resuming would mask a dead stream.
        if (lastError.empty()) {
            ended = false;
            audioEof.store(false, std::memory_order_relaxed);
        }
        // Arm the video thread (it waits on cv for exactly this).
        chainArmed = true;
        chainFail = false;
        cv.notify_all();
    }

    // Video decode thread: pull one packet from vPktQ for the backward chain
    // refill. Bounded wait — the demuxer feeds this queue, but an EOF park or
    // a slow read must end the refill quietly instead of parking the display
    // thread (the refill runs inside the gate-hold budget, single exit).
    // Frees a queue slot, so the parked-enqueuer notification is required —
    // same shape as VideoLoop's dequeue notify.
    AVPacket* ScrubPullPacket() {
        AVPacket* p = nullptr;
        {
            std::unique_lock<std::mutex> lk(vPktM);
            vPktCv.wait_for(lk, std::chrono::milliseconds(50), [&] {
                return stop || wantSeek || !vPktQ.empty();
            });
            if (!vPktQ.empty()) {
                p = vPktQ.front();
                vPktQ.pop_front();
                vPktQBytes -= (size_t)p->size + sizeof(AVPacket);
            }
        }
        vPktCv.notify_all(); // a worker parked on the now-freed slot
        return p;
    }

    // Backward GOP-chain extend (docs/50 §11, spec §3.1): decode the GOP
    // before the ring front and prepend it, so backward scrubbing walks
    // decoded frames instead of keyframe-seeking. Runs on the video decode
    // thread INSTEAD of the forward gate hold — the ring's single writer, so
    // the only ring concurrency is TrimRing's caps. The demuxer rewind is
    // delegated to the worker (fmt is worker-owned; DoChainSeekStage runs on
    // the worker loop top, serialized with DoSeekStages), and the only
    // aborting concurrency is a UI SeekCommon superseding us, checked per
    // packet (contract 4). Returns true when the demuxer MOVED — the
    // caller's in-hand packet is pre-chain-seek and must be dropped (the
    // refill re-reads its region in order); false leaves the pipeline
    // untouched (seek failed / request never ran — the caller decodes on).
    bool ScrubChainExtend() {
        AVFrame* work = av_frame_alloc();
        if (!work) return false; // OOM: quiet end, demuxer untouched
        double lo = 0.0;
        uint64_t gen = 0;
        {
            std::lock_guard<std::mutex> lk(m);
            // Call condition (contract 1): a live frame-scrub session with
            // the dial within kRefillAheadSecs of the ring front, no pending
            // user seek. The gate-hold context already established !stop.
            if (jogRing.empty() || wantSeek || jogTargetPts < 0 ||
                !jogging.load(std::memory_order_relaxed)) {
                av_frame_free(&work);
                return false;
            }
            lo = jogRing.front().pts;
            // Trigger window (#101 T1): the legacy headway is 2 s (refill on
            // demand, dial nearly at the front); armed with a reverse
            // direction the prefill keeps the window at kPrefillAheadSecs —
            // the chain refills while the runway below the dial is smaller
            // than the depth target, so the walk meets a filled ring.
            const double windowSecs = prefillBack ? kPrefillAheadSecs
                                                  : kRefillAheadSecs;
            if (lo <= 0.05 ||                    // front at the file start (contract 6)
                jogTargetPts - lo >= windowSecs) { // forward decode owns the headway
                av_frame_free(&work);
                return false;
            }
            if (chainTriedLo >= 0 && lo >= chainTriedLo) {
                // This front already had its attempt and has not moved below
                // it since: a retry lands the same keyframe (chainTriedLo
                // docs) — quiet return, the display stalls at lo.
                av_frame_free(&work);
                return false;
            }
            chainTriedLo = lo;
            gen = vSeekSeq.load(std::memory_order_relaxed);
            chainReq = true;
            chainArmed = false;
            chainFail = false;
        }
        cv.notify_all();
        {
            // Lock order m -> vPktM (SeekCommon precedent): a worker parked
            // on a full queue must wake to consume the request.
            std::lock_guard<std::mutex> lk2(vPktM);
            vPktCv.notify_all();
        }
        {
            // Same for a worker parked INSIDE an audio RingPush: the request
            // only reaches the loop top that consumes it once the push's
            // predicate (chainReq joined, #101 fix r1) re-evaluates — without
            // this notify a paused file (ring full, device stopped) parks the
            // worker below the loop top for the whole session and the chain
            // request times out unheard. Lock order m -> ringM (documented);
            // the predicate's on-entry re-check makes one notify enough.
            std::lock_guard<std::mutex> lk2(ringM);
            cvRing.notify_all();
        }
        bool armed = false, failed = false;
        {
            std::unique_lock<std::mutex> lk(m);
            // Bounded: a wedged worker must not park the display thread. The
            // abort keys are the refill's per-packet set (contract 4) — a UI
            // seek bumps vSeekSeq under m in stage (a) before its I/O, so it
            // is seen here even without wantSeek propagating.
            cv.wait_for(lk, std::chrono::milliseconds(250), [&] {
                return stop || wantSeek || chainArmed || chainFail ||
                       jogTargetPts < 0 ||
                       vSeekSeq.load(std::memory_order_relaxed) != gen;
            });
            armed = chainArmed;
            failed = chainFail;
            // Timeout revoke: the worker never consumed the request (worst
            // case it consumes a revoked flag and the stage re-validates
            // under m anyway — a no-op either way).
            chainReq = false;
        }
        if (!armed || failed) {
            av_frame_free(&work);
            return false; // demuxer never moved — in-hand packet stays valid
        }
        // Backward decode (contract 3): consume the post-seek packets, decode
        // forward, prepend everything below lo, and stop once a frame lands
        // at/above lo + seamGuard. Frames in [lo, lo + seamGuard) are decoded
        // and DISCARDED — B-frames sitting just before lo reference frames
        // after it, so the decode must cross the seam for their references to
        // resolve (spec §3.1); they are not ring content.
        const double seamGuard = fps > 0.0 ? 2.0 / fps : 0.07;
        const auto passStart = std::chrono::steady_clock::now();
        bool crossed = false;
        // Frames this pass has placed between the old front and the new one
        // (the insert boundary above rides this count).
        size_t passFrontCount = 0;
        // Pass beacon (T2 fix r2): the UI's 400 ms release gate holds the
        // session exit while this beacon is live — see the field comment.
        passActive.store(true, std::memory_order_release);
        while (true) {
            {
                std::lock_guard<std::mutex> lk(m);
                if (stop || wantSeek || jogTargetPts < 0 || !prefillBack ||
                    vSeekSeq.load(std::memory_order_relaxed) != gen)
                    break; // superseded, or the direction disarmed (#101 T1):
                           // demuxer moved, drop in-hand (return true below)
            }
            AVPacket* p = ScrubPullPacket();
            if (!p) break; // starved/EOF park: quiet end, front keeps what landed
            std::deque<VideoFrame> ready;
            const bool ok = DecodeVideoFrames(p, work, ready);
            av_packet_unref(p);
            av_packet_free(&p);
            if (!ok) break; // codec rejected the packet — DecodeFail owns the streak
            // Frame-graded progressive insert (#106 + the spike's root fix):
            // ONE lock round per decoded frame — and the packet block no
            // longer holds m across the frame loop (a pre-spike shape nested
            // a per-frame lock inside an already-held m: a non-recursive
            // mutex locked twice = UB that presented as a self-deadlock —
            // the 1-quantum escape of a reverse walk left the video thread
            // inside the pass forever while the UI thread sat in
            // pthread_mutex_lock (cdb: thread 0 = ntdll!NtWaitForSingleObject
            // <- libwinpthread_1!pthread_mutex_lock <- jkapp_vplayer
            // +0x328d91; 6/7 runs). Same boundary math as the batch (an
            // ascending decode run landing at begin()+passFrontCount,
            // #104's clamp), the same invariants; the per-frame abort
            // re-check kills the pass between packets as before
            // (cancel-aware 원존).
            bool frameAborted = false;
            for (VideoFrame& vf : ready) {
                if (frameAborted) break;
                if (vf.pts >= lo + seamGuard) {
                    crossed = true; // seam reached — refill done
                    continue;       // the guard frame itself is discarded
                }
                if (vf.pts >= lo) continue; // [lo, lo + seamGuard): decoded
                                            // for the references, discarded
                std::lock_guard<std::mutex> lk(m);
                if (stop || wantSeek || jogTargetPts < 0 || !prefillBack ||
                    vSeekSeq.load(std::memory_order_relaxed) != gen) {
                    frameAborted = true; // nothing pushed this frame;
                                         // the front keeps what landed
                    break;
                }
                if (passFrontCount > jogRing.size())
                    passFrontCount = jogRing.size();
                jogRing.insert(jogRing.begin() + passFrontCount,
                               std::move(vf));
                jogRingBytes += FrameBytes(jogRing[passFrontCount]);
                ++passFrontCount;
                TrimRingBack(); // the caps bind per frame (absolute byte cap)
            }
            if (frameAborted || crossed) break;
        }
        passActive.store(false, std::memory_order_release); // every path's exit
        if (crossed) {
            // Fill-rate evidence (#101 T1): one line per completed pass — a
            // pass only completes when the front genuinely extended, so this
            // is the prefill's PACE, not idle chatter. lo before/after would
            // need a capture; the depth/span/MB at the end + the pass wall
            // time are what the probe reads. (#106: frames= = this pass's
            // placed-frame count — the fill's per-pass volume, which the
            // frame-graded insert distributed over the pass's wall time.)
            std::lock_guard<std::mutex> lk(m);
            if (!jogRing.empty())
                std::fprintf(stderr,
                             "[vptB] prefill t=%.3f pass=%.3f lo=%.3f D=%.3f "
                             "span=%.3f MB=%.1f frames=%zu\n",
                             std::chrono::duration<double>(
                                 std::chrono::steady_clock::now()
                                     .time_since_epoch())
                                 .count(),
                             std::chrono::duration<double>(
                                 std::chrono::steady_clock::now() - passStart)
                                 .count(),
                             jogRing.front().pts, jogTargetPts,
                             jogRing.back().pts - jogRing.front().pts,
                             (double)jogRingBytes / (1024.0 * 1024.0),
                             passFrontCount);
            std::fflush(stderr);
        }
        av_frame_free(&work);
        return true; // the demuxer moved: the caller's in-hand packet is stale
    }

    // UI thread, returns immediately. Arms the interrupt callback on a
    // pre-allocated AVFormatContext (so even avformat_open_input is bounded)
    // and hands the actual demux/codec work to the existing worker thread.
    void BeginOpen(std::string path) {
        openPath_ = std::move(path);
        openDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        fmt = avformat_alloc_context();
        if (fmt) {
            fmt->interrupt_callback.callback = &PlayerCore::InterruptCb;
            fmt->interrupt_callback.opaque = this;
        }
        worker = std::thread([this] { WorkerLoop(); });
    }

    void CancelOpen() { cancelOpen.store(true, std::memory_order_relaxed); }

    // FFmpeg calls this on the worker thread inside open/find_stream_info/seek.
    // Returning 1 aborts the blocking call with AVERROR_EXIT.
    static int InterruptCb(void* ud) {
        auto* p = static_cast<PlayerCore*>(ud);
        if (p->cancelOpen.load(std::memory_order_relaxed)) return 1;
        // The 10 s deadline guards the OPEN phase only — it is disarmed
        // (same thread) before the first playback read, so seeking/reading
        // on a slow file is never aborted by it.
        if (p->openDeadlineActive.load(std::memory_order_relaxed) &&
            std::chrono::steady_clock::now() > p->openDeadline)
            return 1;
        return 0;
    }

    // Worker thread, first stage (spec D1): the demux/codec bring-up that used
    // to block the UI thread. Every failure lands in phase=Failed with a
    // human-readable lastError; the interrupt callback bounds it to 10 s or
    // a user cancel.
    bool OpenStage() {
        auto fail = [&](const std::string& msg) {
            std::lock_guard<std::mutex> lk(m);
            lastError = msg;
            phase = Phase::Failed;
            ended = true; // park the worker loop; UI adopts lastError
            cv.notify_all();
        };
        // Cheap existence gate (T1 review MINOR-2 carry): used to run on the
        // UI thread in OpenPath, where a dead UNC path blocked the UI in
        // fopen for the network timeout. Same check, same classification —
        // now on the worker, where I/O belongs. The check itself is #94-fixed:
        // it used to be narrow CRT fopen, whose Windows bytes resolve through
        // the ANSI code page — a UTF-8 Korean track path (the wire, storage
        // and notation encoding: MusicModel scan leg is libstdc++ fs UTF-8
        // strict, T2 원장 실측) never matched and every Korean filename died
        // as "파일을 찾을 수 없습니다". 파일 터치점 = 네이티브 변환 규약의
        // 이 leg는 fs가 소유한다: fs::path narrow 원문 = UTF-8이라 status()
        // 가 네이티브(wide)로 바꿔 대조한다. avformat_open_input은 내부에서
        // UTF-8을 원래 기대(Win 내부 변환 보유)해 이전과 무절 변화 없음.
        // is_regular_file 유지 = 원 분류 보전: fopen("rb")는 디렉터·읽을 수
        // 없는 entry도 실패했으므로 열리지 않는 것은 같은 문구로 종착한다.
        {
            std::error_code ec;
            const std::filesystem::file_status st =
                std::filesystem::status(openPath_, ec);
            if (ec || !std::filesystem::is_regular_file(st)) {
                fail("파일을 찾을 수 없습니다");
                return false;
            }
        }
        int r = avformat_open_input(&fmt, openPath_.c_str(), nullptr, nullptr);
        if (r < 0) {
            if (cancelOpen.load(std::memory_order_relaxed))
                fail("열기가 취소되었습니다");
            else if (openDeadlineActive.load(std::memory_order_relaxed) &&
                     std::chrono::steady_clock::now() > openDeadline)
                fail("열기 시간 초과");
            else
                fail("open: " + AvErr(r));
            return false;
        }
        if (avformat_find_stream_info(fmt, nullptr) < 0) {
            if (cancelOpen.load(std::memory_order_relaxed))
                fail("열기가 취소되었습니다");
            else if (openDeadlineActive.load(std::memory_order_relaxed) &&
                     std::chrono::steady_clock::now() > openDeadline)
                fail("열기 시간 초과");
            else
                fail("스트림 정보를 읽을 수 없는 파일입니다");
            return false;
        }
        // Open phase survived: disarm the deadline before playback I/O.
        openDeadlineActive.store(false, std::memory_order_relaxed);

        if (fmt->duration > 0) duration = fmt->duration / (double)AV_TIME_BASE;

        const AVCodec* vdec = nullptr;
        const AVCodec* adec = nullptr;
        videoStream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &vdec, 0);
        if (videoStream >= 0) {
            AVStream* st = fmt->streams[videoStream];
            // Dimension caps BEFORE the decoder opens (spec 1a-2): a lying
            // header must not reach vf.pix.resize — a worker bad_alloc would
            // std::terminate the whole desktop process.
            const int64_t w = st->codecpar->width;
            const int64_t h = st->codecpar->height;
            // w/h <= 0: a lying header would slip the maxBytes check on the
            // RGBA branch (negative int64 passes the cap) — reject up front.
            if (w <= 0 || h <= 0) {
                fail("지원하지 않는 비디오 차원");
                return false;
            }
            nv12Out = (w % 2 == 0) && (h % 2 == 0);
            const int64_t maxBytes = nv12Out ? (int64_t)bytesFor(w, h)
                                             : (int64_t)w * h * 4;
            if (w > 8192 || h > 8192 || maxBytes > (int64_t)256 * 1024 * 1024) {
                fail("지원하지 않는 해상도 (최대 8192x8192, 프레임 256MiB)");
                return false;
            }
            videoTb = st->time_base;
            vctx = avcodec_alloc_context3(vdec);
            avcodec_parameters_to_context(vctx, st->codecpar);
            // The AVCodecContext default is thread_count=1 — measured on the
            // user's 4K50 AV1 file that is 43 ms/frame (~23 fps). Frame
            // threading is what makes dav1d usable here (threads=12 decoded
            // at 98 fps in the standalone probe). Cap at 12: the frame-thread
            // pool holds ~threads decoded 4K surfaces, so unbounded auto
            // threading on a 24+ core machine would pin hundreds of MB, and
            // the pipeline depth delays the clock gate (vPipeDelay).
            vctx->thread_count =
                (int)std::clamp(std::thread::hardware_concurrency() / 2, 1u, 12u);
            if (avcodec_open2(vctx, vdec, nullptr) < 0) {
                avcodec_free_context(&vctx);
                videoStream = -1;
            } else {
                videoW = st->codecpar->width;
                videoH = st->codecpar->height;
                // Frame rate for ±1F stepping. r_frame_rate is a sane fallback
                // but some containers carry fake values (1000 fps tbn hacks),
                // so clamp hard.
                AVRational fr = st->avg_frame_rate;
                if (fr.num <= 0 || fr.den <= 0) fr = st->r_frame_rate;
                if (fr.num > 0 && fr.den > 0) {
                    fps = std::clamp((double)fr.num / (double)fr.den, 1.0, 240.0);
                    // Decode-thread clock-gate seed (see vPipeDelay).
                    vDecodeDelay = std::max(0, vctx->has_b_frames) / fps;
                    vPipeDelay = std::max(0.10, vDecodeDelay);
                    // Clump-lead widening (see clumpLead): fps was clamped
                    // [1,240] above, so this is always finite and positive.
                    clumpLead = kClumpFrames / fps;
                }
            }
        }
        audioStream = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, &adec, 0);
        if (audioStream >= 0) {
            AVStream* st = fmt->streams[audioStream];
            audioTb = st->time_base; // seek timebase for audio-only files (T2)
            actx = avcodec_alloc_context3(adec);
            avcodec_parameters_to_context(actx, st->codecpar);
            if (avcodec_open2(actx, adec, nullptr) < 0) {
                avcodec_free_context(&actx);
                audioStream = -1;
            }
        }
        if (videoStream < 0 && audioStream < 0) {
            fail("재생 가능한 오디오/비디오 스트림이 없습니다");
            return false;
        }

        if (videoStream >= 0) {
            sws = sws_getContext(videoW, videoH, vctx->pix_fmt,
                                 videoW, videoH,
                                 nv12Out ? AV_PIX_FMT_NV12 : AV_PIX_FMT_RGBA,
                                 SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (!sws) { fail("sws_getContext failed"); return false; }
        }

        if (audioStream >= 0) {
            audioRate = actx->sample_rate;
            AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
            if (swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_S16, audioRate,
                                    &actx->ch_layout, actx->sample_fmt, actx->sample_rate,
                                    0, nullptr) < 0 || swr_init(swr) < 0) {
                swr_free(&swr); swr = nullptr;
                avcodec_free_context(&actx);
                audioStream = -1;
            }
        }
        if (audioStream >= 0) {
            // The app framework only inits SDL video; the audio subsystem is
            // per-process and SDL_OpenAudioDevice fails without it.
            if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
            ringCap = 1u << 20; // 1 MiB of S16 stereo (~5.8 s at 44.1 kHz)
            ring = (uint8_t*)av_mallocz(ringCap);
            // T3 refill water marks in ring bytes, from the opened format
            // (rate x stereo x 2 bytes x ms — the capacity arithmetic above):
            // refill the ring when under 200 ms, decode video again at 600 ms.
            const size_t bytesPerMs =
                (size_t)audioRate * kAudioCh * sizeof(int16_t) / 1000;
            audioLowWater = bytesPerMs * 200;
            audioHighWater = std::min(bytesPerMs * 600, ringCap - 1);
            SDL_AudioSpec want{};
            want.freq = audioRate;
            want.format = AUDIO_S16SYS;
            want.channels = kAudioCh;
            want.samples = 2048;
            want.callback = &PlayerCore::AudioCallbackC;
            want.userdata = this;
            SDL_AudioSpec got{};
            dev = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
            if (!dev || !ring) {
                // One-shot diagnostic: silent-video fallbacks are hard to
                // distinguish from device problems otherwise.
                std::fprintf(stderr, "[vplayer] audio device open failed: %s\n",
                             SDL_GetError());
                // Surface it in the status text too (T3, spec 1b-3): silent
                // playback must say why. Informational only — the demux/
                // decode pipeline is unaffected, so this deliberately does
                // NOT go through lastError (the T1 classification channel).
                audioDeviceFailed = true;
                if (dev) { SDL_CloseAudioDevice(dev); dev = 0; }
                if (ring) { av_free(ring); ring = nullptr; }
                swr_free(&swr); swr = nullptr;
                avcodec_free_context(&actx);
                audioStream = -1;
            } else {
                devLatency = (double)got.samples / (double)audioRate;
            }
        }

        useWallClock = (audioStream < 0);
        // Presentation-time origin + audio clock rebase (see member docs).
        if (fmt->start_time != AV_NOPTS_VALUE)
            ptsOrigin = fmt->start_time / (double)AV_TIME_BASE;
        if (audioStream >= 0 &&
            fmt->streams[audioStream]->start_time != AV_NOPTS_VALUE)
            audioLead = fmt->streams[audioStream]->start_time *
                            av_q2d(fmt->streams[audioStream]->time_base) -
                        ptsOrigin;
        audioRef = audioLead;
        wallStart = std::chrono::steady_clock::now();
        wallAccum = 0; wallBase = 0; wallPlaying = true;

        if (dev) SDL_PauseAudioDevice(dev, 0); // start unpaused; underruns are silence
        {
            std::lock_guard<std::mutex> lk(m);
            phase = Phase::Running; // publishes ALL OpenStage state to the UI
        }
        cv.notify_all();
        return true;
    }

    void Close() {
        // Abort a hung open first: the interrupt callback (worker thread) sees
        // this without taking any lock and unwinds the blocking FFmpeg call.
        // No early return on a second call: TryClose already set stop, and the
        // dtor must still free the FFmpeg/SDL state (all idempotent below).
        cancelOpen.store(true, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lk(m);
            stop = true;
        }
        cv.notify_all();
        { std::lock_guard<std::mutex> lk(ringM); cvRing.notify_all(); }
        { std::lock_guard<std::mutex> lk(vPktM); vPktCv.notify_all(); }
        if (worker.joinable()) worker.join();
        if (dev) { SDL_CloseAudioDevice(dev); dev = 0; }
        if (sws) { sws_freeContext(sws); sws = nullptr; }
        if (swr) { swr_free(&swr); swr = nullptr; }
        if (actx) avcodec_free_context(&actx);
        if (vctx) avcodec_free_context(&vctx);
        if (fmt) avformat_close_input(&fmt);
        if (ring) { av_free(ring); ring = nullptr; }
        videoQ.clear();
    }

    // Bounded shutdown for the UI thread. Returns true once the worker has
    // exited (caller may destroy the core). False means the worker is stuck
    // inside a never-returning FFmpeg call (silent named pipe, dead network
    // mount): the interrupt callback is only consulted BETWEEN FFmpeg
    // operations, so it cannot unwind a blocked synchronous read (measured,
    // task-1 report 4c) — the caller must Abandon() instead of joining, or
    // the UI thread would freeze forever.
    bool TryClose(int timeoutMs) {
        cancelOpen.store(true, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lk(m);
            stop = true;
        }
        cv.notify_all();
        { std::lock_guard<std::mutex> lk(ringM); cvRing.notify_all(); }
        { std::lock_guard<std::mutex> lk(vPktM); vPktCv.notify_all(); }
        bool done;
        {
            std::unique_lock<std::mutex> lk(m);
            done = cv.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                               [&] { return workerDone; });
        }
        if (done && worker.joinable()) worker.join();
        return done;
    }

    // Give up on a stuck worker: detach the thread and let the caller leak
    // this core (bounded — one per abandoned open). The worker eventually
    // finishes into memory that is never freed and exits; its FFmpeg/SDL
    // state stays alive with it. Deleting here would be a use-after-free.
    void Abandon() {
        if (worker.joinable()) worker.detach();
    }

    // SDL audio thread: pull S16 bytes from the ring, apply volume, advance
    // the master clock. Never blocks (underrun = silence) so the callback is
    // safe to run while the worker holds locks.
    static void AudioCallbackC(void* ud, uint8_t* stream, int len) {
        auto* p = static_cast<PlayerCore*>(ud);
        std::lock_guard<std::mutex> lk(p->ringM);
        const size_t avail = p->RingUsedLocked();
        const size_t n = std::min<size_t>((size_t)len, avail);
        const size_t first = std::min(n, p->ringCap - p->ringR);
        std::memcpy(stream, p->ring + p->ringR, first);
        if (n > first) std::memcpy(stream + first, p->ring, n - first);
        p->ringR = (p->ringR + n) % p->ringCap;
        // Wake a producer parked on a full ring (RingPush's cvRing.wait):
        // a condition_variable's predicate is only re-checked on notify, so
        // a consumer that pops without notifying leaves the worker asleep
        // forever once the ring fills. The baseline never hit the wait
        // (video decode paced the loop); the T3 audio-first refill can.
        // Notify with no waiter is a no-op, so the callback stays lock-light.
        p->cvRing.notify_all();
        if (n < (size_t)len) {
            // Underrun (T3, spec 1b-2): the ring ran dry mid-fill — silence
            // the tail and count it. Lock-free relaxed atomics only: this
            // thread must stay lock-light (ringM above is all it takes).
            // Post-EOF silence is not starvation — the worker raises
            // audioEof when no further audio will be produced, and the
            // count stops there.
            if (!p->audioEof.load(std::memory_order_relaxed))
                p->underruns.fetch_add(1, std::memory_order_relaxed);
            std::memset(stream + n, 0, len - n);
        }
        const float v = p->volume.load(std::memory_order_relaxed);
        if (v < 0.999f) {
            auto* s = reinterpret_cast<int16_t*>(stream);
            for (int i = 0; i < len / 2; ++i) s[i] = (int16_t)(s[i] * v);
        }
        // The master clock advances with consumed TIME, not copied bytes:
        // an underrun's silence IS the presentation position — counting only
        // copied bytes permanently lagged the clock by every silent gap, and
        // the lag accumulated across underruns (A/V desync). The seek-gap /
        // end-of-audio gate (audioEof) keeps the old pinned behaviour: seek
        // silence must not run the clock past its target, and a parked
        // worker must not advance the clock into content that was never
        // decoded.
        const bool starving =
            n < (size_t)len && !p->audioEof.load(std::memory_order_relaxed);
        p->framesPlayed += (starving ? (size_t)len : n) /
                           (kAudioCh * sizeof(int16_t));
    }

    void WorkerLoop() {
        AVPacket* pkt = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        try {
            // Stage 1 (D1): demux/codec bring-up on the worker, not the UI.
            const bool opened = (pkt && frame) ? OpenStage() : false;
            if (!opened && phase != Phase::Failed) {
                // pkt/frame allocation died before any classification.
                std::lock_guard<std::mutex> lk(m);
                lastError = "메모리 부족 (재생 초기화 실패)";
                phase = Phase::Failed;
                ended = true;
            }
            if (opened) {
                // Demux/decode split: video packets flow through vPktQ to a
                // dedicated decode thread gated by the presentation clock.
                // Started after OpenStage published videoStream/vctx (the
                // happens-before boundary is Running's m transition below,
                // but the worker itself only touches these after open too).
                if (videoStream >= 0)
                    vthread = std::thread([this] { VideoLoop(); });
                while (true) {
                    {
                        std::unique_lock<std::mutex> lk(m);
                        cv.wait(lk, [&] {
                            return stop || wantSeek || chainReq || !ended;
                        });
                        if (stop) break;
                        if (wantSeek) {
                            // Consume this request BEFORE the unlocked I/O so
                            // a wantSeek seen in stage (c) can only mean a
                            // newer request (which then owns the pipeline).
                            wantSeek = false;
                            // Stage (a) under lk; stage (b) releases lk for
                            // the avformat_seek_file I/O; stage (c) re-locks
                            // (see DoSeekStages).
                            const SeekResult sr = DoSeekStages(lk);
                            if (sr == SeekResult::Superseded)
                                continue; // newest target re-seeks next pass
                            // Ok: demux below continues from the new position.
                            // Failed: clock restored — demux below continues
                            // from the (unmoved) pre-seek position. Either
                            // way the stage-(a) flush emptied the ring, so
                            // the next pass re-arms audio decode, and a
                            // pre-seek "audio produces nothing" verdict is
                            // stale.
                        }
                        if (chainReq) {
                            // Backward chain refill (Task 3, DoChainSeekStage):
                            // the video decode thread asked the demuxer to
                            // step below the ring front. Consumed here BEFORE
                            // any read so no pre-chain-seek packet can be
                            // enqueued after the stage's queue drain.
                            chainReq = false;
                            DoChainSeekStage(lk);
                            continue; // resume reads from the new position
                        }
                    }
                    const int r = av_read_frame(fmt, pkt);
                    if (r == AVERROR(EAGAIN)) {
                        // Transient resource shortage: brief sleep + bounded
                        // retry so a chatty demuxer can't spin the CPU forever.
                        if (++eagainStreak > 50) {
                            std::lock_guard<std::mutex> lk(m);
                            lastError = "읽기 지연 (EAGAIN 반복)";
                            ended = true;
                            audioEof.store(true, std::memory_order_relaxed);
                            eagainStreak = 0;
                            cv.notify_all();
                            continue;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        continue;
                    }
                    eagainStreak = 0;
                    if (r < 0) {
                        std::lock_guard<std::mutex> lk(m);
                        // EOF parks quietly (normal end); anything else records
                        // WHY playback stopped — the UI shows it next to Replay.
                        if (r != AVERROR_EOF)
                            lastError = "읽기 오류: " + AvErr(r);
                        ended = true; // park; Seek()/stop wake us again
                        // Parked = no further audio packets will be pushed
                        // (T3): the callback's silence fills after the ring
                        // drains are end-of-playback, not starvation.
                        audioEof.store(true, std::memory_order_relaxed);
                        cv.notify_all();
                        continue;
                    }
                    // Video packets are only enqueued (demux/decode split —
                    // see the vPktQ member docs): enqueueing is a memcpy of
                    // ~100 KB, so the demuxer reaches interleaved audio
                    // packets immediately and the T3 video-skip branch is
                    // unnecessary — audio-first is now structural, and no
                    // video packet is ever dropped mid-GOP.
                    if (pkt->stream_index == videoStream) {
                        EnqueueVideoPacket(pkt);
                    } else if (pkt->stream_index == audioStream && actx &&
                               !jogging.load(std::memory_order_relaxed)) {
                        // Stale-audio gate (audioSkipBelow): audio below the
                        // seek target is landing rewind — decoding it would
                        // park the demuxer on a full ring below the video
                        // clock gate (frozen picture after every
                        // keyframe-clamped seek) and desync A/V. Drop until
                        // the demuxer reaches the target. Only a POSITIVELY
                        // classified packet may disarm the gate: NOPTS pts
                        // cannot be classified, so they decode but keep the
                        // gate armed (a missed drop is the pre-fix behaviour,
                        // a wrong drop loses audio), and a negative real pts
                        // (AAC encoder priming, first packet of the track) is
                        // rewind by definition — decoding it at track start
                        // disarmed the gate for the whole landing rewind
                        // (stale-picture root cause, diag-stale-frame-release).
                        const double aPts =
                            pkt->pts == AV_NOPTS_VALUE
                                ? -1.0
                                : pkt->pts * av_q2d(audioTb) - ptsOrigin;
                        if (audioSkipBelow < 0) {
                            // gate disarmed: normal decode
                            if (DecodeAudioPacket(pkt, frame))
                                audioEof.store(false, std::memory_order_relaxed);
                        } else if (aPts >= 0 && aPts >= audioSkipBelow) {
                            audioSkipBelow = -1; // audio caught up: disarm
                            if (DecodeAudioPacket(pkt, frame))
                                audioEof.store(false, std::memory_order_relaxed);
                        } else if (aPts >= 0) {
                            // stale: keep gating — the demuxer must reach t
                        } else {
                            // unclassifiable: decode, gate stays armed
                            if (DecodeAudioPacket(pkt, frame))
                                audioEof.store(false, std::memory_order_relaxed);
                        }
                    }
                    av_packet_unref(pkt);
                }
            }
        } catch (...) {
            // Last-resort barrier (spec 1a-3): a worker exception — bad_alloc
            // on a giant frame, STL misuse — must end playback, not terminate
            // the desktop process. Error codes stay the normal path.
            std::lock_guard<std::mutex> lk(m);
            lastError = "재생 중 내부 오류가 발생했습니다";
            ended = true;
            audioEof.store(true, std::memory_order_relaxed); // parked (T3)
            // An exception mid-seek (between stage (a) and stage (c)) must
            // not leave the flag latched: a stuck seekInFlight would make a
            // later successful open's first seek skip its undo capture and a
            // later failed seek restore a phantom snapshot.
            seekInFlight = false;
            if (phase == Phase::Opening) phase = Phase::Failed;
        }
        // The video decode thread parks on vPktCv once the queue drains; it
        // only exits on stop (Close/TryClose notify vPktCv with the other
        // shutdown gates). Join before freeing the worker's own AVPacket.
        if (vthread.joinable()) vthread.join();
        av_packet_free(&pkt);
        av_frame_free(&frame);
        // Open failed (or exception): park until Close() stops us — the UI
        // keeps the core alive to display lastError.
        {
            std::unique_lock<std::mutex> lk(m);
            cv.wait(lk, [&] { return stop; });
            workerDone = true; // TryClose's shutdown predicate
        }
        cv.notify_all();
    }

    // Consecutive decode failures across streams. One success clears the
    // streak; 30 in a row stop playback with a classified reason instead of
    // spinning silently on garbage (spec 1a-4). decodeFailStreak itself is
    // worker-only, so the counter bump needs no lock.
    void DecodeFail(const char* what) {
        if (++decodeFailStreak < 30) return;
        std::lock_guard<std::mutex> lk(m);
        lastError = std::string(what) + " 디코딩 오류 지속";
        decodeFailStreak = 0;
        ended = true;
        audioEof.store(true, std::memory_order_relaxed); // parked (T3)
        cv.notify_all();
    }

    // m held. Trim the jog ring to its caps. The span cap yields to display
    // protection (the chain keeps ~2s ahead of D, so the 1s margin behind D
    // is normally untouched); the byte cap is absolute and always binds
    // (spec §5 — memory bound is sacred). The ring has NO backpressure: the
    // trim IS the bound, so the caller never parks on it.
    //
    // Prefill-era reroute (#101 T1 fix r2, structure CONFIRMED before patch —
    // the pre-patch long-« receipt `engine/tmp/t1b_fix2/fix2r0_pre_stderr.log`):
    // during an armed reverse session the demuxer keeps reading FORWARD past
    // the ring back after a fill's seam (its readahead is unthrottled — audio
    // decode is skipped in a jog), and every frame above the back APPENDS
    // through here. Twice observed: the append-trim ate the fill the pass had
    // just placed below the dial — the two lo-RISE rows (0.000→4.067, twice)
    // are the recovery signature — and the second one jammed the refill for
    // the walk's remainder (chainTriedLo's exact-unmoved rule then blocked
    // every later attempt while D walked D<lo for 165 rows). In an armed
    // reverse session the disposable end of the ring is the TAIL (the
    // post-dial readahead), never the front runway — so the caps bind with
    // TrimRingBack's rule there (its span display-protection mirror keeps the
    // 1 s margin above the dial; the byte cap stays unconditional). No
    // session / disarm = the legacy front-trim loop bit for bit.
    void TrimRing() {
        if (prefillBack) {
            TrimRingBack();
            return;
        }
        while (!jogRing.empty()) {
            const double span = jogRing.back().pts - jogRing.front().pts;
            const bool overSpan = span > kJogRingMaxSecs;
            const bool overBytes = jogRingBytes > kJogRingMaxBytes;
            if (!overSpan && !overBytes) break;
            if (overSpan && !overBytes &&
                !(jogTargetPts < 0.0 ||
                  jogRing.front().pts < jogTargetPts - 1.0))
                break; // display-protection: the span cap waits for D to move on
            jogRingBytes -= FrameBytes(jogRing.front());
            jogRing.pop_front();
        }
    }

    // m held. Trim the jog ring to its caps, evicting from the BACK.
    // Prepend-path variant (chain refill, Task 3 fix round — review
    // Important): the chain being built at the front IS the point of the
    // prepend, and prepends sit 1-4 s below the dial — outside the 1 s
    // display-protection margin — so the front-evicting TrimRing popped the
    // frame just prepended at the caps: zero extension, and chainTriedLo then
    // blocked retry, in exactly the long-scrub steady state the refill exists
    // for. The back region is ahead of a display walking backward and is
    // re-decodable by the forward path (the chain-refill dedup guard skips
    // only frames at/below the ring back, so frames above a trimmed back
    // re-append when the demuxer re-reads them). The span cap mirrors the
    // front rule's display protection exactly (never take a frame the display
    // is about to grow into — within 1 s ABOVE the dial); the byte cap is
    // absolute and always binds (spec §5 — memory bound is sacred).
    void TrimRingBack() {
        while (!jogRing.empty()) {
            const double span = jogRing.back().pts - jogRing.front().pts;
            const bool overSpan = span > kJogRingMaxSecs;
            const bool overBytes = jogRingBytes > kJogRingMaxBytes;
            if (!overSpan && !overBytes) break;
            if (overSpan && !overBytes &&
                !(jogTargetPts < 0.0 ||
                  jogRing.back().pts > jogTargetPts + 1.0))
                break; // display-protection mirror: the span cap waits for D
            jogRingBytes -= FrameBytes(jogRing.back());
            jogRing.pop_back();
        }
    }

    // m held. Retain one decoded frame in the jog ring (append at the back,
    // the live-play direction) and trim the caps (time span, bytes).
    // (#101 T1: the old prepend one-frame sink JogRingPushFrontLocked was
    // absorbed by the chain pass's insert-at-prefix-boundary — a sequential
    // push_front cannot hold an ASCENDING forward-decoded run.)
    void JogRingPushLocked(VideoFrame vf) {
        const size_t fb = FrameBytes(vf);
        jogRing.push_back(std::move(vf));
        jogRingBytes += fb;
        TrimRing();
    }

    // Returns false when decoding should stop (seek/stop requested).
    // Runs on the video decode thread (VideoLoop). Decode + convert one
    // packet, then push the frames under m. vdecM covers only the codec
    // calls — released before any m acquisition so DoSeekStages' stage-(a)
    // flush (m -> vdecM) can never invert against us.
    // Decode one packet into `ready`: send/receive + pts conversion (the
    // frame->pts * videoTb - ptsOrigin idiom, NOPTS rejected) + pooled NV12/
    // RGBA conversion. vdecM is taken inside and released before any m
    // acquisition — callers push under m afterwards. Pure extraction of
    // DecodeVideoPacket's decode body so the backward chain refill
    // (ScrubChainExtend) shares the exact pipeline instead of duplicating it;
    // VideoLoop's behavior is unchanged. Returns false when the codec
    // rejected the packet (DecodeFail already classified the streak).
    bool DecodeVideoFrames(AVPacket* pkt, AVFrame* frame,
                           std::deque<VideoFrame>& ready) {
        // Pipeline-delay sample for the clock gate (vPipeDelay): the sent
        // packet's pts minus the received frame's pts. Only valid when both
        // pts are known; the EMA tracks the decoder's steady-state depth.
        const bool haveSentPts =
            pkt->pts != AV_NOPTS_VALUE && videoTb.den > 0 && videoTb.num > 0;
        const double sentPts = haveSentPts
                                   ? pkt->pts * av_q2d(videoTb) - ptsOrigin
                                   : 0.0;
        {
            std::lock_guard<std::mutex> lkDec(vdecM);
            if (avcodec_send_packet(vctx, pkt) < 0) { DecodeFail("비디오"); return true; }
            while (true) {
                if (avcodec_receive_frame(vctx, frame) < 0) break;
                decodeFailStreak = 0; // a decoded frame resets the failure streak
                const double pts = frame->pts == AV_NOPTS_VALUE
                                       ? -1.0
                                       : frame->pts * av_q2d(videoTb) - ptsOrigin;
                if (pts < 0) { av_frame_unref(frame); continue; }
                if (haveSentPts) {
                    const double lag = std::clamp(sentPts - pts, 0.0, 0.5);
                    vPipeDelay += 0.25 * (lag - vPipeDelay);
                }
                VideoFrame vf;
                vf.pts = pts;
                vf.w = videoW;
                vf.h = videoH;
                // Pooled buffer: reuse a released allocation, else allocate
                // (bounded by videoQ + pipeline depth at steady state; the
                // pool itself is capped so a burst cannot grow it forever).
                std::shared_ptr<std::vector<uint8_t>> buf;
                for (auto& slot : vPool) {
                    if (slot.use_count() == 1) { buf = slot; break; }
                }
                if (!buf) {
                    buf = std::make_shared<std::vector<uint8_t>>();
                    if (vPool.size() < 10) vPool.push_back(buf);
                }
                vf.nv12 = nv12Out;
                vf.pix = buf;
                if (vf.pix->size() != FrameBytes(vf))
                    vf.pix->resize(FrameBytes(vf));
                uint8_t* dst[4] = { vf.pix->data(), nullptr, nullptr, nullptr };
                int dstStride[4] = { videoW * 4, 0, 0, 0 };
                if (nv12Out) {
                    dst[1] = vf.pix->data() + (size_t)videoW * videoH;
                    dstStride[0] = videoW;
                    dstStride[1] = videoW;
                }
                sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, dstStride);
                av_frame_unref(frame);
                ready.push_back(std::move(vf));
            }
        } // vdecM released — the seek flush can proceed while we push
        return true;
    }

    // Returns false when decoding should stop (seek/stop requested).
    // Runs on the video decode thread (VideoLoop). Decode + convert one
    // packet, then push the frames under m. vdecM covers only the codec
    // calls — released before any m acquisition so DoSeekStages' stage-(a)
    // flush (m -> vdecM) can never invert against us.
    bool DecodeVideoPacket(AVPacket* pkt, AVFrame* frame) {
        std::deque<VideoFrame> ready;
        if (!DecodeVideoFrames(pkt, frame, ready)) return true;
        for (VideoFrame& vf : ready) {
            std::unique_lock<std::mutex> lk(m);
            if (stop || wantSeek) return false;
            if (vf.pts < dropBeforePts) continue; // stale frame from before the seek
            // Jog ring retention (frame-scrub history): always, before any
            // videoQ decision. During a frame-scrub jog the videoQ push
            // below is SKIPPED: nothing pops while paused, so the videoQ cap
            // would park this thread and stall the dial — the ring is the
            // jog path's sink. The skip is gated on jogTargetPts: the legacy
            // keyframe jog (SetJog without JogTo) keeps the videoQ push so
            // the picture keeps updating; the gate arms when JogTo starts
            // driving the target.
            const bool jogFrameMode = jogging.load(std::memory_order_relaxed) &&
                                      jogTargetPts >= 0;
            if (jogFrameMode) {
                // Chain-refill re-read guard: after ScrubChainExtend moved
                // the demuxer below the ring front, the demuxer RE-READS the
                // GOP the ring already holds on its way back past it — those
                // frames arrive with pts at or below the ring back. Appending
                // them would break the ring's pts ordering (JogFrame walks it
                // backwards from the newest frame). Normal forward decode is
                // strictly pts-increasing (decoders emit presentation order),
                // so this never trips outside a post-refill re-read.
                if (!jogRing.empty() && vf.pts <= jogRing.back().pts)
                    continue;
                JogRingPushLocked(std::move(vf));
                continue;
            }
            JogRingPushLocked(vf); // copy — vf still moves to videoQ below
            // Backpressure: hold at most kVideoQMaxFrames pending frames
            // (~200 ms at 30 fps / ~120 ms at 50 fps — see kVideoQMaxFrames).
            // Unlike the pre-split worker loop, a park here blocks ONLY video
            // decode — the demuxer keeps feeding the audio ring independently,
            // so no RefillDue() escape is needed. Timed wait (review
            // Important-1) stays: while paused nothing pops, so NOTHING notifies
            // this wait; the 50 ms escape re-checks the predicate and drops the
            // frame on timeout (the display gate drops late frames the same way,
            // and the clock gate upstream stops decode from running ahead of a
            // frozen clock by more than kVideoLead + vDecodeDelay anyway).
            const bool ok = cv.wait_for(lk, std::chrono::milliseconds(50), [&] {
                return stop || wantSeek || videoQ.size() < kVideoQMaxFrames;
            });
            if (stop || wantSeek) return false;
            if (!ok) continue; // queue still full at timeout: drop
            videoQ.push_back(std::move(vf));
        }
        return true;
    }

    // Worker thread: move one video packet into the decode queue. Bounded by
    // kVPktQMaxBytes — parking here backpressures the demuxer itself (which
    // is the point: the audio ring's backpressure only exists for A/V files).
    void EnqueueVideoPacket(AVPacket* pkt) {
        AVPacket* copy = av_packet_alloc();
        if (!copy) return; // OOM: drop one packet; DecodeFail catches streaks
        if (av_packet_ref(copy, pkt) < 0) { av_packet_free(&copy); return; }
        {
            std::unique_lock<std::mutex> lk(vPktM);
            // wantSeek in the predicate: a seek requested while the demuxer
            // is parked here must reach the loop top (SeekCommon notifies
            // vPktCv under vPktM).
            vPktCv.wait(lk, [&] {
                return stop || wantSeek || chainReq ||
                       vPktQBytes < kVPktQMaxBytes;
            });
            // chainReq in the predicate AND the drop below: a packet read
            // before the chain request was observed is pre-chain-seek —
            // enqueueing it after DoChainSeekStage's drain would put a stale
            // forward packet in front of the refill stream. Dropped here it
            // never reaches the queue (the refill region is re-read anyway).
            if (stop || wantSeek || chainReq) {
                av_packet_free(&copy);
                return;
            }
            vPktQBytes += (size_t)copy->size + sizeof(AVPacket);
            vPktQ.push_back(copy);
        }
        vPktCv.notify_all(); // hand the packet to the decode thread
    }

    // Video decode thread (demux/decode split). Drains vPktQ in order,
    // holding each packet until it is near-due on the presentation clock
    // (kVideoLead + the decoder's frame-threading latency + clumpLead — the
    // B-frame clump width, see kVideoLead). Packet order is never broken, so
    // the reference chain stays intact; the clock gate is what bounds
    // decode-ahead.
    void VideoLoop() {
        AVPacket* pkt = av_packet_alloc();
        AVFrame* frame = av_frame_alloc();
        if (pkt && frame) {
            while (true) {
                AVPacket* mine = nullptr;
                uint64_t mySeq = 0;
                {
                    std::unique_lock<std::mutex> lk(vPktM);
                    // Bounded park (prefill #101 T1): an empty-queue idle is
                    // the prefill's engine seat. The chain refill used to
                    // fire ONLY out of a gate-hold (a packet in hand held
                    // near-due) — which never arrives while the queue is
                    // empty, exactly a reverse walk that outran the ring
                    // (e.g. the demuxer parked on EOF after re-reading the
                    // drained span): the walk then waited out the whole
                    // refill. The 50 ms escape keeps an idle park at ~20
                    // wakeups/s that fall straight through unless the UI
                    // armed the prefill.
                    vPktCv.wait_for(lk, std::chrono::milliseconds(50),
                                    [&] { return stop || !vPktQ.empty(); });
                    if (stop) break;
                    // Capture the seek generation BEFORE dequeuing: a packet
                    // taken from the queue before stage (a)'s drain must
                    // abort in the gate loop below even if the seek's
                    // wantSeek window was missed (see vSeekSeq). A stale
                    // read here can only cause one harmless dropped packet.
                    if (!vPktQ.empty()) {
                        mySeq = vSeekSeq.load(std::memory_order_relaxed);
                        mine = vPktQ.front();
                        vPktQ.pop_front();
                        vPktQBytes -= (size_t)mine->size + sizeof(AVPacket);
                    }
                }
                vPktCv.notify_all(); // a freed slot may unpark the demuxer
                if (!mine) {
                    // Park-escape window spent on the prefill: runs OUTSIDE
                    // the vPktM above (its handshake takes m; m -> vPktM is
                    // the documented order, and the reverse nesting would
                    // invert). True = the demuxer moved (the refill re-reads
                    // its region) but there is no in-hand packet to drop.
                    // Either way re-park above for the next window.
                    ScrubChainExtend();
                    continue;
                }
                // Clock gate: hold the packet until it is near-due. A seek
                // aborts the hold — the held packet is pre-seek (stage (a)
                // flushed the queue and the codec behind us), so it is
                // dropped, not decoded. The abort keys on vSeekSeq, not just
                // wantSeek: a seek that ran while we slept 10 ms here is
                // invisible to a plain wantSeek re-check (see vSeekSeq).
                bool seekAbort = false;
                while (!stop) {
                    double gateClock;
                    {
                        std::lock_guard<std::mutex> lk(m);
                        if (wantSeek ||
                            vSeekSeq.load(std::memory_order_relaxed) != mySeq) {
                            seekAbort = true;
                            break;
                        }
                        // Jog frame-scrub: decode runs to the DIAL target, not
                        // the (pinned) clock — max() keeps non-jog playback
                        // identical (jogTargetPts is -1 outside a session).
                        gateClock = std::max(ClockNow(), jogTargetPts);
                    }
                    const double pts = mine->pts == AV_NOPTS_VALUE
                                           ? -1.0
                                           : mine->pts * av_q2d(videoTb) - ptsOrigin;
                    if (pts < 0 ||
                        pts <= gateClock + kVideoLead + vPipeDelay + clumpLead)
                        break;
                    // Forward decode is caught up (hold) — spend the idle on
                    // the backward chain refill (Task 3, ScrubChainExtend).
                    // Single exit: the extend completes or aborts, then the
                    // gate re-evaluates. True = the demuxer moved, so the
                    // in-hand packet is pre-chain-seek (the refill re-reads
                    // its region in order): drop it like a seek abort and
                    // dequeue fresh.
                    if (ScrubChainExtend()) {
                        seekAbort = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                if (!stop && !seekAbort) {
                    // A false return means stop/seek fired mid-decode: on
                    // stop the outer wait's predicate ends this loop; on
                    // seek the queue is empty (stage (a) flushed it) and the
                    // thread parks until the post-seek packets arrive. The
                    // loop itself must NEVER exit on wantSeek — that would
                    // permanently kill video after the first seek.
                    DecodeVideoPacket(mine, frame);
                }
                av_packet_unref(mine);
                av_packet_free(&mine);
            }
        }
        if (frame) av_frame_free(&frame);
        if (pkt) av_packet_free(&pkt);
    }

    // Returns whether any converted audio reached the ring — the refill
    // window's productivity signal (T3): a window over a stream that
    // decodes to nothing must be abandoned, not held open forever.
    bool DecodeAudioPacket(AVPacket* pkt, AVFrame* frame) {
        if (avcodec_send_packet(actx, pkt) < 0) { DecodeFail("오디오"); return false; }
        uint64_t gen;
        { std::lock_guard<std::mutex> lk(ringM); gen = seekGen; }
        bool pushedAny = false;
        while (avcodec_receive_frame(actx, frame) == 0) {
            decodeFailStreak = 0; // a decoded frame resets the failure streak
            const int maxOut = swr_get_out_samples(swr, frame->nb_samples);
            if (maxOut <= 0) { av_frame_unref(frame); continue; }
            uint8_t* out = (uint8_t*)av_malloc((size_t)maxOut * kAudioCh * 2);
            if (!out) { av_frame_unref(frame); continue; }
            const int conv = swr_convert(swr, &out, maxOut,
                                         (const uint8_t**)frame->data, frame->nb_samples);
            if (conv > 0 && RingPush(gen, out, (size_t)conv * kAudioCh * 2))
                pushedAny = true;
            av_free(out);
            av_frame_unref(frame);
            if (stop) break;
        }
        return pushedAny;
    }

    // Blocks while the ring is full (backpressure); aborts on stop or seek.
    // The predicate must see wantSeek: while paused nothing drains the ring,
    // so without it a parked worker would sleep through every seek request
    // (the SeekCommon cvRing notify is what guarantees it is re-checked).
    // Reading wantSeek here is ordered: the notifier sets it under m, then
    // takes and releases ringM around the notify; this waiter re-reads under
    // the ringM it just acquired — the same benign-by-construction shape the
    // `stop` read below always had.
    // chainReq joins that set (#101 T1 fix r1): a paused file's audio ring
    // fills to the cap with nothing draining it, so the WORKER sits parked
    // HERE — below the loop top that owns chainReq — for as long as the
    // session lasts. A chain request armed by ScrubChainExtend must reach the
    // worker anyway (backward prefill is the whole point of #101), so the
    // predicate exits on it and the arm notifies cvRing too (the on-entry
    // re-check makes one notify enough — the flag stays set until the worker
    // consumes it at its loop top). A return-by-chainReq drops this one audio
    // packet's bytes: the demuxer is about to rewind to the chain landing and
    // re-read everything from there; the session's exit is the precision seek
    // that rebases both domains anyway.
    bool RingPush(uint64_t gen, const uint8_t* src, size_t bytes) {
        std::unique_lock<std::mutex> lk(ringM);
        cvRing.wait(lk, [&] {
            return stop || wantSeek || seekGen != gen || chainReq ||
                   RingFreeLocked() >= bytes;
        });
        if (stop || wantSeek || seekGen != gen || chainReq) return false;
        const size_t first = std::min(bytes, ringCap - ringW);
        std::memcpy(ring + ringW, src, first);
        if (bytes > first) std::memcpy(ring, src + first, bytes - first);
        ringW = (ringW + bytes) % ringCap;
        return true;
    }

    // UI thread: hand back the next frame whose pts is due at `clock`.
    // Only frames TRULY expired (older than one frame interval behind the
    // clock) are dropped — anything merely not-yet-due stays queued and pops
    // on its own later tick. (The old latest-wins rule dropped every frame up
    // to clock+0.02 after the first pop, so a decode burst — B-frame reordering
    // makes the decode gate admit packets in 3-4 frame clumps — was consumed
    // as 1 display + N-1 discards, capping the playback display rate at ~0.5x
    // content fps. docs/50 section 9.) False = nothing due yet.
    bool PopVideoFrame(double clock, VideoFrame& out) {
        bool popped = false;
        {
            std::lock_guard<std::mutex> lk(m);
            if (videoQ.empty()) return false;
            if (videoQ.front().pts > clock + 0.02) {
                // Gate-starved first frame after a seek: the demuxer can only
                // land on a keyframe, which may sit above the shifted gate
                // (negative avDelay parks the gate |avDelay| below the target
                // and no decodable frame exists that far back). Display the
                // landing frame once instead of freezing the picture until
                // the clock crawls |avDelay| forward — forever while paused.
                if (!postSeekJump) return false;
                out = std::move(videoQ.front());
                videoQ.pop_front();
                postSeekJump = false;
                popped = true;
            } else {
                out = std::move(videoQ.front());
                videoQ.pop_front();
                // Unrenderable history = older than a full frame interval
                // behind the clock. Anything in between keeps its queue slot
                // and is displayed on a later tick (the UI chain polls at
                // 61 Hz, faster than any supported frame rate).
                const double frameInterval =
                    fps > 0.0 ? 1.0 / fps : 1.0 / 30.0;
                while (!videoQ.empty() &&
                       videoQ.front().pts < clock - frameInterval) {
                    out = std::move(videoQ.front());
                    videoQ.pop_front();
                }
                postSeekJump = false;
                popped = true;
            }
        }
        // The producer's backpressure wait (videoQ full) is only re-checked on
        // notify; without this, a drained queue leaves it parked forever and
        // EOF is never detected (ended never set).
        cv.notify_all();
        return popped;
    }
};

// UI-thread teardown. Bounded: a worker stuck inside a never-returning FFmpeg
// call can't be joined (see PlayerCore::TryClose) — then detach + release so
// the core is intentionally leaked (never deleted) instead of freezing the UI
// thread forever or freeing state the worker is still using.
template <typename CorePtr>
static void ClosePlayer(CorePtr& p) {
    if (!p) return;
    if (p->TryClose(2000)) { p.reset(); return; }
    p->Abandon();
    p.release();
}

ClientVPlayerApp::~ClientVPlayerApp() = default;

void ClientVPlayerApp::PlayerCoreDeleter::operator()(PlayerCore* p) const noexcept {
    delete p; // full type visible here; only reached when TryClose succeeded
}

void ClientVPlayerApp::OnInit() {
    auto main = std::make_unique<VPlayerRoot>("Video Player");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(960),
                                   jk::text::ScaleUiPx(640) });
    main->SetAttrFlags(WA_CHROMELESS); // server close button only (docs/23 §9)
    SetMainWindow(std::move(main));

    SetTimerInterval(16); // 틱 = 배송 채널(#89 T1/T2 — 더티는 진행 중만)

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme(); // JKTheme 팔레트 봉합 (P2 단계 3)
    ImGui::GetIO().IniFilename = nullptr;
    // Korean UI (열기... picker button) — desktop font resolver (docs/63
    // §4.1, shot/filedlg 동일). 빈 해석은 커스텀 폰트 스킵(내장 기본
    // 글리프) — 하드코딩 malgun은 리눅스에서 AddFont 시점 assert 사망
    // (vplayer WSL 부팅 실측, docs/70 §6 #6 선행 블록).
    ImGuiIO& io = ImGui::GetIO();
    (void)jk::text::AddImGuiKoreanFont(io.Fonts);
    lastFrame_ = std::chrono::steady_clock::now();

    // 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §8.1): 자기 도구 선언 — 연결
    // 수명 동안 서버가 보관. 배치 근거(Task 4 리뷰 ⚠): OnInit은
    // JKClientApplication::Init의 surface_->Connect() 이후에만 불린다(src/
    // client/JKClientApplication.cpp :166 → :196), 따라서 SendAgentToolRegister의
    // "연결 전 조용한 false" 경로에 걸리지 않는다(영구 미등록 함정).
    // 재접속: JKClientApplication엔 재 Connect 경로가 없어(Connect 실패 시
    // Init false + 앱 종료) 1회 등록이 충분.
    // 스키마는 MCP inputSchema 그대로(브로커가 tools/list에 실는다).
    if (jk::client::JKClientSurface* surface = Surface()) {
        using Decl = jk::client::JKClientSurface::AgentToolDecl;
        std::vector<Decl> tools = {
            {"open", "Open a media file (async; poll get_status)",
             "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}"},
            {"play_pause", "Toggle play/pause", "{}"},
            // play_stop(#115b 원장행 승계 — v1.6 7종째): "정지" = 완전
            // 정지 — 토글과 구별되는 방향 고정 멈춤(재생 중이든 아니든
            // pause로 확정·위치 보존 — seek(0) 리셋은 조그 링 도메인과의
            // 충돌 회피 재량). 어휘 접점 = "완전히 정지해줘" 1행
            // (ChatRouter kRouteTable).
            {"play_stop", "Stop playback (pause at current position; not a toggle)", "{}"},
            {"seek", "Seek to absolute seconds",
             "{\"type\":\"object\",\"properties\":{\"seconds\":{\"type\":\"integer\"}},\"required\":[\"seconds\"]}"},
            {"set_volume", "Set volume percent 0..100",
             "{\"type\":\"object\",\"properties\":{\"percent\":{\"type\":\"integer\"}},\"required\":[\"percent\"]}"},
            {"set_av_delay", "Set A/V offset in seconds (-1..1)",
             "{\"type\":\"object\",\"properties\":{\"seconds\":{\"type\":\"integer\"}},\"required\":[\"seconds\"]}"},
            {"get_status", "Playback status snapshot (opened/paused/pos/dur/volume/error)", "{}"},
        };
        // [2026-12-21 docs/131 R3] 암시 라우팅 선언 — app_open의 view + video/*
        // 요청을 이 앱의 open 도구로 연결한다.
        surface->SendAgentToolRegister(
            "vplayer", tools, false, std::string(),
            "[{\"operation\":\"view\",\"mime\":[\"video/*\"],"
            "\"tool\":\"open\"}]");
    }

    // Probe affordance (vpt8): open a file without injected keyboard/mouse —
    // the path row needs focus, which synthetic input can't win reliably
    // while the desktop is in use. Probes set JK_VPLAYER_OPEN and spawn the
    // jkx directly; harmless no-op when the variable is absent.
    if (const char* env = std::getenv("JK_VPLAYER_OPEN"); env && env[0]) {
        std::snprintf(pathBuf_, sizeof(pathBuf_), "%s", env);
        OpenPath(pathBuf_);
    }
}

void ClientVPlayerApp::OnClose() {
    ClosePlayer(player_); // stops worker + audio device before ImGui teardown
    if (renderer_ && videoTex_) {
        SDL_DestroyTexture(static_cast<SDL_Texture*>(videoTex_));
    }
    videoTex_ = nullptr;
    if (imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        imguiReady_ = false;
    }
}

bool ClientVPlayerApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    if (ev.type == JKEventType::Timer) {
        // #89 T2 —Timer 무조건 더티 관용구(스파이크 원장 §1a)의 조건화:
        // 재생 중은 프레임마다 더티(동영상 — 스펙 예외 조항), 비재생 정지
        // 화면은 무렌더(진행 중 판정은 FrameClockNeeded — 아래).
        if (FrameClockNeeded()) frameDirty_ = true;
    }
    return true;
}

// 진행 중 판정(#89 T2 — 스펙 설계 3 "다음 프레임을 계속 필요로 하는 상태").
// 산치 원문은 jk::idle::Progressing(include/apps/ClientIdlePolicy.h) 단일
// 진실원 — selftest 2i-c가 같은 수형을 단정한다.
bool ClientVPlayerApp::FrameClockNeeded() {
    // 스크럽(조그 드래그·휠·시크 슬라이더·역재생 펌프) — 플레임 펌프 자체가
    // 프레임을 진행시킨다.
    if (reverseActive_ || jogActive_ || wheelScrubbing_ || seekingUi_) {
        return true;
    }
    // 극장 모드 OSD — 하단 밴드 2.5s 카운트다운+200ms 페이드(스펙 §2.3).
    // osdShown_/osdAlpha_는 TheaterUi의 BuildUi가 매 렌더 재계산한다 —
    // 렌더가 멈춘 상태에서의 판정은 마지막 렌더 시점 값(카운트다운 소멸
    // 프레임은 이 조건이 다시 렌더를 일으켜 재계산한다).
    if (fullscreenUi_ &&
        (osdShown_ || (osdAlpha_ > 0.02f && osdAlpha_ < 0.98f))) {
        return true;
    }
    if (!player_) return false;
    const PlayerCore::Snap st = player_->SnapNow();
    if (st.opening) {
        openingLatched_ = true;
        return true;   // 비동기 열기 진행 중 — 스피너/진행 표시
    }
    if (openingLatched_) {
        openingLatched_ = false;
        return true;   // 열기 종료 경계 1프레임(성공/실패 문구 착상)
    }
    return jk::idle::Progressing(jk::idle::VplayerProgress{
        /*opening=*/false, /*playing=*/st.opened && !st.paused && !st.ended,
        /*scrubbing=*/false, /*osdAnimating=*/false });
}

void ClientVPlayerApp::OnIdle() {
    // #89 T2 — 응답 펌프의 렌더 분리: 답신 수령이 렌더 프레임에만 일어나면
    // 정지 화면(무렌더) 앱은 파커드 쿼리를 영원히 못 받는다 — 펌프는 매
    // 이터레이션 돌고, 수령한 응답이 UI 상태를 바꿀 때만 더티를 낸다.
    PumpAgentReplies();
}

void ClientVPlayerApp::OnFrameCommitted() {
    frameDirty_ = false;
}

void ClientVPlayerApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer))
            return;
        imguiReady_ = true;
        // 극장 모드 외부 토글 동기화(스펙 §2.2): 구독은 코어
        // (JKClientApplication::Init — 설정 허브 §2.3 단일 펌프)가 소유.
    }
    renderer_ = renderer;

    const auto now = std::chrono::steady_clock::now();
    const float dt = std::chrono::duration<float>(now - lastFrame_).count();
    lastFrame_ = now;

    ImGui_ImplJKWindow_NewFrame(dt, w, h);
    ImGui::NewFrame();

    SyncVideoTexture(renderer);
    BuildUi(w, h);

    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
}

// Async open (spec D1): validates the path cheaply, arms a PlayerCore in the
// `opening` state and returns immediately — the worker thread does the demux/
// codec work and reports openError_ / playback through the state machine.
void ClientVPlayerApp::OpenPath(const char* path) {
    openError_.clear();
    ClosePlayer(player_); // bounded: never freezes the UI on a stuck worker
    // A wheel scrub session must not outlive its PlayerCore: the flag has no
    // release event of its own, and a stale session would fire its idle
    // release (a precision Seek to a dead target) against the next file.
    // The drag path self-heals on release; the wheel needs this explicit cut.
    wheelScrubbing_ = false;
    WheelFlowReset(); // the rate/inertia state must not outlive its core either
    // A reverse auto-play session must not outlive its PlayerCore either:
    // st.opening suspends the cadence but BuildUi resumes on the next file
    // with the stale jogTarget_/jogWasPlaying_ — the pump would SeekScrub/
    // JogTo the fresh core toward file A's position, walk it to 0, and
    // finishScrub would force SetJog(false) + a wrong SetPaused(false).
    // Same reasoning as the wheel cut: no release event of its own.
    reverseActive_ = false;
    reverseAcc_ = 0.0;
    // 극장 모드 OSD 타이머도 파일 경계에서 리셋(스펙 §2.3 주의 ②) — 스테일
    // 활동 타임스탬프는 새 파일의 첫 프레임에 OSD를 즉시 소멸시킨다.
    osdShown_ = false;
    osdAlpha_ = 0.f;
    osdLastActivity_ = std::chrono::steady_clock::now();
    lastOsdTick_ = std::chrono::steady_clock::now();
    if (renderer_ && videoTex_) SDL_DestroyTexture(static_cast<SDL_Texture*>(videoTex_));
    videoTex_ = nullptr;
    texW_ = texH_ = 0;
    hasFrame_ = false;
    // The render gauge is a per-file verdict instrument — a stale window
    // straddling re-open would post the previous file's counts (final review).
    renderFrames_ = 0;
    renderHz_ = 0;
    renderWindowStart_ = 0.0;
    if (!path || !path[0]) { openError_ = "empty path"; return; }
    // The picker's next start folder is the CURRENT file's folder — every
    // open site feeds this (CLI arg, drag-drop, picker reply alike), not just
    // picker replies. A drive-root file ("I:\x.mp4") yields "I:", which Win32
    // resolves as current-dir-on-drive, not the root — normalize to "I:\".
    {
        const std::string p(path);
        const size_t slash = p.find_last_of("/\\");
        if (slash != std::string::npos) {
            std::string dir = p.substr(0, slash);
            if (dir.size() == 2 && dir[1] == ':') dir += '\\';
            lastDir_ = std::move(dir);
        }
    }
    // Existence gate moved into OpenStage (T2, T1 review MINOR-2 carry):
    // fopen on a dead UNC path blocks for the network timeout — on the UI
    // thread that froze the whole app. The worker classifies it as a failed
    // open ("파일을 찾을 수 없습니다") instead.
    PlayerCore* raw = nullptr;
    try {
        raw = new PlayerCore();
        raw->BeginOpen(path); // spawns the (existing) worker; never blocks
    } catch (const std::exception&) {
        openError_ = "메모리 부족"; // new/BeginOpen failure (spec 1a-3)
        delete raw; // dtor runs Close() on any half-armed state
        return;
    } catch (...) {
        openError_ = "플레이어 초기화 실패";
        delete raw;
        return;
    }
    player_.reset(raw);
}

// --- File picker (specs/2026-09-13-file-dialog Task 3) ----------------------
// One file_open query in flight at a time (palette SendTool pattern). The
// server parks the query, spawns the filedlg dialog, and completes the query
// when the dialog closes — the reply body is {"ok":true,"path":"..."} on open
// or {"ok":false} on cancel (plus the immediate error variants
// dialog_busy/bad_request/spawn_failed and the 600 s dialog_timeout).

void ClientVPlayerApp::RequestOpenDialog() {
    jk::client::JKClientSurface* surface = Surface();
    if (!surface || !surface->IsConnected()) return;
    if (fileOpenQueryId_ != 0) return; // already in flight — ignore
    std::string args = std::string("{\"filter\":\"") + EscapeJson(kVideoFilter) +
                       "\"";
    if (!lastDir_.empty())
        args += ",\"start\":\"" + EscapeJson(lastDir_) + "\"";
    args += "}";
    const uint32_t id = nextQueryId_++;
    if (!surface->SendAgentQuery(id, "{\"tool\":\"file_open\",\"args\":" +
                                        args + "}"))
        return;
    fileOpenQueryId_ = id;
}

// --- 극장 모드 (스펙 §2.2-2.3) ----------------------------------------------
// window_fullscreen 쿼리 1-in-flight(file_open 선례). 명시 on 0/1로 클라
// 의도를 고정한다(생략형 반전 대신 — 응답과 의도가 어긋날 여지 제거).

void ClientVPlayerApp::RequestFullscreen(bool on) {
    jk::client::JKClientSurface* surface = Surface();
    if (!surface || !surface->IsConnected()) return;
    if (fsQueryId_ != 0) return; // already in flight — ignore
    const uint32_t id = nextQueryId_++;
    if (!surface->SendAgentQuery(id, std::string("{\"tool\":\"window_fullscreen\","
                                                 "\"args\":{\"on\":") +
                                         (on ? "1" : "0") + "}}"))
        return;
    fsQueryId_ = id;
}

// 외부 토글 동기화(스펙 §2.2 → 설정 허브 §2.3 단일 펌프 이관): 코어 펌프가
// 전달한 window.fullscreen(_exit) 이벤트 중 자기 표면 id 것만 골라 미러를
// 갱신한다. 도구 응답 경로와 최종 상태가 항상 일치(동일 서버 상태의 두 통로 —
// 이벤트가 늦게 와도 no-op).
void ClientVPlayerApp::OnAgentEvent(const std::string& js) {
    const bool fsOn =
        js.find("\"topic\":\"window.fullscreen\"") != std::string::npos;
    const bool fsOff =
        js.find("\"topic\":\"window.fullscreen_exit\"") != std::string::npos;
    if (!fsOn && !fsOff) return;
    jk::client::JKClientSurface* surface = Surface();
    if (!surface) return;
    char needle[32];
    std::snprintf(needle, sizeof(needle), "\"id\":%u,", surface->SurfaceId());
    if (js.find(needle) == std::string::npos) return;
    if (fsOn != fullscreenUi_) {
        fullscreenUi_ = fsOn;
        osdShown_ = false;
        osdAlpha_ = 0.f;
        const auto now = std::chrono::steady_clock::now();
        osdLastActivity_ = now;
        lastOsdTick_ = now;
    }
}

// 극장 모드 본문(스펙 §2.3): 표면 전체가 비디오(서버 크롬 스트립 스킵)이고,
// 컨트롤은 하단 22% 밴드에 마우스가 있고 최근 2.5s 내 입력이 있을 때만
// 200ms 페이드로 나타난다. 상태 문구(오류류)는 OSD 히든과 무관히 좌상단에
// 항상 렌더 — 에러는 사라지면 안 된다. 창 모드의 세션 릴리스 핸들러(드래그
// /휠)는 BuildUi 본문에만 있으므로, 극장 진입 시점에 열린 세션은 같은
// precision-seek 계약으로 즉시 마무리한다(릴리스 이벤트가 극장에 갇히지 않게).
void ClientVPlayerApp::TheaterUi(int w, int h) {
    ImGuiIO& io = ImGui::GetIO();

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2((float)w, (float)h));
    const ImGuiWindowFlags wf = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoSavedSettings |
                                ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::Begin("vplayer", nullptr, wf);

    PlayerCore* p = player_.get();
    const PlayerCore::Snap st = p ? p->SnapNow() : PlayerCore::Snap{};

    // 상태 문구 누적 렌더러 — 좌상단부터 쌓는다(OSD와 무관히 상시).
    float statusY = 6.0f;
    auto statusText = [&](const char* msg, bool error) {
        if (!msg || !msg[0]) return;
        ImGui::SetCursorScreenPos(ImVec2(8.0f, statusY));
        if (error) ImGui::TextColored(kErrorRed, "%s", msg);
        else ImGui::TextUnformatted(msg);
        statusY += ImGui::GetTextLineHeightWithSpacing() + 2.0f;
    };

    if (!p) {
        statusText(openError_.c_str(), true);
        ImGui::End();
        return;
    }
    if (st.opening) {
        statusText("여는 중...", false);
        ImGui::SetCursorScreenPos(ImVec2(8.0f, statusY));
        if (ImGui::Button("취소"))
            p->CancelOpen();
        ImGui::End();
        return;
    }
    if (st.openFailed) {
        openError_ = st.error.empty() ? "파일을 열 수 없습니다" : st.error;
        ClosePlayer(player_);
        statusText(openError_.c_str(), true);
        ImGui::End();
        return;
    }
    if (!st.opened) {
        ImGui::End();
        return;
    }

    // One-shot failed-seek notice + device-failure notice (창 모드와 동일 규약,
    // 스트립 밖 상시 렌더).
    if (!st.seekError.empty() &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                      st.seekErrorAt).count() < 3.0)
        statusText(st.seekError.c_str(), true);
    if (st.audioDeviceFailed)
        statusText("오디오 장치를 열 수 없음(무음 재생)", true);

    // 비디오: 표면 전체 aspect-fit 중앙(창 모드와 동일 코드, avail = 전체).
    if (hasFrame_ && videoTex_ && texW_ > 0 && texH_ > 0) {
        const ImVec2 avail((float)w, (float)h);
        float scale = std::min(avail.x / texW_, avail.y / texH_);
        scale = std::max(scale, 0.01f);
        const ImVec2 size(texW_ * scale, texH_ * scale);
        ImGui::SetCursorScreenPos(ImVec2((avail.x - size.x) * 0.5f,
                                         (avail.y - size.y) * 0.5f));
        ImGui::Image((ImTextureID)videoTex_, size);
        // 더블클릭 = 해제(스펙 §2.2 — 양쪽 모드에서 토글).
        if (ImGui::IsItemHovered() &&
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            RequestFullscreen(!fullscreenUi_);
    } else if (!openError_.empty()) {
        statusText(openError_.c_str(), true);
    }

    // Underrun counter (T3) — bottom-right, 극장 모드에서도 유지.
    if (p->audioStream >= 0) {
        char ubuf[32];
        std::snprintf(ubuf, sizeof(ubuf), "underrun: %llu",
                      (unsigned long long)p->underruns.load(std::memory_order_relaxed));
        const ImVec2 tsz = ImGui::CalcTextSize(ubuf);
        ImGui::SetCursorScreenPos(
            ImVec2(w - tsz.x - 12.0f, h - tsz.y - 10.0f));
        ImGui::TextUnformatted(ubuf);
    }

    // 창 모드 세션(드래그/휠 스크럽) 마무리 — 릴리스 핸들러가 BuildUi 본문에만
    // 있어 극장 모드에 갇히면 SetJog(true)(무음) 잠금이 남는다. 첫 극장 프레임에
    // precision-seek 계약으로 즉시 마무리.
    if (jogActive_ || wheelScrubbing_) {
        const double durD = st.dur > 0 ? st.dur : 1.0;
        const double t = p->fps > 0.0
                             ? std::round(std::clamp(jogTarget_, 0.0, durD) * p->fps) / p->fps
                             : jogTarget_;
        p->Seek(t);
        p->SetJog(false);
        if (jogWasPlaying_) p->SetPaused(false);
        reverseActive_ = false;
        reverseAcc_ = 0.0;
        jogActive_ = false;
        wheelScrubbing_ = false;
        WheelFlowReset();
        // opus 리뷰 NIT-5: 창 모드 슬라이더 드래그 중 F11이면 seekingUi_가
        // 남아 커밋/동기가 멈는다 — 극장 진입 시 같이 정산.
        seekingUi_ = false;
    }

    // --- OSD 스트립 -------------------------------------------------------
    // 하단 22% 밴드 + 최근 활동 2.5s + 200ms 페이드(스펙 §2.3). 히든이면
    // 그리지 않는다 — 입력 흡수 없음(비디오 위 더블클릭이 항상 유효).
    const auto now = std::chrono::steady_clock::now();
    const float bandY = (float)h * 0.78f;
    const bool inBand = io.MousePos.y >= bandY && io.MousePos.x >= 0.0f &&
                        io.MousePos.x < (float)w && io.MousePos.y < (float)h;
    const bool active = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f ||
                        io.MouseWheel != 0.0f || io.MouseClicked[0];
    if (active) osdLastActivity_ = now;
    osdShown_ = inBand &&
        std::chrono::duration<double>(now - osdLastActivity_).count() < 2.5;
    // [vpt12] 프로브 소유 탐점 — 구조 확인 완료 후 소각 (I4 소박). 페이드는
    // 눈확인으로 본다 (프로브 구조 확인은 osd gate의 cadence 한계만 남김).
    const float dt = std::chrono::duration<float>(now - lastOsdTick_).count();
    lastOsdTick_ = now;
    const float target = osdShown_ ? 1.0f : 0.0f;
    osdAlpha_ += (target - osdAlpha_) * std::min(1.0f, dt / 0.2f); // 200ms 선형
    if (osdAlpha_ <= 0.02f) {
        // Space 토글만 OSD 히든에서도 유지(키보드 UX — 스펙 §2.2 스페이스 규약).
        if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Space, false) &&
            st.dur > 0 && !st.ended && !reverseActive_)
            p->SetPaused(!st.paused);
        ImGui::End();
        return;
    }
    {
        // opus 리뷰 NIT-4: 가시 OSD 경로에서도 Space 토글 — 창 모드의 상시
        // 처리(:2656 규약)와 정합. 위 히든 분기와 상호배타라 이중 발화 없음.
        if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Space, false) &&
            st.dur > 0 && !st.ended && !reverseActive_)
            p->SetPaused(!st.paused);
    }

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, osdAlpha_);
    ImGui::SetNextWindowPos(ImVec2(0.0f, (float)h - 64.0f));
    ImGui::SetNextWindowSize(ImVec2((float)w, 64.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.08f, 0.10f, 0.82f));
    // NOTE: NoBringToFrontOnFocus 은 금지 — CreateNewWindow는 이 플래그 창을
    // g.Windows "맨 앞"(push_front)에 밀어 넣는다(imgui 1.92). 그러면 스트립이
    // 기본 창(전면 비디오)보다 먼저 렌더되어 비디오에 영구히 가려진다(vpt12
    // 런 5-7 결함: 게이트·드로 데이터는 정상, 픽셀만 소실). 스트립은 항상
    // 기본 창 "뒤"(push_back)로 생성되어야 비디오 위에 그려진다.
    const ImGuiWindowFlags of = ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoSavedSettings;
    ImGui::Begin("##theater_osd", nullptr, of);

    // Play/Pause(창 모드와 동일 가드) | Replay | 시크 슬라이더(커밋-on-release,
    // reverseActive_ 가드) | 시간/전체 | vol | 해제 버튼.
    if (!reverseActive_ && ImGui::Button(st.paused ? "재생" : "일시정지"))
        p->SetPaused(!st.paused);
    if (st.ended && !reverseActive_) {
        ImGui::SameLine();
        if (ImGui::Button("다시 재생")) {
            p->Seek(0);
            p->SetPaused(false);
        }
    }
    ImGui::SameLine();
    if (!seekingUi_)
        seekUi_ = (float)st.pos;
    const float dur = (float)(st.dur > 0 ? st.dur : 1.0);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - jk::text::ScaleUiPxF(320.0f));
    ImGui::SliderFloat("##fsseek", &seekUi_, 0.0f, dur, "");
    if (ImGui::IsItemActivated())
        seekingUi_ = true;
    if (seekingUi_ && ImGui::IsItemDeactivatedAfterEdit()) {
        if (!reverseActive_)
            p->Seek(seekUi_);
        seekingUi_ = false;
    }
    ImGui::SameLine();
    char tbuf[16], dbuf[16];
    FormatTime(tbuf, sizeof(tbuf),
               (jogActive_ || wheelScrubbing_ || reverseActive_) ? jogTarget_
                                                                 : st.pos);
    FormatTime(dbuf, sizeof(dbuf), st.dur);
    ImGui::Text("%s / %s", tbuf, dbuf);
    ImGui::SameLine();
    float vol = st.vol;
    ImGui::SetNextItemWidth(jk::text::ScaleUiPxF(110.0f));
    if (ImGui::SliderFloat("##fsvol", &vol, 0.0f, 1.0f, "vol %.2f"))
        p->SetVolume(vol);
    ImGui::SameLine();
    if (ImGui::Button("전체화면 해제"))
        RequestFullscreen(false);

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    ImGui::End();
}

void ClientVPlayerApp::PumpAgentReplies() {
    if (fileOpenQueryId_ == 0 && fsQueryId_ == 0)
        return; // nothing parked; nothing sent otherwise
    jk::client::JKClientSurface* surface = Surface();
    jk::client::AgentReply reply;
    while (surface && surface->PollAgentReply(reply)) {
        // window_fullscreen 응답(스펙 §2.2): AgentJson에 bool 접근자가 없어
        // "fullscreen":true/false 문자열 스캔(서버 reply 포맷은 공백 없음).
        // 오류 응답(pipe_error/window_not_found)은 fsQueryId_만 리셋 —
        // fullscreenUi_ 불변(다음 토글 재시도). 진입/이탈 시점마다 OSD 타이머
        // 리셋(스테일 타이머 방지).
        if (fsQueryId_ != 0 && reply.queryId == fsQueryId_) {
            fsQueryId_ = 0; // cleared on ok AND error
            const bool nowOn =
                reply.json.find("\"fullscreen\":true") != std::string::npos;
            const bool nowOff =
                reply.json.find("\"fullscreen\":false") != std::string::npos;
            if (nowOn != nowOff && nowOn != fullscreenUi_) {
                fullscreenUi_ = nowOn;
                osdShown_ = false;
                osdAlpha_ = 0.f;
                const auto now = std::chrono::steady_clock::now();
                osdLastActivity_ = now;
                lastOsdTick_ = now;
                frameDirty_ = true;   // #89 T2 — 거울 갱신 = 내용 변화
            }
            continue;
        }
        if (fileOpenQueryId_ == 0 || reply.queryId != fileOpenQueryId_) continue;
        fileOpenQueryId_ = 0; // cleared on open AND on cancel/error
        agent::AgentJson body(reply.json);
        std::string path;
        // Any reply without a usable path is "cancelled, ignore" — 취소,
        // dialog_busy, bad_request, spawn_failed, dialog_timeout alike.
        if (!body.ok() || !body.GetStr("path", path) || path.empty()) continue;
        // lastDir_ is recorded in OpenPath — every open site feeds it there.
        OpenPath(path.c_str());
        frameDirty_ = true;   // #89 T2 — 파일 열기 = 내용 변화(재생 전환)
    }
}

// 앱 도구 허브 (스펙 2026-09-19-app-tool-hub §8.1): 전부 UI/프레임 스레드 —
// 기존 UI→PlayerCore 세터 경로(BuildUi의 SetPaused/Seek/SetVolume/...
// SnapNow 패턴)와 동일 스레드라 새 락 없음. 인자 검증은 앱이 한다(서버는
// 패스스루 계약). 어느 경로도 블로킹 I/O를 넣지 않는다(프레임 루프 스톨 금지).
// JsonEsc는 이 파일 스코프의 EscapeJson과 동일 구현(따옴표/백슬래시/제어문자)
// — 중복 정의 대신 재사용.
bool ClientVPlayerApp::OnAgentToolCall(const std::string& tool,
                                       const std::string& argsJson,
                                       std::string& out) {
    jk::agent::AgentJson args(argsJson);
    if (tool == "get_status") {
        // 코어 부재 = (a) 열기 시도가 아직 없거나 (b) 열기 실패가 UI에 이미
        // 흡수된 뒤다. BuildUi는 openFailed 스냅을 openError_로 옮기고 즉시
        // ClosePlayer하므로(1프레임 내), 실패 후 get_status는 Snap{} 기본값
        // — 전부 false에 error "" — 를 반환해 마지막 open의 분류된 실패가
        // 에이전트 표면에서 통째로 증발했다(폰 브리지에서 accepted=true 뒤
        // 영구 침묵으로 관측). 코어가 없으면 openError_가 실패 여부의 유일한
        // 생존 기록 — 이를 그대로 보고한다.
        if (!player_) {
            out = std::string("{\"opened\":false,\"opening\":false,"
                              "\"openFailed\":") +
                  (openError_.empty() ? "false" : "true") +
                  ",\"paused\":false,\"ended\":false,\"pos\":0.000,"
                  "\"dur\":0.000,\"volume\":0.80,\"error\":\"" +
                  EscapeJson(openError_) + "\"}";
            return true;
        }
        const PlayerCore::Snap st = player_->SnapNow();
        char buf[512];
        std::snprintf(buf, sizeof(buf),
            "{\"opened\":%s,\"opening\":%s,\"openFailed\":%s,\"paused\":%s,"
            "\"ended\":%s,\"pos\":%.3f,\"dur\":%.3f,\"volume\":%.2f,"
            "\"error\":\"%s\"}",
            st.opened ? "true" : "false", st.opening ? "true" : "false",
            st.openFailed ? "true" : "false", st.paused ? "true" : "false",
            st.ended ? "true" : "false", st.pos, st.dur, st.vol,
            EscapeJson(st.error).c_str());
        out = buf;
        return true;
    }
    // open은 player_ 없는 신규 인스턴스에서도 유효(OpenPath가 코어를 만든다)
    // — !player_ 가드보다 앞에 둔다. 브리프 순서(가드 아래)의 결함: 기동 직후
    // open이 no_player로 거절됐다(실행 검증으로 발견).
    if (tool == "open") {
        std::string path;
        if (args.ok()) args.GetStr("path", path);
        // [2026-12-21 docs/131 R3] app_open 중계 args는 uri/mime/operation —
        // uri를 경로로 받는다(file:// 접두 제거 — 로컬 파일 한정).
        if (path.empty() && args.ok()) {
            std::string uri;
            if (args.GetStr("uri", uri) && !uri.empty()) {
                if (uri.rfind("file://", 0) == 0) path = uri.substr(7);
                else path = uri;
            }
        }
        if (!args.ok() || path.empty()) {
            out = "{\"error\":\"bad_args\",\"need\":\"path\"}";
            return false;
        }
        OpenPath(path.c_str());
        out = "{\"accepted\":true}";   // 비동기 — 진행은 get_status
        return true;
    }
    if (!player_) { out = "{\"error\":\"no_player\"}"; return false; }
    if (tool == "play_pause") {
        const PlayerCore::Snap st = player_->SnapNow();
        player_->SetPaused(!st.paused);
        out = std::string("{\"paused\":") + (!st.paused ? "true" : "false") + "}";
        return true;
    }
    if (tool == "play_stop") {
        // "정지" = 완전 정지(방향 고정 — 토글 아님): 어떤 상태든 pause로
        // 확정한다. 재생 위치는 원존 보존(시킹 리셋 없음 — seek(0) 재지정은
        // 조그 링/프레임 상태 도메인과의 충돌 위험, 정지 = 시간 진행의 종료
        // 이지 좌표 파산이 아님). idempotent — 이미 paused면 무변화.
        const PlayerCore::Snap st = player_->SnapNow();
        player_->SetPaused(true);
        out = std::string("{\"stopped\":true,\"paused\":true,\"pos\":") +
              std::to_string(st.pos) + "}";
        return true;
    }
    if (tool == "seek") {
        int sec = 0;
        if (!args.ok() || !args.GetInt("seconds", sec) || sec < 0) {
            out = "{\"error\":\"bad_args\",\"need\":\"seconds:int>=0\"}";
            return false;
        }
        player_->Seek(static_cast<double>(sec));
        out = "{\"ok\":true}";
        return true;
    }
    if (tool == "set_volume") {
        int p = 0;
        if (!args.ok() || !args.GetInt("percent", p) || p < 0 || p > 100) {
            out = "{\"error\":\"bad_args\",\"need\":\"percent:int 0..100\"}";
            return false;
        }
        player_->SetVolume(static_cast<float>(p) / 100.0f);
        out = "{\"ok\":true}";
        return true;
    }
    if (tool == "set_av_delay") {
        int s = 0;
        if (!args.ok() || !args.GetInt("seconds", s) || s < -1 || s > 1) {
            out = "{\"error\":\"bad_args\",\"need\":\"seconds:int -1..1\"}";
            return false;
        }
        player_->SetAvDelay(static_cast<float>(s));
        out = "{\"ok\":true}";
        return true;
    }
    out = "{\"error\":\"unknown_tool\"}";
    return false;
}

void ClientVPlayerApp::SyncVideoTexture(SDL_Renderer* renderer) {
    PlayerCore* p = player_.get();
    // IsRunning() is the happens-before gate for the worker-written decode
    // state read below locklessly (videoW/fps/avDelay-adjacent fields): during
    // the Opening phase the worker is still mid-write, so don't touch them.
    if (!p || !p->IsRunning() || p->videoW <= 0) return;
    VideoFrame vf;
    if (p->jogging.load(std::memory_order_relaxed)) {
        // Frame-scrub: display the frame at the live dial target (ring hit)
        // or the decode creep toward it (fallback seek) — the clock gate
        // does not apply, the dial owns the picture. avDelay is scrub-domain
        // pure (spec: display-gate shift only for playback) and not applied.
        if (!p->JogFrame(vf)) return;
        // Creep display policy (#103 fix 1): when the dial target sits BELOW
        // the shown picture AND the decode front is still crawling up to it
        // (the wedged fallback's keyframe landing → forward decode), do NOT
        // walk the picture forward through the gap the user never asked to
        // cross — hold the last displayed frame and surface a backfill
        // status instead; the hold's landing reflects the target as the
        // creep closes (the hit then sits at/below the dial). An ahead
        // target's creep = a natural forward walk (원존, unchanged).
        const PlayerCore::CreepState cs = p->CreepAgainst(lastShownPts_);
        if (cs.holding) {
            const auto hNow = std::chrono::steady_clock::now();
            if (hNow - lastHoldLog_ >= std::chrono::milliseconds(1000)) {
                lastHoldLog_ = hNow;
                std::fprintf(stderr,
                             "[vptHOLD] hold T=%.3f frontier=%.3f gap=%.3f\n",
                             cs.target, cs.frontier, cs.shownGap);
                std::fflush(stderr);
            }
        }
        holdActive_ = cs.holding;
        holdGap_ = cs.shownGap;
        if (cs.holding) return; // the display holds the last uploaded frame
    } else {
        holdActive_ = false; // non-session render owns the picture
        // The user A/V offset lives here — a display-gate shift only. Positive
        // avDelay shows frames earlier relative to the audio clock (= audio
        // later), without touching the clock/seek domain (no stepping drift).
        const double gate = p->ClockNow() +
                            (double)p->avDelay.load(std::memory_order_relaxed);
        if (!p->PopVideoFrame(gate, vf)) return;
    }

    if (!videoTex_ || texW_ != vf.w || texH_ != vf.h) {
        if (videoTex_) SDL_DestroyTexture(static_cast<SDL_Texture*>(videoTex_));
        // NV12 for even-dimension sources (the D3D11/GL backends render it
        // with a YUV→RGB shader — no CPU conversion), RGBA fallback for odd.
        videoTex_ = SDL_CreateTexture(renderer,
                                      vf.nv12 ? SDL_PIXELFORMAT_NV12
                                              : SDL_PIXELFORMAT_ABGR8888,
                                      SDL_TEXTUREACCESS_STREAMING, vf.w, vf.h);
        texW_ = vf.w;
        texH_ = vf.h;
        hasFrame_ = false;
        if (videoTex_) SDL_SetTextureScaleMode(static_cast<SDL_Texture*>(videoTex_),
                                               SDL_ScaleModeLinear);
    }
    if (videoTex_) {
        // Count the upload only when it succeeded — a failed upload must not
        // inflate the verdict gauge while the picture goes stale/black.
        // SDL_Update* return 0 on success, -1 on failure (SDL_render.h) — the
        // inverted `if (!uploaded) return;` here (398fe30's hardening wave,
        // landed after task 4's e2e run) took every SUCCESSFUL upload as a
        // failure: hasFrame_ never set, "no frame yet" at 0 Hz for both NV12
        // and RGBA playback while audio kept the clock running.
        const int upRet =
            vf.nv12 ? SDL_UpdateNVTexture(static_cast<SDL_Texture*>(videoTex_), nullptr,
                                          vf.pix->data(), vf.w,
                                          vf.pix->data() + (size_t)vf.w * vf.h, vf.w)
                    : SDL_UpdateTexture(static_cast<SDL_Texture*>(videoTex_), nullptr,
                                        vf.pix->data(), vf.w * 4);
        if (upRet != 0) return;
        hasFrame_ = true;
        // Display truth (#102 fix 2): remember WHICH frame the dial domain's
        // picture currently is — the session-entry seed reads this instead of
        // the audio clock (the header note carries the why).
        lastShownPts_ = vf.pts;
        // Render-rate window (see header comment).
        const double now = SDL_GetTicks() / 1000.0;
        if (renderHz_ == 0 || now - renderWindowStart_ >= 1.0) {
            renderHz_ = renderFrames_;
            renderFrames_ = 0;
            renderWindowStart_ = now;
        }
        ++renderFrames_;
    }
}

void ClientVPlayerApp::BuildUi(int w, int h) {
    ImGuiIO& io = ImGui::GetIO();

    // F11 = 전체화면 토글(스펙 §2.2) — 창/극장 양쪽 모드 공통. 경로 필드
    // 타이핑 중에는 무시(백엔드가 F11을 ImGuiKey_F11로 매핑한다).
    if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F11, false))
        RequestFullscreen(!fullscreenUi_);

    // 극장 모드: 별도 본문(창 모드 무손상). 서버가 fullscreen layer의 크롬
    // 24pt 스트립을 그리지 않으므로 SetCursorPosY(30) 보정도 없다.
    if (fullscreenUi_) {
        TheaterUi(w, h);
        return;
    }

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2((float)w, (float)h));
    const ImGuiWindowFlags wf = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoSavedSettings |
                                ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::Begin("vplayer", nullptr, wf);

    // The server reserves the top title band of every surface as window
    // chrome (title drag + close X, JKWindow kTitle) — clicks there start a
    // move grab and never reach this app. Push the first row below the
    // band + 6px margin. (T3 fix r1: 고정 30 → 밴드 산식 진실원, s=1.0 등호 30.)
    ImGui::SetCursorPosY(static_cast<float>(jk::text::AppContentTopOffset()));

    // Path row + Open + "열기..." (file_open picker, agent channel).
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - jk::text::ScaleUiPxF(170.0f));
    ImGui::InputTextWithHint("##path", "미디어 파일 경로 (mp4 / mkv / wav ...)",
                             pathBuf_, sizeof(pathBuf_));
    ImGui::SameLine();
    if (ImGui::Button("열기"))
        OpenPath(pathBuf_);
    ImGui::SameLine();
    if (ImGui::Button("열기..."))
        RequestOpenDialog();

    PlayerCore* p = player_.get();
    if (!p) {
        if (!openError_.empty())
            // 의도적 잔존 — 의미색 (P2 테마 스왑 제외)
            ImGui::TextColored(kErrorRed, "%s", openError_.c_str());
        ImGui::End();
        return;
    }

    const PlayerCore::Snap st = p->SnapNow();

    // Async open (D1): the worker owns demux/codec init — the UI reports
    // progress and offers the cancel affordance (interrupt_callback flag).
    if (st.opening) {
        ImGui::TextUnformatted("여는 중...");
        ImGui::SameLine();
        if (ImGui::Button("취소"))
            p->CancelOpen();
        ImGui::End();
        return;
    }
    if (st.openFailed) {
        // Adopt the classified open failure and drop the core — the idle
        // error screen below renders the same text from openError_.
        openError_ = st.error.empty() ? "파일을 열 수 없습니다" : st.error;
        ClosePlayer(player_);
        ImGui::TextColored(kErrorRed, "%s",
                           openError_.c_str());
        ImGui::End();
        return;
    }
    if (!st.opened) {
        ImGui::End();
        return;
    }

    // Transport controls. Reverse session owns the transport — cadence
    // drives jogTarget_, and a pause/play/replay here would fight it
    // (docs/50 §10 final-review MINOR; joins the Space/arrow guards).
    if (!reverseActive_ && ImGui::Button(st.paused ? "Play" : "Pause"))
        p->SetPaused(!st.paused);
    if (st.ended && !reverseActive_) {
        ImGui::SameLine();
        if (ImGui::Button("Replay")) {
            p->Seek(0);
            p->SetPaused(false);
        }
        // Classified stop reason (read error / decode streak), next to
        // 다시 재생 — semantic red, same path as openError_.
        if (!st.error.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(kErrorRed, "%s",
                               st.error.c_str());
        }
    }

    // Seek slider: while dragged, keep the local value; commit on release.
    if (!seekingUi_)
        seekUi_ = (float)st.pos;
    const float dur = (float)(st.dur > 0 ? st.dur : 1.0);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - jk::text::ScaleUiPxF(160.0f));
    ImGui::SliderFloat("##seek", &seekUi_, 0.0f, dur, "");
    if (ImGui::IsItemActivated())
        seekingUi_ = true;
    if (seekingUi_ && ImGui::IsItemDeactivatedAfterEdit()) {
        // Guarded commit (docs/50 §10 review): during a reverse session the
        // seek is dropped, but seekingUi_ still resets — otherwise the
        // slider would never resync to st.pos again.
        if (!reverseActive_)
            p->Seek(seekUi_);
        seekingUi_ = false;
    }

    char tbuf[16], dbuf[16];
    FormatTime(tbuf, sizeof(tbuf),
               (jogActive_ || wheelScrubbing_ || reverseActive_) ? jogTarget_
                                                                 : st.pos);
    FormatTime(dbuf, sizeof(dbuf), st.dur);
    ImGui::SameLine();
    ImGui::Text("%s / %s", tbuf, dbuf);

    ImGui::SameLine();
    float vol = st.vol;
    ImGui::SetNextItemWidth(jk::text::ScaleUiPxF(120.0f));
    if (ImGui::SliderFloat("##vol", &vol, 0.0f, 1.0f, "vol %.2f"))
        p->SetVolume(vol);

    // Manual A/V offset (user request): positive = audio later relative to
    // video. Pure display-gate shift — see SyncVideoTexture.
    float avd = p->avDelay.load(std::memory_order_relaxed);
    ImGui::SetNextItemWidth(jk::text::ScaleUiPxF(160.0f));
    if (ImGui::SliderFloat("##avsync", &avd, -1.0f, 1.0f, "A/V sync %+.2f s"))
        p->SetAvDelay(avd);
    ImGui::SameLine();
    // 의도적 잔존 — 의미색 (P2 테마 스왑 제외)
    ImGui::TextColored(ImVec4(0.65f, 0.65f, 0.7f, 1.0f), "(+) audio later");

    // Render-rate metric (docs/50 §7.4-① verdict gauge) — always shown.
    ImGui::SameLine();
    ImGui::Text("렌더 %dHz", renderHz_);

    // One-shot failed-seek notice (T2, spec D3): the clock was restored to
    // the pre-seek position and playback continues, so the notice auto-
    // expires instead of sticking (a new seek request clears it too).
    if (!st.seekError.empty() &&
        std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                      st.seekErrorAt).count() < 3.0)
        ImGui::TextColored(kErrorRed, "%s", st.seekError.c_str());

    // Device-failure surfacing (T3, spec 1b-3): silent playback says why.
    // Informational status of a degraded-but-running pipeline — deliberately
    // not lastError/openError_ (the T1 classification channels stay
    // separate); the same notice color as the failed-seek status above.
    if (st.audioDeviceFailed)
        ImGui::TextColored(kErrorRed, "%s", "오디오 장치를 열 수 없음(무음 재생)");

    // Creep-hold status (#103 fix 1): the picture is held because the
    // session's decode is still filling the ring back toward a target the
    // user pulled BELOW the shown frame (the wedge's forward crawl — the
    // display policy keeps that crawl suppressed). Same one-line convention
    // as the notices above; the number = how far the requested dial sits
    // behind the shown picture.
    if (holdActive_)
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f),
                           "뒤 버퍼 채우는 중 — %.1fs", holdGap_);

    ImGui::Separator();

    // Video area: aspect-fit, centered.
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImVec2 vidMin(0, 0), vidMax(0, 0);
    if (hasFrame_ && videoTex_ && texW_ > 0 && texH_ > 0) {
        float scale = std::min(avail.x / texW_, avail.y / texH_);
        scale = std::max(scale, 0.01f);
        const ImVec2 size(texW_ * scale, texH_ * scale);
        const ImVec2 cur = ImGui::GetCursorPos();
        ImGui::SetCursorPos(ImVec2(cur.x + (avail.x - size.x) * 0.5f,
                                   cur.y + (avail.y - size.y) * 0.5f));
        ImGui::Image((ImTextureID)videoTex_, size);
        vidMin = ImGui::GetItemRectMin();
        vidMax = ImGui::GetItemRectMax();
        // 더블클릭 = 극장 모드 진입(스펙 §2.2 — 창 모드에서도 토글).
        if (ImGui::IsItemHovered() &&
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            RequestFullscreen(!fullscreenUi_);
    } else if (!openError_.empty()) {
        // 의도적 잔존 — 의미색 (P2 테마 스왑 제외)
        ImGui::TextColored(kErrorRed, "%s", openError_.c_str());
    } else {
        ImGui::TextUnformatted("no frame yet");
    }

    // --- Jog knob overlay (translucent, floats over the video's bottom-right)
    // Drag = rotary scrub: tangential mouse motion spins the dial, time
    // follows, the clock is auto-paused and re-pinned per debounced seek so
    // the picture tracks the knob. Release = one precision seek to the
    // snapped frame, then playback state is restored.
    const bool jogUi = vidMax.x > vidMin.x && st.dur > 0 &&
                       (vidMax.x - vidMin.x) >= 220.0f &&
                       (vidMax.y - vidMin.y) >= 120.0f;
    if (jogUi) {
        const float kD = 64.0f;  // knob diameter
        const float kM = 16.0f;  // inset from the video rect
        const ImVec2 kmin(vidMax.x - kM - kD, vidMax.y - kM - kD);
        const ImVec2 kmax(kmin.x + kD, kmin.y + kD);
        const ImVec2 c((kmin.x + kmax.x) * 0.5f, (kmin.y + kmax.y) * 0.5f);
        const double dur = (double)st.dur;

        // ±1F step (frame-precise, paused-friendly). Guarded against an
        // active knob drag or wheel scrub (both own the transport while
        // active); Left/Right keys below share this path.
        const double fps = p->fps;
        // One full revolution = sPerRev seconds (tuned; scales with clip
        // length but never coarser than ~1 s/rev on short clips). Shared by
        // the drag (dθ per pixel) and the wheel (1/16 rev per tick).
        const double sPerRev = std::clamp(dur / 8.0, 1.0, 30.0);
        auto stepFrame = [&](int n) {
            if (fps <= 0.0 || jogActive_ || wheelScrubbing_ || reverseActive_)
                return;
            double t = std::clamp(st.pos + (double)n / fps, 0.0, dur);
            t = std::round(t * fps) / fps;
            p->Seek(t);
        };

        // Shared scrub finish (drag release / wheel idle release): one
        // precision seek to the snapped frame, audio decode back on, and the
        // pre-scrub pause state restored. Declared before the step buttons so
        // the "<<" toggle-off can converge on it too (single exit contract).
        auto finishScrub = [&]() {
            const double t = fps > 0.0
                                 ? std::round(std::clamp(jogTarget_, 0.0, dur) * fps) / fps
                                 : jogTarget_;
            p->Seek(t);
            p->SetJog(false);
            if (jogWasPlaying_) p->SetPaused(false);
            // Reverse auto-play converges here too: any scrub release ends a
            // reverse session (its own toggle-off / 0-reach auto-finish, or a
            // drag/wheel takeover), so there is exactly one exit contract.
            reverseActive_ = false;
            reverseAcc_ = 0.0;
        };

        // Translucent step buttons + reverse auto-play toggle, left of the
        // knob. "<<" (spec section 7 v2) walks the jog ring backward at
        // content fps; the shared pump below turns each new target into
        // JogTo (ring hit) or the debounced SeekScrub fallback.
        ImGui::SetCursorScreenPos(ImVec2(kmin.x - 116.0f, c.y - 11.0f));
        // 의도적 잔존 — 의미색 (P2 테마 스왑 제외): 비디오 위 반투명 오버레이
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.16f, 0.20f, 0.55f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.25f, 0.25f, 0.32f, 0.80f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.32f, 0.32f, 0.42f, 0.90f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.9f, 0.9f, 0.95f, 0.75f));
        // The tint reflects the state going INTO this frame (the pre-click
        // value): capturing the count before the button keeps the style stack
        // balanced on every path — the click handler mutates reverseActive_,
        // so a post-mutation guard would pop entries that were never pushed
        // (toggle-on) or strand the tint entry (every exit while displayed).
        const int pushed = reverseActive_ ? 1 : 0;
        if (pushed)
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  ImVec4(0.12f, 0.24f, 0.43f, 0.85f)); // active tint
        if (ImGui::Button("<<", ImVec2(30, 22))) {
            if (reverseActive_) {
                finishScrub(); // toggle-off = the one exit contract
            } else {
                // Toggle-on: open the shared jog session. A still-open wheel
                // session (target-only, no release yet) is superseded —
                // letting both run would double-finish (two seeks). On that
                // supersede the wheel session's pause verdict is KEPT (it
                // paused the clock first; st.paused no longer holds the
                // truth) — same rule as the drag/wheel entry blocks.
                const bool takeover = wheelScrubbing_;
                wheelScrubbing_ = false;
                if (takeover) WheelFlowReset(); // the wheel glide must not outlive its supersede
                reverseActive_ = true;
                reverseAcc_ = 0.0;
                reverseLastTick_ = std::chrono::steady_clock::now();
                if (!takeover) jogWasPlaying_ = !st.paused && !st.ended;
                if (jogWasPlaying_ && st.paused == false) p->SetPaused(true);
                p->SetJog(true);
                // Prefill trigger (#101 T1): a "«" session walking backward —
                // the walk starts from a (possibly shallow) ring, so the
                // backfill arms immediately.
                p->SetJogPrefill(true);
                if (!takeover) {
                    // Session-entry seed (#102 fix 2): the dial originates at
                    // the frame the user is LOOKING at (the display truth),
                    // not the audio clock — during playback the clock rides a
                    // measured 6-8 frames ahead of the picture and a reverse
                    // entry's first tick wobbled the picture FORWARD
                    // (spike a2). A paused entry's shown frame = the pinned
                    // landing (quantized, the same base); no display yet =
                    // the clock fallback.
                    const double seedPts =
                        (hasFrame_ && lastShownPts_ >= 0.0)
                            ? lastShownPts_ : st.pos;
                    scrubClock_.Reset(seedPts); jogTarget_ = seedPts;
                    // Session-entry evidence row (#102 fix 2, the [vptB]
                    // idiom): the entry's clock value vs the seeded dial —
                    // the probe's a2 gate reads WHICH truth owns the seed.
                    std::fprintf(stderr, "[vptSEED] entry=rev pos=%.3f shown=%.3f seed=%.3f\n",
                                 st.pos, lastShownPts_, seedPts);
                    std::fflush(stderr);
                } else scrubClock_.SetTarget(jogTarget_);
                jogLastSent_ = -1;
                jogLastSeek_ = std::chrono::steady_clock::now();
            }
        }
        if (pushed) ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("<", ImVec2(30, 22))) stepFrame(-1);
        ImGui::SameLine();
        if (ImGui::Button(">", ImVec2(30, 22))) stepFrame(+1);
        ImGui::PopStyleColor(4);

        ImGui::SetCursorScreenPos(kmin);
        ImGui::InvisibleButton("##jogknob", ImVec2(kD, kD));
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();

        const bool activated = ImGui::IsItemActivated();
        if (activated) {
            // Drag start: freeze the clock (auto-pause) and skip audio decode
            // while scrubbing. A drag takes over any open session (wheel
            // scrub or reverse auto-play) — its release below becomes the
            // single finish (no stale flags, no double seek). On takeover the
            // in-flight dial target and the pre-scrub pause verdict are
            // KEPT: the first session to pause captured the truth, and the
            // target is the user's accumulated dial position.
            const bool takeover = wheelScrubbing_ || reverseActive_;
            wheelScrubbing_ = false;
            WheelFlowReset(); // a drag start kills the wheel glide too
            reverseActive_ = false;
            reverseAcc_ = 0.0;
            jogActive_ = true;
            if (!takeover) jogWasPlaying_ = !st.paused && !st.ended;
            if (jogWasPlaying_ && st.paused == false) p->SetPaused(true);
            p->SetJog(true);
            if (!takeover) {
                // Session-entry seed (#102 fix 2): display truth — the same
                // rule as the « toggle-on's entry (the header note).
                const double seedPts =
                    (hasFrame_ && lastShownPts_ >= 0.0) ? lastShownPts_ : st.pos;
                scrubClock_.Reset(seedPts); jogTarget_ = seedPts;
                std::fprintf(stderr, "[vptSEED] entry=drag pos=%.3f shown=%.3f seed=%.3f\n",
                             st.pos, lastShownPts_, seedPts);
                std::fflush(stderr);
            } else scrubClock_.SetTarget(jogTarget_);
            jogLastSent_ = -1;
            knobCX_ = c.x; knobCY_ = c.y;
            jogMouseX_ = io.MousePos.x; jogMouseY_ = io.MousePos.y;
            jogLastSeek_ = std::chrono::steady_clock::now();
        }
        if (jogActive_ && !ImGui::IsItemActive()) {
            // Release: precision seek to the snapped frame, restore transport.
            finishScrub();
            jogActive_ = false;
        }
        if (jogActive_ && !activated) {
            // Tangential delta: dθ = cross(r, dMouse) / |r|². Wrap-free and
            // exact for any drag speed; skip when the pointer sits on the
            // center (r too small for a stable direction). The activation
            // frame is excluded: its MouseDelta is the press-placement jump
            // (the cursor can teleport onto the knob), not a rotation —
            // feeding it in once spun the dial by whole seconds.
            const float rx = jogMouseX_ - knobCX_, ry = jogMouseY_ - knobCY_;
            const float r2 = rx * rx + ry * ry;
            const float dx = io.MouseDelta.x, dy = io.MouseDelta.y;
            if (r2 > 36.0f && (dx != 0.0f || dy != 0.0f)) {
                const double dth = (double)(rx * dy - ry * dx) / (double)r2;
                jogTarget_ = std::clamp(
                    jogTarget_ + dth * 0.15915494309 * sPerRev, 0.0, dur);
                // Direction event (prefill trigger, #101 T1): a backward drag
                // spin arms the backfill, a forward spin disarms — the
                // per-packet aborts unwind a pass in flight promptly.
                if (dth != 0.0) p->SetJogPrefill(dth < 0.0);
            }
            jogMouseX_ += dx;
            jogMouseY_ += dy;
        }

        // Mouse-wheel scrub (spec 1d, D5 as re-designed #100 T1 + r2): ticks
        // over the knob still open the same jog session as a drag (auto-pause,
        // silent decode skip, shared target via the pump below), and wheel-up
        // = forward (the drag's clockwise = +dθ convention) — but a tick is
        // now a RATE, not a landing, and the r2 tick scale is NON-LINEAR in
        // the tick gap (user verdict 2026-10-17: "아직 프레임 단위가 아닌
        // 시간 단위" — the uniform sPerRev/16 quantum (~7 frames/tick on a
        // 30 s clip) never reached frame-level precision):
        //   - a deliberate tick (gap ≥ kWQuiet, or the session's first tick)
        //     = ONE 2-frame quantum (frame-level fine control), and
        //   - a fast run accelerates quadratically up to kWFastTick
        //     (0.25 s/tick at zero gap) so continuous scrolling keeps its
        //     scan speed.
        // The uniform sPerRev scale is GONE from the wheel leg (the drag
        // keeps its dθ-per-pixel scale). The tick is ALSO a rate sample (the
        // session ends in the wheelInertia_ decay below, not in a fixed idle
        // timeout). While a drag is held the drag owns the finish: ticks
        // still move the shared target (latest wins) but the rate samples
        // stay with the wheel.
        constexpr double kWQuiet = 0.120;     // slow-tick gap = inertia gate (s)
        constexpr double kWDecayHalf = 0.150; // inertia velocity half-life (s)
        constexpr double kWDecayCap = 0.5;    // extension ≤ |rate| × cap (s)
        constexpr double kWEma = 0.35;        // rate smoothing across ticks
        constexpr double kWFastTick = 0.25;   // acceleration ceiling (s/tick)
        if (hot && io.MouseWheel != 0.0f) {
            if (!jogActive_ && !wheelScrubbing_) {
                // Entry mirrors the drag start: auto-pause if playing, skip
                // audio decode, seed the target from the live position. A
                // reverse session is taken over the same way (its target and
                // pause verdict are kept).
                const bool takeover = reverseActive_;
                reverseActive_ = false;
                reverseAcc_ = 0.0;
                wheelScrubbing_ = true;
                if (!takeover) jogWasPlaying_ = !st.paused && !st.ended;
                if (jogWasPlaying_ && st.paused == false) p->SetPaused(true);
                p->SetJog(true);
                if (!takeover) {
                    // Session-entry seed (#102 fix 2): display truth — the
                    // same rule as the « toggle-on's entry (the header note).
                    const double seedPts =
                        (hasFrame_ && lastShownPts_ >= 0.0)
                            ? lastShownPts_ : st.pos;
                    scrubClock_.Reset(seedPts); jogTarget_ = seedPts;
                    std::fprintf(stderr, "[vptSEED] entry=wheel pos=%.3f shown=%.3f seed=%.3f\n",
                                 st.pos, lastShownPts_, seedPts);
                    std::fflush(stderr);
                } else scrubClock_.SetTarget(jogTarget_);
                jogLastSent_ = -1;
                jogLastSeek_ = std::chrono::steady_clock::now();
                WheelFlowReset(); // the rate estimate is per-session
            }
            // r2 tick scale: the gap since the previous tick event picks the
            // quantum. gap < 0 (session's first tick) and a deliberate gap
            // (≥ kWQuiet — the continuity is broken) land exactly ONE
            // 2-frame step; inside a fast run the size accelerates with the
            // square of the gap ratio, saturating at kWFastTick in the zero
            // gap. Value-continuous at the kWQuiet gate; every intermediate
            // gap is a legal size in between (no dead band, no cliff).
            const auto tickNow = std::chrono::steady_clock::now();
            const double tSec = std::chrono::duration<double>(
                tickNow.time_since_epoch()).count();
            const double gap = wheelTickN_ > 0 ? tSec - wheelTickT_[0] : -1.0;
            const double slowTick = 2.0 / (fps > 0.0 ? fps : 30.0);
            double tickSize = slowTick;
            if (gap >= 0.0 && gap < kWQuiet) {
                const double f = 1.0 - gap / kWQuiet; // 0 at the gate → 1 at zero gap
                tickSize = slowTick + (kWFastTick - slowTick) * f * f;
            }
            wheelLastTickFast_ = gap >= 0.0 && gap < kWQuiet;
            const double tickSec = (double)io.MouseWheel * tickSize;
            jogTarget_ = std::clamp(jogTarget_ + tickSec, 0.0, dur);
            // Direction event (prefill trigger, #101 T1): the first backward
            // tick arms, a forward tick disarms (a wheel session can flip
            // direction mid-stream — each tick is its own direction verdict).
            if (tickSec > 0.0) p->SetJogPrefill(false);
            else if (tickSec < 0.0) p->SetJogPrefill(true);
            // Direction-SWITCH flow discard (#102 fix 1, jog-dirswitch-spike
            // candidate 1, grade A — receipts engine/tmp/t2dirsw): the moment
            // a tick of the OPPOSITE direction arrives, the OLD direction's
            // wheel flow state dies WITH it — the EMA rate window,
            // wheelVel_, the inertia decay phase and its budget. Measured,
            // with the old state kept: b1's switch tick (reverse, fast run)
            // was swallowed by the forward inertia glide — net +0.043 with
            // the picture frozen for +941 ms; b2's 300 ms gap drifted +0.124
            // FORWARD before the reverse quantum; c1/c2's first switch tick
            // answered at half a quantum. Direction change = an intent
            // change: the new tick starts a fresh rate window of its own
            // direction, so its quantum is the first thing that lands and a
            // release after it cannot resurrect a dead-direction coast. This
            // AMENDS #100 T1 review M-1/M-2's "the window is KEPT" ruling
            // for the direction-switch case only — that case's quiet-gap
            // discounting (same-direction deliberate stop) is untouched.
            if (wheelTickN_ > 0 && wheelTickSec_[0] != 0.0 &&
                ((wheelTickSec_[0] > 0.0) != (tickSec > 0.0))) {
                WheelFlowReset();
            }
            // Tick-rate sample (#100 T1): the newest ticks first; one
            // MouseWheel event that carries several ticks is ONE sample
            // (merging beats sampling a ~0 real-time gap that would divide
            // by clock noise). A tick after 120 ms of quiet still lands on
            // the same window (#100 T1 review M-1: the window is KEPT, never
            // discarded — the block below lets the quiet gap into its span,
            // so the next estimate honestly discounts the pre-gap rate).
            {
                if (wheelInertia_) {
                    // The decay is interrupted: this tick resumes manual
                    // control. The sample window is KEPT — its span now
                    // includes the quiet gap, so the next estimate honestly
                    // discounts the pre-gap rate (a deliberate stop slows
                    // the next glide down).
                    wheelInertia_ = false;
                    wheelInertiaBudget_ = 0.0;
                }
                if (wheelTickN_ > 0 &&
                    tSec - wheelTickT_[0] < 0.002) {
                    wheelTickSec_[0] += tickSec; // same-frame merge
                } else {
                    if (wheelTickN_ < kWheelTickWin) ++wheelTickN_;
                    for (int i = wheelTickN_ - 1; i > 0; --i) {
                        wheelTickSec_[i] = wheelTickSec_[i - 1];
                        wheelTickT_[i] = wheelTickT_[i - 1];
                    }
                    wheelTickSec_[0] = tickSec;
                    wheelTickT_[0] = tSec;
                }
                if (wheelTickN_ >= 2) {
                    // 3-tick window rate: content-seconds moved across the
                    // window over the span between the newest and oldest
                    // kept ticks. Zero or unmeasurable span → keep the
                    // previous estimate (honest: no evidence, no overwrite).
                    const double spanT =
                        wheelTickT_[0] - wheelTickT_[wheelTickN_ - 1];
                    if (spanT > 0.005) {
                        double spanSec = 0.0;
                        for (int i = 0; i < wheelTickN_; ++i)
                            spanSec += wheelTickSec_[i];
                        const double rate = spanSec / spanT;
                        wheelVel_ = wheelVel_ == 0.0
                                        ? rate
                                        : wheelVel_ + (rate - wheelVel_) * kWEma;
                    }
                }
            }
            if (!jogActive_) {
                wheelLastTick_ = std::chrono::steady_clock::now();
            }
        }

        // Reverse auto-play cadence (spec section 7 v2): walk jogTarget_
        // backward one frame per content-fps period, in real time. The UI
        // frame gate is the 16 ms Timer (OnInit SetTimerInterval), so the
        // accumulator carries sub-frame remainders. fps unknown: fall back
        // to 30 fps pacing (spec section 4: pts-based dial is time-accumulated
        // either way). Each new target flows through the shared pump below —
        // ring hit = JogTo, exhaustion = debounced SeekScrub (the accepted
        // GOP-boundary stutter).
        if (reverseActive_) {
            const double stepSec = fps > 0.0 ? 1.0 / fps : 1.0 / 30.0;
            const auto now = std::chrono::steady_clock::now();
            // Bounded carry: a UI-thread stall must replay as at most
            // kReverseCarryMax of backward motion, not a burst of catch-up
            // frames (docs/50 §10 final-review MINOR — the carry previously
            // accumulated unbounded).
            reverseAcc_ = std::min(
                reverseAcc_ +
                    std::chrono::duration<double>(now - reverseLastTick_).count(),
                kReverseCarryMax);
            reverseLastTick_ = now;
            while (reverseAcc_ >= stepSec && jogTarget_ > 0.0) {
                reverseAcc_ -= stepSec;
                jogTarget_ = std::clamp(jogTarget_ - stepSec, 0.0, dur);
            }
            if (jogTarget_ <= 0.0) {
                // Ring walked to the file start: auto-finish with the same
                // precision-seek contract as a manual toggle-off.
                finishScrub();
            }
            // Pacing evidence for the vpt11 gate — structure-only checks
            // cannot see cadence (vpt11 header note, docs/50 §10 review).
            // Once per second, stderr, same convention as seek failures.
            if (now - reverseLastLog_ >= std::chrono::seconds(1)) {
                reverseLastLog_ = now;
                std::fprintf(stderr, "[vpt11] rev pos=%.3f D=%.3f fps=%.1f\n",
                             jogTarget_, scrubClock_.Pos(), fps);
                std::fflush(stderr);
            }
        }

        // Frame-scrub pump: drag/wheel/reverse all feed the shared target T;
        // the display clock D chases it (zero-blocking — JogTo per moved D,
        // decode runs to it). The 16 s ring + backward GOP-chain refill
        // supply the frames; the keyframe scrub seek fires ONLY as a stall
        // fallback when the chain cannot serve the position. The single
        // jogTargetPts slot coalesces both.
        if ((jogActive_ && !activated) || (wheelScrubbing_ && !jogActive_) ||
            reverseActive_) {
            // Position-tracking flow (spec §3.2): inputs own T, the display clock D
            // chases it at up to kFlowMax frames per UI frame; JogTo(D) each frame
            // D moved. The decode gate + chain buffer supply the frames — no seeks
            // in the hot path.
            constexpr double kFlowMax = 8.0;
            scrubClock_.SetTarget(jogTarget_);
            const double d = scrubClock_.Chase(fps, kFlowMax, dur);
            if (d != jogLastSent_) {
                p->JogTo(d);
                jogLastSent_ = d;
            }
            // Stuck fallback ONLY (chain refills backward; forward decode creeps —
            // a D pinned at the ring front with the target far below means the
            // chain cannot serve this position, e.g. no earlier keyframe): fire the
            // legacy keyframe scrub seek after 250 ms of no progress.
            // (#105 note: the "out-of-buffer = immediate jump" rewrite was
            // REVERTED here — its jump-on-transient spam (13 [vptJUMP] rows,
            // prefill extinction) and a pump stop (tool_timeout chain, 3
            // runs) are receipted in engine/tmp/t2jog101 p106a/b/c and
            // fix5_receipts; the boundary contract ("버퍼밖 깊은 뒤로는
            // 포기") waits on its boundary spec before re-landing.)
            const bool ringMiss = st.jogRingLo >= 0.0 && d < st.jogRingLo - 0.5 / (fps > 0.0 ? fps : 30.0);
            if (ringMiss) {
                const auto now = std::chrono::steady_clock::now();
                if (st.jogRingLo == scrubLastRingLo_) {
                    if (std::chrono::duration<double>(now - scrubStallSince_).count() >= 0.250 &&
                        jogTarget_ != jogLastSent_) {
                        p->SeekScrub(jogTarget_);
                        jogLastSent_ = jogTarget_;
                        scrubStallSince_ = now; // re-arm — one fallback per stall
                    }
                } else {
                    scrubStallSince_ = now; // ring moved — chain is making progress
                }
                scrubLastRingLo_ = st.jogRingLo;
            }
            // vpt13 flow evidence (docs/50 §11 probe gate): 100 ms throttle.
            const auto now = std::chrono::steady_clock::now();
            if (now - scrubLastLog_ >= std::chrono::milliseconds(100)) {
                scrubLastLog_ = now;
                std::fprintf(stderr, "[vpt13] D=%.3f T=%.3f lo=%.3f\n",
                             d, jogTarget_, st.jogRingLo);
                std::fflush(stderr);
            }
            // « prefill re-arm (T1 fix r1, review I-1): a reverse-active
            // session has NO per-event direction driver of its own — every
            // fallback SeekScrub above disarms prefillBack in SeekCommon and,
            // without this line, nothing re-arms it, demoting the rest of the
            // session to the legacy 2 s notch (for slow-to-decode content
            // where one pass outlasts the 250 ms stall window, the very first
            // fallback removes the depth target entirely). The cadence itself
            // IS the direction evidence — reverseActive_ only walks backward —
            // so the re-arm is unconditional here and placed AFTER the
            // fallback to win the same frame. One m-acquired bool store, the
            // same class as this frame's SnapNow. Wheel/drag sessions keep
            // their own per-event arming (a forward tick must keep disarming).
            if (reverseActive_) p->SetJogPrefill(true);
        }

        // Wheel inertia (#100 T1 + r2): a FAST-ended gesture (the last tick
        // gap < kWQuiet) keeps the target extending 120 ms after that last
        // tick at the estimated rate, decaying on a ~150 ms half-life
        // measured from the tick (the decay clock starts at the tick, so the
        // gate only REVEALS the already-decaying glide), bounded by a total
        // extension of |rate|×0.5 s. When the glide is done (rate below the
        // stop threshold, budget spent, or the target pinned at a file
        // bound) finishScrub is the single exit — the same snap/restore as a
        // drag release. r2 refinement: a session that ended on a SLOW (≥
        // kWQuiet — deliberate) tick does NOT coast — a frame-level
        // adjustment glide would move the dial right after the user aimed
        // it, undoing the precision the whole r2 exists for; it releases on
        // the legacy 400 ms idle contract instead. The session stays open
        // the whole span either way: wheel sessions have no release event,
        // and this block is their only finisher.
        if (wheelScrubbing_ && !jogActive_ && !io.MouseWheel) {
            if (!wheelInertia_) {
                const double quiet = std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - wheelLastTick_).count();
                if (wheelLastTickFast_ && wheelVel_ != 0.0) {
                    if (quiet >= kWQuiet) {
                        wheelInertia_ = true;
                        // Budget = the plan's extension cap — an unreachable
                        // safety net: the true decay integral is
                        // |v0|×half-life/ln2 ≈ 0.22×|v0| < 0.5×|v0| in any
                        // run (decayT is real time while the per-frame dt is
                        // also clamped below), so the cap never binds.
                        wheelInertiaBudget_ =
                            std::abs(wheelVel_) * kWDecayCap;
                        wheelInertiaFrame_ = std::chrono::steady_clock::now();
                    }
                } else if (quiet >= 0.400 &&
                           !p->passActive.load(std::memory_order_acquire)) {
                    // A slow-ended gesture (or a lone tick whose rate the
                    // estimate cannot see — it needs ≥2 samples): the 400 ms
                    // idle release is exactly the legacy shape, so slow
                    // deliberate ticking keeps ONE session.
                    // Session continuity (T2 fix r2, #108 post): a PASS in
                    // flight holds this exit — releasing mid-pass closed the
                    // session and the next tick re-entered with a fresh seed
                    // at the pass frontier frame (the dial truth lost between
                    // sessions = the bwd landing err 9.0/9.8 lineage). The
                    // quiet clock keeps running, so the deferred release
                    // fires the frame after the pass ends — the session rides
                    // through the pass, and the snap seeks the user's dial
                    // target, not the frontier.
                    finishScrub();
                    wheelScrubbing_ = false;
                }
            } else {
                const auto now = std::chrono::steady_clock::now();
                double dtF = std::chrono::duration<double>(
                                 now - wheelInertiaFrame_).count();
                wheelInertiaFrame_ = now;
                dtF = std::clamp(dtF, 0.0, 0.05); // stall must not become a jump
                const double decayT = std::chrono::duration<double>(
                    now - wheelLastTick_).count();
                const double v =
                    wheelVel_ * std::pow(0.5, decayT / kWDecayHalf);
                double add = v * dtF;
                if (std::abs(add) > wheelInertiaBudget_) // the plan's cap
                    add = add < 0.0 ? -wheelInertiaBudget_
                                    : wheelInertiaBudget_;
                wheelInertiaBudget_ -= std::abs(add);
                const double nt = std::clamp(jogTarget_ + add, 0.0, dur);
                const bool boundStop =
                    (nt == 0.0 && add < 0.0) || (nt == dur && add > 0.0);
                jogTarget_ = nt;
                if (wheelInertiaBudget_ <= 0.0 || boundStop ||
                    std::abs(v) < 0.03) { // <3% real-time speed → imperceptible glide left
                    finishScrub();
                    wheelScrubbing_ = false;
                }
            }
        }

        // Knob visuals: base disc + rim, position arc from 12 o'clock and a
        // head dot at the arc end. Drag/hover brightens the glass.
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float rad = kD * 0.5f;
        const ImU32 colBase = ImGui::IsItemActive()
                                  ? IM_COL32(30, 60, 110, 170)
                                  : hot ? IM_COL32(24, 24, 32, 150)
                                        : IM_COL32(16, 16, 22, 90);
        const ImU32 colRim = hot ? IM_COL32(140, 190, 255, 190)
                                 : IM_COL32(160, 170, 190, 110);
        dl->AddCircleFilled(c, rad, colBase, 24);
        dl->AddCircle(c, rad, colRim, 24, 2.0f);
        const double frac = std::clamp(
            ((jogActive_ || wheelScrubbing_ || reverseActive_) ? jogTarget_
                                                               : (double)st.pos) /
                dur,
            0.0, 1.0);
        if (frac > 0.002) {
            const float kTwoPi = 6.28318530718f;
            const float a0 = -kTwoPi * 0.25f; // 12 o'clock
            const float a1 = a0 + (float)(frac * 2.0) * kTwoPi;
            dl->PathArcTo(c, rad - 6.0f, a0, a1, 24);
            dl->PathStroke(IM_COL32(120, 220, 140, 200), 0, 3.5f);
            dl->AddCircleFilled(ImVec2(c.x + (rad - 6.0f) * std::cos(a1),
                                       c.y + (rad - 6.0f) * std::sin(a1)),
                                4.0f, IM_COL32(120, 220, 140, 255), 12);
        }
    }

    // Underrun diagnostic (T3, spec 1b-2): display-only debug counter in the
    // bottom-right status region, neutral status color (not an error). The
    // count is cumulative since the file opened and never resets mid-file;
    // hidden when there is no audio stream at all — a missing device is not
    // an underrun (spec edge).
    if (p->audioStream >= 0) {
        char ubuf[32];
        std::snprintf(ubuf, sizeof(ubuf), "underrun: %llu",
                      (unsigned long long)p->underruns.load(std::memory_order_relaxed));
        const ImVec2 tsz = ImGui::CalcTextSize(ubuf);
        ImGui::SetCursorScreenPos(
            ImVec2(w - tsz.x - 12.0f, h - tsz.y - 10.0f));
        ImGui::TextUnformatted(ubuf);
    }

    // Space toggles pause (unless typing in the path field).
    if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Space, false) &&
        st.dur > 0 && !st.ended && !jogActive_ && !wheelScrubbing_ &&
        !reverseActive_) {
        p->SetPaused(!st.paused);
    }

    // Left/Right = ±1 frame. repeat=false on purpose: key repeat would fire a
    // full flush-seek per repeat (~20/s). Skipped while a knob drag or wheel
    // scrub owns the transport (the debounced scrub seek would override it).
    if (!io.WantTextInput && st.dur > 0 && p->fps > 0.0 && !jogActive_ &&
        !wheelScrubbing_ && !reverseActive_) {
        int step = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)) step = -1;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false)) step = +1;
        if (step) {
            double t = std::clamp(st.pos + (double)step / p->fps, 0.0, (double)st.dur);
            p->Seek(std::round(t * p->fps) / p->fps);
        }
    }

    ImGui::End();
}


// P3 theme hot-swap (docs/52): the palette was snapshotted into ImGuiStyle
// at OnInit - re-apply it after a preset swap.
void ClientVPlayerApp::OnThemeChanged() { jk::theme::ApplyImGuiTheme(); }

} // namespace jk