// 채팅 명령 라우터 (스펙 2026-10-07-desktop-chat-app §1.3). 어휘 표·앱 별명
// 표 둘 다 이 파일 상단 정적 배열 단일 진실원 — 채팅 앱(jkapp_chat stub
// 백엔드)·셀프테스트(케이스 1n)가 같은 표를 먹는다. 어휘 확장은 표 1행
// 추가+해당 축 셀프테스트 갱신뿐.
//
// 절단 규약(스펙 §1.3 "app=접어체 앞 어절"): 뒤접미 동사형 트리거("켜줘"
// 등)를 걷어내고 남은 앞부분에서 마지막 어절을 앱어로 삼은 뒤, 한국어 조사
// (을/를/은/는/이/가)를 떼어낸다. 어절 1개만 보는 것이 MVP — "테트리스 다시
// 켜줘"의 앱어는 "다시"(launch_app unknown_app로 서버판정 이탈 — 스펙 밖
// 확장은 룰링 몫).
//
// 정규화는 순수 std: 앞뒤 ASCII 공백 제거 + ASCII 소문화 + **접미 문장부호
// 절단**(소형 배치 4 원장행 — STT가 접미 마침표를 붙인 발화 "지뢰찾기 켜줘."
// 가 뒤접미·exact 등호 전부 파산 → Info — 절단 뒤 무부호 원문과 같은 판정).
// 접미만 절단 — 앞·중간 무접촉(정확 매치 어휘 파손 금지 계약). UTF-8 판정은
// byte 접미 비교로 안전(UTF-8은 접두·접미가 byte 정렬을 보존한다).
// ec-safe — 실패 경로가 없는 룩업이므로 error_code 대상도 없다.

#include <apps/ChatRouter.h>

#include <agent/JKAgentJson.h>

#include <algorithm>
#include <cctype>
#include <mutex>
#include <string>
#include <vector>

