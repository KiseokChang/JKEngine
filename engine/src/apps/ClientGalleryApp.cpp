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
#include <agent/JKAgentJson.h>  // system_dialog 응답·open 도구 인자 판독
#include <text/JKImGuiFont.h>
#include <ui/JKUIKit.h>  // 공용 칩/빈 상태 — 갤러리가 첫 소비자(docs/120 §9)
#include <client/JKClientSurface.h>
#include <JKImageLoader.h>
#include <imgui_impl_jkwindow.h>
#include "theme/JKThemeImGui.h"
#include <JKTextAtlas.h>
#include <JKWindow.h>
#include <SDL.h>

#include <json/JKJson.h>  // 폴더 경로 요청 JSON 인용/이스케이프
#include <media/JKMediaJson.h>
#include <media/JKMediaTags.h>  // 한국어 태그 배지 표시(P2)
#include <port/JKCrtShim.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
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

// §4.3.1 — 디코드 가능한 이미지만 격자에 노출한다(HEIC/WebP/GIF 등은 인식하되
// 숨기고 개수로 정직하게 노출). 영상은 디코드 없이 기본 타일+배지라 통과.
bool IsGridImage(const media::MediaItem& it) {
    if (it.kind != media::MediaKind::Image) return false;
    bool decodable = false;
    if (!media::ClassifyMediaPath(it.path, nullptr, &decodable)) return false;
    return decodable;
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

ClientGalleryApp::~ClientGalleryApp() { StopThumbWorker(); }

// ---------------------------------------------------------------- 생명주기

void ClientGalleryApp::OnInit() {
    auto main = std::make_unique<GalleryRoot>("Gallery");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(720),
                                   jk::text::ScaleUiPx(560) });
    main->SetAttrFlags(WA_CHROMELESS);
    SetMainWindow(std::move(main));

    SetTimerInterval(16);  // 틱 = 배송 채널(활동/더티 아님 — #89 T1 계약)

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);

    StartThumbWorker();
    if (Surface()) {
        // [2026-12-21 docs/131 R3] 암시 라우팅 선언 — app_open view+image/*를
        // 이 앱의 open 도구(전체 보기)로 연결한다.
        using Decl = client::JKClientSurface::AgentToolDecl;
        std::vector<Decl> tools = {
            {"open",
             "Open an indexed image in the gallery full view",
             "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":"
             "\"string\"},\"uri\":{\"type\":\"string\"}}}"},
        };
        Surface()->SendAgentToolRegister(
            "gallery", tools, false, std::string(),
            "[{\"operation\":\"view\",\"mime\":[\"image/*\"],"
            "\"tool\":\"open\"}]");
        Surface()->SendMediaEventSubscribe(true);
        StartListQuery();  // include_sources=true 페이지 0
    }
    frameDirty_ = true;
}

void ClientGalleryApp::OnClose() {
    if (Surface() && Surface()->IsConnected())
        Surface()->SendMediaEventSubscribe(false);
    StopThumbWorker();
    for (auto& entry : textures_) {
        if (entry.second.cell) SDL_DestroyTexture(entry.second.cell);
        if (entry.second.view) SDL_DestroyTexture(entry.second.view);
    }
    textures_.clear();
    thumbResults_.clear();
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
    // 배너가 떠 있는 동안은 계속 렌더해 만료 후 사라지게 하고, 디코드 예산에
    // 걸려 이월된 썸네일 작업이 있으면 다음 프레임을 이어 간다.
    frameDirty_ = banner_.Active() || thumbPending_.load() > 0;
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
    // P3-lite: 검색어가 있으면 관련도 정렬(태그 정확 > 부분 > 경로).
    q.sort = queryText_.empty() ? media::MediaQuery::Sort::CapturedDesc
                                : media::MediaQuery::Sort::Relevance;
    q.cursor = cursor;
    q.limit = 500;  // 서버 상한(§4.4)
    if (filter_ == Filter::Images)
        q.kinds = {media::MediaKind::Image};
    else if (filter_ == Filter::Videos)
        q.kinds = {media::MediaKind::Video};
    q.text = queryText_;  // 빈 문자열 = 검색 없음(JSON에서도 부재)
    // [2026-12-18] 질의측 임베딩 요청 — 서버가 검색어를 벡터로 바꿔 태그/텍스트
    // 순위와 RRF 융합한다(임베딩 불가 기기는 자동으로 기존 텍스트 경로).
    q.semantic = queryText_;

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
    // 서버는 media.changed(id diff)를 200ms 코얼레싱으로 발행한다(Task 9).
    // 앱은 id를 개별 적용하지 않고 전체 resync 재조회로 수렴한다 — 이벤트
    // 유실 복구의 정본도 같은 Query{resync:true}다(§4.5).
    eventResync_ = true;
    frameDirty_ = true;
}

