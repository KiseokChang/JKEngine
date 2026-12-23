// include/jkhooks_android.h — 안드로이드 JNI 훅 ABI 단일 선언 (docs/106 §4)
//
// 정의 = android/jkdesktop-apk/app/src/main/jni/jkvoice_bridge.cpp (libjkdesk
// 전용). 소비자 = jkweb(/talk 라우터)·서버·허브 TU.
//
// 왜 weak인가: 같은 TU가 클라 모듈(libjkc)에도 컴파일되지만 훅 정의는
// jkdesk에만 있다 — weak 선언이면 링크에서 미정의가 허용되고, 콜사이트는
// `if (JkXxx)` 선조회로 정직하게 건너뛴다(데스크톱/리눅스 빌드 = 훅 0).
//
// 규약: 모든 훅은 int 반환(0 = 실패/미적용, 1 = 전달됨). 인자 소유권 없음.
#ifndef JK_HOOKS_ANDROID_H
#define JK_HOOKS_ANDROID_H

#if defined(__GNUC__)
#define JK_WEAK_HOOK __attribute__((weak))
#else
#define JK_WEAK_HOOK
#endif

extern "C" {
// 브라우저 — BrowserActivity 개봉/닫기/뒤앞(방향 0=뒤 1=앞).
JK_WEAK_HOOK int JkStartBrowserActivity(const char* url);
JK_WEAK_HOOK int JkCloseBrowserActivity(void);
JK_WEAK_HOOK int JkBrowserNavigate(int dir);

// 음성/TTS — /voice 개시·정지, 응답 발화, 큐 자동 턴.
JK_WEAK_HOOK int JKAndroidVoiceBegin();
JK_WEAK_HOOK int JKTtsSpeak(const char* text);
JK_WEAK_HOOK int JkTtsStopAll(void);
JK_WEAK_HOOK int JKVoiceAutoturnStart();

// UI v2 MVP — 시스템 오버레이 JK 버튼(다른 앱 위에서 jkdesktop 복귀).
// 반환 = 토글 후 표시 중 여부(권한 없음 = 설정 화면만 열고 0).
JK_WEAK_HOOK int JkToggleOverlayButton();

// 동영상 재생(MVP) — path 빈 문자열 = 최근 동영상. 정의 = jkvoice_bridge.
JK_WEAK_HOOK int JkPlayVideo(const char* path);

// [2026-12-23 docs/131] generic ACTION_VIEW — URI/로컬 경로 + MIME을
// 플랫폼 기본 앱에 위임. 반환 1 = 전달, 0 = 실패/훅 부재.
JK_WEAK_HOOK int JkOpenWithView(const char* uri, const char* mime);

// [2026-11-21] 재생 제어 — cmd = "play_pause" | "next" | "prev" | "stop".
// 재생기가 떠 있지 않으면 0(정직 실패 — 조용한 성공 금지).
JK_WEAK_HOOK int JkVideoCommand(const char* cmd);

// [2026-11-22] 오디오 진단 — 경로의 소리를 즉시 재생(믹서 경유 없음).
// 반환 1 = 재생 시작, 0 = 실패. /talk "소리 테스트"가 소비.
JK_WEAK_HOOK int JkAudioPing(const char* path);

// [2026-12-07 P2] 이미지 객체 태그 — 쉼표 구분 소문자 COCO 라벨을 out에 쓴다.
// 반환 1 = 검출기 실행 성공(out은 빈 문자열일 수 있음 = 태그 없음),
// 0 = 실패(미지원/오류). 소비 = jk::media::DetectImageTags.
JK_WEAK_HOOK int JkDetectTags(const char* path, char* out, int cap);

// [2026-12-16 docs/128] 전원 상태 — 야간 벡터 배치 게이트(충전/배터리).
// 반환 1 = 조회 성공(*charging 0/1, *pct 0..100), 0 = 실패(훅 부재/오류).
// 소비 = MediaService 벡터 워커(Android 전용). 폰 앱 UID는 배터리 sysfs가
// SELinux로 막혀 BatteryManager JNI(JkPower) 경유만 성립(실측).
JK_WEAK_HOOK int JkPowerState(int* charging, int* pct);
}

#endif  // JK_HOOKS_ANDROID_H
