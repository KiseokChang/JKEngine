// 갤러리 — 시스템 미디어 인덱스의 타임라인 뷰어 (스펙
// 2026-11-28-media-index-gallery-design §5/§13, Task 8).
//
// 앱이 하지 않는 것(§5.3): 디렉터리 열거, 원본 파일 디코드, 디스크 썸네일
// 캐시, 설정 JSON의 스캔 로직, 스캔 세대 관리. 앱은 서버 인덱스에 쿼리하고,
// 이벤트/썸네일 도착을 폴링하며, 화면에 보이는 셀의 GPU 텍스처만 소유한다.
//
// 이 파일의 순수 계산은 apps/GalleryTimeline.h(날짜 행/페이지 병합)와
// apps/GalleryModel.h(FitThumb/FitFull/WrapStep)에 있다 — 셀프테스트 쌍둥이가
// 같은 부품을 직단정한다.
#include <apps/ClientGalleryApp.h>

#include <apps/GalleryModel.h>  // FitThumb/FitFull/WrapStep — 순수 비율/순환 부품
#include <text/JKImGuiFont.h>
#include <client/JKClientSurface.h>
#include <JKImageLoader.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <JKTextAtlas.h>
#include <JKWindow.h>
#include <SDL.h>

#include <media/JKMediaJson.h>
#include <port/JKCrtShim.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <ctime>
#include <string>
#include <utility>

namespace jk {
namespace {

// 표면 배경 — 테마 appClearBg로 칠한다(ImGui 창 뒤 흰 플래시 방지, 선례 동일).
class GalleryRoot : public JKWindow {
public:
    explicit GalleryRoot(const std::string& title) : JKWindow(title) {}
    void OnPaintClient(JKDC& dc) override {
        const JKRect client = GetClientRect();
        const auto& t = jk::theme::current();
        dc.SetColor(t.appClearBg.r, t.appClearBg.g, t.appClearBg.b, 255);
        dc.FillRect(client);
    }
};

// SDL_GetBasePath 기반 exe dir — settings.json 경로 조립에만 쓴다(std::filesystem
// 경유 금지: Windows 좁은 문자열은 ACP로 해석되어 UTF-8 경로가 깨진다).
std::string ExeDir() {
    char base[1024] = {};
    char* p = SDL_GetBasePath();
    if (p) {
        std::snprintf(base, sizeof(base), "%s", p);
        SDL_free(p);
    }
    return base;
}

std::string ReadTextFile(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return std::string();
    std::string text;
    char chunk[4096];
    std::size_t n = 0;
    while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) text.append(chunk, n);
    std::fclose(f);
    return text;
}

bool WriteTextFile(const std::string& path, const std::string& text) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    std::fclose(f);
    return ok;
}

std::string EscapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out;
}

// "a","b" 형태의 배열 내부에서 문자열 원소를 순서대로 뽑는다(우리 파일 형식만
// 다룬다 — 중괄호/대괄호 중첩 없음). 파손 성분은 조용히 건너뛴다.
std::vector<std::string> ParseQuotedStrings(const std::string& inner) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < inner.size()) {
        if (inner[i] != '"') {
            ++i;
            continue;
        }
        ++i;
        std::string value;
        while (i < inner.size() && inner[i] != '"') {
            if (inner[i] == '\\' && i + 1 < inner.size()) ++i;
            value.push_back(inner[i++]);
        }
        if (i < inner.size()) ++i;  // 닫는 인용부호
        out.push_back(std::move(value));
    }
    return out;
}

std::string FileNameOf(const std::string& path) {
    const std::size_t sep = path.find_last_of("/\\");
    return sep == std::string::npos ? path : path.substr(sep + 1);
}

int Utf8SeqLen(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c >> 5) == 0x6) return 2;
    if ((c >> 4) == 0xE) return 3;
    if ((c >> 3) == 0x1E) return 4;
    return 1;
}

// 13sp 라벨 1행 — 셀 폭을 넘으면 말줄임(…). UTF-8 경계를 지킨다.
std::string Ellipsize(ImFont* font, float size, const std::string& s,
                      float maxW) {
    if (font == nullptr) return s;
    if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, s.c_str()).x <= maxW) return s;
    const std::string ell = "…";
    const float ellW = font->CalcTextSizeA(size, FLT_MAX, 0.0f, ell.c_str()).x;
    std::string out;
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t len =
            std::min<std::size_t>(Utf8SeqLen(static_cast<unsigned char>(s[i])),
                                  s.size() - i);
        std::string candidate = out + s.substr(i, len);
        if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, candidate.c_str()).x + ellW >
            maxW)
            break;
        out = std::move(candidate);
        i += len;
    }
    return out + ell;
}

// 날짜 헤더 문구 — 오늘/어제/YYYY년 M월 D일. day 0 = "날짜 없음".
std::string FormatDayLabel(std::int64_t day) {
    if (day <= 0) return "날짜 없음";
    const std::time_t now = std::time(nullptr);
    std::tm nowTm{};
    if (jk::crt::LocaltimeS(&nowTm, &now) != 0) return "날짜 없음";

    std::tm todayTm = nowTm;
    todayTm.tm_hour = 0;
    todayTm.tm_min = 0;
    todayTm.tm_sec = 0;
    todayTm.tm_isdst = -1;
    const std::time_t today = std::mktime(&todayTm);

    std::tm yesterdayTm = nowTm;
    yesterdayTm.tm_mday -= 1;
    yesterdayTm.tm_hour = 0;
    yesterdayTm.tm_min = 0;
    yesterdayTm.tm_sec = 0;
    yesterdayTm.tm_isdst = -1;
    const std::time_t yesterday = std::mktime(&yesterdayTm);

    if (day == static_cast<std::int64_t>(today)) return "오늘";
    if (day == static_cast<std::int64_t>(yesterday)) return "어제";

    const std::time_t t = static_cast<std::time_t>(day);
    std::tm tm{};
    if (jk::crt::LocaltimeS(&tm, &t) != 0) return "날짜 없음";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%d년 %d월 %d일", tm.tm_year + 1900,
                  tm.tm_mon + 1, tm.tm_mday);
    return buf;
}

