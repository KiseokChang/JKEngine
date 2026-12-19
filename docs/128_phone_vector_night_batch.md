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

## 5. 런타임 연결 as-built (2026-12-16)

- **프리빌트 재사용**: `engine/tmp/eg2/build-android/bin/`의 llama-server
  (arm64, PR #30054)와 공유 라이브러리 7종을 APK `jniLibs/arm64-v8a/`로
  복사 — `llama-server`는 `libllamaserver.so`, NDK의 `libomp.so` 동봉.
  `llvm-strip --strip-debug`로 252MB→**28MB**(jniLibs 총 88MB, APK 66MB).
- **모델 배치**: gguf 2종(310MB+555MB)을 폰 `files/models/`에 넣는다(내부
  저장소 = 재설치 -k 후에도 유지). 워커는 `models/` 또는
  `/storage/emulated/0/Download/jkmodel/` 순으로 찾는다.
- **전원 JNI**: 앱 UID는 `/sys/class/power_supply/battery/*`가 SELinux로
  Permission denied(실측) → `JkPower.java`(BatteryManager) + JNI 훅
  `JkPowerState(&charging,&pct)`. `MainActivity.onCreate`에서 `JkPower.init`.
- **워커**(`MediaService::VectorLoop`, Android): 60초 주기 →
  `state/vector_batch.json`(없으면 기본 01–06시·충전·15%·500장, `force`로
  게이트 우회 테스트) → 모델/서버 존재 확인(부재 1회 로그) → `NextVectorBatch`
  → llama-server 스폰(`--embeddings --mmproj --host 127.0.0.1 --port 18091
  --ctx-size 4096 --batch-size 4096 -t 4`) → **`/health` 200 대기**(TCP 리슨만
  보고 보내면 로드 중 400 — 폰 실측: model loaded 3.3s) → 이미지별
  base64→`/v1/embeddings`→`SetVector`→5장마다 sidecar → 종료.
- **정리**: `CreateKillOnCloseJob`/`AssignToJob`/`TerminateJobTree`로 프로세스
  그룹 킬(Spawn이 `/bin/sh -c`라 단독 `KillProcess`는 셸만 죽고 llama-server가
  고아로 남아 포트를 쥐는 것을 폰 실측).
- **프로토콜 실측(폰, 직접 curl)**: 중첩 content 이미지 요청 → HTTP 200,
  prompt_tokens 256, 24초/장(1.9MB PNG). 텍스트 질의 → 200. `/health` → 200.
- **미완**: APK 재설치 후 배치 워커 E2E 1장 회수 확인(adb 무선 연결이 끊겨
  설치 대기 — 재연결 후 force 설정으로 확인 예정).

### 5.1 실측에서 나온 2차 수형 — SplitHostPort가 fallbackPort를 무시 (2026-12-16)

- 워커 첫 실측: `llama-server` 스폰·모델 로드·`/health` 200까지 성공했지만
  이미지 임베딩이 **http 400 `invalid input type`**. 같은 JSON을 Termux curl로
  보내면 200(24초). 요청 본문 길이·앞부분은 curl과 바이트 일치(2,633,746B)였다.
- 진원: `HttpPostPlain("127.0.0.1", 18091, …)`이 실제로는 **11434**로 갔다 —
  `SplitHostPort`가 포트 없는 host에서 호출부 fallbackPort를 무시하고 늘 11434
  (Ollama 기본)로 덮어쓴다. 폰 Termux에 Ollama가 11434로 떠 있어서(실측 `ps`에
  ollama 존재) 거절 응답("invalid input type")을 받았다. 수형 = `*portOut`
  초기값(호출부 fallback) 존중, 0일 때만 11434. (JKLlmEngine 기존 호출은
  fallback=11434라 무변.)
- 부수 수형 2건: ① `HttpPostPlain`이 request를 `net::Send` 1회로 보내던 것 —
  raw send는 부분 전송 가능하므로 전체 전송 루프(1MB 청크)로 강화.
  ② 응답 수집이 `resp += buf`(NUL 종료 가정)이던 것 → `append(buf, got)`.
- 정리(Job) 수형은 실측 확인: 실패 배치 후에도 llama-server 프로세스 잔존 0
  (`CreateKillOnCloseJob`/`AssignToJob`/`TerminateJobTree` — 프로세스 그룹 킬).
- 재빌드 후 워커 E2E(force 1장) 확인 예정.

### 5.2 워커 E2E 성공 (2026-12-16, 디버그 APK, force 1장)

- `/health` 200 대기 → 이미지 1장 `/v1/embeddings` → **embedded id=1 dim=768 (1/1)**,
  `batch done embedded=1 failed=0`. 소요: 서버 로드 ~3s + 임베딩 ~25s.
- sidecar `state/media_vectors.json` 생성(9,874B, schema1 dim768 id1, 벡터 값이
  curl 실측과 동일 — `-0.076982833…`).
- Job 정리 확인: 배치 후 llama-server 프로세스 0.
- 부수 발견: 폰 Termux에 Ollama가 11434로 상시 실행 중 — SplitHostPort 수형이
  없었다면 임베딩 요청이 계속 Ollama로 갔을 것(실측 400).
- 테스트 후 `state/vector_batch.json`(force) 제거 → 기본 야간 정책으로 복귀.
  settings.json 배율은 사용자 원래 값 1.5로 복원.

## 6. 이월 (정직)

- 실제 야간 자동 실행(충전·01–06시)은 실시간 야간 대기 대신 `force` 설정으로
  같은 코드 경로를 검증했다(정책 판정은 selftest vec-4/4b, 전원 JNI는 실기기
  로드 확인 수준). 전원 상태 값의 실측 로그는 후속.
- 질의 측 텍스트 임베딩(검색 시 0.3s)은 미연결 — 현재 검색은 태그+텍스트.
  서버가 살아있을 때만 벡터 질의를 허용하는 배선은 후속.

### 5.3 배치 중 정책 재확인 + 질의측 텍스트 임베딩 (2026-12-18)

- 워커: 배치 시작과 **이미지마다** 정책 게이트를 재확인(`GateOpen` 람다 —
  충전 해제/배터리 하한/시간창 이탈 시 중단, `[vectors] gate closed mid-batch`).
  시작 시 `[vectors] gate open hour=.. charging=.. pct=.. force=..` 1행 로그.
- 질의 임베딩(검색 시 0.3s): `MediaQuery.semantic`(≤256B) 신설 — 갤러리 검색어가
  함께 전송되면 서버(`MediaService::QueryEmbed`)가 텍스트 전용 llama-server
  (`libllamaserver.so -m embeddinggemma-2-Q8_0.gguf --embeddings --port 18092
  --ctx-size 512 --batch-size 512 -t 2`, mmproj 없음)로 임베딩해 `vec`를 채운다.
  결과는 LRU 32 캐시(갤러리 재조회 반복 대응), 준비 대기 최대 4s, 실패 = vec
  없음(텍스트 필터 폴백). MediaService Start에서 백그라운드 스폰, Stop에서 Job 킬.
- 하이브리드 RRF 의미 정정: `vec`가 있으면 `text`는 **필터가 아니라 순위 채널** —
  태그/경로 불일치 항목도 벡터 채널에 실려 RRF 합집합 결과에 포함(이전엔 텍스트
  AND 필터가 의미 검색 후보를 잘라냈다). 셀프테스트 media-2o(합집합)·media-2p
  (semantic JSON).
- 텍스트 전용 서버 검증(Termux, 스트립 llama libs): 모델 로드 1.8s,
  `{"model":"embeddinggemma-2","input":"task: search result | query: 고양이"}`
  → HTTP 200, 11 tokens, **0.117s**, 768d. (APK 내부 QueryEmbed E2E는 폰 잠금
  해제 후.)

### 5.4 폰 릴리스 실측 — 벡터 로드·질의 임베딩 서버 (2026-12-19)

- 릴리스 0.21(빌드 32912be1, restore.flag로 state/models 복원) 부팅 후
  `adb forward tcp:18091 tcp:8091`으로 in-process HTTP 확인.
- 서버 로그(`/sdcard/Download/jk_srv.err.log` 원문):
  `media: vectors loaded 51` — 복원된 sidecar의 벡터 51건이 스토어에 로드됨.
  `[qembed] text llama-server pid=23550 port=18092 model_dir=models/` →
  모델 로드 `server_run_i: model loaded`·`listening on http://127.0.0.1:18092`.
- APK 내부 질의 임베딩 서버 직접 검증: `adb forward tcp:18092 tcp:18092` →
  `POST /v1/embeddings`(`task: search result | query: mountain`) →
  **HTTP 200·0.246s·dim=768·norm=1.0**(11 토큰). Termux 실측 0.117s 대비
  APK 내 서버 실측 0.246s.
- 갤러리 `/talk` "갤러리 열어줘" → `Launch gallery` ok → `/shot` 캡처에서
  검색창·썸네일 목록 정상 표시.
- **남은 수동 게이트 1건(정직)**: 검색창 입력으로 `MediaQuery.semantic` →
  `QueryEmbed` → 하이브리드 RRF까지의 UI E2E는 자동 주입 불가 —
  `adb shell input -d 2 tap`으로 검색창/필터 칩을 탭해도 엔진 화면에 무반응
  (DeX 표면에 주입 미도달 — 기존 원존 재확인). 사용자가 DeX/TV에서 갤러리
  검색창에 질의어를 입력해 결과(의미 검색 + 배지)를 눈으로 확인하는 1회
  실측이 남는다. 코드 경로 자체는 셀프테스트 media-2o/2p + Termux curl로
  검증된 상태.
