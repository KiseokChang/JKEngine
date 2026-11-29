// jk::media 썸네일 키·렌디션·방향 구현 — 헤더 계약 참조.
//
// 순수 계산부는 파일 I/O를 하지 않는다. 워커(ThumbService::Produce)만 디스크를
// 만진다: 캐시 존재 확인 → (있으면) 캐시 디코드로 치수 보고 → (없거나 손상)
// 원본 디코드 → EXIF 방향 적용 → 핏 축소 → PNG 저장.
//
// Windows 경로 함정: EXIF 머리 읽기만 UTF-8 → UTF-16 변환 + _wfopen으로
// 연다(스캐너의 CreateFileW leg와 같은 계약). 디코드/인코드는 브리프가 지정한
// jk::LoadImageFile / jk::SaveImageFile을 그대로 쓴다(T3 갤러리 선례와 같은
// narrow 경로 한계를 승계 — 이 태스크 범위 밖).

#include <media/JKMediaThumb.h>

#include <JKImageLoader.h>
#include <media/JKMediaMeta.h>
#include <media/JKMediaModel.h>
#include <text/JKTextConv.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <system_error>
#include <utility>

namespace jk::media {
namespace {

constexpr std::size_t kHeadCap = 64u * 1024u;  // 스캐너와 같은 머리 상한

// JPEG 마커열에서 APP1 "Exif\0\0" 뒤 TIFF 블록 오프셋/길이를 찾는다.
// JKMediaScanner.cpp의 동명 헬퍼와 같은 순수 마커 열이다 — 서로 다른 TU의
// 익명 네임스페이스라 공유할 수 없어 짧은 루틴만 중복한다(계약은 동일:
// SOS/EOI 전에 없거나 경계가 깨지면 false).
bool JpegExifTiff(const std::uint8_t* d, std::size_t n, std::size_t* off,
                  std::size_t* len) {
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    std::size_t pos = 2;
    while (pos < n) {
        if (d[pos] != 0xFF) return false;
        std::size_t markerPos = pos;
        while (markerPos + 1 < n && d[markerPos + 1] == 0xFF) ++markerPos;
        if (markerPos + 1 >= n) return false;
        const std::uint8_t marker = d[markerPos + 1];
        if (marker == 0xD8 || marker == 0x01 ||
            (marker >= 0xD0 && marker <= 0xD7)) {
            pos = markerPos + 2;
            continue;
        }
        if (marker == 0xD9 || marker == 0xDA) return false;
        if (markerPos + 4 > n) return false;
        const std::size_t segLen =
            (static_cast<std::size_t>(d[markerPos + 2]) << 8) | d[markerPos + 3];
        if (segLen < 2 || markerPos + 2 + segLen > n) return false;
        if (marker == 0xE1 && segLen >= 8 &&
            std::memcmp(d + markerPos + 4, "Exif\0\0", 6) == 0) {
            *off = markerPos + 10;
            *len = segLen - 8;
            return true;
        }
        pos = markerPos + 2 + segLen;
    }
    return false;
}

// UTF-8 경로를 와이드 경로로 열어 파일 전체를 읽는다. stb의 narrow fopen이
// ACP로 해석해 한글 경로를 놓치는 문제를 우회하는 유일한 개방 지점 — 디코드는
// 호출자가 LoadImageMemory로 한다(브리프 계약 유지).
bool ReadAllBytes(const std::string& path, std::vector<std::uint8_t>* out) {
    if (out == nullptr) return false;
#if defined(_WIN32)
    const std::wstring wide = jk::text::Utf8ToUtf16(path);
    if (wide.empty()) return false;
    std::FILE* f = _wfopen(wide.c_str(), L"rb");
#else
    std::FILE* f = std::fopen(path.c_str(), "rb");
#endif
    if (f == nullptr) return false;
    // 원본 미디어가 비정상적으로 크면 디코드 전에 거부한다(서버 OOM 방어).
    constexpr std::size_t kMaxSourceBytes = 512u * 1024u * 1024u;
    std::vector<std::uint8_t> bytes;
    std::uint8_t chunk[64 * 1024];
    std::size_t got = 0;
    while ((got = std::fread(chunk, 1, sizeof chunk, f)) > 0) {
        bytes.insert(bytes.end(), chunk, chunk + got);
        if (bytes.size() > kMaxSourceBytes) {
            std::fclose(f);
            return false;
        }
    }
    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    if (!ok) return false;
    *out = std::move(bytes);
    return true;
}

// UTF-8 경로를 열어 머리 kHeadCap 바이트를 읽는다. 실패 = 0바이트.
std::size_t ReadHead(const std::string& path, std::uint8_t* buf,
                     std::size_t cap) {
#if defined(_WIN32)
    const std::wstring wide = jk::text::Utf8ToUtf16(path);
    if (wide.empty()) return 0;
    std::FILE* f = _wfopen(wide.c_str(), L"rb");
#else
    std::FILE* f = std::fopen(path.c_str(), "rb");
#endif
    if (f == nullptr) return 0;
    const std::size_t got = std::fread(buf, 1, cap, f);
    std::fclose(f);
    return got;
}

// 원본 파일에서 EXIF Orientation을 읽는다. JPEG가 아니거나 실패 = 0.
std::uint8_t OrientationOfFile(const std::string& path) {
    const std::string ext = detail::ExtensionOf(path);
    if (ext != ".jpg" && ext != ".jpeg") return 0;
    std::uint8_t head[kHeadCap];
    const std::size_t got = ReadHead(path, head, sizeof head);
    std::size_t off = 0, len = 0;
    if (got == 0 || !JpegExifTiff(head, got, &off, &len)) return 0;
    std::uint8_t orientation = 0;
    return ParseExifOrientation(head + off, len, &orientation) ? orientation
                                                                : 0;
}

// RGBA8 영역 평균 축소(다운스케일 전용). 상자 [x0,x1) x [y0,y1)를 평균한다.
bool DownscaleRgba(const std::vector<std::uint8_t>& src, int sw, int sh,
                    int dw, int dh, std::vector<std::uint8_t>* out) {
    if (out == nullptr || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return false;
    if (src.size() != static_cast<std::size_t>(sw) * sh * 4) return false;
    out->assign(static_cast<std::size_t>(dw) * dh * 4, 0);
    for (int dy = 0; dy < dh; ++dy) {
        const int y0 = static_cast<int>(static_cast<long long>(dy) * sh / dh);
        int y1 = static_cast<int>(static_cast<long long>(dy + 1) * sh / dh);
        if (y1 <= y0) y1 = y0 + 1;
        for (int dx = 0; dx < dw; ++dx) {
            const int x0 = static_cast<int>(static_cast<long long>(dx) * sw / dw);
            int x1 = static_cast<int>(static_cast<long long>(dx + 1) * sw / dw);
            if (x1 <= x0) x1 = x0 + 1;
            // 큰 축소비에서도 합이 넘치지 않게 64비트 누산.
            std::uint64_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int y = y0; y < y1; ++y) {
                const std::uint8_t* p =
                    &src[(static_cast<std::size_t>(y) * sw + x0) * 4];
                for (int x = x0; x < x1; ++x, p += 4) {
                    r += p[0];
                    g += p[1];
                    b += p[2];
                    a += p[3];
                    ++n;
                }
            }
            std::uint8_t* d = &(*out)[(static_cast<std::size_t>(dy) * dw + dx) * 4];
            d[0] = static_cast<std::uint8_t>((r + n / 2) / n);
            d[1] = static_cast<std::uint8_t>((g + n / 2) / n);
            d[2] = static_cast<std::uint8_t>((b + n / 2) / n);
            d[3] = static_cast<std::uint8_t>((a + n / 2) / n);
        }
    }
    return true;
}

// 같은 요청/배치인가. SetWanted의 재게시 단락(short-circuit) 판정에 쓴다.
bool SameRequest(const ThumbRequest& a, const ThumbRequest& b) {
    return a.id == b.id && a.path == b.path && a.stamp == b.stamp &&
           a.cls == b.cls && a.w == b.w && a.h == b.h;
}

bool SameBatch(const std::vector<ThumbRequest>& a,
               const std::vector<ThumbRequest>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!SameRequest(a[i], b[i])) return false;
    }
    return true;
}

}  // namespace