const char* SourceStatusLabel(media::MediaSource::Status s) {
    switch (s) {
        case media::MediaSource::Status::Ok: return "정상";
        case media::MediaSource::Status::Scanning: return "스캔 중";
        case media::MediaSource::Status::PermissionDenied: return "권한 없음";
        case media::MediaSource::Status::Offline: return "오프라인";
        case media::MediaSource::Status::Degraded: return "부분 오류";
        case media::MediaSource::Status::Error: return "오류";
    }
    return "오류";
}

// 테마 토큰 → ImGui 색. 알파만 상태 변주에 쓴다(리터럴 색 없음).
ImU32 Col(const SDL_Color& c, int alpha = 255) {
    return IM_COL32(c.r, c.g, c.b, alpha);
}

}  // namespace

ClientGalleryApp::~ClientGalleryApp() = default;

std::string ClientGalleryApp::SettingsPath() {
    std::string dir = ExeDir();
    if (dir.empty()) return "state/settings.json";
    const char last = dir.back();
    if (last != '/' && last != '\\') dir += '/';
    return dir + "state/settings.json";
}

// ---------------------------------------------------------------- 생명주기

void ClientGalleryApp::OnInit() {
    auto main = std::make_unique<GalleryRoot>("Gallery");
    main->SetWindowRect(JKRect{0, 0, 720, 560});
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    SetTimerInterval(16);  // 틱 = 배송 채널(활동/더티 아님 — #89 T1 계약)

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);

    if (Surface()) {
        Surface()->SendMediaEventSubscribe(true);
        StartListQuery();  // include_sources=true 페이지 0
    }
    frameDirty_ = true;
}

void ClientGalleryApp::OnClose() {
    if (Surface() && Surface()->IsConnected())
        Surface()->SendMediaEventSubscribe(false);
    for (auto& entry : textures_) {
        if (entry.second.cell) SDL_DestroyTexture(entry.second.cell);
        if (entry.second.view) SDL_DestroyTexture(entry.second.view);
    }
    textures_.clear();
    thumbJobs_.clear();
    if (imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        imguiReady_ = false;
    }
}

void ClientGalleryApp::OnThemeChanged() { jk::theme::ApplyImGuiTheme(); }

bool ClientGalleryApp::PreProcessMessage(const JKEvent& ev) {
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    // 타이머 틱은 활동이 아니다 — 렌더 원 = 입력/테마(게이트) + 응답/썸네일
    // 도착(OnIdle의 frameDirty_).
    return true;
}

void ClientGalleryApp::OnFrameCommitted() {
    // 배너가 떠 있는 동안은 계속 렌더해 만료 후 사라지게 한다(모션은 배너뿐).
    frameDirty_ = banner_.Active();
}

// ------------------------------------------------------------------ 미디어

void ClientGalleryApp::StartListQuery() {
    if (!Surface()) return;
    ++epoch_;          // 진행 중 체인은 늦은 응답 필터로 버려진다
    staging_.clear();
    SendListPage(true, 0, epoch_);
    nextScanQueryMs_ = SDL_GetTicks() + 500;
}

void ClientGalleryApp::SendListPage(bool includeSources, std::uint64_t cursor,
                                    std::uint64_t epoch) {
    auto* surface = Surface();
    if (!surface) return;
    media::MediaQuery q;
    q.include_sources = includeSources;
    q.include_trashed = (filter_ == Filter::Trash);
    q.resync = (cursor == 0);
    q.sort = media::MediaQuery::Sort::CapturedDesc;
    q.cursor = cursor;
    q.limit = 500;  // 서버 상한(§4.4)
    if (filter_ == Filter::Images)
        q.kinds = {media::MediaKind::Image};
    else if (filter_ == Filter::Videos)
        q.kinds = {media::MediaKind::Video};

    const std::uint32_t id = nextQueryId_++;
    queryMeta_[id] = QueryMeta{epoch, includeSources};
    ++inFlight_;
    if (!surface->SendMediaQuery(id, media::MediaQueryToJson(q))) {
        queryMeta_.erase(id);
        if (inFlight_ > 0) --inFlight_;
        return;
    }
    frameDirty_ = true;
}

void ClientGalleryApp::OnMediaReply(const media::MediaQueryResult& result) {
    // 한 페이지를 체인 스테이징에 병합 — 체인 완료 시 items_로 교체한다.
    apps::MergeTimelinePage(&staging_, result.items);
    if (replyHasSources_) sources_ = result.sources;
    scanning_ = result.scanning;
    scanned_ = result.scanned;
    totalHint_ = result.total_hint;
    totalEstimate_ = result.total_estimate;
    haveReply_ = true;
    frameDirty_ = true;
}

void ClientGalleryApp::OnMediaEvent(const std::string& /*eventJson*/) {
    // v1 서버는 이벤트를 아직 발행하지 않지만, 도착하면 전체 resync 재조회로
    // 수렴한다(이벤트 유실 복구의 정본은 Query{resync:true}, §4.5).
    eventResync_ = true;
    frameDirty_ = true;
}

