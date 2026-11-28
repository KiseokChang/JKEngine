#ifndef JKMEDIASNAPSHOT_H
#define JKMEDIASNAPSHOT_H

// jk::media — 미디어 인덱스 스냅샷 영속성 (스펙
// 2026-11-28-media-index-gallery-design §4.5). 인메모리 MediaStore가 단일
// 진실원이고, 이 모듈은 그 상태를 재시작 너머로 넘기는 파일 leg만 소유한다.
//
// 계약:
//  - 저장은 원자적이다: 같은 폴더의 `<path>.tmp`에 완성본을 먼저 쓰고
//    fs::rename으로 교체한다 — 부분 쓰기가 진짜 이름에 도달하지 않는다
//    (MusicDirStore::WriteSettingsAtomic 원문 계약 승계. Windows UCRT는
//    존재 대상 교체 rename이 실패하므로 .bak 사다리로 걷는다).
//  - 경로는 UTF-8 정본(스펙 전역 제약). 문자열은 jk::json::Quote.
//  - 로드는 fail-closed: 파스 실패 = err "corrupt", 미지 스키마 = err
//    "schema". 파일 부재·읽기 실패는 "io". 부분 적용은 없다(로컬에 모은 뒤
//    성공 시에만 out에 할당).
//  - next_id를 보존한다 — 재시작 후 id 재사용 방지(스펙 §4.5).
//
// 64비트 항목 값(id/size/mtime/captured_at/trashed_at/expires_at)은 JSON
// **문자열**로 기록하고 strtoull/strtoll로 읽는다: 로더인 AgentJson에 배열
// int64 접근자가 없고 JS 수는 2^53을 넘으면 정밀도를 잃기 때문이다. bool은
// 0/1 정수. 이 헤더는 플랫폼 파일 I/O를 노출하지 않는다(앱·서버 공용 형).

#include <cstdint>
#include <string>
#include <vector>

#include <media/JKMediaModel.h>

namespace jk::media {

// 스냅샷 스키마 버전. 불일치 파일은 "schema"로 거부한다 — 구스키마를 조용히
// 승격하지 않는다(필드 의미가 바뀌면 재스캔이 정답인 계열).
inline constexpr std::uint32_t kMediaSnapshotSchema = 1;

// 파일 하나에 담는 인덱스 상태. generation/next_id는 스토어의 세대·ID 카운터를
// 그대로 옮긴다.
struct MediaSnapshot {
    std::uint32_t schema = kMediaSnapshotSchema;
    std::uint64_t epoch = 0;
    std::uint64_t generation = 0;
    std::vector<MediaItem> items;
    std::uint64_t next_id = 1;
};

// 원자적으로 저장한다(trailing err 선택). 실패하면 err에 1행 사유.
bool SaveMediaSnapshot(const MediaSnapshot& s, const std::string& path,
                       std::string* err);

// 파일에서 스냅샷을 읽는다. 손상 = false + "corrupt", 스키마 불일치 = false +
// "schema", 파일 부재/읽기 실패 = false + "io". err는 null 허용.
bool LoadMediaSnapshot(const std::string& path, MediaSnapshot* out,
                       std::string* err);

}  // namespace jk::media

#endif  // JKMEDIASNAPSHOT_H