ThumbFit FitCell(int srcW, int srcH, int cellW, int cellH) {
    if (srcW <= 0 || srcH <= 0 || cellW <= 0 || cellH <= 0) return {};
    if (srcW <= cellW && srcH <= cellH) return {srcW, srcH};  // 업스케일 금지
    // cellW/srcW <= cellH/srcH 이면 폭이 상한(정수 교차곱으로 비교).
    if (static_cast<std::int64_t>(cellW) * srcH <=
        static_cast<std::int64_t>(cellH) * srcW) {
        int h = static_cast<int>(static_cast<std::int64_t>(cellW) * srcH / srcW);
        if (h < 1) h = 1;
        return {cellW, h};
    }
    int w = static_cast<int>(static_cast<std::int64_t>(cellH) * srcW / srcH);
    if (w < 1) w = 1;
    return {w, cellH};
}

ThumbFit FitView(int srcW, int srcH, int capLong) {
    if (srcW <= 0 || srcH <= 0 || capLong <= 0) return {};
    if (srcW >= srcH) {
        if (srcW <= capLong) return {srcW, srcH};
        int h = static_cast<int>(static_cast<std::int64_t>(capLong) * srcH / srcW);
        if (h < 1) h = 1;
        return {capLong, h};
    }
    if (srcH <= capLong) return {srcW, srcH};
    int w = static_cast<int>(static_cast<std::int64_t>(capLong) * srcW / srcH);
    if (w < 1) w = 1;
    return {w, capLong};
}