void ClientGalleryApp::PumpMedia() {
    auto* surface = Surface();
    if (!surface) return;

    client::MediaReplyMsg msg;
    while (surface->PollMediaReply(msg)) {
        if (msg.queryId >= 0x80000000u) {  // mutate 응답
            if (!msg.ok)
                banner_.Post(ui::BannerKind::Err, "요청을 처리하지 못했습니다");
            frameDirty_ = true;
            continue;
        }
        auto metaIt = queryMeta_.find(msg.queryId);
        if (metaIt == queryMeta_.end()) continue;  // 이미 취소/소비된 응답
        const QueryMeta meta = metaIt->second;
        queryMeta_.erase(metaIt);
        if (inFlight_ > 0) --inFlight_;

        if (!msg.ok) {
            banner_.Post(ui::BannerKind::Err, "미디어 인덱스 응답 오류");
            frameDirty_ = true;
            continue;
        }
        media::MediaQueryResult result;
        if (!media::MediaItemsFromJson(msg.json, &result)) {
            banner_.Post(ui::BannerKind::Err,
                         "미디어 인덱스 응답을 해석하지 못했습니다");
            frameDirty_ = true;
            continue;
        }
        if (meta.epoch != epoch_) continue;  // 취소된 체인의 늦은 응답

        replyHasSources_ = meta.sources;
        OnMediaReply(result);

        if (result.next_cursor != 0) {
            SendListPage(false, result.next_cursor, meta.epoch);
        } else {
            // 체인 완료 — 새 스냅샷으로 교체(스캔 폴링 중에도 깜빡임 없음).
            items_ = std::move(staging_);
            staging_.clear();
            if (fullView_ && FindItem(fullId_) == nullptr) CloseFull();
            PruneTextures();
            nextScanQueryMs_ = SDL_GetTicks() + 500;
        }
    }

    client::MediaThumbReadyMsg ready;
    while (surface->PollMediaThumbReady(ready)) {
        if (!ready.ok || ready.cachePath.empty()) continue;  // 기본 타일 유지
        thumbJobs_.push_back(ThumbJob{ready.id, ready.cls, ready.cachePath});
        frameDirty_ = true;
    }

    std::vector<std::string> events;
    if (surface->DrainMediaEvents(events) > 0)
        for (const std::string& e : events) OnMediaEvent(e);
}

void ClientGalleryApp::OnIdle() {
    if (!Surface()) return;
    PumpMedia();
    const Uint32 now = SDL_GetTicks();
    if (eventResync_ && inFlight_ == 0) {
        eventResync_ = false;
        StartListQuery();
        return;
    }
    if (!eventResync_ && scanning_ && inFlight_ == 0 &&
        static_cast<std::int32_t>(now - nextScanQueryMs_) >= 0) {
        StartListQuery();  // 스캔 중 폴링(완료 시 부분 결과를 전체로 교체)
    }
}

void ClientGalleryApp::ApplyThumbJobs() {
    if (!renderer_) return;  // 다음 렌더로 이월(작업 큐는 유지)
    while (!thumbJobs_.empty()) {
        ThumbJob job = std::move(thumbJobs_.front());
        thumbJobs_.pop_front();
        if (job.cls != "cell" && job.cls != "view") continue;

        LoadedImage img;
        if (!jk::LoadImageFile(job.cachePath, img) || img.w <= 0 || img.h <= 0)
            continue;  // 인덱스 렌디션 로드 실패 = 기본 타일(무한 재시도 금지)

        MediaTexture& entry = textures_[job.id];
        SDL_Texture** slot = (job.cls == "view") ? &entry.view : &entry.cell;
        int* pw = (job.cls == "view") ? &entry.viewW : &entry.cellW;
        int* ph = (job.cls == "view") ? &entry.viewH : &entry.cellH;
        if (*slot) {
            SDL_DestroyTexture(*slot);
            *slot = nullptr;
        }
        *pw = 0;
        *ph = 0;
        SDL_Texture* tex = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32,
                                             SDL_TEXTUREACCESS_STREAMING,
                                             img.w, img.h);
        if (!tex) continue;
        SDL_UpdateTexture(tex, nullptr, img.rgba.data(), img.w * 4);
        *slot = tex;
        *pw = img.w;
        *ph = img.h;
    }

    // 작은 메모리 풀 — 넘치면 이번/직전 배치 밖의 항목부터 소각한다(현재
    // 프레임 드로우리스트에 기록된 텍스처는 아직 없다 — BuildUi 전 호출).
    constexpr std::size_t kMaxTextures = 192;
    if (textures_.size() > kMaxTextures) {
        for (auto it = textures_.begin();
             it != textures_.end() && textures_.size() > kMaxTextures;) {
            const bool keep =
                it->first == fullId_ ||
                std::find(lastThumbBatch_.begin(), lastThumbBatch_.end(),
                          it->first) != lastThumbBatch_.end();
            if (keep) {
                ++it;
                continue;
            }
            if (it->second.cell) SDL_DestroyTexture(it->second.cell);
            if (it->second.view) SDL_DestroyTexture(it->second.view);
            it = textures_.erase(it);
        }
    }
}

void ClientGalleryApp::RequestThumbs(std::vector<std::uint64_t> ids,
                                     const char* cls) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    const std::string clsStr = (cls != nullptr) ? cls : "cell";
    // 같은 배치면 재전송하지 않는다 — 서버는 최신 배치 교체 계약이라 순서가
    // 흔들리면 썸네일이 계속 재생성된다(§4.6). 정렬은 id 오름차순 고정.
    if (ids == lastThumbBatch_ && clsStr == lastThumbClass_) return;
    lastThumbBatch_ = ids;
    lastThumbClass_ = clsStr;

    auto* surface = Surface();
    if (!surface) return;
    std::string json = "{\"ids\":[";
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i != 0) json += ',';
        json += '"';
        json += std::to_string(ids[i]);
        json += '"';
    }
    json += "],\"class\":\"";
    json += clsStr;
    json += "\"}";
    surface->SendMediaThumbWanted(json);
}

void ClientGalleryApp::PruneTextures() {
    for (auto it = textures_.begin(); it != textures_.end();) {
        if (FindItem(it->first) != nullptr || it->first == fullId_) {
            ++it;
            continue;
        }
        if (it->second.cell) SDL_DestroyTexture(it->second.cell);
        if (it->second.view) SDL_DestroyTexture(it->second.view);
        it = textures_.erase(it);
    }
}

const ClientGalleryApp::MediaTexture* ClientGalleryApp::FindTexture(
    std::uint64_t id) const {
    const auto it = textures_.find(id);
    return it == textures_.end() ? nullptr : &it->second;
}

const media::MediaItem* ClientGalleryApp::FindItem(std::uint64_t id) const {
    for (const media::MediaItem& it : items_)
        if (it.id == id) return &it;
    return nullptr;
}

// ------------------------------------------------------------ 폴더 관리

