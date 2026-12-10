// include/media/JKMediaTags.h — COCO 80 태그의 한국어 별칭·표시 (2026-12-09)
//
// 태그 원본은 검출기의 **영어 소문자 COCO 라벨**(cat, clock …)로 인덱스에
// 저장한다(플랫폼/모델 교체에 불변). 사용자 질의·표시는 한국어가 기본이므로
// 이 표가 두 일을 한다:
//   1) 검색: "고양이" 토큰이 태그 `cat`과 매칭(TagMatchesKo)
//   2) 표시: 배지에 "고양이"(TagLabelKo) — 미매핑 라벨은 영어 그대로(정직)
//
// 헤더 온리 — 서버(검색)와 클라(배지)가 같은 표를 공유한다(CMake 목록 무변).
#ifndef JK_MEDIA_TAGS_H
#define JK_MEDIA_TAGS_H

#include <cstddef>
#include <string>

namespace jk {
namespace media {

struct TagKoEntry {
    const char* en;  // COCO 라벨(소문자)
    const char* ko;  // 한국어 별칭 — '/' 구분, 첫 항목이 표시명
};

inline const TagKoEntry* TagKoTable(std::size_t* count) {
    static const TagKoEntry kTable[] = {
        {"person", "사람"}, {"bicycle", "자전거"}, {"car", "자동차/차"},
        {"motorcycle", "오토바이"}, {"airplane", "비행기"}, {"bus", "버스"},
        {"train", "기차"}, {"truck", "트럭"}, {"boat", "보트/배"},
        {"traffic light", "신호등"}, {"fire hydrant", "소화전"},
        {"stop sign", "정지 표지판/정지표지"}, {"parking meter", "주차 미터기"},
        {"bench", "벤치"}, {"bird", "새"}, {"cat", "고양이"},
        {"dog", "개/강아지"}, {"horse", "말"}, {"sheep", "양"},
        {"cow", "소"}, {"elephant", "코끼리"}, {"bear", "곰"},
        {"zebra", "얼룩말"}, {"giraffe", "기린"}, {"backpack", "백팩/배낭"},
        {"umbrella", "우산"}, {"handbag", "핸드백/가방"}, {"tie", "넥타이"},
        {"suitcase", "여행 가방/캐리어"}, {"frisbee", "프리스비"},
        {"skis", "스키"}, {"snowboard", "스노보드"},
        {"sports ball", "스포츠 공/공"}, {"kite", "연"},
        {"baseball bat", "야구 방망이"}, {"baseball glove", "야구 글러브"},
        {"skateboard", "스케이트보드"}, {"surfboard", "서핑보드"},
        {"tennis racket", "테니스 라켓"}, {"bottle", "병"},
        {"wine glass", "와인잔"}, {"cup", "컵"}, {"fork", "포크"},
        {"knife", "나이프/칼"}, {"spoon", "숟가락"}, {"bowl", "그릇/볼"},
        {"banana", "바나나"}, {"apple", "사과"}, {"sandwich", "샌드위치"},
        {"orange", "오렌지"}, {"broccoli", "브로콜리"}, {"carrot", "당근"},
        {"hot dog", "핫도그"}, {"pizza", "피자"}, {"donut", "도넛"},
        {"cake", "케이크"}, {"chair", "의자"}, {"couch", "소파"},
        {"potted plant", "화분"}, {"bed", "침대"},
        {"dining table", "식탁/테이블"}, {"toilet", "변기"},
        {"tv", "티브이/티비/TV"}, {"laptop", "노트북"}, {"mouse", "마우스"},
        {"remote", "리모컨"}, {"keyboard", "키보드"},
        {"cell phone", "핸드폰/휴대폰"}, {"microwave", "전자레인지"},
        {"oven", "오븐"}, {"toaster", "토스터"}, {"sink", "싱크대"},
        {"refrigerator", "냉장고"}, {"book", "책"}, {"clock", "시계"},
        {"vase", "꽃병"}, {"scissors", "가위"}, {"teddy bear", "곰인형"},
        {"hair drier", "헤어드라이어"}, {"toothbrush", "칫솔"},
    };
    if (count != nullptr) *count = sizeof(kTable) / sizeof(kTable[0]);
    return kTable;
}

// ASCII 대소문자 무시 비교(태그는 소문자 정본, 표도 소문자).
inline bool TagAsciiEqFolded(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

// 태그 → 첫 한국어 별칭. 없는 라벨은 원문(정직).
inline std::string TagLabelKo(const std::string& tag) {
    std::size_t n = 0;
    const TagKoEntry* table = TagKoTable(&n);
    for (std::size_t i = 0; i < n; ++i) {
        if (!TagAsciiEqFolded(tag, table[i].en)) continue;
        const std::string aliases(table[i].ko);
        const std::size_t slash = aliases.find('/');
        return slash == std::string::npos ? aliases : aliases.substr(0, slash);
    }
    return tag;
}

// 별칭 중 하나가 토큰과 '정확히' 같은가 — 관련도 정렬의 최고 가점
// (조사 없는 정확 질의). TagMatchesKo(부분/양방향)와 구분해 쓴다.
inline bool TagKoExact(const std::string& tag, const std::string& token) {
    if (token.empty()) return false;
    std::size_t n = 0;
    const TagKoEntry* table = TagKoTable(&n);
    for (std::size_t i = 0; i < n; ++i) {
        if (!TagAsciiEqFolded(tag, table[i].en)) continue;
        const std::string aliases(table[i].ko);
        std::size_t start = 0;
        while (start <= aliases.size()) {
            const std::size_t slash = aliases.find('/', start);
            const std::string alias =
                aliases.substr(start, slash == std::string::npos
                                          ? std::string::npos
                                          : slash - start);
            if (alias == token) return true;
            if (slash == std::string::npos) break;
            start = slash + 1;
        }
        return false;
    }
    return false;
}

// 한국어 토큰이 태그와 매칭하는가 — 별칭 중 하나에 토큰이 포함되거나
// 그 반대(조사 붙은 질의 "고양이가" 흡수). UTF-8 부분 일치.
inline bool TagMatchesKo(const std::string& tag, const std::string& token) {
    if (token.empty()) return false;
    std::size_t n = 0;
    const TagKoEntry* table = TagKoTable(&n);
    for (std::size_t i = 0; i < n; ++i) {
        if (!TagAsciiEqFolded(tag, table[i].en)) continue;
        const std::string aliases(table[i].ko);
        std::size_t start = 0;
        while (start <= aliases.size()) {
            const std::size_t slash = aliases.find('/', start);
            const std::string alias =
                aliases.substr(start, slash == std::string::npos
                                          ? std::string::npos
                                          : slash - start);
            if (!alias.empty() &&
                (alias.find(token) != std::string::npos ||
                 token.find(alias) != std::string::npos))
                return true;
            if (slash == std::string::npos) break;
            start = slash + 1;
        }
        return false;
    }
    return false;
}

}  // namespace media
}  // namespace jk

#endif  // JK_MEDIA_TAGS_H