std::string ThumbPath(const std::string& stateDir, std::uint64_t id,
                      const char* cls, std::uint64_t stamp) {
    std::string dir = stateDir;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    return dir + "/media/thumbs/" + std::to_string(id) + "_" +
           (cls != nullptr ? cls : "") + "_" + std::to_string(stamp) + ".png";
}

std::uint64_t MediaStamp(std::uint64_t size, std::int64_t mtime) {
    // ThumbCacheKey(JKMediaModel.h)와 같은 FNV-1a 64 — 원문 '|' 구분.
    const std::string seed =
        std::to_string(size) + "|" + std::to_string(mtime);
    std::uint64_t h = 14695981039346656037ULL;  // offset basis
    for (unsigned char c : seed) {
        h ^= c;
        h *= 1099511628211ULL;  // prime
    }
    return h;
}

ThumbFit RotateDims(int srcW, int srcH, std::uint8_t orientation) {
    if (srcW <= 0 || srcH <= 0) return {};
    if (orientation >= 5 && orientation <= 8) return {srcH, srcW};
    return {srcW, srcH};
}

bool ApplyOrientation(std::vector<std::uint8_t>* rgba, int* w, int* h,
                      std::uint8_t orientation) {
    if (rgba == nullptr || w == nullptr || h == nullptr) return false;
    const int sw = *w;
    const int sh = *h;
    if (sw <= 0 || sh <= 0) return false;
    if (rgba->size() != static_cast<std::size_t>(sw) * sh * 4) return false;
    if (orientation < 1 || orientation > 8) return false;
    if (orientation == 1) return true;

    // EXIF 사양의 8방향: 소스(x,y) → 목적지(dx,dy). 5..8은 축 교환.
    const int dw = (orientation >= 5) ? sh : sw;
    const int dh = (orientation >= 5) ? sw : sh;
    std::vector<std::uint8_t> dst(rgba->size());
    const std::uint8_t* src = rgba->data();
    for (int y = 0; y < sh; ++y) {
        for (int x = 0; x < sw; ++x) {
            int dx = x;
            int dy = y;
            switch (orientation) {
                case 2: dx = sw - 1 - x; break;                 // 좌우 거울
                case 3: dx = sw - 1 - x; dy = sh - 1 - y; break;  // 180도
                case 4: dy = sh - 1 - y; break;                 // 상하 거울
                case 5: dx = y; dy = x; break;                  // 주대각 전치
                case 6: dx = sh - 1 - y; dy = x; break;         // 90도 CW
                case 7: dx = sh - 1 - y; dy = sw - 1 - x; break;  // 반대각
                default: dx = y; dy = sw - 1 - x; break;        // 8: 90도 CCW
            }
            std::memcpy(&dst[(static_cast<std::size_t>(dy) * dw + dx) * 4],
                        &src[(static_cast<std::size_t>(y) * sw + x) * 4], 4);
        }
    }
    *rgba = std::move(dst);
    *w = dw;
    *h = dh;
    return true;
}

ThumbService::~ThumbService() { Stop(); }

void ThumbService::Start(const std::string& stateDir, int workers) {
    Stop();
    state_dir_ = stateDir;
    if (workers < 1) workers = 1;
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = false;
        wanted_.clear();
        next_index_ = 0;
        ++generation_;
        ready_.clear();
    }
    threads_.reserve(static_cast<std::size_t>(workers));
    for (int i = 0; i < workers; ++i)
        threads_.emplace_back([this] { WorkerLoop(); });
}