bool ClientGalleryApp::AddGalleryDir(const std::string& path) {
    const std::string kvPath = SettingsPath();
    std::string text = ReadTextFile(kvPath);
    if (text.empty()) text = "{}";

    const std::string key = "\"gallery.dirs\"";
    auto kp = text.find(key);
    if (kp != std::string::npos) {
        const auto lb = text.find('[', kp);
        const auto rb = text.find(']', lb == std::string::npos ? kp : lb);
        if (lb == std::string::npos || rb == std::string::npos) return false;
        const std::string inner = text.substr(lb + 1, rb - lb - 1);
        const std::vector<std::string> existing = ParseQuotedStrings(inner);
        if (std::find(existing.begin(), existing.end(), path) != existing.end())
            return true;  // 이미 등록됨(멱등)
        const std::string add =
            (inner.find('"') == std::string::npos ? "" : ",") + std::string("\"") +
            EscapeJson(path) + "\"";
        text.insert(rb, add);
    } else {
        const auto rb2 = text.rfind('}');
        if (rb2 == std::string::npos) return false;
        const std::string add =
            (text.find('{') + 1 == rb2 ? "" : ",") +
            std::string("\"gallery.dirs\":[\"") + EscapeJson(path) + "\"]";
        text.insert(rb2, add);
    }
    return WriteTextFile(kvPath, text);
}

bool ClientGalleryApp::RemoveGalleryDir(const std::string& path) {
    const std::string kvPath = SettingsPath();
    std::string text = ReadTextFile(kvPath);
    if (text.empty()) return false;
    const std::string key = "\"gallery.dirs\"";
    const auto kp = text.find(key);
    if (kp == std::string::npos) return false;
    const auto lb = text.find('[', kp);
    const auto rb = text.find(']', lb == std::string::npos ? kp : lb);
    if (lb == std::string::npos || rb == std::string::npos) return false;

    const std::vector<std::string> dirs =
        ParseQuotedStrings(text.substr(lb + 1, rb - lb - 1));
    std::string inner;
    bool changed = false;
    for (const std::string& dir : dirs) {
        if (dir == path) {
            changed = true;
            continue;
        }
        if (!inner.empty()) inner += ',';
        inner += '"';
        inner += EscapeJson(dir);
        inner += '"';
    }
    if (!changed) return true;  // 목록에 없음(멱등)
    text.replace(lb + 1, rb - lb - 1, inner);
    return WriteTextFile(kvPath, text);
}

void ClientGalleryApp::SendMutate(const char* op) {
    auto* surface = Surface();
    if (!surface) return;
    std::string json = "{\"op\":\"";
    json += (op != nullptr) ? op : "";
    json += "\"}";
    surface->SendMediaMutate(nextMutateId_++, json);
}

std::vector<const media::MediaItem*> ClientGalleryApp::VisibleItems() const {
    std::vector<const media::MediaItem*> out;
    out.reserve(items_.size());
    for (const media::MediaItem& it : items_) {
        bool show = false;
        switch (filter_) {
            case Filter::All: show = !it.is_trashed; break;
            case Filter::Images:
                show = !it.is_trashed && it.kind == media::MediaKind::Image;
                break;
            case Filter::Videos:
                show = !it.is_trashed && it.kind == media::MediaKind::Video;
                break;
            case Filter::Trash: show = it.is_trashed; break;
        }
        if (show) out.push_back(&it);
    }
    return out;
}

// ------------------------------------------------------------------- 렌더

void ClientGalleryApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer)) return;
        imguiReady_ = true;
    }
    renderer_ = renderer;  // SDL 렌더러는 여기에만 존재(텍스처 지연 업로드)
    ApplyThumbJobs();

    ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
    ImGui::NewFrame();
    visibleIds_.clear();
    BuildUi(w, h);
    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);

    // 이번 프레임 보이는 셀(또는 전체 보기의 한 장)만 요청 — id 오름차순 한 배치.
    if (fullView_ && fullId_ != 0)
        RequestThumbs({fullId_}, "view");
    else
        RequestThumbs(visibleIds_, "cell");
}

