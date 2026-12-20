// include/apps/JKAppDisplay.h — 앱 표시명·아이콘 자산의 단일 정본
// (docs/116 X6/D5: 런처·작업표시줄이 같은 표를 소비한다 — 복제 금지).
//
//  - AppDisplayTitleFor: 모듈 키(영문 소문자) → 한국어 표시명. 미등록 = nullptr
//    (호출부가 키/창 제목으로 정직 열화).
//  - AppIconAssetBase: 모듈 키 → 런처 아이콘 PNG 베이스("assets/icons/launcher_*").
//    호출부가 "@1x.png"/"@2x.png"를 붙인다. 빈 문자열 = 전용 아이콘 없음.
//  - AppKeyForDisplayTitle: 표시명 → 모듈 키(작업표시줄 창 제목 역조회 — 서버가
//    앱 키를 모르는 창(구 클라 등)의 폴백).
#ifndef JK_APP_DISPLAY_H
#define JK_APP_DISPLAY_H

#include <string>

namespace jk {

struct AppDisplayEntry {
    const char* key;
    const char* title;
};

// [2026-11-24 완성도] 런처 라벨 정본 — 표시명은 여기서 한 번만 정한다.
inline const AppDisplayEntry* AppDisplayEntries(std::size_t* count) {
    static const AppDisplayEntry kMap[] = {
        {"browser", "브라우저"}, {"chat", "채팅"}, {"clock", "시계"},
        {"files", "파일"}, {"gallery", "갤러리"}, {"iconedit", "아이콘"},
        {"library", "라이브러리"}, {"minesweeper", "지뢰찾기"}, {"music", "음악"},
        {"notes", "메모"}, {"notify", "알림"}, {"palette", "팔레트"},
        {"script", "스크립트"}, {"settings", "설정"}, {"shot", "스크린샷"},
        {"snap", "캡처"}, {"taskmgr", "작업"}, {"terminal", "터미널"},
        {"tetris", "테트리스"}, {"vplayer", "비디오"}, {"agentmgr", "에이전트"},
        {"pcx", "PCX"}, {"vector", "벡터"}, {"vfont", "V폰트"},
        {"vpres", "프리젠"}, {"recog", "인식"}, {"jango", "잔고"},
        {"imguidemo", "ImGui"}, {"testwin", "테스트"},
        {"styleguide", "UI 키트"},
    };
    if (count) *count = sizeof(kMap) / sizeof(kMap[0]);
    return kMap;
}

inline const char* AppDisplayTitleFor(const std::string& name) {
    std::size_t n = 0;
    const AppDisplayEntry* e = AppDisplayEntries(&n);
    for (std::size_t i = 0; i < n; ++i) {
        if (name == e[i].key) return e[i].title;
    }
    return nullptr;
}

inline std::string AppKeyForDisplayTitle(const std::string& title) {
    if (title.empty()) return std::string();
    std::size_t n = 0;
    const AppDisplayEntry* e = AppDisplayEntries(&n);
    for (std::size_t i = 0; i < n; ++i) {
        if (title == e[i].title) return e[i].key;
    }
    return std::string();
}

// 런처 셀 아이콘 선택 로직을 그대로 승격(셸 원문 규칙):
//  minesweeper → launcher_mine / terminal:lf·hx → 전용 아트 /
//  안전한 이름([A-Za-z0-9_]) → launcher_<app> / 그 밖 = 빈 문자열.
inline std::string AppIconAssetBase(const std::string& appName) {
    if (appName == "minesweeper") return "assets/icons/launcher_mine";
    if (appName == "terminal:apps-bin/lf/lf.exe")
        return "assets/icons/launcher_lf";
    if (appName == "terminal:apps-bin/helix/hx.exe")
        return "assets/icons/launcher_helix";
    if (appName.rfind("terminal:", 0) == 0) {
        const std::string cmd = appName.substr(9);
        const bool isLf = cmd.rfind("lf", 0) == 0;
        const bool isHx = cmd.rfind("hx", 0) == 0 ||
                          cmd.rfind("helix", 0) == 0;
        if (isLf) return "assets/icons/launcher_lf";
        if (isHx) return "assets/icons/launcher_helix";
        return std::string();
    }
    if (appName.empty() || appName.size() >= 100) return std::string();
    for (char c : appName) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_';
        if (!ok) return std::string();
    }
    return "assets/icons/launcher_" + appName;
}

}  // namespace jk

#endif  // JK_APP_DISPLAY_H
