// include/server/JKAppIntents.h — 앱 간 암시 라우팅 필터(docs/131 R3, 2026-12-21).
//
// Android intent-filter / Tizen app-control 매니페스트의 대응물. 앱이
// AgentToolRegister의 선택 `intents` 블록으로 "이런 operation/URI/MIME을
// 받을 수 있다"를 선언하면 서버 `app_open`이 매칭해 대상 앱 도구를 호출한다.
// 순수 부품(서버·셀프테스트 공용) — I/O·락 없음.
#ifndef JK_APP_INTENTS_H
#define JK_APP_INTENTS_H

#include <string>
#include <vector>

namespace jk {
namespace server {

struct AppIntentFilter {
    std::string operation = "view";  // 빈 값 = "view" 규약
    std::string tool;                // 매칭 시 대상 앱에서 호출할 앱 도구명
    std::vector<std::string> mimes;        // "video/mp4" | "video/*"
    std::vector<std::string> uriPrefixes;  // "file://" | "http" 등 접두
};

// MIME 패턴 매칭 — 정확 일치 2점, "type/*" 와일드카드 1점, "*/*" 1점.
inline int MimeMatchScore(const std::string& pattern,
                          const std::string& mime) {
    if (pattern.empty() || mime.empty()) return 0;
    if (pattern == mime) return 2;
    if (pattern == "*/*") return 1;
    const size_t slash = pattern.find("/*");
    if (slash != std::string::npos && slash + 2 == pattern.size()) {
        if (mime.size() > slash && mime.compare(0, slash, pattern, 0, slash) == 0 &&
            mime[slash] == '/') {
            return 1;
        }
    }
    return 0;
}

inline bool StartsWithCi(const std::string& s, const std::string& prefix) {
    if (prefix.size() > s.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        char a = s[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

// 필터 점수 — 0 = 불일치, >0 = 일치(클수록 구체적).
//  규칙: ①operation 일치 필수(빈 operation = "view")
//        ②mimes 선언 시 요청 MIME 필수 + 패턴 일치(정확 2/와일드 1)
//        ③uriPrefixes 선언 시 요청 URI 필수 + 접두 일치(+2)
//        ④둘 다 비어 있으면 operation 전용 필터(+1) — 최하 우선순위.
inline int IntentMatchScore(const AppIntentFilter& f,
                            const std::string& operation,
                            const std::string& mime,
                            const std::string& uri) {
    const std::string& fop = f.operation.empty() ? "view" : f.operation;
    const std::string& rop = operation.empty() ? "view" : operation;
    if (fop != rop) return 0;
    int score = 1;
    if (!f.mimes.empty()) {
        if (mime.empty()) return 0;
        int best = 0;
        for (const std::string& p : f.mimes) {
            const int s = MimeMatchScore(p, mime);
            if (s > best) best = s;
        }
        if (best == 0) return 0;
        score += best;
    }
    if (!f.uriPrefixes.empty()) {
        if (uri.empty()) return 0;
        bool ok = false;
        for (const std::string& p : f.uriPrefixes) {
            if (!p.empty() && StartsWithCi(uri, p)) {
                ok = true;
                break;
            }
        }
        if (!ok) return 0;
        score += 2;
    }
    return score;
}

// 권한 키 조합 — app_call.<src>.<dst> (src/dst는 앱 토큰).
inline std::string AppCallPermKey(const std::string& src,
                                 const std::string& dst) {
    return "app_call." + src + "." + dst;
}

}  // namespace server
}  // namespace jk

#endif  // JK_APP_INTENTS_H