namespace jk {

namespace {

// ── 어휘 표 (스펙 §1.3 + #115b 재생·알림 도메인) ─────────────────────
// trigger = 정규화 텍스트의 뒤접미 일치(byte). 배열 순서 = 판정 순서 —
// 앞 어절을 공유하는 트리거는 긴 쪽을 먼저 둔다("앞으로 가져와"가 짧은
// "앞으로"에, "실행해줘"가 "실행"에 잡아먹히지 않게). #115b 신설 exact 행은
// 표 **끝**에 둔다 — 신설 행이 기존 앞 행의 접두 판정을 건드리지 않는
// 순서 계약(리포트 접점 표·2y-⑩ — "창 목록 보여줘"는 여전히 ListWindows
// 먼저).
struct RouteEntry {
    ChatAction::Kind kind;
    const char* trigger;
    // #115b T1 (스펙 D1 무인자 강제): exact=true 행은 정규화 발화 **전체**가
    // 트리거와 등호일 때만 성립한다(뒤접미 일치만으론 부르지 않는다). 무인자
    // 조작("멈춰줘")에 접사·인자가 붙은 발화("볼륨 50으로 멈춰줘")는 토글
    // 지시로 오해하지 않고 Info(stub 안내)로 떨어뜨린다 — 인자 필요 조작은
    // LLM 턴 소관(D1 — 신규 파서 금지 계약).
    bool exact = false;
    // #115b T1 (스펙 D3 접점 실측): AppTool 행의 app_tool 릴레이 대상 — 앱
    // 네임스페이스+도구 이름. 행은 **도구 접점이 실측으로 존재하는 조작만**
    // 세운다: 재생 토글 = vplayer play_pause(ClientVPlayerApp.cpp 등록 원문
    // — OnInit SendAgentToolRegister 6종). 접점 부재 어휘("다음 곡"·vplayer
    // 정지·"알림 뭐 왔어"류 읽기)는 행 자체를 두지 않고 stub로 배제한다
    // (D3 — 신설 도구 금지 — v2 후보·리포트 원장행).
    const char* toolApp = "";
    const char* toolName = "";
    // [2026-12-10 docs/124] DaySummaryRange 행의 회고 기간(일). 0 = 무관.
    int days = 0;
};

constexpr RouteEntry kRouteTable[] = {
    // 폰 브라우저 닫기(사용자 실측 2026-11-07 — "브라우저 닫아줘" mic 원존): exact
    // 행 — **Close 접미 행보다 앞 배치**(뒤접미 판정은 배열 순서로 갈림 —
    // "브라우저"가 기존 Close의 앱어로 새는 것을 봉쇄 — 2y-⑩ 순서 계약 동형).
    // [바탕화면 복귀 어휘 2026-11-08 — 사용자 질의 "브라우저 상태→바탕화면"
    // 원존 소비] — 브라우저가 닫히면 DeX 표면(2)의 바탕화면이 들통(위계
    // 원존) = 사실상 복귀 지시. 컨트롤 앱 BACK 버튼의 앱 단독 keyevent 주입
    // 불가(시스템 권한 — 결함 원존)의 대체 UX 축이기도 하다.
    // 네비 체계 뒤/앞(스펙 2026-11-08-jkdesktop-navigation-design §2 —
    // DeX 하단바·Android 3버튼 관례 원존 — 사용자 원존 "백 키·홈키·메뉴키"):
    // 브라우저 웹 히스토리 뒤/앞 — exact 행(브라우저 창은 창 서버 도구 밖).
    {ChatAction::AmpkBack,    "브라우저 뒤로",   true},
    {ChatAction::AmpkBack,    "브라우저 뒤로가", true},   // STT 조사 변형 계열
    {ChatAction::AmpkFwd,     "브라우저 앞으로", true},
    {ChatAction::AmpkClose,   "브라우저 닫아줘", true},
    {ChatAction::AmpkClose,   "브라우저 꺼줘",   true},
    {ChatAction::AmpkClose,   "바탕화면으로",   true},
    {ChatAction::AmpkClose,   "바탕화면 돌아가", true},
    {ChatAction::AmpkClose,   "바탕화면 가줘",   true},
    // 레이아웃 정리(셸 2.0 S5 — 태스크바 정리 셀과 공용 — 스펙 §3).
    {ChatAction::LayoutSave,  "창 정리해줘",   true},
    {ChatAction::LayoutSave,  "창 정리",       true},
    {ChatAction::Close,       "닫아줘"},
    {ChatAction::Close,       "꺼줘"},
    // [자연어 폭 확장 2026-11-08 — 거실 무PC 축(STT 변형 실체 기반)]
    {ChatAction::Close,       "종료해줘"},   // STT 동의 계열 — 꺼줘/닫아줘의 말투 다양성
    {ChatAction::Close,       "종료"},
    {ChatAction::Focus,       "앞으로 가져와"},
    {ChatAction::Focus,       "앞으로"},
    {ChatAction::Focus,       "포커스"},
    {ChatAction::ListWindows, "창 목록"},
    // #115b T1 — 신설 Launch 트리거 "보여줘"(알림 보여줘 접점 — 알림 별명
    // 1행)의 복합 발화 방어 행: 뒤접미 판정은 중간 어절을 보지 못하므로
    // "창 목록 보여줘"는 그대로 두면 기존 "창 목록" ListWindows의 뜻으로
    // 안 갈리고 Launch(앱어 "목록"→unknown_app)로 새는 원장행(2y-⑩ — 본
    // 행 2개로 봉합 — 1표 1의미 유지 — 같은 ListWindows 지시).
    {ChatAction::ListWindows, "창 목록 보여줘"},
    {ChatAction::ListWindows, "창목록 보여줘"},
    {ChatAction::ListWindows, "창목록"},
    {ChatAction::ListWindows, "뭐 떠 있어"},
    {ChatAction::ListWindows, "뭐 떠"},
    {ChatAction::ListWindows, "뭐떠"},
    {ChatAction::ListWindows, "뭐 띄웠어"},   // STT 동의 계열 — 현장 말투 변형
    // #124 브라우저 구두 v1 (스펙 2026-11-01-voice-service-browser-v1 §5) —
    // 폰 APK BrowserActivity 개봉. **Launch 행들보다 앞 배치** — 접미 판정은
    // 배열 순서로 갈린다("브라우저 열어줘"가 Launch "열어줘" 행에 눌리는 것을
    // 막음 — 2y-⑩ 순서 계약 동형). URL/검색 어휘는 Launch 행의 URL 휴리스틱
    // (아래 Launch case 원문)으로 흡수 — 신규 파서 금지(D1 계약) 원존.
    {ChatAction::AmpkOpen,    "브라우저 열어줘", true},
    {ChatAction::AmpkOpen,    "브라우저 켜줘",   true},
    {ChatAction::Launch,      "열게요"},   // #124 r4b — STT 열음화 흡침(폰 원문
                                           //  "유투브 닷컴을 열게요" — 열어줘 변차)
    {ChatAction::Launch,      "열어줘"},
    // [자연어 폭 확장 2026-11-08 — STT 변형·현장 말투 열] — **긴 트리거 선두
    // 계약(2y-⑩)** : "실행시켜줘"는 "켜줘"의 접미를 공유하므로 "켜줘" 앞에
    // 두지 않으면 "테트리스 실행시켜줘"가 "켜줘"행에 눌려 앱어 "실행시"로
    // 파산(실측 1n-v3 원문).
    {ChatAction::Launch,      "실행시켜줘"},
    {ChatAction::Launch,      "켜줘"},
    {ChatAction::Launch,      "실행해줘"},
    {ChatAction::Launch,      "실행"},
    {ChatAction::Launch,      "띄워줘"},
    {ChatAction::Launch,      "틀어줘"},   // 음악/영상 계열 상용 계열
    {ChatAction::Launch,      "오픈해줘"},
    {ChatAction::Launch,      "열어줄래"}, // STT 열음화 계열("열게요" 계보 연장)
    // #115b T1 신설 어휘 v1.5 (스펙 2026-10-27-voice-vocab-design §1·D1-D3).
    // 재생계 — 도구 접점 = vplayer play_pause(무인자 "{}")라 7행 전부
    // 같은 릴레이 대상이다. **토글 수용 원장행**: "정지(seek stop)" 류
    // 방향 고정 도구는 당초 부재(ClientVPlayerApp OnAgentToolCall —
    // open/play_pause/seek/set_volume/set_av_delay/get_status 6종)하고
    // music의 spatial_stop은 다른 앱 도메인(음역 오유 가능)이라 접점의
    // 정직 채용은 토글 한 형태 — "멈춰줘"가 멈춰 있으면 이어서 재생하고,
    // "재생해줘"가 재생 중이면 멈춘다. 안내문(AppToolGuide)에도 양방향으로
    // 인쇄한다. (v1.6 갱신 — play_stop 도구가 7종째로 신설되어 #115b
    // 원장행 D3 "vplayer 정지 접점 부재"는 해소 — 아래 신설 행.)
    {ChatAction::AppTool,     "멈춰줘",   true, "vplayer", "play_pause"},
    {ChatAction::AppTool,     "멈춰",     true, "vplayer", "play_pause"},
    {ChatAction::AppTool,     "정지해줘", true, "vplayer", "play_pause"},
    {ChatAction::AppTool,     "정지",     true, "vplayer", "play_pause"},
    {ChatAction::AppTool,     "일시정지", true, "vplayer", "play_pause"},
    {ChatAction::AppTool,     "재생해줘", true, "vplayer", "play_pause"},
    {ChatAction::AppTool,     "재생",     true, "vplayer", "play_pause"},
    // 알림 — 도구 접점 = notify **창 open**(launch_app — 기존 Launch 경로
    // 재용·앱 키 = kAliasTable 별명 1행 "알림"→notify). notify의 읽기 도구는
    // 부재(ClientNotifyApp 등록 0 — Subscribe만; publish_event는 서버 쓰기
    // 전용)라 "알림 뭐 왔어"류 읽기 발화 = D3 배제(stub — 2y-⑮ 어설션).
    // #118 T2 신설 어휘(스펙 2026-10-27-window-overlay-design D3) — 창 번호
    // 배지 켬 2행(overlay_numbers 서버 도구 — T1 원존 재용 — 새 도구 0).
    // exact 행 — "번호 보여줘" 류 접사("번호 자주 보여줘")는 Info(D1 무인자
    // 강제 정합). **Launch "보여줘" 행보다 앞 배치** — 뒤접미 판정은 배열
    // 순서로 갈리므로 "번호 보여줘"가 "보여줘"(Launch·비exact)에 눌려 앱어
    // "번호"의 launch로 새는 것을 막는다("창 목록 보여줘" 방어 행 2y-⑩ 동형
    // 순서 계약 — 2y-⑲).
    {ChatAction::OverlayNumbers, "창 번호 보여줘", true},
    {ChatAction::OverlayNumbers, "번호 보여줘",   true},
    {ChatAction::Launch,      "보여줘"},
    // v1.6 신설(vplayer play_stop 7종째 — #115b 원장행 승계): "완전히 정지"
    // = 방향 고정 멈춤(토글 아님). 표 **끝** 배치 — 신설 exact 행이 기존
    // 앞 행("정지해줘"/"정지" 등 접두 공유)의 접미 판정을 건드리지 않는 순서
    // 계약(2y-⑩ 원존). exact 게이트라 "완전히 정지해줘"는 앞 exact 행과
    // 등호가 아니라 여기 도달한다.
    {ChatAction::AppTool,     "완전히 정지해줘", true, "vplayer", "play_stop"},
    // [2026-11-21] 재생목록 이동 — 안드로이드는 플랫폼 재생기로 위임.
    {ChatAction::AppTool,     "다음 영상",  true, "vplayer", "next"},
    {ChatAction::AppTool,     "다음영상",   true, "vplayer", "next"},
    {ChatAction::AppTool,     "이전 영상",  true, "vplayer", "prev"},
    {ChatAction::AppTool,     "이전영상",   true, "vplayer", "prev"},
    // 하루 정리 친구 v1 (스펙 docs/superpowers/specs/2026-11-07-day-summary-
    // friend-design.md — 사용자 백로그 원문): exact 행 — 접사 발화("오늘 정리
    // 좀 해줘") = Info(D1 무인자 강제 정합). **표 끝 배치**(신설 행이 기존 앞
    // 행의 접미 판정을 건드리지 않는 순서 계약 — 2y-⑩ 동형).
    {ChatAction::DaySummary, "오늘 정리해줘", true},
    // [2026-12-10 docs/124] 하루 정리 심화 — 기간 회고/이력. 모두 exact 행
    // (D1 무인자 강제 정합 — "지난 7일 정리 좀" 같은 접사 발화는 Info→LLM).
    // 표 끝 배치(신설 행이 기존 행 접미 판정을 건드리지 않는 2y-⑩ 순서 계약).
    {ChatAction::DaySummaryRange, "지난 7일 정리해줘", true, "", "", 7},
    {ChatAction::DaySummaryRange, "지난 일주일 정리해줘", true, "", "", 7},
    {ChatAction::DaySummaryRange, "이번 주 정리해줘", true, "", "", 7},
    {ChatAction::DaySummaryRange, "지난 30일 정리해줘", true, "", "", 30},
    {ChatAction::DaySummaryRange, "지난 한 달 정리해줘", true, "", "", 30},
    // [2026-12-16 4순위] 기간 어휘 확장 — 14일/2주/3일.
    {ChatAction::DaySummaryRange, "지난 14일 정리해줘", true, "", "", 14},
    {ChatAction::DaySummaryRange, "지난 2주 정리해줘", true, "", "", 14},
    {ChatAction::DaySummaryRange, "지난 3일 정리해줘", true, "", "", 3},
    {ChatAction::DaySummaryHistory, "정리 이력", true},
    {ChatAction::DaySummaryHistory, "요약 이력", true},

};

// ── 앱 별명 표 (라이브러리 appName 규약 인지) ────────────────────────
// 내장 둘의 영문 스폰 키(카탈로그 appName)가 1순위, 한국어 별명이 그 뒤.
// 표 밖 어절은 정리 후 그대로 스폰 키로 통과 — launch_app 존재 검증은
// 서버 몫(JKWindowServer jkapp_<app> 모듈 파일 판정)이므로 라우터는 임의로
// 거르지 않는다(fail-open — 실수 어절도 서버가 unknown_app로 정직 회신).
struct AliasEntry {
    const char* alias;
    const char* appName;
};

constexpr AliasEntry kAliasTable[] = {
    {"minesweeper", "minesweeper"},
    {"지뢰찾기",     "minesweeper"},
    {"tetris",      "tetris"},
    {"테트리스",     "tetris"},
    {"notify",      "notify"},      // #115b T1 — 알림 창 open(launch_app
                                    // 존재 검증은 서버 몫 — fail-open 원존)
    {"알림",        "notify"},
    // T8-런처 폰 실측(2026-11-04 — "터미널 켜줘" unknown_app 원문 — 런처 축의
    // 모듈 키와 어휘의 갭): 런처 그리드의 30셀 모듈 키 중 구두 도메인의
    // 상징 4종을 별명으로 승계한다 — 모듈 자체의 영문 키(terminal·music 등)
    // 은 ExtractAppWord가 통과시킨다(표 밖 fail-open 원존).
    {"터미널",       "terminal"},
    {"음악",         "music"},
    {"설정",         "settings"},
    {"메모",         "notes"},
    // [자연어 폭 확장 2026-11-08 — 앱어 동의 계열] — 브라우저 = Launch
    // 류 동사에 붙으면 AmpkOpen 승천(아래 Launch case 분기 원존),
    // Close 류 동사에 붙으면 AmpkClose 승천 — 단일 별명행으로 양축 흡수.
    {"browser",     "browser"},
    {"브라우저",     "browser"},
    {"메모장",       "notes"},   // STT 공용 호칭("메모" 대등 계열)
    {"노트",         "notes"},
    // [2026-11-16] 트레이 시계 클릭 leg: "시계 켜줘" → clock 앱.
    {"시계",         "clock"},
    // [2026-11-20] 동영상 leg — 폰 실측 "비디오 플레이어 켜줘"가 '플레이어'로
    // 새어 unknown_app. 시청자 어휘 3종을 vplayer로 모은다(안드로이드는 서버가
    // 플랫폼 재생기로 위임).
    {"비디오",       "vplayer"},
    // [2026-11-25 감사] 런처 21앱 구두 진입 — 표 밖 이름은 마지막 어절로 새어
    // unknown_app이 됐다("라이브러리 켜줘"→'라이브러리'는 통과, "에이전트 관리자"
    // →'관리자' 실패). 앱어 계열을 한 번에 채운다.
    {"라이브러리",   "library"},  {"파일",     "files"},
    {"갤러리",       "gallery"},  {"사진",     "gallery"},
    {"스크린샷",     "shot"},     {"캡처",     "snap"},
    {"알림",         "notify"},   {"작업",     "taskmgr"},
    {"아이콘",       "iconedit"}, {"팔레트",   "palette"},
    {"스크립트",     "script"},   {"에이전트", "agentmgr"},
    {"관리자",       "agentmgr"}, {"채팅",     "chat"},
    {"메모",         "notes"},
    {"플레이어",     "vplayer"},
    {"영상",         "vplayer"},
    {"clock",       "clock"},
};

// #124 r4 — 발음→도메인 복원 표 (2026-11-01 폰 실측 원존: "youtube.com 열어줘"
// 가 ko-KR STT로 "유부브닷컴 열게요"류 한글 발음 표기가 되어 저널
// launch_app youtube = unknown_app 5건 원문 — URL 휴리스틱 앞 단계에서 복원).
// 표 밖 = 통과(파서 신설 금지 D1 — 모양 분류 표 1종 연장).
struct PhonemeDom { const char* spoken; const char* url; };
constexpr PhonemeDom kPhonemeDomTable[] = {
    {"유부브닷컴",   "https://www.youtube.com"},
    {"유부브",       "https://www.youtube.com"},
    {"유튜브닷컴",   "https://www.youtube.com"},
    {"유튜브",       "https://www.youtube.com"},
    {"유투브닷컴",   "https://www.youtube.com"},  // r4b — 폰 실측 표기(2026-11-01)
    {"유투브",       "https://www.youtube.com"},  // r4b
    {"유툽",         "https://www.youtube.com"},
    {"네이버닷컴",   "https://www.naver.com"},
    {"네이버",       "https://www.naver.com"},
    {"구글닷컴",     "https://www.google.com"},
    {"구글",         "https://www.google.com"},
    {"쿠팡",         "https://www.coupang.com"},
    {"다음닷컴",     "https://www.daum.net"},
    {"지메일",       "https://mail.google.com"},
};
std::string RestorePhonemeDomain(const std::string& w) {
    for (const PhonemeDom& p : kPhonemeDomTable) {
        if (w == p.spoken) return p.url;
    }
    return "";
}

// r4c — 조사 절단 leg(폰 원문 "유투브 **닷컴을** 열게요" — 앞 어절에 조사
// "을"이 붙어 표 등호 실패): 표 검색 직전에만 말미 조사를 떼고 시도(표 밖
// 어절은 통과 — 원칙 유지).
std::string StripJosa(const std::string& w) {
    static const char* kJosa2[] = {"으로", "에서", "에게", "부터", "까지"};
    static const char* kJosa1[] = {"을", "를", "은", "는", "이", "가",
                                   "와", "과", "의", "도", "만", "에"};
    for (const char* j2 : kJosa2) {
        const std::string p(j2);
        if (w.size() > p.size() &&
            w.compare(w.size() - p.size(), p.size(), p) == 0)
            return w.substr(0, w.size() - p.size());
    }
    for (const char* j1 : kJosa1) {
        const std::string p(j1);
        if (w.size() > p.size() &&
            w.compare(w.size() - p.size(), p.size(), p) == 0)
            return w.substr(0, w.size() - p.size());
    }
    return w;
}

// 앞뒤 공백(공백·탭·개행) 제거 + ASCII 소문화 + **접미 문장부호 절단**(소형
// 배치 4 원장행 — STT 접미 부호: 마침표·느낌표·물음표·쉼표 + 한국어 부호
// 。！？，·). 접미만 — 앞·중간 부호는 무접촉(절단 규약: "정확 매치 어휘의
// 앞부분 절단 금지 — 접미만"). 부호 사이 공백("켜줘. !")도 같은 순환에서
// 흡수한다. 한국어는 소문화 무영향.
std::string NormalizeText(const std::string& raw) {
    std::string s = raw;
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    s = s.substr(b, e - b);
    auto StripSuffix = [&s](const char* suf) {
        const std::string p(suf);
        if (s.size() >= p.size() &&
            s.compare(s.size() - p.size(), p.size(), p) == 0) {
            s.resize(s.size() - p.size());
            return true;
        }
        return false;
    };
    bool stripped = true;
    while (stripped && !s.empty()) {
        stripped = false;
        if (std::isspace(static_cast<unsigned char>(s.back()))) {
            s.pop_back();
            stripped = true;
            continue;
        }
        if (s.back() == '.' || s.back() == '!' || s.back() == '?' ||
            s.back() == ',') {
            s.pop_back();
            stripped = true;
            continue;
        }
        for (const char* p : {"。", "！", "？", "，", "·"}) {
            if (StripSuffix(p)) {
                stripped = true;
                break;
            }
        }
    }
    return s;
}

bool EndsWith(const std::string& s, const char* suffix) {
    const std::string suf(suffix);
    return s.size() >= suf.size() &&
           s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

// ── "창 3"/"3번 창" 화법의 숫자 판정 부품 (#118 T2 — 스펙
//    2026-10-27-window-overlay-design D3) ────────────────────────────────
// 정확매치 어휘 표의 한계(brief 원존): 배지 숫자는 가변이라 표 행이 못 된다
// — 숫자 포함 발화의 즉발은 정규식성. 본 부품 = **순수·결정**(selftest 2y-⑲
// — 스폰 어셜션 0 원존): 정규화 문자열(NormalizeText 통과본 — 무손·소문화)
// 의 숫자 접미/접두 추출만 하고, 다른 판정(사이닝·상한·stub)은 하지 않는다.
// 성립 형 4종(접어체 무공백 붙음을 흡수하기 위한 2종 추가 — ExtractAppWord
// 의 "접어체는 무공백으로 붙어 도는 일이 많다" 원존):
//   "3번 창"·"3번창" (숫자 어절+「번 창」접미)  "창 3"·"창3" (「창」접두+숫자
//   접미). 반환 0 = 화법 아님·"창 0" 포함(배지는 1..N — 0은 지시 불성립 —
//   호출측이 Info stub로 떨어뜨린다 — D1 정합). 상한 99999 — 배지 스냅샷
//   범위 밖 과대 수도의 int 넘침 방지(서버 num 판정이 window_not_found로
//   정직 회신하는 축과 무관한 파서 자기 보호).
int ParseWindowNumberSpeech(const std::string& norm) {
    auto DigitsValue = [](const std::string& t) -> int {
        if (t.empty()) return 0;
        int v = 0;
        for (char c : t) {
            if (c < '0' || c > '9') return 0;
            v = v * 10 + (c - '0');
            if (v > 99999) return 0;
        }
        return v == 0 ? 0 : v;
    };
    const std::string byun_chang = "번 창";
    const std::string byunchang = "번창";
    // 형 A — 「번 창」접미: 접미 앞부분을 떼어 완전숫자 어절만 판정(조사·한글
    // 수사("창 삼") 등은 v1 미구어 — 원장행: 전사 계보의 실관측 EYES 몫).
    for (const std::string& suf : {byun_chang, byunchang}) {
        if (norm.size() > suf.size() &&
            norm.compare(norm.size() - suf.size(), suf.size(), suf) == 0) {
            std::string head = norm.substr(0, norm.size() - suf.size());
            while (!head.empty() &&
                   std::isspace(static_cast<unsigned char>(head.back()))) {
                head.pop_back();
            }
            const int v = DigitsValue(head);
            if (v > 0) return v;
        }
    }
    // 형 B — 「창」접두: 접두 뒤가 (공백 생략 가능) 전부 숫자면 성립.
    const std::string chang = "창";
    if (norm.compare(0, chang.size(), chang) == 0 &&
        norm.size() > chang.size()) {
        size_t b = chang.size();
        while (b < norm.size() &&
               std::isspace(static_cast<unsigned char>(norm[b]))) {
            ++b;
        }
        const int v = DigitsValue(norm.substr(b));
        if (v > 0) return v;
    }
    return 0;
}

// Info 안내문용 트리거 라벨 — 표와 같은 진실원에서 뽑아 인쇄한다.
const char* KindLabel(ChatAction::Kind kind) {
    switch (kind) {
        case ChatAction::Launch:      return "앱 실행";
        case ChatAction::Close:       return "창 닫기";
        case ChatAction::Focus:       return "창 앞으로";
        case ChatAction::ListWindows: return "창 목록";
        case ChatAction::AppTool:     return "재생 조작";
        case ChatAction::OverlayNumbers: return "창 번호 표지";
        case ChatAction::AmpkOpen:    return "브라우저 개봉";  // #124
        case ChatAction::AmpkClose:   return "브라우저 닫기";  // 폰 브라우저 닫기 leg
        case ChatAction::AmpkBack:    return "브라우저 뒤로";  // 네비 체계(스펙 §2)
        case ChatAction::AmpkFwd:     return "브라우저 앞으로";
        case ChatAction::LayoutSave:  return "창 배치 정리";  // 셸 2.0 S5
        case ChatAction::Info:        break;
    }
    return "안내";
}

// AppTool 즉발 안내문 — play_pause는 토글이라 방향을 고정 문장으로 못 쓴다:
// 양방향 표기(재생 중=멈춤·멈춰 있음=이어서 재생)가 정직(표 토글 원장행).
// 그 밖의 도구는 릴레이 대상을 그대로 알린다(차기 도메인 행 안내 계열).
std::string AppToolGuide(const std::string& app, const std::string& toolName) {
    if (toolName == "play_pause") {
        return "'" + app + "' 재생 토글을 보냅니다 — 재생 중이면 멈추고, "
                          "멈춰 있으면 이어서 재생합니다.";
    }
    if (toolName == "play_stop") {
        // 방향 고정 문어(토글 아님 — play_stop 계약): 항상 멈춤 방향.
        return "'" + app + "' 재생을 정지합니다(현재 위치 유지 — "
                          "재개는 '재생해줘').";
    }
    return "'" + app + "' 도구 '" + toolName + "'을(를) 보냅니다.";
}

// 뒤접미 트리거를 걷어낸 앞부분에서 마지막 어절을 추출 → 조사 절단.
// 공백만 남으면 ""(호출측이 Info 분기).
std::string ExtractAppWord(const std::string& text, const char* trigger) {
    std::string s = text.substr(0, text.size() - std::string(trigger).size());
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    if (b >= e) return "";
    // 마지막 어절 — 접어체는 무공백으로 붙어 도는 일이 많지만 어절이 갈리면
    // 가장 뒤 어절 하나가 앱어(스펙 "접어체 앞 어절").
    size_t wordB = e;
    while (wordB > b && !std::isspace(static_cast<unsigned char>(s[wordB - 1]))) --wordB;
    std::string word = s.substr(wordB, e - wordB);
    // 조사 절단 — 발화 "테트리스를 켜줘"의 「를」 같은 것. 남는 어근이 빠지면
    // 조사로 보고 뗀다(어근 통째가 조사인 극단은 앱어 보존 — 절단 금지).
    static constexpr const char* kParticles[] = {
        "을", "를", "은", "는", "이", "가",
    };
    for (const char* p : kParticles) {
        if (EndsWith(word, p)) {
            std::string stem = word.substr(0, word.size() - std::string(p).size());
            if (!stem.empty()) return stem;
        }
    }
    return word;
}

// 별명 해소 — 표 밖은 통과(fail-open, 위 표 주석). 정규화가 이미 적용된
// 어절이므로 영문 키는 대소문자 무시로 맞는다.
std::string ResolveAppName(const std::string& word) {
    for (const AliasEntry& a : kAliasTable) {
        if (word == a.alias) return a.appName;
    }
    return word;
}

// 별명 우선 앱어 판정 — 트리거 앞부분의 공백을 모두 지운 뒤 별명 표의
// 별명으로 끝나면(조사 1개 허용, 가장 긴 별명 우선) 그 별명을 앱어로 쓴다.
// Whisper가 "지뢰 찾기"로 띄어 쓰거나 "그거"처럼 하지 않은 말을 앞에 붙여도
// 별명으로 잡힌다(2026-11-01 폰 실측: "그거 지뢰 찾기 켜줘" → 마지막 어절
// '찾기'로 Launch 오류). 미명중 = "" → 호출측이 종전 ExtractAppWord 경로.
std::string ExtractAliasWord(const std::string& text, const char* trigger) {
    const std::string head =
        text.substr(0, text.size() - std::string(trigger).size());
    std::string compact;
    for (char c : head) {
        if (!std::isspace(static_cast<unsigned char>(c))) compact += c;
    }
    auto longestAlias = [](const std::string& s) -> std::string {
        std::string best;
        for (const AliasEntry& a : kAliasTable) {
            const std::string alias(a.alias);
            if (alias.size() > best.size() && EndsWith(s, a.alias)) best = alias;
        }
        return best;
    };
    std::string w = longestAlias(compact);
    if (!w.empty()) return w;
    for (const char* p : {"을", "를", "은", "는", "이", "가"}) {
        if (EndsWith(compact, p)) {
            w = longestAlias(compact.substr(0, compact.size() - std::string(p).size()));
            if (!w.empty()) return w;
        }
    }
    return "";
}

// 앱어 = 별명 우선(위), 별명 밖은 종전 마지막 어절(표 밖 앱 fail-open 원존).
std::string ExtractTargetWord(const std::string& text, const char* trigger) {
    const std::string alias = ExtractAliasWord(text, trigger);
    return alias.empty() ? ExtractAppWord(text, trigger) : alias;
}

std::string InfoGuide() {
    std::string s = "인식하지 못했습니다. 채팅에서 쓸 수 있는 명령:\n";
    // 표 순회 — 접두 공유로 인한 중복 트리거(긴/짧은 형)은 첫 등장만 인쇄.
    for (const RouteEntry& e : kRouteTable) {
        const std::string line = std::string("  '") + e.trigger + "' — " +
                                 KindLabel(e.kind) + "\n";
        if (s.find(line) != std::string::npos) continue;
        s += line;
    }
    s += "예: '지뢰찾기 켜줘', '멈춰줘', '알림 보여줘', '창 목록', "
         "'창 번호 보여줘', '창 3'";
    return s;
}

// ── 근사 매칭(fuzzy) 단계 (2026-11-01 — 사용자 승인) ─────────────────
// 음성 전사가 등록 명령과 조금만 어긋나도("지뢰찾기 교조"·"멈처줘") 정확
// 매칭이 파산해 LLM(폰 실측 2~7s·가끔 10s+)으로 넘어가던 원장행의 수형.
// 정확 매칭·창 번호 화법이 모두 실패(Info)한 뒤에만 개입한다 — 정확 경로
// 무변경 계약.
//
// 후보 = 표에서 생성(어휘 2본 금지 — 표 1행 추가가 후보도 늘린다):
//   (a) kAliasTable **한글 별명**(비ASCII 시작) × kRouteTable 비exact
//       Launch·Close 트리거 → "별명 트리거"
//   (b) kRouteTable exact 행 트리거 단독(AppTool·OverlayNumbers…)
//   (c) kRouteTable ListWindows 트리거 단독
//
// 비교 = 공백 제거 → 한글 음절(U+AC00–U+D7A3)을 초성/중성/종성 자모로 분해
// (종성 없음 = 기호 없음 — 있음/없음 차이는 삽입·삭제 1). 비한글 문자는 그
// 코드포인트 1기호. 자음은 초성·종성 공용 기호(호환 자모 U+3131..)로 둔다.
// 가중 편집거리: 삽입/삭제 1 · 치환 1 · 비슷한 소리 치환 0.5:
//   자음 그룹 {ㄱ,ㅋ,ㄲ} {ㄷ,ㅌ,ㄸ} {ㅂ,ㅍ,ㅃ} {ㅈ,ㅊ,ㅉ} {ㅅ,ㅆ} — 그룹 내 0.5
//   모음 = (활음, 기본모음) 쌍 — 활음 다르면 +0.5, 기본모음 다르면 +0.5
//   (모음↔모음 치환은 0.5 또는 1). 표(발음 기준 — 합성 기준 아님):
//     ㅏ(-,a) ㅐ(-,ae) ㅑ(y,a) ㅒ(y,ae) ㅓ(-,eo) ㅔ(-,e) ㅕ(y,eo) ㅖ(y,e)
//     ㅗ(-,o) ㅘ(w,a) ㅙ(w,ae) ㅚ(w,e) ㅛ(y,o) ㅜ(-,u) ㅝ(w,eo) ㅞ(w,e)
//     ㅟ(w,i) ㅠ(y,u) ㅡ(-,eu) ㅢ(ɰ,i) ㅣ(-,i)
//   ㅚ = [we](표준발음법 제4항 붙임 허용음) 채택 → ㅚ≡ㅞ 비용 0(현대 서울
//   발화의 동음 — 전사가 둘을 가르지 못한다). ㅐ↔ㅔ = 기본모음만 달라 0.5.
//   자음↔모음 치환 = 1.
//
// 채택: 최소 비용 ≤ 0.25 × 후보 자모 수 **그리고** 다른 의미 묶음 최선과의
// 차 ≥ 0.5. 의미 묶음 = 후보 문장을 정확 경로로 태운 결과(kind·app·tool)
// — "지뢰찾기 켜줘"/"지뢰찾기 열어줘"는 같은 Launch minesweeper라 경쟁 아님.
// 채택 시 후보 문장을 **정확 경로(RouteExact)**로 다시 태운다 — 근사 단계를
// 다시 부르지 않는 함수라 재귀 깊이 1 고정(무한 재귀 구조적 불가).

std::u32string DecodeUtf8(const std::string& s) {
    std::u32string out;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        char32_t cp = 0;
        size_t n = 0;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c >> 5) == 0x6) { cp = c & 0x1F; n = 2; }
        else if ((c >> 4) == 0xE) { cp = c & 0x0F; n = 3; }
        else if ((c >> 3) == 0x1E) { cp = c & 0x07; n = 4; }
        else { out.push_back(0xFFFD); ++i; continue; }
        if (i + n > s.size()) { out.push_back(0xFFFD); break; }
        bool bad = false;
        for (size_t k = 1; k < n; ++k) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc >> 6) != 0x2) { bad = true; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (bad) { out.push_back(0xFFFD); ++i; continue; }
        out.push_back(cp);
        i += n;
    }
    return out;
}

