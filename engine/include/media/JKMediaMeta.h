#ifndef JKMEDIAMETA_H
#define JKMEDIAMETA_H

// jk::media — 촬영시각 메타데이터 파서 (스펙
// 2026-11-28-media-index-gallery-design §4.3).
//
// 셋 다 순수 함수다: 파일 I/O 없음. 스캐너(Task 4)가 파일 머리 바이트를 읽어
// 넘기고, 이 모듈은 바이트열만 해석한다. 실패는 fail-closed — false를
// 돌려주고 *out은 건드리지 않는다(부분 출력 금지). 성공 시에만 기록한다.
//
//  - EXIF 날짜 문자열은 시간대 표기가 없는 벽시계 값이다. EXIF 2.3 계약대로
//    **UTC로 해석**한다(로컬 TZ 미적용) — TZ가 다른 기기에서도 정렬·표시가
//    같아야 한다. timegm/_mkgmtime 가용성에 기대지 않고 civil-days
//    알고리즘으로 계산한다(플랫폼 편차 제거, mktime 금지).
//  - MP4는 ISO BMFF(QuickTime) 1904-01-01 epoch의 초를 저장한다. Unix epoch
//    차이 상수 2082844800을 뺀다.
//  - 0/음수 촬영시각은 여기서 "미상"으로 바꾸지 않는다 — 후보 우선순위
//    선택은 ChooseCapturedAt(JKMediaModel.h)의 몫이다.

#include <cstddef>
#include <cstdint>

namespace jk::media {

// "YYYY:MM:DD HH:MM:SS" (EXIF DateTime / DateTimeOriginal 형식) → Unix 초
// (UTC 해석). 형식·범위(달력 포함) 검사 실패면 false. out은 null 불가.
bool ParseExifDateString(const char* s, std::int64_t* out);

// TIFF 블록(II/MM + 42 + IFD offset)에서 tag 0x9003(DateTimeOriginal, ASCII)을
// 찾아 Unix 초로 변환한다. 입력은 EXIF APP1 페이로드의 TIFF 블록 시작을
// 가정한다. IFD0에 직접 있거나, Exif SubIFD(tag 0x8769) 한 단계 안쪽도 본다.
// 매직 불일치·경계 침범·태그 부재 = false.
bool ParseExifDateTimeOriginal(const std::uint8_t* data, std::size_t n,
                               std::int64_t* out);

// ISO BMFF(MP4/MOV) 상자(box)를 걸어 `mvhd`의 creation_time을 Unix 초로
// 변환한다. version 0 = 32비트, version 1 = 64비트. moov/trak 등 컨테이너
// 안쪽도 재귀한다. 상자 크기·경계가 깨지면 false.
bool ParseMp4CreationTime(const std::uint8_t* data, std::size_t n,
                          std::int64_t* out);

// TIFF 블록(II/MM + 42 + IFD offset)에서 EXIF Orientation(tag 0x0112,
// SHORT, count 1)을 읽는다. 유효 범위 1..8만 성공이고, 그 밖·태그 부재·형식
// 불일치 = false(*out 미변경). 날짜 파서와 같은 fail-closed 계약이며
// Exif SubIFD 한 단계 폴백도 공유한다(일부 작성기 호환).
bool ParseExifOrientation(const std::uint8_t* data, std::size_t n,
                          std::uint8_t* out);

// ---- 표시 메타(§4.2 width/height/duration_ms) --------------------------
// 갤러리 전체 보기의 메타 행과 영상 길이 배지의 근거. 실패 = false + 출력
// 미변경(0 유지) — 손상 파일이 항목을 오염시키지 않는다.

// PNG: 8바이트 시그니처 + 첫 IHDR 청크(width/height, 빅엔디언). 길이/타입
// 검사를 통과한 0이 아닌 값만 성공(음수·0 = 손상).
bool ParsePngDimensions(const std::uint8_t* data, std::size_t n,
                        std::int32_t* width, std::int32_t* height);

// JPEG: 마커열을 걸어 SOFn(0xC0..0xCF 중 DHT/JPG/DAC 제외)의 세로/가로를
// 읽는다. SOS/EOI 전에 프레임 헤더가 없거나 경계가 깨지면 false.
bool ParseJpegDimensions(const std::uint8_t* data, std::size_t n,
                         std::int32_t* width, std::int32_t* height);

// MP4: `mvhd`의 version 0/1에서 timescale·duration을 읽어 ms로 변환한다.
// timescale 0·오버플로·상자 손상 = false. duration이 0이면 성공 시에도
// *out=0(미상 길이)이다.
bool ParseMp4DurationMs(const std::uint8_t* data, std::size_t n,
                        std::int64_t* out);

}  // namespace jk::media

#endif  // JKMEDIAMETA_H