void ClientGalleryApp::BuildUi(int w, int h) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(w), static_cast<float>(h)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 12));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin(
        "gallery", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
            ImGuiWindowFlags_NoScrollWithMouse);
    if (open) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const auto& t = jk::theme::current();
        const float top =
            std::max(12.0f, static_cast<float>(jk::text::AppContentTopOffset()));
        ImGui::SetCursorPos(ImVec2(12.0f, top));

        // 키보드(전체 보기) — IsKeyPressed는 NewFrame 안에서만 성립.
        ImGuiIO& io = ImGui::GetIO();
        if (fullView_ && !io.WantTextInput) {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                CloseFull();
            else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false))
                StepFull(-1);
            else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false))
                StepFull(+1);
        }

        if (fullView_) {
            BuildFullViewUi(w, h);
        } else {
            BuildTopBar(w);

            const ImVec2 winPos = ImGui::GetWindowPos();
            const float leftX = winPos.x + 12.0f;
            const float rightX = winPos.x + static_cast<float>(w) - 12.0f;
            const float barY = winPos.y + top + 50.0f;
            if (scanning_) {
                // 2px 진행 바 — 바닥 트랙은 셀 면, 채움은 selectionBg.
                dl->AddRectFilled(ImVec2(leftX, barY), ImVec2(rightX, barY + 2.0f),
                                   Col(t.launcherCellFace));
                if (totalHint_ > 0) {
                    float ratio =
                        static_cast<float>(scanned_) / static_cast<float>(totalHint_);
                    if (ratio > 1.0f) ratio = 1.0f;
                    if (ratio > 0.0f)
                        dl->AddRectFilled(
                            ImVec2(leftX, barY),
                            ImVec2(leftX + (rightX - leftX) * ratio, barY + 2.0f),
                            Col(t.selectionBg));
                }
                // "스캔 중 n" — total_hint==0인 v1 한계에서 m을 가장하지 않는다.
                char buf[64];
                if (totalHint_ > 0)
                    std::snprintf(buf, sizeof(buf), "스캔 중 %u/%u", scanned_,
                                  totalHint_);
                else
                    std::snprintf(buf, sizeof(buf), "스캔 중 %u", scanned_);
                ImFont* font = ImGui::GetFont();
                const ImVec2 ts =
                    font->CalcTextSizeA(12.0f, FLT_MAX, 0.0f, buf);
                dl->AddText(font, 12.0f,
                            ImVec2(rightX - ts.x, barY + 4.0f),
                            Col(t.widgetText, 150), buf);
            }

            const float contentY = barY + (scanning_ ? 20.0f : 4.0f);
            ImGui::SetCursorScreenPos(ImVec2(leftX, contentY));

            // 미지원 형식 개수 — 조용히 숨기지 않는다(§4.3.1/§13.3).
            int unsupported = 0;
            for (const media::MediaItem& item : items_) {
                if (item.kind != media::MediaKind::Image) continue;
                bool decodable = false;
                if (media::ClassifyMediaPath(item.path, nullptr, &decodable) &&
                    !decodable)
                    ++unsupported;
            }
            if (unsupported > 0) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "지원하지 않는 형식 %d장",
                              unsupported);
                ImFont* font = ImGui::GetFont();
                const ImVec2 ts =
                    font->CalcTextSizeA(12.0f, FLT_MAX, 0.0f, buf);
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float chipW = ts.x + 20.0f;
                dl->AddRectFilled(p, ImVec2(p.x + chipW, p.y + 22.0f),
                                   Col(t.launcherCellFace), 11.0f);
                dl->AddRect(p, ImVec2(p.x + chipW, p.y + 22.0f),
                            Col(t.launcherCellOutline), 11.0f);
                dl->AddText(font, 12.0f, ImVec2(p.x + 10.0f, p.y + 5.0f),
                            Col(t.widgetText, 160), buf);
                ImGui::Dummy(ImVec2(chipW, 26.0f));
            }

            // 빈 상태 4종 + 타임라인.
            const std::vector<const media::MediaItem*> visible = VisibleItems();
            bool accessIssue = false;
            for (const media::MediaSource& s : sources_) {
                if (s.status == media::MediaSource::Status::PermissionDenied ||
                    s.status == media::MediaSource::Status::Offline) {
                    accessIssue = true;
                    break;
                }
            }
            if (!haveReply_) {
                BuildEmptyState("불러오는 중",
                                "미디어 인덱스에 연결하고 있습니다", nullptr,
                                EmptyAction::None);
            } else if (sources_.empty() && items_.empty() && !scanning_) {
                BuildEmptyState("사진 폴더가 없습니다",
                                "폴더를 추가하면 사진이 여기에 모입니다",
                                "폴더 추가", EmptyAction::Folder);
            } else if (items_.empty() && scanning_) {
                BuildEmptyState(
                    "스캔 중",
                    "사진을 찾는 중입니다 — 결과가 도착하면 자동으로 표시됩니다",
                    nullptr, EmptyAction::None);
            } else if (items_.empty() && accessIssue) {
                BuildEmptyState("사진에 접근할 수 없습니다",
                                "설정에서 권한을 확인해 주세요", "다시 시도",
                                EmptyAction::Retry);
            } else if (visible.empty()) {
                if (filter_ == Filter::Trash)
                    BuildEmptyState("휴지통이 비어 있습니다",
                                    "삭제한 항목이 30일 동안 여기에 보관됩니다",
                                    nullptr, EmptyAction::None);
                else
                    BuildEmptyState("사진이 없습니다",
                                    "새 사진이 생기면 자동으로 나타납니다",
                                    nullptr, EmptyAction::None);
            } else {
                BuildTimeline();
            }
        }

        BuildFolderPopup();
        banner_.Draw();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void ClientGalleryApp::BuildTopBar(int /*w*/) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& t = jk::theme::current();
    const ImU32 outline = Col(t.launcherCellOutline);
    const ImU32 hoverOutline = Col(jk::theme::Lighten(t.launcherCellOutline, 0.10f));
    const ImU32 selFace = Col(t.selectionBg);
    const ImU32 label = Col(t.launcherLabelText);

    auto chip = [&](const char* text, Filter f) {
        ImGui::PushID(text);
        ImFont* font = ImGui::GetFont();
        const ImVec2 ts = font->CalcTextSizeA(14.0f, FLT_MAX, 0.0f, text);
        const float chipW = ts.x + 28.0f;  // 좌우 14
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::InvisibleButton("chip", ImVec2(chipW, 44.0f));
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 vp(p.x, p.y + 6.0f);
        const ImVec2 vq(p.x + chipW, vp.y + 32.0f);
        const bool active = (filter_ == f);
        if (active) dl->AddRectFilled(vp, vq, selFace, 16.0f);
        dl->AddRect(vp, vq,
                    active ? selFace : (hovered ? hoverOutline : outline),
                    16.0f, 0, 1.0f);
        dl->AddText(font, 14.0f,
                    ImVec2(vp.x + (chipW - ts.x) * 0.5f,
                           vp.y + (32.0f - ts.y) * 0.5f),
                    active ? label : outline, text);
        ImGui::PopID();
        if (clicked && filter_ != f) {
            filter_ = f;
            items_.clear();
            staging_.clear();
            visibleIds_.clear();
            CloseFull();
            StartListQuery();
        }
        ImGui::SameLine(0.0f, 8.0f);  // 칩 간격 8
    };

    chip("전체", Filter::All);
    chip("사진", Filter::Images);
    chip("영상", Filter::Videos);
    chip("휴지통", Filter::Trash);

    const float btnW = 64.0f;
    const float localRight = ImGui::GetWindowSize().x - 12.0f - btnW;
    ImGui::SameLine(localRight);
    ImGui::SetCursorScreenPos(
        ImVec2(ImGui::GetCursorScreenPos().x,
               ImGui::GetCursorScreenPos().y + 6.0f));
    if (ImGui::Button("폴더", ImVec2(btnW, 32.0f))) openFolderPopup_ = true;
}