void ClientGalleryApp::PumpMedia() {
    auto* surface = Surface();
    if (!surface) return;
    PumpDialogReply();

    client::MediaReplyMsg msg;
    while (surface->PollMediaReply(msg)) {
        if (msg.queryId >= 0x80000000u) {  // mutate 응답
            std::string op;
            const auto opIt = mutateOps_.find(msg.queryId);
            if (opIt != mutateOps_.end()) {
                op = opIt->second;
                mutateOps_.erase(opIt);
            }
            // 와이어 ok=1은 "본문이 비어 있지 않다"는 뜻이고, 정책 거부는
            // 본문의 {"ok":false,"error":...}로 온다(서버 empty 정책).
            const bool bodyOk =
                msg.json.find("\"ok\":false") == std::string::npos;
            if (!msg.ok || !bodyOk) {
                if (msg.json.find("\"error\":\"confirm_required\"") !=
                    std::string::npos)
                    banner_.Post(ui::BannerKind::Err,
                                 "확인 절차를 거쳐 다시 시도하세요");
                else if (msg.json.find("\"error\":\"unavailable\"") !=
                         std::string::npos)
                    banner_.Post(ui::BannerKind::Err,
                                 "오프라인/권한 없음 소스는 비울 수 없습니다");
                else
                    banner_.Post(ui::BannerKind::Err,
                                 "요청을 처리하지 못했습니다");
            } else if (op == "add_source") {
                banner_.Post(ui::BannerKind::Ok, "폴더를 추가했습니다");
            } else if (op == "remove_source") {
                banner_.Post(ui::BannerKind::Ok, "폴더를 제거했습니다");
            } else if (op == "rescan") {
                banner_.Post(ui::BannerKind::Info, "다시 스캔합니다");
            } else if (op == "trash") {
                banner_.Post(ui::BannerKind::Ok, "휴지통으로 이동했습니다");
            } else if (op == "restore") {
                banner_.Post(ui::BannerKind::Ok, "복원했습니다");
            } else if (op == "empty") {
                banner_.Post(ui::BannerKind::Ok, "영구 삭제했습니다");
            }
            // 어떤 변경 응답이든 목록을 다시 받고 선택을 푼다 — 서버가
            // 정본이고 앱은 그 결과를 반영만 한다.
            ClearSelection();
            selectionMode_ = false;
            StartListQuery();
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
            if (!pendingOpenPath_.empty()) {
                // [2026-12-21 docs/131 R3] open 도구 대기 경로 — 새 스냅샷
                // 도착 시 열거나 정직하게 실패 표기.
                const std::uint64_t pid =
                    FindItemIdByPath(pendingOpenPath_);
                pendingOpenPath_.clear();
                if (pid != 0) {
                    filter_ = Filter::All;
                    OpenFull(pid);
                } else {
                    banner_.Post(ui::BannerKind::Err,
                                 "갤러리에서 항목을 찾지 못했습니다");
                }
                frameDirty_ = true;
            }
            if (fullView_ && FindItem(fullId_) == nullptr) CloseFull();
            PruneTextures();
            nextScanQueryMs_ = SDL_GetTicks() + 500;
        }
    }

    client::MediaThumbReadyMsg ready;
    while (surface->PollMediaThumbReady(ready)) {
        if (!ready.ok || ready.cachePath.empty()) continue;  // 기본 타일 유지
        {
            std::lock_guard<std::mutex> lock(thumbMutex_);
            thumbIn_.push_back(ThumbJob{ready.id, ready.cls, ready.cachePath});
        }
        ++thumbPending_;
        thumbCv_.notify_one();
        frameDirty_ = true;
    }

    std::vector<std::string> events;
    if (surface->DrainMediaEvents(events) > 0)
        for (const std::string& e : events) OnMediaEvent(e);
}

