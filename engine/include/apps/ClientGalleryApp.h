#ifndef CLIENTGALLERYAPP_H
#define CLIENTGALLERYAPP_H

// 갤러리 — 시스템 미디어 인덱스의 타임라인 뷰어 (스펙
// 2026-11-28-media-index-gallery-design §5/§13, Task 8).
//
// 방향 전환: 이 앱은 더 이상 파일시스템을 열거하지 않는다. 서버의
// jk::server::MediaService(= 미디어 인덱스)에 쿼리·구독하고, 받은 항목을
// 날짜 행 타임라인으로 그리기만 한다. 앱이 소유하는 자원은 **화면에 보이는
// 셀의 GPU 텍스처 풀(메모리)** 뿐이다(§5.3) — 디스크 썸네일 캐시·원본 디코드·
// 폴더 열거는 전부 서버 인덱스로 이동했다.
//
// 데이터 흐름:
//   OnInit        → SendMediaQuery(include_sources=true) + MediaEventSubscribe
//   OnIdle(매 루프) → MediaReply/MediaEvent/MediaThumbReady 폴링, 필요 시 재쿼리
//   RenderOverlay → BuildUi(보이는 셀 id 수집) → id 오름차순 ThumbWanted 배치
//   ThumbReady    → 워커 스레드가 cachePath PNG를 읽어 디코드(UI 비차단),
//                   UI 스레드는 완료분의 SDL 텍스처 업로드만 예산 안에서 한다
//   폴더 추가/제거 → MediaMutate{op:add_source|remove_source, path} (설정 JSON은
//                   서버가 원자적으로 소유·갱신 — §4.3/§5.3)
//   [새로고침]     → MediaMutate{op:rescan}
//   선택 모드       → [삭제]=trash / 휴지통 [복원]=restore,
//                   [비우기]=empty(confirm:1) — ids 배열. 확인은 서버 소유
//                   시스템 대화상자(docs/131 R1) + 서버 정책(§5.2, 에이전트
//                   미노출 §12).
//
// UI 계약(§13): 창 720×560, 칩 32(히트 44), 셀 120×90+18 라벨, 날짜 헤더
// 20sp, 영상 길이 배지, 빈 상태 4종, 전체 보기는 인덱스 view 렌디션. 색은
// 테마 토큰만 쓴다(리터럴 색 없음 — 테마 전환 생존).

#include <client/JKClientApplication.h>
#include <ui/JKBanner.h>
#include <apps/GalleryTimeline.h>
#include <media/JKMediaStore.h>
#include <JKImageLoader.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

struct SDL_Texture;

namespace jk {

class ClientGalleryApp : public JKClientApplication {
public:
    ClientGalleryApp() = default;
    ~ClientGalleryApp() override;

    // 미디어 응답/이벤트 훅 — 프레임 루프(OnIdle)가 폴링 결과를 넘긴다.
    // OnMediaReply: 한 페이지를 체인 스테이징에 병합하고 스캔 진행/소스 상태를
    //   반영한다(체인 완료 시 앱이 items_로 교체 — 깜빡임 없음).
    // OnMediaEvent: 인덱스 변경 통지(원문 JSON) — 재조회로 수렴(이벤트 유실
    //   복구는 resync 쿼리가 정본, §4.5).
    void OnMediaReply(const media::MediaQueryResult& result);
    void OnMediaEvent(const std::string& eventJson);

protected:
    void OnInit() override;
    void OnClose() override;
    void OnThemeChanged() override;
    bool PreProcessMessage(const JKEvent& ev) override;
    bool IsFrameDirty() const override { return frameDirty_; }
    void OnFrameCommitted() override;
    void OnIdle() override;
    void RenderOverlay(SDL_Renderer* renderer, int w, int h) override;

private:
    enum class Filter { All, Images, Videos, Trash };
    enum class EmptyAction { None, Folder, Retry, ClearSearch };

