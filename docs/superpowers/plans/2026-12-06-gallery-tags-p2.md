# 갤러리 객체 태그 P2 구현 플랜 — 2026-12-06

근거: docs/122(검출기 스파이크), docs/superpowers/specs/2026-12-05-gallery-semantic-search-design.md.
전제: P1(파일명 검색) 완료. 폰 지연 측정 완료(83.9ms/장, docs/122).
**진행 상태(2026-12-07): Task 1·2·3·4 구현 완료 — 스냅샷 tags[],
ITagDetector(JNI MediaPipe), 스캔 태그 워커, text가 태그와 매칭 +
셀 태그 배지. 실기기 39/36 태그 기록. Task 5(프로브 확장)는 후속.**

## 목표

스캔 시 **온디바이스 객체 태그**를 생성해 인덱스에 저장하고, 갤러리 검색에서
태그로 정확 매칭한다. 태그는 COCO 80 한계를 정직하게 표기(클래스 밖 = 없음).

## Task 1 — 모델/스냅샷 확장

- `MediaItem`에 `std::vector<std::string> tags;`(소문자 COCO 라벨) +
  `std::uint32_t tag_source`(0=없음, 1=detector) 추가.
- `JKMediaJson`: items/query 결과에 `tags` 배열 직렬화·파싱(부재 = 빈 배열,
  하위 호환). 스냅샷 스키마 버전 +1(구 스냅샷은 태그 없음으로 로드).
- `content_hash`는 스캐너의 정체성(이미 있음) 재사용 — 파일 변경 시 태그 무효화.
- 셀프테스트: JSON 왕복, 구 스냅샷 로드, 태그 필터.

## Task 2 — 검출기 경계

- `media::ITagDetector` (include/media): `bool Detect(const std::string& path,
  std::vector<std::string>* tags)` — 경로의 이미지를 읽어 라벨 목록.
- Android 구현: Java 헬퍼 `JkTagDetector.detect(String path): String[]`
  (MediaPipe `tasks-vision` ObjectDetector, EfficientDet-Lite0 float32,
  score≥0.30, 최대 20). 네이티브는 기존 JNI 계층(`JkHttp`/TTS 선례)으로 호출.
  모델은 APK assets에 14MB 추가(또는 옵션 다운로드).
- 비Android: no-op detector(fail-open, 태그 없음) — PC 개발/프로브에서 정직.
- 게이트: JNI 호출 실패 = 태그 없음 + 로그 1회(조용한 성공 금지).

## Task 3 — 스캔 워커 태그 파이프

- `MediaService` 스캔 완료 후(또는 배치 단위) tag 큐 → 워커 스레드에서
  `ITagDetector::Detect` → `store.UpdateTags(id, tags, tag_source)`.
- 태그 생성 중에도 UI 무차단(스냅샷은 태그 도착 시 갱신·세대 증가).
- 파일 변경/삭제 시 태그 무효화(content_hash 불일치 = 재검출).
- 폰 예산: 장당 100~250ms, 1,000장 2~4분(백그라운드, 취소 가능).
- `media.changed` 코얼레싱 200ms 계승 — 태그 일괄은 묶음 1회.

## Task 4 — 쿼리/UI

- `MediaQuery.mode` 추가: `"tag"`(태그 정확 매칭) — 기존 `text`와 AND 결합.
  태그 매칭은 소문자 정확 일치(복수형/동의어는 태그 사전 후속).
- 갤러리: 결과 셀에 태그 배지(최대 2개 + "+N"), 검색 창은 그대로.
- 빈 상태: "태그가 없습니다 — COCO 80 객체만 태그됩니다" 정직 안내(선택).

## Task 5 — 검증

- PC: 태그 주입 픽스처(no-op detector 대체 파서)로 쿼리 필터·JSON·스냅샷
  왕복 단위 테스트. probe_media_index에 `text+mode=tag` 케이스 추가.
- 폰: docs/122 §4의 최소 벤치 앱으로 지연 실측 → APK 반영 후
  `/talk` "고양이 사진 찾아줘"(후속 어휘) 또는 UI 검색 확인(EYES).
- 회귀: 셀프테스트 1,132+ / 미디어·갤러리 프로브.

## 리스크

- MediaPipe AAR 크기(+~10MB)와 APK 증가 — 모델은 옵션 다운로드로 분리 가능.
- JNI 스레드/Attach 수명 — 기존 JkHttp 패턴 승계(Attach/Detach).
- 태그 품질: 작은 객체/클래스 밖 객체는 EG2 벡터·캡션 채널 몫(docs/122).
- 빌드 환경: 16GB RAM에서 Gradle+NDK 빌드는 증분·메모리 제한 설정 사용.