void ClientGalleryApp::OnIdle() {
    if (!Surface()) return;
    PumpMedia();
    DrainThumbResults();
    const Uint32 now = SDL_GetTicks();
    // 검색 디바운스(350ms) — 타이핑마다 서버 쿼리를 보내지 않는다.
    if (searchApplyAtMs_ != 0 &&
        static_cast<std::int32_t>(now - searchApplyAtMs_) >= 0) {
        searchApplyAtMs_ = 0;
        std::string t(searchBuf_);
        const std::size_t b = t.find_first_not_of(" \t\r\n");
        const std::size_t e = t.find_last_not_of(" \t\r\n");
        t = (b == std::string::npos) ? std::string() : t.substr(b, e - b + 1);
        if (t != queryText_) {
            queryText_ = std::move(t);
            StartListQuery();
        }
    }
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

void ClientGalleryApp::StartThumbWorker() {
    std::lock_guard<std::mutex> lock(thumbMutex_);
    if (thumbThread_.joinable()) return;
    thumbStop_ = false;
    thumbThread_ = std::thread([this] { ThumbWorkerMain(); });
}

void ClientGalleryApp::StopThumbWorker() {
    {
        std::lock_guard<std::mutex> lock(thumbMutex_);
        if (!thumbThread_.joinable()) return;
        thumbStop_ = true;
        thumbIn_.clear();
        thumbOut_.clear();
    }
    thumbCv_.notify_all();
    thumbThread_.join();
    thumbResults_.clear();
    thumbPending_ = 0;
}

void ClientGalleryApp::ThumbWorkerMain() {
    for (;;) {
        ThumbJob job;
        {
            std::unique_lock<std::mutex> lock(thumbMutex_);
            thumbCv_.wait(lock, [this] {
                return thumbStop_ || !thumbIn_.empty();
            });
            if (thumbStop_) return;
            // 셀(작은 PNG)을 view(장변 2560)보다 먼저 — 도착 순서와 무관.
            std::size_t pick = 0;
            for (std::size_t i = 0; i < thumbIn_.size(); ++i) {
                if (thumbIn_[i].cls == "cell") {
                    pick = i;
                    break;
                }
            }
            job = std::move(thumbIn_[pick]);
            thumbIn_.erase(thumbIn_.begin() +
                           static_cast<std::ptrdiff_t>(pick));
        }

        // 느린 구간은 여기다 — UI 스레드는 이 대기를 하지 않는다.
        ThumbResult out;
        out.id = job.id;
        out.cls = std::move(job.cls);
        out.ok = jk::LoadImageFile(job.cachePath, out.img) &&
                 out.img.w > 0 && out.img.h > 0;

        {
            std::lock_guard<std::mutex> lock(thumbMutex_);
            thumbOut_.push_back(std::move(out));
        }
        // 결과 소비 더티는 OnIdle(DrainThumbResults)이 표시한다 — SDL 객체를
        // 워커에서 건드리지 않으므로 깨울 렌더 표면은 없다.
    }
}

void ClientGalleryApp::DrainThumbResults() {
    std::deque<ThumbResult> ready;
    {
        std::lock_guard<std::mutex> lock(thumbMutex_);
        if (thumbOut_.empty()) return;
        ready.swap(thumbOut_);
    }
    for (ThumbResult& r : ready)
        thumbResults_.push_back(std::move(r));
    frameDirty_ = true;  // 완료된 장이 있으면 즉시 업로드 프레임을 연다
}

void ClientGalleryApp::ApplyThumbJobs() {
    if (!renderer_) return;  // 다음 렌더로 이월(결과 큐는 유지)

    // 프레임당 업로드 예산(§3 UI 비차단): 최대 kThumbUploadPerFrame건 AND
    // kThumbUploadBudgetMs. 파일 읽기+디코드는 워커가 이미 마쳤고 여기서는
    // SDL 텍스처 생성/업로드만 한다. 2560px view가 앞에 있어도 작은 cell을
    // 먼저 집는다. 남은 결과는 큐에 남고 OnFrameCommitted가 더티를 유지한다.
    const auto budgetStart = std::chrono::steady_clock::now();
    int processed = 0;
    while (!thumbResults_.empty() && processed < kThumbUploadPerFrame) {
        std::size_t pick = 0;
        for (std::size_t i = 0; i < thumbResults_.size(); ++i) {
            if (thumbResults_[i].cls == "cell") {
                pick = i;  // 셀 우선 — view는 같은 예산 안에서만.
                break;
            }
        }
        ThumbResult r = std::move(thumbResults_[pick]);
        thumbResults_.erase(thumbResults_.begin() +
                            static_cast<std::ptrdiff_t>(pick));
        if (thumbPending_.load() > 0) --thumbPending_;
        ++processed;
        if (!r.ok || (r.cls != "cell" && r.cls != "view")) continue;

        MediaTexture& entry = textures_[r.id];
        SDL_Texture** slot = (r.cls == "view") ? &entry.view : &entry.cell;
        int* pw = (r.cls == "view") ? &entry.viewW : &entry.cellW;
        int* ph = (r.cls == "view") ? &entry.viewH : &entry.cellH;
        if (*slot) {
            SDL_DestroyTexture(*slot);
            *slot = nullptr;
        }
        *pw = 0;
        *ph = 0;
        SDL_Texture* tex = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32,
                                             SDL_TEXTUREACCESS_STREAMING,
                                             r.img.w, r.img.h);
        if (!tex) continue;
        SDL_UpdateTexture(tex, nullptr, r.img.rgba.data(), r.img.w * 4);
        *slot = tex;
        *pw = r.img.w;
        *ph = r.img.h;

        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - budgetStart)
                                   .count();
        if (elapsedMs >= kThumbUploadBudgetMs) break;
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

std::uint64_t ClientGalleryApp::FindItemIdByPath(
    const std::string& path) const {
    if (path.empty()) return 0;
    std::string want = path;
    for (char& ch : want)
        if (ch == '\\') ch = '/';
    for (const media::MediaItem& it : items_) {
        if (it.path == path) return it.id;
        std::string norm = it.path;
        for (char& ch : norm)
            if (ch == '\\') ch = '/';
        if (norm == want) return it.id;
    }
    return 0;
}

// ------------------------------------------------------------ 폴더 관리

// 소스 추가/제거는 인덱스 API 단일 창구(§4.3/§5.3) — 앱은 설정 JSON을 읽거나
// 쓰지 않는다. 서버가 settings.json 평면 키를 원자적으로 갱신하고 재스캔한다.
void ClientGalleryApp::SendMutate(const char* op, const std::string& path) {
    auto* surface = Surface();
    if (!surface) return;
    const std::string opName = (op != nullptr) ? op : "";
    std::string json = "{\"op\":";
    json += jk::json::Quote(opName);
    if (!path.empty()) {
        json += ",\"path\":";
        json += jk::json::Quote(path);
    }
    json += "}";
    const std::uint32_t id = nextMutateId_++;
    mutateOps_[id] = opName;
    surface->SendMediaMutate(id, json);
}

// 휴지통/복원/비우기는 id 배열이 본문이다 — 64비트 id는 전역 JSON 계약대로
// 문자열 원소로 싣는다(서버 ParseIdArray는 숫자도 받지만 정본은 문자열).
// empty만 confirm:1을 함께 보낸다(서버가 없으면 confirm_required).
void ClientGalleryApp::SendMutateIds(const char* op,
                                     const std::vector<std::uint64_t>& ids,
                                     bool confirm) {
    auto* surface = Surface();
    if (!surface) return;
    const std::string opName = (op != nullptr) ? op : "";
    std::string json = "{\"op\":";
    json += jk::json::Quote(opName);
    json += ",\"ids\":[";
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (i != 0) json += ',';
        json += '"';
        json += std::to_string(ids[i]);
        json += '"';
    }
    json += "]";
    if (confirm) json += ",\"confirm\":1";
    json += "}";
    const std::uint32_t id = nextMutateId_++;
    mutateOps_[id] = opName;
    surface->SendMediaMutate(id, json);
}

