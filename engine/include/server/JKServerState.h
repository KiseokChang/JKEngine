#ifndef JKSERVERSTATE_H
#define JKSERVERSTATE_H

// [P1 — docs/108 1단계] 서버 상태 파일 계층 — 경로·지문 규약의 단일 TU.
// docs/106 §1-3(서버 TU 분리)의 선행 추출: HandleAgentQuery 등 허브 코드가
// 같은 TU의 파일 스코프 조력자에 직접 결합돼 있던 것을 이 모듈로 수렴한다.
// 소비 = JKWindowServer.cpp(별칭 경유 — 콜사이트 무변경)·향후 JKAgentHub.
#include <string>

namespace jk {
namespace server {
namespace state {

// exe-dir(구분자 없음). Android = CWD(".") — app-private files state seam
// (nativeLibraryDir 읽기전용 원존, jksrv_main chdir 계약 승계).
std::string ExeDirNoSlash();

// state 디렉토리(생성 보증) = ExeDirNoSlash + "/state".
std::string StateDir();

// settings.json / notes.json 경로 규약.
std::string SettingsKvPath();
std::string NotesPath();

// 레거시 "/state" → 새 `<exeDir>/state` 1회 복사(중요 5).
// pre-fix 버그는 exe-dir 절단 실패로 `StateDir()`가 드라이브 루트의 `/state`를
// 가리켰다. 새 디렉터리에 아직 없는 파일만, 덮어쓰기 없이 복사한다:
// settings.json / permissions.json / trust.json / notes.json / theme.json.
// media_index.json·로그는 복사하지 않는다(인덱스는 재스캔이 정본). 멱등·
// 실패 내성 — 복사 실패는 무시하고 계속한다. 반환 = 복사한 파일 수.
int MigrateLegacyStateDir(const std::string& newDir);

// 지문 형식: 정확히 "sha256:" + 64 소문자 hex(로더 형식 — docs/37).
bool ValidFingerprint(const std::string& fp);

// [2026-12-24] DeX 자유창 옵트인 — env JK_WINDOW_DEX_FREEFORM 또는
// state/settings.json의 jk.window_dex_freeform(true/1). 기본 = false
// (= DeX 풀스크린 요청, 스펙 2026-11-01-jkdesktop-apk-unified §3).
bool DexFreeformPreferred();

}  // namespace state
}  // namespace server
}  // namespace jk

#endif  // JKSERVERSTATE_H