void ClientGalleryApp::BuildFolderPopup() {
    if (openFolderPopup_) {
        ImGui::OpenPopup("##gallery-folder");
        openFolderPopup_ = false;
    }
    if (!ImGui::BeginPopup("##gallery-folder")) return;

    ImGui::TextUnformatted("사진 폴더");
    ImGui::Separator();
    ImGui::SetNextItemWidth(320.0f);
    ImGui::InputTextWithHint("##gdir", "사진 폴더 경로 (/sdcard/DCIM 등)",
                             dirBuf_, sizeof(dirBuf_));
    ImGui::SameLine();
    if (ImGui::Button("추가") && dirBuf_[0] != '\0') {
        const std::string path = dirBuf_;
        if (AddGalleryDir(path)) {
            statusLine_ = "추가됨: " + path;
            banner_.Post(ui::BannerKind::Ok, statusLine_);
            SendMutate("reload_sources");
            StartListQuery();
            dirBuf_[0] = '\0';
        } else {
            statusLine_ = "폴더 추가 실패(설정 파일 쓰기)";
            banner_.Post(ui::BannerKind::Err, statusLine_);
        }
    }

    ImGui::Separator();
    ImGui::TextUnformatted("소스");
    if (sources_.empty()) {
        ImGui::TextDisabled("등록된 소스가 없습니다");
    } else {
        ImGui::PushTextWrapPos(420.0f);
        for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
            const media::MediaSource& s = sources_[static_cast<std::size_t>(i)];
            ImGui::PushID(i);
            ImGui::TextUnformatted(s.path.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("[%s]", SourceStatusLabel(s.status));
            if (s.user) {
                ImGui::SameLine();
                if (ImGui::SmallButton("제거")) {
                    if (RemoveGalleryDir(s.path)) {
                        statusLine_ = "제거됨: " + s.path;
                        banner_.Post(ui::BannerKind::Ok, statusLine_);
                        SendMutate("reload_sources");
                        StartListQuery();
                    } else {
                        banner_.Post(ui::BannerKind::Err, "폴더 제거 실패");
                    }
                }
            }
            ImGui::PopID();
        }
        ImGui::PopTextWrapPos();
    }

    ImGui::Separator();
    if (ImGui::Button("새로고침")) {
        SendMutate("rescan");
        StartListQuery();
        banner_.Post(ui::BannerKind::Info, "다시 스캔합니다");
    }
    ImGui::SameLine();
    if (ImGui::Button("닫기")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void ClientGalleryApp::BuildEmptyState(const char* title, const char* hint,
                                       const char* button,
                                       EmptyAction action) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& t = jk::theme::current();
    ImFont* font = ImGui::GetFont();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float contentH = 48.0f + 12.0f + 24.0f + 6.0f + 18.0f + 16.0f +
                           (button != nullptr ? 44.0f : 0.0f);
    const float cx = p.x + avail.x * 0.5f;
    float y = p.y + std::max(0.0f, (avail.y - contentH) * 0.5f);

    dl->AddRectFilled(ImVec2(cx - 24.0f, y), ImVec2(cx + 24.0f, y + 48.0f),
                       Col(t.launcherCellFace), 8.0f);
    dl->AddRect(ImVec2(cx - 24.0f, y), ImVec2(cx + 24.0f, y + 48.0f),
                Col(t.launcherCellOutline), 8.0f);
    y += 48.0f + 12.0f;

    auto centered = [&](float size, const char* text, ImU32 col, float yy) {
        const ImVec2 sz = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        dl->AddText(font, size, ImVec2(cx - sz.x * 0.5f, yy), col, text);
    };
    centered(16.0f, title, Col(t.widgetText), y);
    y += 24.0f + 6.0f;
    centered(12.0f, hint, Col(t.widgetText, 160), y);
    y += 18.0f + 16.0f;

    if (button != nullptr) {
        ImGui::SetCursorScreenPos(ImVec2(cx - 60.0f, y));
        if (ImGui::Button(button, ImVec2(120.0f, 44.0f))) {
            switch (action) {
                case EmptyAction::Folder:
                    openFolderPopup_ = true;
                    break;
                case EmptyAction::Retry:
                    SendMutate("reload_sources");
                    StartListQuery();
                    banner_.Post(ui::BannerKind::Info, "다시 시도합니다");
                    break;
                case EmptyAction::None:
                    break;
            }
        }
        y += 44.0f;
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, y + 12.0f));
    ImGui::Dummy(ImVec2(1.0f, 1.0f));
}

