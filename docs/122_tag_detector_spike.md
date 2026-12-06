# 122 — 갤러리 객체 태그 검출기 스파이크 (2026-12-06)

목적: 의미 검색 P2(온디바이스 객체 태그)의 검출기 후보를 실측하고,
EG2 벡터와의 역할 분담을 판정한다. (P1 = 파일명 검색, docs/119 §8.11)

## 1. 후보와 방법

- **EfficientDet-Lite0** (MediaPipe, COCO 80) — float32(14MB) / int8(4.4MB)
- PC CPU(MediaPipe Python 1.3.0), Commons 11장(`engine/tmp/eg2/img`),
  score≥0.30, 이미지당 워밍 1회 + 3회 평균.
- 태그 = 검출 라벨(점수) — "여러 객체 중 하나" 질의가 검출로 잡히는지.

## 2. 결과 (PC CPU)

| 이미지 | float32 | int8 |
|---|---|---|
| cat_sofa | cat 0.60 | cat 0.61 |
| cat_closeup | cat 0.79 | cat 0.88 |
| car_street | car 0.53 | truck 0.61, car 0.50 |
| car_road | **person만** | person만 |
| person_dog | **person 0.45, 개 없음** | person 0.39, 개 없음 |
| park_tree | (없음) | (없음) |
| bird_branch | bird 0.87 | bird 0.89 |
| table_food | dining table 0.74, bowl 0.66, **broccoli 0.54**, knife 0.48, cup 0.41 | broccoli 0.68, bowl 0.64 … |
| noodle_soup | carrot 0.60, bowl 0.54, spoon 0.39 | carrot 0.55, bowl 0.52 |
| market_people | person 0.75 | person 0.72 |
| dog_portrait | person 0.80, dog 0.39 | person 0.80, dog 0.41 |
| **평균 지연** | **74.7ms** | **87.5ms** |

- int8이 이 CPU에서는 더 느림(XNNPACK dequant 경로) — **float32 권장**.
- 폰 Snapdragon 888 추정: 1.5~3× → **100~220ms/장**(EG2 실측의 CPU 비율 근거).

## 3. 판정

1. **강점**: 화면에서 큰 COCO 객체(고양이·새·사람·테이블·브로콜리)는 정확히 잡는다.
   태그는 "고양이" 질의의 정확 매칭·개수 표기에 적합.
2. **한계(실측)**:
   - `person_dog`의 **작은 개를 못 잡음**(person만 0.45). EG2 이미지 벡터는 이 사진을
     1위로 찾았음(docs/121) — **역할이 정확히 갈린다**.
   - `car_road`의 자동차 미검출, `park_tree`의 나무는 **COCO 클래스 자체가 없음**,
     `만두`도 클래스 없음.
   - `cat_sofa`에서 소파(couch) 미검출 — 장면 전체 객체는 놓칠 수 있다.
3. **결론**: 태그는 **정확한 COCO 객체**, EG2 벡터는 **장면·작은 객체·클래스 밖 객체**.
   둘을 RRF로 결합하는 설계(docs/…semantic-search-design)가 실측으로 정당화됨.
   태그 v1은 COCO 80 한계를 정직하게 표기(클래스 밖 = 태그 없음).

## 4. 폰 측정 계획 (환경 메모리 확보 후)

- 최소 Android 벤치 앱(Java, MediaPipe `tasks-vision`): EfficientDet-Lite0 float32로
  동일 11장을 3회 추론, `TAGSPIKE` 로그로 장당 ms·라벨 출력.
- 목표: 폰 100~250ms/장 → 1,000장 2~4분(스캔 워커 백그라운드 전제).
- 통과 시 P2 구현: 스캔 워커에서 태그 생성 → 스냅샷 v2(`tags[]`, `content_hash`) →
  `MediaQuery.mode=tag` + 검색 UI 배지.

## 5. 함정

- MediaPipe Python은 모델당 CPU 가속기를 재등록(로그 소음) — 무해.
- int8이 항상 빠르지 않다(이 CPU): 모델/백엔드별 실측 필수.
- COCO에 없는 도메인 객체(나무·만두)는 검출 태그로 해결 불가 — 캡션/벡터 채널 몫.

## 6. 폰 실측 (2026-12-07, SM-F926N Snapdragon 888)

최소 MediaPipe 벤치 앱(Java, `tasks-vision 0.10.14`, EfficientDet-Lite0
float32)으로 동일 11장을 3회씩 추론.

- **평균 83.9ms/장** (범위 68.8~98.5ms) — PC 74.7ms 대비 약 12% 느림.
- 검출 결과는 PC와 **완전 등호**: cat 0.60/0.79, car 0.53, person_dog는
  person 0.45만(개 미검출), bird 0.87, table_food broccoli 0.54, dog_portrait
  dog 0.39/person 0.80.
- 규모 환산: **1,000장 ≈ 84초**, 10,000장 ≈ 14분 — 스캔 워커 백그라운드로
  충분히 실용적(앞선 추정 100~250ms/장보다 훨씬 빠름).
- 모델/전처리: MediaPipe가 처리(assets 모델, score≥0.30). 앱 크기 64MB(모델 14MB 포함).

**판정**: 객체 태그 P2는 폰에서 **비용 문제 없음**. 남은 것은 엔진 통합
(스냅샷 `tags[]` → `ITagDetector` JNI → 스캔 워커 → `mode=tag`/배지, 플랜
2026-12-06-gallery-tags-p2.md).

## 7. 폰 통합 실측 (2026-12-07, P2)

- APK에 MediaPipe tasks-vision + EfficientDet-Lite0(assets) 봉입, 네이티브 태그
  워커가 JNI(`JkDetectTags`)로 `JkTagDetector.detectTags(path)` 호출.
- SM-F926N 실기기: 엔진 스캔 후 **39개 중 36개 항목에 태그 기록**
  (`media_index.json`의 `tags`/`tag_source`) — 예: `["traffic light"]`.
- 함정: 앱을 폰 화면(꺼짐)으로 띄우면 즉시 pause → 엔진 미부팅.
  **`am start --display 2`(DeX 데스크톱)** 로 기동해야 스캔/태그가 돈다.
- 스크린샷(UI 화면)에서는 COCO가 UI 요소를 오탐(`traffic light` 등) —
  실사진 위주 소스에서는 정상. 태그 v1은 COCO 한계를 그대로 노출한다.
- 검색: 기존 검색어가 **path 또는 태그**와 매칭(토큰 AND) — UI 변경 0.
  갤러리 셀 좌하단에 첫 태그 배지 표시.
