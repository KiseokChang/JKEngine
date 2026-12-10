# 128. 폰 안 갤러리 벡터 — 야간/충전 배치 (2026-12-11)

> 사용자 결정: "갤러리 기능 정도는 폰 안에서 됐으면 해요", 공급원은 **① 야간 배치**.
> 이 문서는 그 결정의 기준선(as-built)과 남은 런타임 작업을 정리한다.
>
> 축 구분(중요): ①은 **언제** 돌리나(스케줄), ② llama.cpp 번들은 **무엇으로**
> 돌리나(온디바이스 런타임+모델), ③ 클라우드는 **어디서** 계산하나. ①과 ②는
> 한 세트(폰 안에서 야간에 llama.cpp로)이고 ③만 대안 축이다.

## 1. 이번에 착지한 것 (폰 안에서 도는 토대)

### 1.1 벡터 sidecar 영속화 — `include/media/JKVectorStore.h`

- 파일: `state/media_vectors.json` — `{"schema":1,"dim":N,"items":[{"id","path","v"}]}`.
  id는 문자열(전역 64비트 JSON 계약), v는 dim개 유한값.
- 왜 sidecar: 미디어 스냅샷(항목 JSON)에 수십 MB 벡터 문자열을 넣으면 스캔/변경마다
  다시 쓴다. 벡터는 배치에서만 바뀌므로 별도 원자 저장(.tmp+rename)이 맞다.
- 로드: id가 있고 **경로가 일치**하는 레코드만 적용(재스캔/이동 stale 드롭).
  파손/차원 불일치 = 0건(다음 배치가 다시 만든다 — 스냅샷 원존).
- 저장: 차원 혼합/비유한값 = false(조용한 부분 저장 금지). 0건 = no-op.
- `MediaService::Start`가 로드, `Stop`이 저장. 스캔 교체(`local = store_`)는
  스토어 복사에 vectors_가 포함되므로 첫 스캔 뒤에도 유지된다.
- `MediaStore::GetVector/VectorIds` 추가(순회 결정론).

### 1.2 야간 배치 정책 — `include/media/JKVectorBatch.h`

- `BatchWindowOpen(local_hour, charging, battery_pct, policy)`:
  충전 필수·배터리 하한(기본 15%)·창 `[start,end)`(자정 넘김 지원).
  기본 01:00–06:00, 최대 500장/회(폰 30초/장 ≈ 4.2시간 — 야간 창 안).
- `NextVectorBatch(store, max)`: **이미지·비휴지통·벡터 없음**, id 오름차순, 상한.
- 정책은 순수 함수 — 워커 밖에서 셀프테스트가 전 경계를 단정한다.

## 2. 검증 (실측)

- 셀프테스트 **1,179 PASS** RC=0: `vec-1`(JSON 왕복), `vec-2`(차원/파손/스키마
  거부), `vec-3`(저장/로드·stale 경로 드롭·파일 삭제), `vec-4`(창/충전/배터리·
  자정 넘김), `vec-5`(배치 후보 필터·상한).
- APK jni CMake 사본 목록에도 두 TU를 추가(폰 링크 경로).

## 3. 남은 것 — 폰 런타임 (정직)

벡터를 **만들** 실행기는 아직 없다. docs/121 실측 기준:

- 폰 llama.cpp `llama-server` + EG2 Q8(310MB 텍스트 + 555MB mmproj), RSS ≈1.4GB.
- 텍스트 질의 0.23–0.33s, 이미지 22–74s/장(CPU). 1,000장 ≈ 8시간.
- ① 배치 워커(충전/야간/배터리 게이트 + `NextVectorBatch` 소비 + `SetVector` +
  sidecar 저장)는 정책/영속화가 준비됐으므로 다음 단계에서 실행기만 꽂으면 된다.
- 실행기 배포 형태: llama-server는 `libllamaserver.so`로 jniLibs에 넣어
  nativeLibraryDir에서 실행(W^X), 모델 gguf는 앱 `files/models/`로 **adb push**
  (865MB — APK에 넣지 않는다). 모델 부재 시 워커는 조용히 스킵하지 않고
  `[vectors] model absent`를 1행 남기고 대기한다(CLAUDE.md 규율).
- 질의 측 임베딩: 배치 때만 서버를 띄우면 낮에는 벡터 질의가 안 된다. v1은
  태그+텍스트를 1차(항상 동작), 벡터 질의는 서버가 살아 있을 때만(또는 후속
  텍스트 전용 경량 런타임). 이 결정은 런타임 탑재와 함께 확정한다.
- MRL 256 차원 권장: 저장 약 1KB/장(10k = 10MB), 랭킹 손실 작음.

## 4. 다음 단계 체크리스트

1. llama.cpp(PR #30054) arm64 크로스 빌드 → `libllamaserver.so` 봉입(메모리 여유 필요).
2. gguf 2종 폰 배포(`adb push`), 앱 시작 시 존재 확인 로그.
3. `VectorBatchWorker`(Android 전용) — 10분 폴링, 정책 통과 시 서버 스폰 →
   배치 순회 → sidecar 저장 → 서버 종료. 진행 로그는 stderr 1행/장.
4. 검색창 벡터 질의 연결(서버 생존 시) + RRF 융합(이미 배선됨).
5. 폰 실측: 야간 창 시뮬레이션(정책 파라미터 임시 조정), 회수 건수·소요 시간 기록.