// ------------------------------------------------------------ 선택 모드

void ClientGalleryApp::ToggleSelection(std::uint64_t id) {
    const auto it = std::find(selection_.begin(), selection_.end(), id);
    if (it == selection_.end())
        selection_.push_back(id);
    else
        selection_.erase(it);
    frameDirty_ = true;
}

bool ClientGalleryApp::IsSelected(std::uint64_t id) const {
    return std::find(selection_.begin(), selection_.end(), id) !=
           selection_.end();
}

void ClientGalleryApp::ClearSelection() {
    selection_.clear();
    frameDirty_ = true;
}

// [2026-12-21 docs/131 R1] 파괴 조작 확인 — 서버 소유 시스템 대화상자에
// 요청한다. 대상 목록은 요청 시점 스냅샷이라 이후 선택이 바뀌어도 안전하다.
void ClientGalleryApp::RequestMutateConfirm(
    const char* op, const std::vector<std::uint64_t>& ids) {
    auto* surface = Surface();
    if (!surface || !surface->IsConnected() || ids.empty()) return;
    if (dialogPending_) return;  // 단일 슬롯 — 중복 요청 무시
    const bool emptyOp = std::string(op) == "empty";
    const std::string n = std::to_string(ids.size());
    const std::string title = emptyOp ? "휴지통 비우기" : "삭제 확인";
    const std::string message =
        emptyOp ? ("휴지통의 " + n +
                   "개 항목을 영구 삭제할까요? 되돌릴 수 없습니다.")
                : ("선택한 " + n +
                   "개 항목을 휴지통으로 보낼까요?");
    const char* buttons = emptyOp ? "[\"비우기\",\"취소\"]"
                                  : "[\"삭제\",\"취소\"]";
    const std::uint32_t qid = nextDialogId_++;
    if (!surface->SendSystemDialogAsync(qid, title, message, buttons)) {
        banner_.Post(ui::BannerKind::Err, "확인 대화상자를 열 수 없습니다");
        frameDirty_ = true;
        return;
    }
    dialogPending_ = true;
    dialogQueryId_ = qid;
    dialogOp_ = op ? op : "";
    dialogTargets_ = ids;
}

void ClientGalleryApp::PumpDialogReply() {
    auto* surface = Surface();
    if (!surface) return;
    client::AgentReply reply;
    while (surface->PollAgentReply(reply)) {
        if (!dialogPending_ || reply.queryId != dialogQueryId_) continue;
        dialogPending_ = false;
        dialogQueryId_ = 0;
        jk::agent::AgentJson r(reply.json);
        if (!r.ok()) {
            banner_.Post(ui::BannerKind::Err,
                         "대화상자가 닫혔거나 사용할 수 없습니다");
        } else {
            int choice = -1;
            r.GetInt("choice", choice);
            if (choice == 0) {
                const char* op = dialogOp_.c_str();
                SendMutateIds(op, dialogTargets_,
                              dialogOp_ == "empty");
            }
        }
        dialogOp_.clear();
        dialogTargets_.clear();
        frameDirty_ = true;
    }
}

// [2026-12-21 docs/131 R3] app_open view+image/* → 갤러리 전체 보기.
bool ClientGalleryApp::OnAgentToolCall(const std::string& tool,
                                       const std::string& argsJson,
                                       std::string& resultJson) {
    if (tool != "open") return JKClientApplication::OnAgentToolCall(
        tool, argsJson, resultJson);
    jk::agent::AgentJson args(argsJson);
    std::string path, uri;
    if (args.ok()) {
        args.GetStr("path", path);
        args.GetStr("uri", uri);
    }
    if (path.empty() && !uri.empty()) {
        if (uri.rfind("file://", 0) == 0) path = uri.substr(7);
        else path = uri;
    }
    if (path.empty()) {
        resultJson = "{\"error\":\"bad_args\",\"need\":\"path\"}";
        return false;
    }
    const std::uint64_t foundId = FindItemIdByPath(path);
    if (foundId != 0) {
        filter_ = Filter::All;
        OpenFull(foundId);
        resultJson = "{\"accepted\":true,\"id\":\"" +
                     std::to_string(foundId) + "\"}";
        return true;
    }
    // 현재 필터/검색에 없는 항목(예: 영상 탭에서 이미지 열기) — 전체 목록을
    // 다시 받아 스냅샷 도착 시 연다(자동 실행이 아니라 이미 열린 갤러리 내부
    // 라우팅 — 사용자 결정 3의 미실행 대상 오류와 별개).
    pendingOpenPath_ = path;
    filter_ = Filter::All;
    queryText_.clear();
    searchBuf_[0] = '\0';
    selectionMode_ = false;
    ClearSelection();
    StartListQuery();
    resultJson = "{\"accepted\":true,\"pending\":true}";
    return true;
}