void ClientGalleryApp::BuildTimeline() {
    const std::vector<const media::MediaItem*> visible = VisibleItems();
    std::vector<media::MediaItem> snapshot;
    snapshot.reserve(visible.size());
    for (const media::MediaItem* it : visible) snapshot.push_back(*it);
    const std::vector<apps::TimelineRow> rows = apps::BuildTimeline(snapshot);

    std::uint64_t clickedId = 0;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##timeline", ImVec2(0, 0), ImGuiChildFlags_None);
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const auto& t = jk::theme::current();
        const ImU32 headerCol = Col(t.launcherCellOutline);
        const ImU32 faceCol = Col(t.launcherCellFace);
        const ImU32 outlineCol = Col(t.launcherCellOutline);
        const ImU32 outlineHover =
            Col(jk::theme::Lighten(t.launcherCellOutline, 0.10f));
        const ImU32 labelCol = Col(t.launcherLabelText);
        const ImU32 selCol = Col(t.selectionBg);
        const ImU32 badgeBg = Col(t.appClearBg, 178);   // 검정 70% 기능색(토큰 파생)
        const ImU32 badgeText = Col(t.selectionText);
        ImFont* font = ImGui::GetFont();

        const ImVec2 clipMin = dl->GetClipRectMin();
        const ImVec2 clipMax = dl->GetClipRectMax();
        const ImVec2 origin = ImGui::GetCursorScreenPos();

        const float cellW = 120.0f;
        const float cellH = 90.0f;
        const float labelH = 18.0f;
        const float gap = 12.0f;
        const float stepX = cellW + gap;
        const float stepY = cellH + labelH + gap;
        const float availW = ImGui::GetContentRegionAvail().x;
        int cols = static_cast<int>(availW / stepX);
        if (cols < 2) cols = 2;  // §13.2 — 최소 2열

        float total = 0.0f;
        for (const apps::TimelineRow& row : rows) {
            total += 16.0f + 24.0f + 8.0f;
            const int n = static_cast<int>(row.items.size());
            const int nr = (n + cols - 1) / cols;
            total += static_cast<float>(nr) * stepY;
        }

        int cellSerial = 0;
        float y = origin.y;
        for (const apps::TimelineRow& row : rows) {
            y += 16.0f;  // 날짜 헤더 위 여백
            if (y + 24.0f > clipMin.y && y < clipMax.y) {
                const std::string label = FormatDayLabel(row.day);
                dl->AddText(font, 20.0f, ImVec2(origin.x, y), headerCol,
                            label.c_str());
            }
            y += 24.0f + 8.0f;  // 헤더 아래 여백

            for (std::size_t i = 0; i < row.items.size(); ++i) {
                const media::MediaItem& it = row.items[i];
                const int col = static_cast<int>(i) % cols;
                const int rowIx = static_cast<int>(i) / cols;
                const float x = origin.x + static_cast<float>(col) * stepX;
                const float cy = y + static_cast<float>(rowIx) * stepY;
                const float boxBottom = cy + cellH + labelH;
                // 클립 밖 셀은 그리지 않는다(레이아웃은 total로 유지).
                if (boxBottom < clipMin.y || cy > clipMax.y) continue;

                visibleIds_.push_back(it.id);  // 썸네일 요청 대상

                ImGui::SetCursorScreenPos(ImVec2(x, cy));
                ImGui::PushID(cellSerial++);
                const bool clicked =
                    ImGui::InvisibleButton("cell", ImVec2(cellW, cellH + labelH));
                const bool hovered = ImGui::IsItemHovered();
                if (hovered) ImGui::SetTooltip("%s", it.path.c_str());
                if (clicked) clickedId = it.id;
                ImGui::PopID();

                const bool selected = (it.id == selectedId_);
                dl->AddRectFilled(ImVec2(x, cy), ImVec2(x + cellW, cy + cellH),
                                  faceCol, 8.0f);
                if (const MediaTexture* mt = FindTexture(it.id)) {
                    if (mt->cell && mt->cellW > 0 && mt->cellH > 0) {
                        const gallery::FitSize fit = gallery::FitThumb(
                            mt->cellW, mt->cellH, cellW, cellH);
                        if (fit.w > 0.0f && fit.h > 0.0f) {
                            const float tx = x + (cellW - fit.w) * 0.5f;
                            const float ty = cy + (cellH - fit.h) * 0.5f;
                            dl->AddImage((ImTextureID)mt->cell,
                                         ImVec2(tx, ty),
                                         ImVec2(tx + fit.w, ty + fit.h));
                        }
                    }
                }
                dl->AddRect(ImVec2(x, cy), ImVec2(x + cellW, cy + cellH),
                            hovered ? outlineHover : outlineCol, 8.0f, 0, 1.0f);
                if (selected)
                    dl->AddRect(ImVec2(x, cy), ImVec2(x + cellW, cy + cellH),
                                selCol, 8.0f, 0, 2.0f);

                // 영상 길이 배지 — 우하단 28×16, 기본 타일 위.
                if (it.kind == media::MediaKind::Video && it.duration_ms > 0) {
                    char buf[32];
                    const int secs = it.duration_ms / 1000;
                    std::snprintf(buf, sizeof(buf), "%d:%02d", secs / 60,
                                  secs % 60);
                    const float bw = 28.0f;
                    const float bh = 16.0f;
                    const ImVec2 bp(x + cellW - bw - 4.0f,
                                    cy + cellH - bh - 4.0f);
                    dl->AddRectFilled(bp, ImVec2(bp.x + bw, bp.y + bh), badgeBg,
                                      4.0f);
                    const ImVec2 ts =
                        font->CalcTextSizeA(11.0f, FLT_MAX, 0.0f, buf);
                    dl->AddText(font, 11.0f,
                                ImVec2(bp.x + (bw - ts.x) * 0.5f,
                                       bp.y + (bh - ts.y) * 0.5f),
                                badgeText, buf);
                }

                // 파일명 1행 — 셀 폭 말줄임, 호버 툴팁에 전체 경로.
                const std::string name = FileNameOf(it.path);
                const std::string clipped =
                    Ellipsize(font, 13.0f, name, cellW - 4.0f);
                const ImVec4 clipRect(x, cy + cellH, x + cellW,
                                      cy + cellH + labelH);
                dl->AddText(font, 13.0f, ImVec2(x + 2.0f, cy + cellH + 1.0f),
                            labelCol, clipped.c_str(), nullptr, 0.0f, &clipRect);
            }
            const int n = static_cast<int>(row.items.size());
            const int nr = (n + cols - 1) / cols;
            y += static_cast<float>(nr) * stepY;
        }

        if (total > 0.0f) {
            // 스크롤 범위 확장 — 셀은 절대 좌표로 그렸으므로 더미로 내용 크기를
            // 세운다(보이지 않는 셀은 버튼/그리기 없이 높이만 기여).
            ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + total));
            ImGui::Dummy(ImVec2(1.0f, 1.0f));
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    if (clickedId != 0) OpenFull(clickedId);
}