// 초성 19 / 종성 27 → 호환 자모 코드포인트(초성·종성 공용 기호).
constexpr char32_t kChoJamo[19] = {
    0x3131, 0x3132, 0x3134, 0x3137, 0x3138, 0x3139, 0x3141, 0x3142, 0x3143,
    0x3145, 0x3146, 0x3147, 0x3148, 0x3149, 0x314A, 0x314B, 0x314C, 0x314D,
    0x314E,
};
constexpr char32_t kJongJamo[28] = {
    0,      0x3131, 0x3132, 0x3133, 0x3134, 0x3135, 0x3136, 0x3137, 0x3139,
    0x313A, 0x313B, 0x313C, 0x313D, 0x313E, 0x313F, 0x3140, 0x3141, 0x3142,
    0x3144, 0x3145, 0x3146, 0x3147, 0x3148, 0x314A, 0x314B, 0x314C, 0x314D,
    0x314E,
};

// 공백 제거 + 음절 분해. 중성 = 호환 자모 U+314F + 중성 인덱스(연속 배치).
std::u32string ToJamo(const std::string& text) {
    std::u32string out;
    for (char32_t cp : DecodeUtf8(text)) {
        if (cp == U' ' || cp == U'\t' || cp == U'\r' || cp == U'\n') continue;
        if (cp >= 0xAC00 && cp <= 0xD7A3) {
            const unsigned idx = static_cast<unsigned>(cp - 0xAC00);
            out.push_back(kChoJamo[idx / 588]);
            out.push_back(static_cast<char32_t>(0x314F + (idx % 588) / 28));
            if (idx % 28) out.push_back(kJongJamo[idx % 28]);
        } else {
            out.push_back(cp);
        }
    }
    return out;
}