std::vector<const media::MediaItem*> ClientGalleryApp::VisibleItems() const {
    std::vector<const media::MediaItem*> out;
    out.reserve(items_.size());
    for (const media::MediaItem& it : items_) {
        bool show = false;
        switch (filter_) {
            case Filter::All:
                // 디코드 불가 이미지는 기본 격자에서 숨긴다(§4.3.1 — N장 칩으로
                // 개수만 노출). 영상은 기본 타일+배지.
                show = !it.is_trashed &&
                       (it.kind == media::MediaKind::Video || IsGridImage(it));
                break;
            case Filter::Images:
                show = !it.is_trashed && IsGridImage(it);
                break;
            case Filter::Videos:
                show = !it.is_trashed && it.kind == media::MediaKind::Video;
                break;
            case Filter::Trash:
                show = it.is_trashed &&
                       (it.kind == media::MediaKind::Video || IsGridImage(it));
                break;
        }
        if (show) out.push_back(&it);
    }
    return out;
}

// ------------------------------------------------------------------- 렌더

void ClientGalleryApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    const auto diag0 = std::chrono::steady_clock::now();
    if (!imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer)) return;
        imguiReady_ = true;
    }
    // 첫 프레임 초기화(ImGui 백엔드 + 폰트 아틀라스)를 썸네일 디코드와
    // 분리한다 — 2026-11-30 스톨이 "overlay 5초"로만 남았을 때 첫 프레임
    // 초기화인지 디코드인지 가릴 수 없었다.
    const auto diagInit = std::chrono::steady_clock::now();
    renderer_ = renderer;  // SDL 렌더러는 여기에만 존재(텍스처 지연 업로드)
    ApplyThumbJobs();
    const auto diag1 = std::chrono::steady_clock::now();

    ImGui_ImplJKWindow_NewFrame(1.0f / 60.0f, w, h);
    ImGui::NewFrame();
    visibleIds_.clear();
    BuildUi(w, h);
    const auto diag2 = std::chrono::steady_clock::now();
    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
    const auto diag3 = std::chrono::steady_clock::now();

    // 이번 프레임 보이는 셀(또는 전체 보기의 한 장)만 요청 — id 오름차순 한 배치.
    // 영상은 v1 포스터가 없다 — 어떤 썸네일도 요청하지 않는다(기본 타일+배지).
    if (fullView_ && fullId_ != 0) {
        const media::MediaItem* item = FindItem(fullId_);
        if (item != nullptr && item->kind == media::MediaKind::Image)
            RequestThumbs({fullId_}, "view");
        else
            RequestThumbs({}, "view");  // 영상 전체 보기 — 이전 view 배치 정리
    } else {
        RequestThumbs(visibleIds_, "cell");
    }
    const auto diag4 = std::chrono::steady_clock::now();
    // 코어의 [uistall] overlay=100ms+를 어느 단계가 만들었는지 남긴다.
    // 총량만으로는 썸네일 디코드와 1,000행 타임라인 재구성을 구분할 수 없다.
    // 2026-11-30 미디어 프로브의 간헐 실패(6→5→2→0→0행)에서 총량만 남아
    // 원인을 못 가렸다 — 이후 재발은 같은 실행에서 단계별 수치를 얻는다.
    const double totalMs =
        std::chrono::duration<double, std::milli>(diag4 - diag0).count();
    // 코어의 commit 스톨 임계는 100ms다. 이 행은 그 임계 바로 아래(90ms)에서
    // 먼저 남겨, 코어가 스톨 행을 쓰는 순간에는 반드시 단계 분해가 함께 있게
    // 한다(2026-11-30 프로브 실패가 overlay=97로 임계에 걸쳐 단계 행을
    // 놓쳤다). 90ms 미만 프레임의 잡음은 남기지 않는다.
    if (totalMs >= 90.0) {
        const auto ms = [](auto a, auto b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        UiStallReport(
            "[gallery-overlay] total=%.0f init=%.0f thumb=%.0f build=%.0f "
            "draw=%.0f request=%.0f items=%zu visible=%zu jobs=%zu\n",
            totalMs, ms(diag0, diagInit), ms(diagInit, diag1),
            ms(diag1, diag2), ms(diag2, diag3), ms(diag3, diag4),
            items_.size(), visibleIds_.size(),
            static_cast<std::size_t>(thumbPending_.load()));
    }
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
            // 검색 행(32px+여백)만큼 본문을 내린다 — BuildTopBar가 칩 아래에
            // 검색 입력을 그린다.
            const float barY = winPos.y + top + 84.0f;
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

            // 미지원 형식 개수 — **현재 필터 기준**으로 격자에서 숨긴 항목을
            // 센다(§4.3.1/§13.3). 영상 필터에는 해당 없음.
            int unsupported = 0;
            for (const media::MediaItem& item : items_) {
                if (item.kind != media::MediaKind::Image) continue;
                if (IsGridImage(item)) continue;  // 디코드 가능 = 숨길 대상 아님
                bool inFilter = false;
                switch (filter_) {
                    case Filter::All:
                    case Filter::Images:
                        inFilter = !item.is_trashed;
                        break;
                    case Filter::Videos:
                        break;
                    case Filter::Trash:
                        inFilter = item.is_trashed;
                        break;
                }
                if (inFilter) ++unsupported;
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

            // 빈 상태 4종 + 타임라인. 선택 모드에서는 하단 액션 바 높이를
            // 예약한다 — 자식 창이 전체를 먹으면 바 버튼이 클릭을 못 받는다.
            // 휴지통 필터는 선택 모드가 아니어도 하단 [복원]/[비우기] 바를
            // 항상 보여 준다 — "휴지통에 버튼이 없다"는 실사용 피드백.
            const float actionBarH =
                (selectionMode_ || filter_ == Filter::Trash) ? 56.0f : 0.0f;
            if (actionBarH > 0.0f)
                ImGui::BeginChild("##gallery-body", ImVec2(0, -actionBarH));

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
            } else if (visible.empty() && !queryText_.empty()) {
                // 검색은 사용자의 의도된 조건 — 소스 접근/스캔 상태보다 우선해
                // "0건"을 정직하게 말한다(권한 안내로 덮이면 검색이 깨진 것처럼
                // 보인다).
                BuildEmptyState("검색 결과 없음",
                                "다른 단어로 검색하거나 조건을 지우세요",
                                "검색 지우기", EmptyAction::ClearSearch);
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

            if (actionBarH > 0.0f) {
                ImGui::EndChild();
                BuildSelectionBar(w);
            }
        }

        BuildFolderPopup();
        banner_.Draw();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void ClientGalleryApp::BuildTopBar(int /*w*/) {
    // 칩은 공용 부품(docs/120) — 갤러리는 상태 전환만 소유한다. 토큰/히트/
    // 호버 규칙이 앱마다 갈라지지 않게 여기서 복제하지 않는다.
    auto chip = [&](const char* text, Filter f) {
        if (ui::Chip(text, filter_ == f) && filter_ != f) {
            filter_ = f;
            items_.clear();
            staging_.clear();
            visibleIds_.clear();
            selectionMode_ = false;
            ClearSelection();
            CloseFull();
            StartListQuery();
        }
        ImGui::SameLine(0.0f, 8.0f);  // 칩 간격 8
    };

    chip("전체", Filter::All);
    chip("사진", Filter::Images);
    chip("영상", Filter::Videos);
    chip("휴지통", Filter::Trash);

    // 선택 토글 + 폴더 — 우측 정렬(선택은 폴더 왼쪽).
    const float btnW = jk::text::ScaleUiPxF(64.0f);
    const float gap = jk::text::ScaleUiPxF(8.0f);
    const float folderX =
        ImGui::GetWindowSize().x - jk::text::ScaleUiPxF(12.0f) - btnW;
    const float selectX = folderX - gap - btnW;
    const float btnY =
        ImGui::GetCursorScreenPos().y + jk::text::ScaleUiPxF(6.0f);
    ImGui::SameLine(selectX);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, btnY));
    if (ImGui::Button(selectionMode_ ? "취소" : "선택",
                       ImVec2(btnW, jk::text::ScaleUiPxF(32.0f)))) {
        selectionMode_ = !selectionMode_;
        ClearSelection();
    }
    ImGui::SameLine(folderX);
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, btnY));
    if (ImGui::Button("폴더", ImVec2(btnW, jk::text::ScaleUiPxF(32.0f)))) openFolderPopup_ = true;

    // 검색 행(칩 아래) — 파일명·경로 토큰 AND. 편집 = 350ms 디바운스,
    // Enter = 즉시. 적용된 검색어가 있으면 결과 수 + [지우기].
    ImGui::SetCursorPos(ImVec2(12.0f, ImGui::GetCursorPosY() + 6.0f));
    const float availW = ImGui::GetContentRegionAvail().x;
    const float searchW = std::min(jk::text::ScaleUiPxF(320.0f),
                                   availW - jk::text::ScaleUiPxF(150.0f));
    ImGui::SetNextItemWidth(searchW > jk::text::ScaleUiPxF(80.0f)
                                ? searchW
                                : jk::text::ScaleUiPxF(80.0f));
    const bool edited = ImGui::InputTextWithHint(
        "##gsearch", "파일명·경로 검색", searchBuf_, sizeof(searchBuf_));
    if (edited) {
        searchApplyAtMs_ = SDL_GetTicks() + 350;
        frameDirty_ = true;
    }
    if (ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Enter, false))
        searchApplyAtMs_ = SDL_GetTicks();  // Enter = 즉시 적용
    if (queryText_.empty() && searchBuf_[0] == '\0') return;
    ImGui::SameLine();
    char countBuf[48];
    std::snprintf(countBuf, sizeof(countBuf), "결과 %u개", totalEstimate_);
    jk::ui::SecondaryText(countBuf);
    ImGui::SameLine();
    if (ImGui::SmallButton("지우기")) {
        searchBuf_[0] = '\0';
        queryText_.clear();
        searchApplyAtMs_ = 0;
        StartListQuery();
        frameDirty_ = true;
    }
}