void ThumbService::Stop() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    for (std::thread& t : threads_) {
        if (t.joinable()) t.join();
    }
    threads_.clear();
    std::lock_guard<std::mutex> lk(mu_);
    stop_ = false;
    wanted_.clear();
    next_index_ = 0;
    ready_.clear();
}

void ThumbService::SetWanted(const std::vector<ThumbRequest>& wanted) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        // UI가 매 프레임 같은 배치를 재게시해도 세대를 올리지 않는다 — 올리면
        // 워커의 진행/완료 결과가 전부 stale로 폐기돼 썸네일이 영영 도착하지
        // 않는다(리뷰 라운드 1 Important). 내용이 다를 때만 교체한다.
        if (SameBatch(wanted_, wanted)) return;
        wanted_ = wanted;  // 최신 배치로 대체 — 이전 배치 잔여는 폐기
        next_index_ = 0;
        ++generation_;
    }
    cv_.notify_all();
}

void ThumbService::PollReady(std::vector<ThumbReady>* out) {
    std::lock_guard<std::mutex> lk(mu_);
    if (out == nullptr) {
        ready_.clear();
        return;
    }
    out->insert(out->end(), std::make_move_iterator(ready_.begin()),
                std::make_move_iterator(ready_.end()));
    ready_.clear();
}

void ThumbService::WorkerLoop() {
    for (;;) {
        ThumbRequest req;
        std::uint64_t gen = 0;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this] { return stop_ || next_index_ < wanted_.size(); });
            if (stop_) return;
            gen = generation_;
            req = wanted_[next_index_++];
        }
        ThumbReady r = Produce(req);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (gen == generation_) ready_.push_back(std::move(r));  // 최신 배치만
        }
    }
}

ThumbReady ThumbService::Produce(const ThumbRequest& req) const {
    ThumbReady out;
    out.id = req.id;
    out.cls = req.cls;
    const std::string cachePath =
        ThumbPath(state_dir_, req.id, req.cls.c_str(), req.stamp);
    out.cache_path = cachePath;

    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::exists(cachePath, ec) && !ec) {
        // 캐시 적중 = 소스 디코드 생략. 작은 PNG라 디코드해 실제 치수를
        // 보고한다(앱이 배치에 쓴다 — T3 갤러리와 같은 폴리 계약).
        jk::LoadedImage cached;
        if (jk::LoadImageFile(cachePath, cached) && cached.w > 0 && cached.h > 0) {
            out.w = cached.w;
            out.h = cached.h;
            out.ok = true;
            return out;
        }
        // 손상 캐시 = 원본에서 1회 재생성(소스 실패가 아니므로 재시도 금지
        // 계약과 무관).
    }

    // 원본은 와이드 경로로 전체 바이트를 읽어 메모리 디코드한다(UTF-8 경로
    // 보존). stbi_load(path)의 ACP 해석은 한글 파일명에서 항상 실패한다.
    std::vector<std::uint8_t> bytes;
    if (!ReadAllBytes(req.path, &bytes) || bytes.empty())
        return out;  // ok=false — 서비스 재시도 금지
    jk::LoadedImage img;
    if (!jk::LoadImageMemory(bytes.data(), bytes.size(), img)) return out;

    const std::uint8_t orientation = OrientationOfFile(req.path);
    if (orientation != 0) ApplyOrientation(&img.rgba, &img.w, &img.h, orientation);

    ThumbFit fit;
    if (req.cls == "view") {
        const int cap = req.w > 0 ? req.w : (req.h > 0 ? req.h : 2560);
        fit = FitView(img.w, img.h, cap);
    } else {
        const int cw = req.w > 0 ? req.w : 160;
        const int ch = req.h > 0 ? req.h : 120;
        fit = FitCell(img.w, img.h, cw, ch);
    }
    if (fit.w <= 0 || fit.h <= 0) return out;

    jk::LoadedImage thumb;
    if (!DownscaleRgba(img.rgba, img.w, img.h, fit.w, fit.h, &thumb.rgba))
        return out;
    thumb.w = fit.w;
    thumb.h = fit.h;

    const fs::path parent = fs::path(cachePath).parent_path();
    if (!parent.empty()) fs::create_directories(parent, ec);
    if (!jk::SaveImageFile(cachePath, thumb)) return out;

    out.w = fit.w;
    out.h = fit.h;
    out.ok = true;
    return out;
}

}  // namespace jk::media