bool IsVowelJamo(char32_t c) { return c >= 0x314F && c <= 0x3163; }

// 모음 (활음, 기본모음) — 위 표 원문. 활음: 0 없음·1 y·2 w·3 ɰ.
// 기본모음: 0 a·1 ae·2 eo·3 e·4 o·5 u·6 eu·7 i.
struct VowelParts { int glide; int base; };
constexpr VowelParts kVowelParts[21] = {
    {0, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 2}, {0, 3}, {1, 2}, {1, 3},  // ㅏㅐㅑㅒㅓㅔㅕㅖ
    {0, 4}, {2, 0}, {2, 1}, {2, 3}, {1, 4}, {0, 5}, {2, 2}, {2, 3},  // ㅗㅘㅙㅚㅛㅜㅝㅞ
    {2, 7}, {1, 5}, {0, 6}, {3, 7}, {0, 7},                          // ㅟㅠㅡㅢㅣ
};

int ConsonantGroup(char32_t c) {
    switch (c) {
        case 0x3131: case 0x314B: case 0x3132: return 1;  // ㄱㅋㄲ
        case 0x3137: case 0x314C: case 0x3138: return 2;  // ㄷㅌㄸ
        case 0x3142: case 0x314D: case 0x3143: return 3;  // ㅂㅍㅃ
        case 0x3148: case 0x314A: case 0x3149: return 4;  // ㅈㅊㅉ
        case 0x3145: case 0x3146: return 5;               // ㅅㅆ
        default: return 0;
    }
}