void ClientGalleryApp::BuildFolderPopup() {
    if (openFolderPopup_) {
        ImGui::OpenPopup("##gallery-folder");
        openFolderPopup_ = false;
    }
    if (!ImGui::BeginPopup("##gallery-folder")) return;

    ImGui::TextUnformatted("사진 폴더");
    ImGui::Separator();
    ImGui::SetNextItemWidth(jk::text::ScaleUiPxF(320.0f));
    ImGui::InputTextWithHint("##gdir", "사진 폴더 경로 (/sdcard/DCIM 등)",
                             dirBuf_, sizeof(dirBuf_));
    ImGui::SameLine();
    if (ImGui::Button("추가") && dirBuf_[0] != '\0') {
        // 인덱스 API — 서버가 settings.json을 원자적으로 갱신+재스캔한다.
        SendMutate("add_source", dirBuf_);
        dirBuf_[0] = '\0';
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
                if (ImGui::SmallButton("제거"))
                    SendMutate("remove_source", s.path);
            }
            ImGui::PopID();
        }
        ImGui::PopTextWrapPos();
    }

    ImGui::Separator();
    if (ImGui::Button("새로고침")) SendMutate("rescan");
    ImGui::SameLine();
    if (ImGui::Button("닫기")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// 하단 선택 액션 바(§5.2) — 선택 모드에서만. [삭제]는 2단 확인을 거쳐
// MediaMutate{op:trash,ids}를 보내고, 휴지통 필터에서는 [복원]/[비우기]를
// 제공한다. 비우기는 첫 클릭 = 무장, 5초 안의 둘째 클릭 = confirm:1 실행.
void ClientGalleryApp::BuildSelectionBar(int w) {
    // 상단 바의 [취소](선택 토글)와 하단 [취소]가 같은 루트 창의 같은 라벨이면
    // ImGui ID가 충돌한다 — 하단 바 전체를 고유 ID 스택 아래 둔다.
    ImGui::PushID("##selection-bar");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const auto& t = jk::theme::current();
    ImFont* font = ImGui::GetFont();
    const ImVec2 winPos = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();
    // 선택 모드 = 선택 항목만 대상. 휴지통 기본 화면 = 선택이 없으면 휴지통
    // 전체를 대상으로 [복원]/[비우기]를 제공한다(버튼이 보이지 않던 문제).
    const bool selecting = selectionMode_;
    std::vector<std::uint64_t> targets = selection_;
    if (!selecting && filter_ == Filter::Trash) {
        for (const media::MediaItem& it : items_) {
            if (it.is_trashed) targets.push_back(it.id);
        }
    }
    const float barH = 44.0f;
    const float leftX = winPos.x + 12.0f;
    const float rightX = winPos.x + static_cast<float>(w) - 12.0f;
    const float y = winPos.y + winSize.y - 12.0f - barH;

    dl->AddRectFilled(ImVec2(leftX, y), ImVec2(rightX, y + barH),
                       Col(t.launcherCellFace), 8.0f);
    dl->AddRect(ImVec2(leftX, y), ImVec2(rightX, y + barH),
                Col(t.launcherCellOutline), 8.0f);

    char buf[64];
    std::snprintf(buf, sizeof(buf), selecting ? "선택 %zu개" : "휴지통 %zu개",
                  targets.size());
    const ImVec2 ts = font->CalcTextSizeA(13.0f, FLT_MAX, 0.0f, buf);
    dl->AddText(font, 13.0f,
                ImVec2(leftX + 12.0f, y + (barH - ts.y) * 0.5f),
                Col(t.widgetText), buf);
    if (dialogPending_) {
        const char* hint = "확인 대화상자를 기다리는 중입니다";
        const ImVec2 hs = font->CalcTextSizeA(12.0f, FLT_MAX, 0.0f, hint);
        dl->AddText(font, 12.0f,
                    ImVec2(leftX + 12.0f + ts.x + 14.0f,
                           y + (barH - hs.y) * 0.5f),
                    Col(t.widgetText, 160), hint);
    }

    const float btnW = 84.0f;
    const float btnH = 32.0f;
    const float gap = 8.0f;
    const float by = y + (barH - btnH) * 0.5f;
    float bx = rightX - 12.0f - btnW;
    const bool hasSel = !targets.empty();

    if (selecting) {
        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        if (ImGui::Button("취소", ImVec2(btnW, btnH))) {
            selectionMode_ = false;
            ClearSelection();
        }
        bx -= gap + btnW;
    }

    if (filter_ == Filter::Trash) {
        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        ImGui::BeginDisabled(!hasSel || dialogPending_);
        if (ImGui::Button("비우기", ImVec2(btnW, btnH))) {
            RequestMutateConfirm("empty", targets);
        }
        ImGui::EndDisabled();
        bx -= gap + btnW;

        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        ImGui::BeginDisabled(!hasSel);
        if (ImGui::Button("복원", ImVec2(btnW, btnH))) {
            SendMutateIds("restore", targets, false);
        }
        ImGui::EndDisabled();
    } else {
        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        ImGui::BeginDisabled(!hasSel || dialogPending_);
        if (ImGui::Button("삭제", ImVec2(btnW, btnH))) {
            RequestMutateConfirm("trash", targets);
        }
        ImGui::EndDisabled();
    }
    ImGui::PopID();
}

void ClientGalleryApp::BuildEmptyState(const char* title, const char* hint,
                                       const char* button,
                                       EmptyAction action) {
    // 그리기는 공용 부품이 소유하고, 갤러리는 이유별 행동만 매핑한다.
    if (!ui::EmptyState(title, hint, button)) return;
    switch (action) {
        case EmptyAction::Folder:
            openFolderPopup_ = true;
            break;
        case EmptyAction::Retry:
            SendMutate("rescan");  // 권한/오프라인 소스 재시도
            break;
        case EmptyAction::ClearSearch:
            searchBuf_[0] = '\0';
            queryText_.clear();
            searchApplyAtMs_ = 0;
            StartListQuery();
            break;
        case EmptyAction::None:
            break;
    }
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
        const ImU32 headerCol = Col(t.widgetText, 180);
        const ImU32 faceCol = Col(t.launcherCellFace);
        const ImU32 outlineCol = Col(t.launcherCellOutline);
        const ImU32 outlineHover =
            Col(jk::theme::Lighten(t.launcherCellOutline, 0.10f));
        const ImU32 labelCol = Col(t.widgetText);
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

                // 썸네일 요청 대상 — 영상은 포스터 없음(v1): 이미지만 요청한다.
                if (it.kind == media::MediaKind::Image)
                    visibleIds_.push_back(it.id);

                ImGui::SetCursorScreenPos(ImVec2(x, cy));
                ImGui::PushID(cellSerial++);
                const bool clicked =
                    ImGui::InvisibleButton("cell", ImVec2(cellW, cellH + labelH));
                const bool hovered = ImGui::IsItemHovered();
                if (hovered) ImGui::SetTooltip("%s", it.path.c_str());
                if (clicked) {
                    if (selectionMode_)
                        ToggleSelection(it.id);  // 선택 모드 = 전체 보기 대신 토글
                    else
                        clickedId = it.id;
                }
                ImGui::PopID();

                const bool selected =
                    selectionMode_ ? IsSelected(it.id) : (it.id == selectedId_);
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

                // 휴지통 셀 구분(§5.2/§6) — 흐린 오버레이 + 좌상단 배지.
                // 만료는 표시 규칙일 뿐 자동 unlink는 없다(복원 가능).
                if (it.is_trashed) {
                    dl->AddRectFilled(
                        ImVec2(x, cy), ImVec2(x + cellW, cy + cellH),
                        Col(t.appClearBg, 96), 8.0f);
                    const bool expired =
                        it.expires_at > 0 &&
                        it.expires_at <
                            static_cast<std::int64_t>(std::time(nullptr));
                    const char* tag = expired ? "만료됨" : "휴지통";
                    const ImVec2 gs =
                        font->CalcTextSizeA(11.0f, FLT_MAX, 0.0f, tag);
                    const float tw = gs.x + 12.0f;
                    dl->AddRectFilled(ImVec2(x + 4.0f, cy + 4.0f),
                                       ImVec2(x + 4.0f + tw, cy + 20.0f),
                                       Col(t.appClearBg, 200), 4.0f);
                    dl->AddText(font, 11.0f,
                                ImVec2(x + 10.0f, cy + 6.0f),
                                Col(t.widgetText), tag);
                }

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

                // 객체 태그 배지(P2) — 첫 태그 1개, 좌하단(영상 길이는 우하단).
                // 태그는 검색어와 같은 소문자 라벨이라 그대로 표시한다.
                if (!it.tags.empty()) {
                    // 표시는 한국어 별칭(없으면 영어 원문 — 정직).
                    const std::string tagLabel =
                        Ellipsize(font, 11.0f, media::TagLabelKo(it.tags[0]),
                                  cellW * 0.55f);
                    const ImVec2 ts = font->CalcTextSizeA(
                        11.0f, FLT_MAX, 0.0f, tagLabel.c_str());
                    const float bw = ts.x + 12.0f;
                    const ImVec2 bp(x + 4.0f, cy + cellH - 20.0f);
                    dl->AddRectFilled(bp, ImVec2(bp.x + bw, bp.y + 16.0f),
                                      badgeBg, 4.0f);
                    dl->AddText(font, 11.0f,
                                ImVec2(bp.x + 6.0f,
                                       bp.y + (16.0f - ts.y) * 0.5f),
                                badgeText, tagLabel.c_str());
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