    // id 키 GPU 텍스처 슬롯. cell = 격자(120×90), view = 전체 보기(장변
    // 2560 렌디션). 둘 다 인덱스가 만든 캐시 PNG를 업로드한 것 — 원본 미디어
    // 파일을 앱이 열지 않는다.
    struct MediaTexture {
        SDL_Texture* cell = nullptr;
        int cellW = 0;
        int cellH = 0;
        SDL_Texture* view = nullptr;
        int viewW = 0;
        int viewH = 0;
    };
    struct ThumbJob {
        std::uint64_t id = 0;
        std::string cls;
        std::string cachePath;
    };
    // 워커 스레드가 파일 읽기+디코드를 마친 결과. SDL 텍스처 생성/업로드는
    // UI 스레드(ApplyThumbJobs)만 한다 — renderer_는 그 스레드에만 있다.
    struct ThumbResult {
        std::uint64_t id = 0;
        std::string cls;
        bool ok = false;
        LoadedImage img;
    };
    struct QueryMeta {
        std::uint64_t epoch = 0;
        bool sources = false;  // 이 페이지가 include_sources를 요청했나
    };

    // 쿼리/미디어 펌프 ---------------------------------------------------
    void StartListQuery();  // 에폭 증가 + 스테이징 리셋 + 페이지 0 전송
    void SendListPage(bool includeSources, std::uint64_t cursor,
                      std::uint64_t epoch);
    void PumpMedia();         // OnIdle — 응답·이벤트·썸네일 폴링
    void ApplyThumbJobs();    // RenderOverlay 앞 — 완료된 디코드의 텍스처 업로드
    // 썸네일 워커: 파일 읽기+디코드는 UI 스레드 밖에서 한다. 1,000장 복사 중
    // 디스크 경합(Defender)에서 한 장 읽기가 100~200ms 걸려 UI 프레임을
    // 붙잡던 실측(2026-12-03 [gallery-overlay] thumb=127~214)의 수형.
    void StartThumbWorker();
    void StopThumbWorker();
    void ThumbWorkerMain();
    void DrainThumbResults();  // OnIdle — 완료 결과를 UI 큐로 옮기고 더티
    void UploadThumb(const ThumbResult& r);
    void RequestThumbs(std::vector<std::uint64_t> ids, const char* cls);
    void PruneTextures();     // 목록에서 사라진 id 텍스처 소각
    const MediaTexture* FindTexture(std::uint64_t id) const;
    const media::MediaItem* FindItem(std::uint64_t id) const;
    std::uint64_t FindItemIdByPath(const std::string& path) const;

    // 폴더 관리 — 앱은 인덱스 API만 호출한다(설정 JSON 직접 편집 금지, §4.3).
    void SendMutate(const char* op, const std::string& path = std::string());
    // 휴지통/복원/비우기 — ids 배열(+empty의 confirm)을 싣는다(§5.2 단일 API).
    void SendMutateIds(const char* op, const std::vector<std::uint64_t>& ids,
                       bool confirm);

    // 선택 모드(§5.2) ---------------------------------------------------
    void ToggleSelection(std::uint64_t id);
    bool IsSelected(std::uint64_t id) const;
    void ClearSelection();
    // [2026-12-21 docs/131 R1] 파괴 조작 확인 — 서버 소유 시스템 대화상자.
    void RequestMutateConfirm(const char* op,
                              const std::vector<std::uint64_t>& ids);
    void PumpDialogReply();
    // R3 암시 라우팅 — gallery.open(uri/path) 도구.
    bool OnAgentToolCall(const std::string& tool, const std::string& argsJson,
                         std::string& resultJson) override;

    // UI -----------------------------------------------------------------
    void BuildUi(int w, int h);
    void BuildTopBar(int w);
    void BuildFolderPopup();
    void BuildTimeline();
    void BuildSelectionBar(int w);
    void BuildEmptyState(const char* title, const char* hint,
                         const char* button, EmptyAction action);
    void BuildFullViewUi(int w, int h);
    void OpenFull(std::uint64_t id);
    void CloseFull();
    void StepFull(int delta);
    std::vector<const media::MediaItem*> VisibleItems() const;