double SubCost(char32_t a, char32_t b) {
    if (a == b) return 0.0;
    if (IsVowelJamo(a) && IsVowelJamo(b)) {
        const VowelParts& va = kVowelParts[a - 0x314F];
        const VowelParts& vb = kVowelParts[b - 0x314F];
        return (va.glide != vb.glide ? 0.5 : 0.0) +
               (va.base != vb.base ? 0.5 : 0.0);
    }
    const int ga = ConsonantGroup(a);
    if (ga != 0 && ga == ConsonantGroup(b)) return 0.5;
    return 1.0;
}

double JamoDistance(const std::u32string& a, const std::u32string& b) {
    std::vector<double> prev(b.size() + 1), cur(b.size() + 1);
    for (size_t j = 0; j <= b.size(); ++j) prev[j] = static_cast<double>(j);
    for (size_t i = 1; i <= a.size(); ++i) {
        cur[0] = static_cast<double>(i);
        for (size_t j = 1; j <= b.size(); ++j) {
            cur[j] = std::min({prev[j] + 1.0, cur[j - 1] + 1.0,
                               prev[j - 1] + SubCost(a[i - 1], b[j - 1])});
        }
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

std::vector<std::string> FuzzyCandidates() {
    std::vector<std::string> c;
    for (const AliasEntry& a : kAliasTable) {
        if (static_cast<unsigned char>(a.alias[0]) < 0x80) continue;  // 한글 별명만
        for (const RouteEntry& e : kRouteTable) {
            if (e.exact) continue;
            if (e.kind != ChatAction::Launch && e.kind != ChatAction::Close) continue;
            c.push_back(std::string(a.alias) + " " + e.trigger);
        }
    }
    for (const RouteEntry& e : kRouteTable) {
        if (e.exact || e.kind == ChatAction::ListWindows) c.push_back(e.trigger);
    }
    return c;
}

std::string RouteExact(const std::string& text, ChatAction& out);

// 근사 판정 본체 — 순수. 결과는 ChatFuzzyInspect(헤더 — 셀프테스트·진단)와
// ChatRouterRoute가 같이 먹는다.
ChatFuzzyProbe FuzzyProbe(const std::string& text) {
    ChatFuzzyProbe p;
    const std::u32string src = ToJamo(NormalizeText(text));
    if (src.empty()) return p;
    struct Group { std::string key; std::string sentence; double cost; size_t len; };
    std::vector<Group> groups;  // 의미 묶음별 최선
    for (const std::string& cand : FuzzyCandidates()) {
        ChatAction a;
        (void)RouteExact(cand, a);
        if (a.kind == ChatAction::Info) continue;  // 표 결함 방어(성립 안 하는 후보)
        const std::string key = std::to_string(static_cast<int>(a.kind)) + "|" +
                                a.app + "|" + a.tool;
        const std::u32string cj = ToJamo(cand);
        const double cost = JamoDistance(src, cj);
        bool found = false;
        for (Group& g : groups) {
            if (g.key != key) continue;
            found = true;
            if (cost < g.cost) { g.cost = cost; g.sentence = cand; g.len = cj.size(); }
        }
        if (!found) groups.push_back({key, cand, cost, cj.size()});
    }
    const Group* best = nullptr;
    const Group* second = nullptr;
    for (const Group& g : groups) {
        if (!best || g.cost < best->cost) { second = best; best = &g; }
        else if (!second || g.cost < second->cost) { second = &g; }
    }
    if (!best) return p;
    p.best = best->sentence;
    p.bestCost = best->cost;
    p.bestLen = static_cast<int>(best->len);
    if (second) { p.second = second->sentence; p.secondCost = second->cost; }
    p.accepted = best->cost <= 0.25 * static_cast<double>(best->len) &&
                 (!second || second->cost - best->cost >= 0.5);
    return p;
}

} // namespace

double ChatFuzzyCost(const std::string& a, const std::string& b) {
    return JamoDistance(ToJamo(a), ToJamo(b));
}

ChatFuzzyProbe ChatFuzzyInspect(const std::string& text) {
    return FuzzyProbe(text);
}

std::string ChatRouterRoute(const std::string& text, ChatAction& out) {
    const std::string guide = RouteExact(text, out);
    if (out.kind != ChatAction::Info) return guide;  // 정확 경로 명중 — 무변경
    const ChatFuzzyProbe p = FuzzyProbe(text);
    if (!p.accepted) return guide;                   // 종전대로 Info(→LLM)
    ChatAction fa;
    const std::string fg = RouteExact(p.best, fa);   // 재귀 깊이 1 — 근사 무개입
    if (fa.kind == ChatAction::Info) return guide;
    out = fa;
    return "'" + p.best + "'(으)로 알아들었습니다 — " + fg;
}

namespace {

std::string RouteExact(const std::string& text, ChatAction& out) {
    out.kind = ChatAction::Info;  // fail-closed — 지시는 명중 시에만 채운다
    out.app.clear();
    out.winNum = 0;   // #118 T2 — 번호 화법도 명중 시에만(fail-closed 동형)
    out.days = 1;     // docs/124 — 기간 회고 명중 시에만 채운다

    const std::string norm = NormalizeText(text);

    const RouteEntry* hit = nullptr;
    for (const RouteEntry& e : kRouteTable) {
        if (!EndsWith(norm, e.trigger)) continue;
        // D1 무인자 강제 — exact 행은 발화 전체 등호만 성립. 불성립은 이 행을
        // 건너뛴다(continue) — 정지 접두 공유 행("일시정지"↔"정지")도 표
        // 순서로 갈림이 유지된다.
        if (e.exact && norm != std::string(e.trigger)) continue;
        hit = &e;
        break;  // 배열 순서 = 판정 순서(긴 트리거 우선 — 표 주석)
    }
    if (!hit) {
        // #118 T2 (스펙 D3) — 숫자 화법("창 3"·"3번 창")의 즉발: 표 행이
        // 될 수 없는 가변 숫자 발화의 결정 부품(위 ParseWindowNumberSpeech
        // — 순수). 0 = 화법 아님·"창 0" — Info stub 정직 유지(D1 정합).
        const int num = ParseWindowNumberSpeech(norm);
        if (num > 0) {
            out.kind = ChatAction::Focus;
            out.winNum = num;
            return std::to_string(num) + "번 창을 앞으로 가져옵니다." +
                   " (배지 숫자 — '창 번호 보여줘'로 번호를 확인할 수 있습니다)";
        }
        return InfoGuide();
    }

    switch (hit->kind) {
        case ChatAction::Launch: {
            const std::string word = ExtractTargetWord(norm, hit->trigger);
            if (word.empty()) return InfoGuide();  // 앱어 부재 — 지시 불성립
            // #124 URL 휴리스틱 — 앱어가 URL 모양(점 포함·http 접두)이면 폰
            // 브라우저 개봉(AmpkOpen)으로 승천 — desktop launch_app
            // unknown_app 오류 대신 웹 개봉. 모양 분류 1종 휴리스틱뿐 —
            // 파서 신설 금지(D1 원존) 준수.
            // r4 — 앞서 발음 복원 표(kPhonemeDomTable — 유부브닷컴 류 한글
            // 발음 표기 복원)로 URL 모양을 만들어 준다.
            // r4b — **띄어쓰기 흩친 도메인**("유투브 닷컴" — 폰 원문 2026-11-
            // 01): 마지막 어절만("닷컴")이 아니라 트리거 앞 전체 어절의 공백을
            // 떼어 합쳐 복원 표 재시도 — 표 결합형 3중 흩침 수형.
            // r4c — 조사 절단(StripJosa — "닷컴을"류 앞 조사)도 표 검색 직전
            // 에만 시도.
            std::string restored = RestorePhonemeDomain(StripJosa(word));
            if (restored.empty()) {
                std::string joined;
                if (norm.size() >= std::string(hit->trigger).size()) {
                    const std::string trg(hit->trigger);
                    if (norm.compare(norm.size() - trg.size(), trg.size(), trg) == 0) {
                        const std::string pre = norm.substr(
                            0, norm.size() - trg.size());
                        for (char c : pre)
                            if (!std::isspace(static_cast<unsigned char>(c)))
                                joined += c;
                        restored = RestorePhonemeDomain(StripJosa(joined));
                    }
                }
            }
            const std::string urlWord = !restored.empty() ? restored : word;
            if (urlWord.find('.') != std::string::npos ||
                urlWord.rfind("http", 0) == 0) {
                out.kind = ChatAction::AmpkOpen;
                out.app = urlWord;
                return !restored.empty()
                    ? "'" + word + "' 를 브라우저로 엽니다 (발음 복원: " +
                          urlWord + ")"
                    : "'" + word + "' 를 브라우저로 엽니다.";
            }
            // [브라우저 개봉 폭 확장 2026-11-08] — 별명표 해소 app=browser =
            // AmpkOpen(개봉 exact 행과 1표 1의미 — jkweb 훅 경유 — 빈 app =
            // 마지막 주소 계약 승계).
            if (ResolveAppName(word) == "browser") {
                out.kind = ChatAction::AmpkOpen;
                out.app.clear();
                return "'" + word + "' 를 브라우저로 엽니다.";
            }
            out.kind = ChatAction::Launch;
            out.app = ResolveAppName(word);
            return "'" + word + "' 앱을 실행합니다.";
        }
        case ChatAction::AmpkBack:
            // 네비 뒤(스펙 §2) — 브라우저 웹 히스토리 뒤로(브로드캐스트 leg).
            out.kind = ChatAction::AmpkBack;
            return "브라우저에서 뒤로 갑니다.";
        case ChatAction::AmpkFwd:
            // 네비 앞(스펙 §2) — BACK 동형 봉입.
            out.kind = ChatAction::AmpkFwd;
            return "브라우저에서 앞으로 갑니다.";
        case ChatAction::LayoutSave:
            // 레이아웃 정리(셸 2.0 S5) — save_layout 서버 도구 위임(jkweb
            // SendServerQuery 경로 — 기존 도구 재용·새 도구 0 계약).
            out.kind = ChatAction::LayoutSave;
            return "창 배치를 정리해 저장합니다.";
        case ChatAction::AmpkClose:
            // 폰 브라우저 닫기(사용자 실측 2026-11-07 원존) — 브라우저를
            // **닫는다**(개봉 AmpkOpen 동형 — 창 서버 도구 미경유 — jkweb 소관).
            // 바탕화면 어휘 행은 회신 = 복귀 문어(브라우저는 이미 닫힘 계약).
            out.kind = ChatAction::AmpkClose;
            if (norm == "바탕화면으로" || norm == "바탕화면 돌아가"
                || norm == "바탕화면 가줘")
                return "화면을 바탕화면으로 돌립니다.";
            return "브라우저 창을 닫습니다.";
        case ChatAction::Close: {
            // [2026-11-15 사용자 실측 "열려있는 창 다 닫아줘" 미동작] 수량
            // 한정어(다/모두/전부)가 있으면 전체 닫기 — 종전에는 "다"가 대상
            // 단어로 오인돼 1창 닫기(또는 허무 앱명)로 샜다.
            const bool allWindows =
                norm.find("다 닫") != std::string::npos ||
                norm.find("모두 닫") != std::string::npos ||
                norm.find("전부 닫") != std::string::npos ||
                norm.find("창 다") != std::string::npos ||
                norm.find("다 종료") != std::string::npos ||
                norm.find("모두 종료") != std::string::npos ||
                norm.find("전부 종료") != std::string::npos;
            if (allWindows) {
                out.kind = ChatAction::CloseAll;
                out.app.clear();
                return "모든 창을 닫습니다.";
            }
            const std::string word = ExtractTargetWord(norm, hit->trigger);
            out.kind = ChatAction::Close;
            if (!word.empty()) {
                out.app = ResolveAppName(word);
                // [브라우저 닫기 폭 확장 2026-11-08] — 브라우저를 닫는 모든
                // 동사("종료해줘" 등) = AmpkClose 승천(단일 별명행으로 양축 —
                // exact 행 계약과 1표 1의미). 브라우저는 창 서버 도구 밖.
                if (out.app == "browser") {
                    out.kind = ChatAction::AmpkClose;
                    out.app.clear();
                    return "브라우저 창을 닫습니다.";
                }
                return "'" + word + "' 창을 닫습니다.";
            }
            return "포커스 창을 닫습니다.";  // app="" — 서버 포커스 창 판정 위임
        }
        case ChatAction::Focus:
            out.kind = ChatAction::Focus;
            return "포커스 창을 앞으로 가져옵니다.";
        case ChatAction::ListWindows:
            out.kind = ChatAction::ListWindows;
            return "떠 있는 창 목록을 불러옵니다.";
        case ChatAction::AppTool:
            out.kind = ChatAction::AppTool;
            out.app = hit->toolApp;
            out.tool = hit->toolName;
            return AppToolGuide(hit->toolApp, hit->toolName);
        case ChatAction::OverlayNumbers:
            // #118 T2 (스펙 D3) — 창 번호 배지 켬. off 어휘는 v1 생략(D3
            // 원존 — 10분 자동 소멸이 끔을 대신한다) — 문어에 그 사실을
            // 정직 표기(가짜 확인문·소멸 시점 미표기 방지).
            out.kind = ChatAction::OverlayNumbers;
            return "떠 있는 창의 제목줄에 번호를 표시합니다(10분 뒤 자동으로 "
                   "사라집니다 — '창 3'처럼 번호로 창을 부를 수 있습니다).";
        case ChatAction::AmpkOpen:
            // #124 — 폰 APK 브라우저 개봉. app이 비면 마지막 주소 그대로·
            // 채워지면 URL 개봉(URL은 Launch URL 휴리스틱 leg에서 세팅).
            // 스폰 leg는 jkweb 소관(Termux am start — 창 서버 도구 미경유).
            out.kind = ChatAction::AmpkOpen;
            out.app.clear();
            return "브라우저 창을 엽니다.";
        case ChatAction::DaySummary:
            // 하루 정리 친구 v1 (스펙 2026-11-07-day-summary-friend-design —
            // 사용자 백로그 원문 소비 계약): 지시 확정 문어 — jkweb의
            // DaySummary leg가 이 kind를 보고 회고 턴을 굴린다(§3).
            out.kind = ChatAction::DaySummary;
            return "오늘의 활동을 정리해 드립니다.";
        case ChatAction::DaySummaryRange:
            // docs/124 — 기간 회고. 기간 값은 표 행 days(명중 행에서만).
            out.kind = ChatAction::DaySummaryRange;
            out.days = (hit->days > 0) ? hit->days : 7;
            return "지난 " + std::to_string(out.days) +
                   "일간의 활동을 정리해 드립니다.";
        case ChatAction::DaySummaryHistory:
            // docs/124 — 저장된 하루 정리 열람(LLM 왕복 0).
            out.kind = ChatAction::DaySummaryHistory;
            return "저장된 정리를 보여 드립니다.";
        case ChatAction::Info:
            break;
    }
    return InfoGuide();  // 도달 없음 — Info도 지시 없음 정합
}

} // namespace

// #124 r6 — 발음 복원 표의 공개 창(LLM 파서·jkweb 공용): 복원 표+조사 절단은
// 라우터 내부 단일 진실원(kPhonemeDomTable)에서 뽑는다(어휘 2본 금지 계약과
// 동형 — 표 확장이 이 창 사용측 전부에 자동 승계).
std::string ChatRestorePhonemeUrl(const std::string& raw) {
    return RestorePhonemeDomain(StripJosa(raw));
}

// ── 자연어 승격 배선 본체 (스펙 2026-10-08-chat-llm-promotion 설계 결정 3·4
// — T4). 라우터와 같은 파일에 두는 계약 사정: kRouteTable/kAliasTable이 이
// 파일의 static 배열 단일 진실원이고, LLM 프롬프트의 트리거 표·앱 키 표는
// 그 표를 **다시 적지 않고** 여기서 직접 조립해야 어휘 확장(표 1행 추가)이
// 승격 프롬프트에도 자동 승계된다(어휘 2본 금지 계약의 LLM 판 확장).
namespace {

std::string TrimWsp(const std::string& raw) {
    static const char* kSpace = " \t\r\n";
    const size_t b = raw.find_first_not_of(kSpace);
    if (b == std::string::npos) return "";
    return raw.substr(b, raw.find_last_not_of(kSpace) - b + 1);
}

// 행동 JSON 스키마 한 줄 — ChatAction 4종(+talk)의 LLM 표면. kind 순서는
// 라우터 열거 순서(Launch/Close/Focus/ListWindows) 승계, talk는 행동 없는
// 정보성 응답(스펙 결정 4 "정보성 응답에는 모델 텍스트를 안내문으로 회신").
//
// **무따옴표·무파이프 계약(실측 원장 — probe_promote_turn ollama leg 영수증)**:
// 본문에 문자 그대로의 " 와 | 를 금한다. ollama leg는 프롬프트가 ollama의
// 재인용 층(JKLlmEngine 원장 — BuildEngineCmd "settings는 ollama leg에서
// ollama의 재인용 층을 한 번 더 통과")을 지나 claude.cmd 사슬로 도달하는데,
// 재인용이 컨텐츠 따옴표를 \" 로 다시 세우면 그 아래 cmd가 지역을 일찍 닫아
// JSON 필드값 launch|close|... 의 | 를 살아있는 파이프로 만든다(실측: cmd가
// 'close'은(는) ... 인식할 수 없습니다 — launch| 로 절단된 우측 조각이 별행
// 개통, exit 255 — claude leg 직행은 지역이 유지되어 통과). 본문에 " · | 가
// 없으면 ShellDqEscape가 무동작이고 모든 층이 인용 지역을 유지해 원문 도달.
// 모델의 **출력** JSON은 인용을 갖는 것이 맞다(파서 검증 대상 — 이 계약은
// 프롬프트 **입력** 본문만 규제한다).
std::string ActionSchemaLine() {
    return "[ 행동 JSON 양식(예시 꼴, 표준 JSON으로 필드명과 값을 큰따옴표로 "
           "감싸라) ] { action: launch / close / focus / list / browser / "
           "btype / talk,  app: 앱 영문 키(앱 조작)·웹사이트 주소(브라우저)·"
           "미사용(btype),  text: 보여줄 한국어 안내문(입력 지시 btype에서는 "
           "입력할 글자 ) }";
    // #124 r6 — browser 확장·#124 2단계(r9) — btype 확장(페이지 입력창 채움
    // +엔터 — LLM이 text에 입력할 글자를 넣어 보낸다). 스키마 확장 류는
    // 갱신행 승계 원존.
}

// 승격 프롬프트 본문 — 프리앰블 불포함(엔진 계약 소관 — 헤더 주석).
//
// **단일 행 계약(실측 원장 — T4 1차 배선 프루프)**: 본문에 실개행("\n" 바이트)
// 을 넣으면 win32 leg(cmd.exe /c 접두 — JKLlmEngine.cpp LlmTurnThread)에서
// cmd가 개행을 명령 분리로 먹어 claude가 아무 것도 받지 못하고(실측: stdout
// 0B·deltas 0B·sawResult=0·ok=1의 공회전 왕복 — probe_promote_turn 영수증)
// 파싱이 폴백한다. 엔진 프리앰블(kLlmTurnPreamble)이 개행 없는 단일 행인 것이
// 그 함정의 선례다 — posix(sh 이중 따옴표 안 개행 합법)는 무관하지만 양축이
// 한 조립식을 먹으므로 본문도 개행 없이 세미콜론 구분으로 맞춘다. 캔 모델의
// 프롬프트는 행구분 없이도 읽는다(트리거 표는 '·' 구분 인쇄). " · | 금지
// 계약은 위 ActionSchemaLine 원장(ollama leg 재인용 층 실측) — 본문 전체가
// 그 같은 규제를 먹는다(모든 인용 지역을 유지해 3 파서 원문 도달).
std::string ComposeChatLlmPrompt(const std::string& text) {
    std::string s =
        "[행동 JSON 요구] 아래 발화를 데스크톱 행동으로 해석해 행동 JSON "
        "한 줄만 출력한다. JSON 앞뒤로 어떤 글도 덧붙이지 않는다(마크다운 "
        "코드펜스도 금지). "
        "양식: " + ActionSchemaLine() + ". "
        "행동 뜻: launch=앱을 띄운다, close=창을 닫는다(app을 비우면 포커스 "
        "창), focus=창을 앞으로 가져온다, list=떠 있는 창 목록을 조회한다, "
        "browser=앱이 아닌 웹사이트를 폰 브라우저로 개봉한다(app에 사이트 "
        "주소를 적는다 — 유부브닷컴 유투브 네이버 같은 발음 표기는 "
        "www.youtube.com www.naver.com 식 표준 주소로 바꿔 app에 적는다). "
        "사이트 지정 검색(예 네이버에서 내일 날씨 검색해줘 류)도 browser로 "
        "해석한다 — app에 그 사이트 검색 주소를 만들어 적는다: 네이버는 "
        "search.naver.com/search.naver?query=검색어 유튜브는 "
        "youtube.com/results?search_query=검색어 구글은 "
        "google.com/search?q=검색어 지정없는 검색은 google.com/search?q=. "
        "검색창에 글을 직접 넣는 지시(예 이 검색창에 ○○ 입력해줘 꼴)는 btype "
        "으로 해석한다 — text에 입력할 글자를 넣어 보낸다(app은 비운다). "
        "talk=행동이 필요하지 않은 대답(text의 문장만 회신한다). ";
    // 트리거 표 — kRouteTable 순회(InfoGuide의 표 재인쇄 선례: 진실원에서
    // 뽑아 인쇄한다). 긴/짧은 형 중복은 같은 kind가 인접하므로 첫 등장만.
    std::string triggers;
    for (const RouteEntry& e : kRouteTable) {
        const std::string line = std::string(e.trigger) + "·" +
                                 KindLabel(e.kind) + "/";
        if (triggers.find(line) != std::string::npos) continue;
        triggers += line;
    }
    s += "트리거 예시(이 정확한 꼴은 이미 즉발 처리되니 참고만): " + triggers;
    // 앱 별명 표 — 한국어 별명 → 카탈로그 appName 규약의 LLM 판 재인쇄.
    std::string apps;
    for (const AliasEntry& a : kAliasTable) {
        apps += std::string(a.appName) + "(" + a.alias + ") ";
    }
    s += "앱 키(별명): " + apps;
    s += "표 밖의 앱 요청도 app에 영문 이름을 적어 launch로 보낸다 — 창 서버가 "
         "존재를 검증해 정직 회신하므로 없는 앱은 만들어 달라는 안내를 text에 "
         "쓴다. 행동 지시가 아닌 일반 질문·대화는 talk로 답한다. ";
    s += "[발화] " + text;
    return s;
}

// LLM 파싱 실패 시의 안내문 원천 — 승격 폴백 계약이 "기존 라우터 guide 원문
// 그대로"라 ChatRouteTurn이 이 함수를 재부를 일은 없다. 이 헬퍼는 파서
// 성공인데 모델이 text를 비워둔 경우(드묾)에만 지시 종류별 기본 문구를
// 만든다 — ChatRouterRoute의 지시별 문구와 같은 어조(복제 주석: 어휘 표와
// 무관한 지시 응답 문구라 표 확장에 연동되지 않는다).
std::string DefaultActionGuide(const ChatAction& a) {
    switch (a.kind) {
        case ChatAction::Launch:
            return "'" + a.app + "' 앱을 실행합니다.";
        case ChatAction::Close:
            return a.app.empty() ? std::string("포커스 창을 닫습니다.")
                                 : "'" + a.app + "' 창을 닫습니다.";
        case ChatAction::AmpkClose:
            // 폰 브라우저 닫기 — 즉발 경로 전용(AmpkOpen 동형 원존 — LLM
            // 스키마 밖 action=방어 사례뿐).
            return "브라우저 창을 닫습니다.";
        case ChatAction::AmpkBack:
            return "브라우저에서 뒤로 갑니다.";
        case ChatAction::AmpkFwd:
            return "브라우저에서 앞으로 갑니다.";
        case ChatAction::LayoutSave:
            return "창 배치를 정리해 저장합니다.";
        case ChatAction::Focus:
            // #118 T2 — 번호 화법의 LLM 판 폴백 문어(파서 성공+빈 text의
            // 방어 사례 — winNum은 즉발 경로만 채운다 — 스키마 4종+talk 원존).
            return a.winNum > 0
                       ? std::to_string(a.winNum) +
                             "번 창을 앞으로 가져옵니다."
                       : std::string("포커스 창을 앞으로 가져옵니다.");
        case ChatAction::ListWindows:
            return "떠 있는 창 목록을 불러옵니다.";
        case ChatAction::OverlayNumbers:
            return "떠 있는 창에 번호를 표시합니다.";
        case ChatAction::AppTool:
            return AppToolGuide(a.app, a.tool);  // LLM은 app_tool을 못 낸다(스키마
                                                 // 4종+talk) — 방어 사례만
        case ChatAction::AmpkOpen:
            // #124 — 브라우저 구두 v1은 즉발 경로 전용(LLM 스키마 4종+talk
            // 원존 유지 — 스키마 밖 action=정직 폴백(858) 계약) — 이 곳 도달은
            // 방어 사례뿐.
            return "브라우저 창을 엽니다.";
        case ChatAction::Info:
            break;
    }
    return "요청을 처리했습니다.";
}

} // namespace

// NR4-1 (T4 fix r1) — 파일 부재=미구성: engine 값만 보면 구조 기본값
// ("ollama")의 우연 일치를 실제 구성으로 쳐주는 오류가 됐다(컨트롤러 룰링 —
// 승격은 opt-in 가법이고 chat.json이 없는 기기는 stub 폴백이 기본). fileKnown
// 표지(JKLlmEngine.h — LoadChatConfig가 engine 키 명시 시만 세운다)가
// 참여해야 문을 연다. 기존 엔진 소비자(jkbridge·jkchat·LlmTurnThread)는 이
// 게이트를 읽지 않아 무영향.
bool ChatLlmEngineConfigured(const agent::ChatConfig& cfg) {
    return cfg.fileKnown &&
           (cfg.engine == "ollama" || cfg.engine == "claude" ||
            cfg.engine == "ollama-direct");
}

std::string ChatLlmTurnPrompt(const std::string& text) {
    return ComposeChatLlmPrompt(text);
}

bool ChatLlmActionParse(const std::string& llmText, ChatAction& out,
                        std::string& note) {
    out.kind = ChatAction::Info;  // fail-closed — 성공 시에만 지시를 채운다
    out.app.clear();
    out.winNum = 0;   // #118 T2 — LLM 스키마는 4종+talk(번호 발화 = 즉발 몫
                      // — 스키마 불변 — 스펙 D4) — fail-closed 동형
    note.clear();

    // (a) 펜스 제거 — 마크다운 코드펜스 감쌈(T1 R4 3회 실측 재현): ```(json류
    // 태그 포함)로 시작하는 행을 행 단위로 걷어낸다. 펜스 안 JSON 자체는 아래
    // (b) 절단의 수한다.
    std::string stripped;
    {
        size_t i = 0;
        for (;;) {
            const size_t nl = llmText.find('\n', i);
            std::string ln = nl == std::string::npos
                                 ? llmText.substr(i)
                                 : llmText.substr(i, nl - i);
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            const size_t fs = ln.find_first_not_of(" \t");
            const bool fence = fs != std::string::npos &&
                               ln.compare(fs, 3, "```") == 0;
            if (!fence) { stripped += ln; stripped += '\n'; }
            if (nl == std::string::npos) break;
            i = nl + 1;
        }
    }

    // (b) 최초 `{` .. 마지막 `}` 절단 — 해설 혼입 헤지(모델이 JSON 앞뒤로
    // 사족을 단다). 괄호 쌍이 성립하지 않으면 파싱 불성립 = 정직 폴백.
    const size_t b = stripped.find('{');
    const size_t e = stripped.rfind('}');
    if (b == std::string::npos || e == std::string::npos || e <= b) {
        return false;
    }
    const std::string pre = TrimWsp(stripped.substr(0, b));
    const std::string post = TrimWsp(stripped.substr(e + 1));

    // (c) 완건 파서 검증 — 절단 스팬을 quickjs JSON 파서(AgentJson — 서버
    //   도구 디스패처와 같은 파서)로 통과시키고 action/app/키를 검증한다.
    //   모양 불량·스키마 밖 값은 false — 호출측의 정직 폴백 계약 대상.
    jk::agent::AgentJson j(stripped.substr(b, e - b + 1));
    if (!j.ok()) return false;
    std::string act;
    if (!j.GetStr("action", act)) return false;
    if (act == "launch") {
        // launch는 app 필수 — 빈 스폰 키는 launch_app 지시로 불성립
        // (라우터 1n-6 "앱어 부재=Info"와 같은 판정 — 여기선 파싱 실패).
        // out은 fail-closed 계약이므로 지시를 채우는 건 검증 통과 이후다.
        std::string app;
        if (!j.GetStr("app", app) || app.empty()) return false;
        out.kind = ChatAction::Launch;
        out.app = app;
    } else if (act == "close") {
        out.kind = ChatAction::Close;
        j.GetStr("app", out.app);   // 무app=포커스 창(라우터 1n-7 폼 그대로)
    } else if (act == "focus") {
        out.kind = ChatAction::Focus;
    } else if (act == "list") {
        out.kind = ChatAction::ListWindows;
    } else if (act == "browser") {
        // #124 r6 — LLM 확장행(스키마 4종+talk에 browser 추가 — 갱신 원존):
        // 폰 브라우저 개봉. app=URL — **한국어 발음 표기도 수용**(LLM 프롬프트가
        // 표준 주소 변환을 지시하지만 표기가 그대로 올 수 있으므로 복원 표
        // 재시도 — 유부브닷컴류 → 표준 URL). 점 모양 없고 복원도 실패하면
        // 값 그대로 통과 — jkweb UrlSafe 게이트+웹 개봉 단계에서 정직 수렴.
        std::string app;
        if (!j.GetStr("app", app) || app.empty()) return false;
        out.kind = ChatAction::AmpkOpen;
        const std::string restored = ChatRestorePhonemeUrl(app);
        out.app = !restored.empty() ? restored : app;
    } else if (act == "btype") {
        // #124 2단계(r9) — 페이지 입력창 채움+엔터. text(입력할 글자) 필수 —
        // app은 미사용. 브라우저 창 수신기가 JS로 적용한다(서버 접촉 0).
        std::string text1;
        if (!j.GetStr("text", text1) || text1.empty()) return false;
        out.kind = ChatAction::AmpkType;
        out.app = text1;   // app 필드 = 입력할 글자 payload(수신기 계약 원존)
    } else if (act == "talk") {
        out.kind = ChatAction::Info;   // 행동 없음 — text만 회신
    } else {
        return false;                  // 스키마 밖 action — 정직 폴백
    }

    // note(안내문 원료) — "text" 필드가 1차, JSON 밖 해설(pre/post)은 다른
    // 내용이면 그 뒤에 병기(스펙 결정 4 — 정보 손실 없음).
    std::string text1;
    j.GetStr("text", text1);
    note = text1;
    const bool hasText = !text1.empty();
    std::string extra;
    if (!pre.empty() && (!hasText || pre != text1)) extra = pre;
    if (!post.empty() && (!hasText || post != text1) && post != pre) {
        if (!extra.empty()) extra += "\n";
        extra += post;
    }
    if (!extra.empty()) {
        if (!note.empty()) note += "\n";
        note += extra;
    }
    return true;
}

// AppTool의 타이핑·웹 경로 정직 문언 — 헤더 계약(3 소비자 공유 1본). 전송
// 없는 표면임을 문언 자체가 말한다(죽은 "보냅니다" 확인문 봉쇄 — fix r1
// Minor 2). AppTool은 현재 재생 토글만이지만 app/tool 원문을 함께 알린다.
std::string ChatAppToolTypingGuide(const ChatAction& a) {
    return "재생 조작(" + a.app + "·" + a.tool +
           ")은 구두(음성) 표면에서만 보낼 수 있습니다 — 타이핑 표면은 재생 "
           "안내만 제공합니다";
}

std::string ChatRouteTurn(const std::string& text, ChatAction& out,
                          const agent::ChatConfig& cfg, bool* usedLlm) {
    if (usedLlm) *usedLlm = false;

    // (1) 정확 트리거 매치 — 기존 즉발 경로 유지(LLM 왕복 0, 지연 최소 계약).
    const std::string stubGuide = ChatRouterRoute(text, out);
    if (out.kind != ChatAction::Info || !ChatLlmEngineConfigured(cfg)) {
        return stubGuide;   // 매치 or 미구성("stub"/미지 값) — 즉발·폴백이 같은 길
    }

    // (2) 비매치 + cfg 구성 — cfg가 고른 엔진으로 동기 1턴(TurnSync — T3).
    //   프롬프트 본문만 여기서 조립하고 프리앰블 접두는 엔진 계약이 소관이다
    //   (BuildEngineCmd/BuildOllamaDirectCmd — 복제 금지).
    //   엔진은 프로세스 수명 정적 멤버 + 락: TurnSync 타임아웃 뒤에도 worker
    //   턴이 busy_ 멤버 atomic을 마주보므로 스택 인스턴스는 금물이고, jkweb의
    //   연결당 스레드는 "한 엔진 1턴" 계약을 이 락으로 직렬화한다.
    static agent::JKLlmEngine llm;
    static std::mutex llmMtx;
    agent::LlmTurnResult r;
    {
        const std::lock_guard<std::mutex> lock(llmMtx);
        if (!llm.TurnSync(ChatLlmTurnPrompt(text), r)) {
            return stubGuide;   // (3) 스폰 실패/턴 실패 — stub 안내문 원문 그대로
        }
    }
    ChatAction llmAction;
    std::string note;
    if (!ChatLlmActionParse(r.result, llmAction, note)) {
        return stubGuide;       // (3) 파싱 불가 — 같은 폴백 계약
    }
    if (usedLlm) *usedLlm = true;
    out = llmAction;
    return note.empty() ? DefaultActionGuide(llmAction) : note;
}

} // namespace jk
