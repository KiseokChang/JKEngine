// include/media/JKTagDetector.h — 온디바이스 객체 태그 검출 경계 (P2, 2026-12-07)
//
// 계약: DetectImageTags(path, tags) — 반환 = 검출기 실행 성공 여부.
//  - 성공 + 태그 없음 = 빈 목록, 호출자는 tag_source=1로 기록해 재검출을 막는다.
//  - 실패 = false(태그 미기록 — 다음 스캔에서 재시도).
//  - 비Android/훅 미정의 = false(데스크톱은 태그 없음 — 정직).
//
// 구현은 Android 전용 JNI 훅(jkhooks_android.h, weak)으로 Java
// JkTagDetector.detectTags(path)를 호출한다. 헤더 온리 — CMake 소스 목록
// 변경 없이 서버 TU들이 그대로 포함한다(docs/106 수동 소스 목록 함정 회피).
#ifndef JK_TAG_DETECTOR_H
#define JK_TAG_DETECTOR_H

#include <cstddef>
#include <string>
#include <vector>

#include <jkhooks_android.h>  // JkDetectTags 약한 훅 선언

namespace jk {
namespace media {

inline bool DetectImageTags(const std::string& path,
                            std::vector<std::string>* tags) {
    if (tags == nullptr) return false;
    tags->clear();
#if defined(__ANDROID__)
    // 훅 미정의(다른 링크 단위)면 null — 조용한 성공 금지, 실패로 남긴다.
    if (JkDetectTags == nullptr) return false;
    char buf[512];
    buf[0] = '\0';
    if (JkDetectTags(path.c_str(), buf, static_cast<int>(sizeof(buf))) == 0)
        return false;
    // out = 쉼표 구분 소문자 라벨(빈 문자열 = 검출 성공·태그 없음).
    const std::string joined(buf);
    std::size_t start = 0;
    while (start < joined.size()) {
        const std::size_t comma = joined.find(',', start);
        std::string tag =
            joined.substr(start, comma == std::string::npos
                                     ? std::string::npos
                                     : comma - start);
        if (!tag.empty()) tags->push_back(std::move(tag));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return true;
#else
    (void)path;
    return false;
#endif
}

}  // namespace media
}  // namespace jk

#endif  // JK_TAG_DETECTOR_H