    // 상태 ---------------------------------------------------------------
    std::vector<media::MediaItem> items_;    // 표시 중인 스냅샷
    std::vector<media::MediaItem> staging_;  // 체인 누적(완료 시 교체)
    std::vector<media::MediaSource> sources_;
    bool haveReply_ = false;
    bool scanning_ = false;
    std::uint32_t scanned_ = 0;
    std::uint32_t totalHint_ = 0;
    std::uint32_t totalEstimate_ = 0;
    Filter filter_ = Filter::All;

    std::uint64_t epoch_ = 0;
    std::uint32_t nextQueryId_ = 1;
    std::uint32_t nextMutateId_ = 0x80000000u;  // ≥ 이 값 = mutate 응답
    int inFlight_ = 0;
    std::uint32_t nextScanQueryMs_ = 0;
    char searchBuf_[128] = {};        // 입력 버퍼(라이브 편집)
    std::string queryText_;           // 적용된 검색어(서버 쿼리에 실림)
    std::uint32_t searchApplyAtMs_ = 0;  // 0 = 대기 없음(디바운스)
    bool eventResync_ = false;
    bool replyHasSources_ = false;  // 현재 OnMediaReply에 소스가 실렸나
    std::unordered_map<std::uint32_t, QueryMeta> queryMeta_;

    // 업로드 예산 — 한 프레임에 UI를 붙잡지 않는다(§3 "UI 비차단").
    // 파일 읽기+디코드는 워커 스레드가 하므로 여기서는 SDL 텍스처
    // 생성/업로드만 예산 안에서 한다. 셀(작은 PNG)이 view(장변 2560)보다
    // 먼저 소비된다; 남은 작업은 다음 프레임으로 이월되고 OnFrameCommitted가
    // 더티를 유지한다.
    static constexpr int kThumbUploadPerFrame = 2;
    static constexpr int kThumbUploadBudgetMs = 8;

    std::unordered_map<std::uint64_t, MediaTexture> textures_;
    // 워커 큐(thumbIn_)는 뮤텍스가 보호한다. thumbOut_/thumbResults_는
    // 뮤텍스 또는 UI 스레드 단독 소유(주석 참조).
    std::thread thumbThread_;
    std::mutex thumbMutex_;
    std::condition_variable thumbCv_;
    bool thumbStop_ = false;
    std::deque<ThumbJob> thumbIn_;        // UI→워커 (뮤텍스)
    std::deque<ThumbResult> thumbOut_;   // 워커→UI (뮤텍스)
    std::deque<ThumbResult> thumbResults_;  // UI 업로드 대기 (UI 단독)
    std::atomic<int> thumbPending_{0};   // 미소비 작업+결과 수(더티 판정)
    std::unordered_map<std::uint32_t, std::string> mutateOps_;  // 요청 id→op
    std::vector<std::uint64_t> visibleIds_;   // 이번 프레임 보이는 셀
    std::vector<std::uint64_t> lastThumbBatch_;
    std::string lastThumbClass_;

    // 선택 모드 + 파괴 조작 확인(서버 시스템 대화상자) — 삭제는 갤러리
    // 표면에서만(에이전트 미노출, §12).
    bool selectionMode_ = false;
    std::vector<std::uint64_t> selection_;
    bool dialogPending_ = false;
    std::uint32_t dialogQueryId_ = 0;
    std::uint32_t nextDialogId_ = 0x7A000000u;
    std::string dialogOp_;
    std::vector<std::uint64_t> dialogTargets_;
    std::string pendingOpenPath_;  // app_open open 도구가 조회 중인 경로

    // 전체 보기 -----------------------------------------------------------
    bool fullView_ = false;
    std::uint64_t fullId_ = 0;
    std::uint64_t selectedId_ = 0;
    SDL_Renderer* renderer_ = nullptr;

    // 폴더 팝업 -----------------------------------------------------------
    bool openFolderPopup_ = false;
    char dirBuf_[512] = {0};
    jk::ui::Banner banner_;

    bool frameDirty_ = true;
    bool imguiReady_ = false;
};

}  // namespace jk

#endif  // CLIENTGALLERYAPP_H