void ClientGalleryApp::BuildFullViewUi(int w, int h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& t = jk::theme::current();
    ImFont* font = ImGui::GetFont();
    const ImVec2 winPos = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();

    // 배경 surface — 전체 창(§13.4).
    dl->AddRectFilled(winPos,
                       ImVec2(winPos.x + winSize.x, winPos.y + winSize.y),
                       Col(t.appClearBg));

    const float leftX = winPos.x + 12.0f;
    const float rightX = winPos.x + static_cast<float>(w) - 12.0f;
    const float topY =
        winPos.y + std::max(12.0f, static_cast<float>(jk::text::AppContentTopOffset()));

    ImGui::SetCursorScreenPos(ImVec2(leftX, topY));
    if (ImGui::Button("격자로")) {
        CloseFull();
        return;
    }
    ImGui::SameLine();
    if (ImGui::Button("<")) StepFull(-1);
    ImGui::SameLine();
    if (ImGui::Button(">")) StepFull(+1);
    if (!fullView_) return;

    const media::MediaItem* item = nullptr;
    for (const media::MediaItem* it : VisibleItems())
        if (it->id == fullId_) {
            item = it;
            break;
        }
    if (item == nullptr) {
        CloseFull();
        return;
    }

    // 우상단 메타: 파일명 · WxH (12sp muted).
    std::string meta = FileNameOf(item->path);
    if (item->width > 0 && item->height > 0) {
        char size[64];
        std::snprintf(size, sizeof(size), "%d×%d", item->width, item->height);
        meta += " · ";
        meta += size;
    }
    const ImVec2 mts = font->CalcTextSizeA(12.0f, FLT_MAX, 0.0f, meta.c_str());
    dl->AddText(font, 12.0f, ImVec2(rightX - mts.x, topY + 10.0f),
                Col(t.widgetText, 160), meta.c_str());

    const float topRowH = 44.0f;
    const float margin = 24.0f;
    const float vpTop = topY + topRowH;
    const float vpBottom = winPos.y + static_cast<float>(h) - 12.0f;
    const float vpW = (rightX - leftX) - margin * 2.0f;
    const float vpH = (vpBottom - vpTop) - margin * 2.0f;

    // 렌디션: view 우선, 준비 전에는 격자 썸네일을 임시 표시(빈 화면 금지).
    SDL_Texture* tex = nullptr;
    int tw = 0;
    int th = 0;
    if (const MediaTexture* mt = FindTexture(fullId_)) {
        if (mt->view && mt->viewW > 0 && mt->viewH > 0) {
            tex = mt->view;
            tw = mt->viewW;
            th = mt->viewH;
        } else if (mt->cell && mt->cellW > 0 && mt->cellH > 0) {
            tex = mt->cell;
            tw = mt->cellW;
            th = mt->cellH;
        }
    }
    if (tex == nullptr && item->width > 0 && item->height > 0) {
        tw = item->width;
        th = item->height;
    }

    const gallery::FitSize fit = gallery::FitFull(tw, th, vpW, vpH);
    const float ix = leftX + margin + std::max(0.0f, (vpW - fit.w) * 0.5f);
    const float iy = vpTop + margin + std::max(0.0f, (vpH - fit.h) * 0.5f);
    if (tex != nullptr && fit.w > 0.0f && fit.h > 0.0f) {
        dl->AddImage((ImTextureID)tex, ImVec2(ix, iy),
                     ImVec2(ix + fit.w, iy + fit.h));
    } else {
        dl->AddRectFilled(
            ImVec2(ix, iy),
            ImVec2(ix + std::max(fit.w, 160.0f), iy + std::max(fit.h, 120.0f)),
            Col(t.launcherCellFace), 8.0f);
    }

    // 좌우 화살표 — 호버 시에만 표시(영역은 보이지 않게 잡는다).
    const float zoneW = 44.0f;
    const float zoneH = std::max(0.0f, vpBottom - vpTop);
    ImGui::PushID("##navleft");
    ImGui::SetCursorScreenPos(ImVec2(leftX, vpTop));
    const bool clickLeft =
        ImGui::InvisibleButton("##left", ImVec2(zoneW, zoneH));
    const bool hoverLeft = ImGui::IsItemHovered();
    ImGui::PopID();
    ImGui::PushID("##navright");
    ImGui::SetCursorScreenPos(ImVec2(rightX - zoneW, vpTop));
    const bool clickRight =
        ImGui::InvisibleButton("##right", ImVec2(zoneW, zoneH));
    const bool hoverRight = ImGui::IsItemHovered();
    ImGui::PopID();

    const float midY = vpTop + zoneH * 0.5f;
    auto arrow = [&](bool hovered, bool left) {
        if (!hovered) return;
        const float bx = left ? leftX + 6.0f : rightX - zoneW + 6.0f;
        dl->AddRectFilled(ImVec2(bx, midY - 20.0f),
                           ImVec2(bx + 32.0f, midY + 20.0f),
                           Col(t.launcherCellFace, 220), 8.0f);
        const char* glyph = left ? "<" : ">";
        const ImVec2 gs = font->CalcTextSizeA(18.0f, FLT_MAX, 0.0f, glyph);
        dl->AddText(font, 18.0f,
                    ImVec2(bx + (32.0f - gs.x) * 0.5f, midY - gs.y * 0.5f),
                    Col(t.widgetText), glyph);
    };
    arrow(hoverLeft, true);
    arrow(hoverRight, false);
    if (clickLeft)
        StepFull(-1);
    else if (clickRight)
        StepFull(+1);
}

void ClientGalleryApp::OpenFull(std::uint64_t id) {
    fullView_ = true;
    fullId_ = id;
    selectedId_ = id;
    frameDirty_ = true;
}

void ClientGalleryApp::CloseFull() {
    fullView_ = false;
    fullId_ = 0;
    frameDirty_ = true;
}

void ClientGalleryApp::StepFull(int delta) {
    if (!fullView_) return;
    const std::vector<const media::MediaItem*> vis = VisibleItems();
    if (vis.empty()) {
        CloseFull();
        return;
    }
    int index = -1;
    for (int i = 0; i < static_cast<int>(vis.size()); ++i)
        if (vis[static_cast<std::size_t>(i)]->id == fullId_) {
            index = i;
            break;
        }
    if (index < 0) {
        CloseFull();
        return;
    }
    const int next = gallery::WrapStep(index, delta,
                                       static_cast<int>(vis.size()));
    fullId_ = vis[static_cast<std::size_t>(next)]->id;
    selectedId_ = fullId_;
    frameDirty_ = true;
}

}  // namespace jk
