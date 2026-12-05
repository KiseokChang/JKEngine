# 121 — EmbeddingGemma 2 실측 스파이크: PC + 폰 (2026-12-05)

요약본: 기억창고 `common/embeddinggemma2.md` (I:/progwork/MyMemoryBank)

목적: 갤러리 "사진 객체 검색"에 EmbeddingGemma 2(EG2)를 쓸 수 있는지,
"여러 객체 중 하나" 질의가 되는지, 폰에서 실제로 돌아가는지를 **실측**으로 판정.

## 0. 결론

1. **EG2 이미지 임베딩은 객체 언급 질의에 강하다** — 11장 중 작은 개·사람·
   브로콜리·만두까지 top-1로 잡았다. 단, 단일 벡터라 위치·개수는 불가.
2. **Ollama로는 이미지 임베딩 불가** — `/api/embed`는 텍스트 전용(공식 스키마).
   이미지는 sentence-transformers(PC) 또는 llama.cpp `llama-server`(폰).
3. **폰에서 동작은 한다** — Snapdragon 888 CPU에서 텍스트 질의 **0.23~0.33s**,
   이미지 1장 **22~74s**. 질의 측은 실용, 대량 인덱싱은 부적합.
4. 따라서 갤러리는 **인덱싱은 PC/GPU·야간 배치(또는 경량 검출 태그)**,
   **질의 임베딩은 폰**이 현실적. 폰 NPU(LiteRT) 경로는 별도 작업.

## 1. PC 실측 (sentence-transformers 6.3, BF16/FP32)

- 모델: `google/embeddinggemma-2` (740M, BF16 체크포인트)
- 이미지 인코딩: FP32 **9.4s/장**, BF16 **57.6s/장**(이 CPU는 BF16 에뮬레이션이
  느림 — 카드 계약상 FP16 금지, CPU는 FP32 권장)
- 데이터: Wikimedia Commons 11장(라이선스 자유) — 고양이 2, 개 2, 사람 다수,
  자동차 2, 나무/공원, 음식 2, 새, 시장 인파
- 단일 객체 질의 10개: **hit@1 10/10, hit@3 10/10**
  - `개` → 작은 두 마리가 우하단에 있는 `person_dog` 1위(큰 개 그림 제침)
  - `브로콜리`·`만두` → 여러 접시 사이의 `table_food` 1위
- 복합 질의 5개: **hit@1 5/5** (`개를 산책시키는 사람`, `건물 앞에 주차된 차`,
  `테이블 위의 음식`, `가지에 앉은 새`, `소파 위의 고양이`)
- 캡션+태그(같은 모델 텍스트 임베딩, 5장 셋): 10/10 — 점수 폭은 캡션이 약간 높음.
  단 캡션은 VLM이 사진마다 생성해야 함(자동 파이프라인 비용).

## 2. 폰 실측 (SM-F926N / Snapdragon 888 / Android 15 / 11.6GB)

경로: llama.cpp (PR #30054 `gemma-embedding2`, b11454+)를 NDK 28.2로
arm64-v8a 크로스 빌드 → `llama-server` + `--mmproj`로 실행.

```
m - embeddinggemma-2-Q8_0.gguf (310MB, 텍스트)
   + mmproj-embeddinggemma-2-Q8_0.gguf (555MB, 비전/오디오)
llama-server --embeddings --mmproj ... --ctx-size 4096 --batch-size 4096 -t 6
```
- 서버 RSS: **≈1.4GB** (피크 1.46GB) — 11.6GB 기기에서 여유.
- 텍스트 질의 `/v1/embeddings`: **0.23~0.33s** (웜, 11토큰), 모델 로드 ~2s.
- 이미지 임베딩: **22~74s/장** (같은 요청 반복 측정: 28.6/27.8s,
  이미지별 21.9~74.0s — 그림/복잡도에 따라 변동).
- llama.cpp Android는 **CPU(NEON/OpenMP)만** 사용 — Adreno/Hexagon NPF 미사용.

**PC 대비 랭킹 일치** (6장 서브셋):

| 질의 | PC top3 | 폰 top3 |
|---|---|---|
| 개 | person_dog .643 / dog_portrait .627 / car_street .610 | person_dog .644 / dog_portrait .627 / car_street .614 |
| 사람 | person_dog .617 / car_street .614 / bird_branch .608 | car_street .624 / person_dog .618 / table_food .608 |
| 자동차 | car_street .626 / table_food .598 / cat_sofa .592 | car_street .632 / table_food .593 / cat_sofa .590 |
| 음식 | table_food .676 / bird_branch .616 / car_street .592 | table_food .670 / bird_branch .599 / car_street .598 |
| 새 | bird_branch .688 / car_street .627 / table_food .621 | bird_branch .675 / car_street .635 / table_food .613 |

- 점수 차 ≤0.02 (Q8 양자화 잡음).
- `사람`만 top-1이 뒤집힘: PC도 1·2위 차 0.003, 폰도 0.006 — 사실상 동률이고
  두 사진 모두 사람이 있음(빈티지 자동차 사진의 남성들). 실패 아님.

## 3. 갤러리 적용 판정

- **질의 측 임베딩(폰)**: 0.3s — 실용. 검색창에서 텍스트 → 벡터 → KNN.
- **이미지 인덱싱(폰)**: 30s/장 기준 1,000장 ≈ 8시간, 10,000장 ≈ 3.5일.
  최초 1회·충전 중 배치는 가능하나 일상 증분에 부적합.
- **권장 구조**:
  1. 경량 검출(YOLO/MobileNet-SSD) → 객체 태그(문자열) — 폰에서 빠름, 정확.
  2. EG2 이미지 벡터 — PC GPU/클라우드/야간 배치로 생성, 인덱스에 저장.
  3. 텍스트 질의 임베딩 — 폰 llama.cpp 또는 태그 BM25.
  4. RRF로 태그·캡션·벡터 결합.
- **비용**: VLM 캡션은 이미지 1장당 토큰 생성이라 EG2 임베딩보다 10~100배.
  개인 갤러리 증분(100장/일)이면 절대량은 감당 가능하나, 폰에선 발열·배터리.

## 4. 재현 절차(요약)

```
# PC (sentence-transformers)
model = SentenceTransformer("google/embeddinggemma-2")
img_emb = model.encode([{"image": path}], normalize_embeddings=True)
q_emb   = model.encode([q], prompt_name="SearchQuery", ...)
# 문서는 prompt_name="Document" 또는 "title: {t} | text: {c}"

# 폰 (llama.cpp)
cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 \
  -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
  -DLLAMA_BUILD_SERVER=ON -DGGML_NATIVE=OFF ...
llama-server -m embeddinggemma-2-Q8_0.gguf --mmproj mmproj-embeddinggemma-2-Q8_0.gguf \
  --embeddings --host 127.0.0.1 --port 18091 --ctx-size 4096
# 이미지 요청 (중요: image_url은 input 항목의 content 안에 중첩)
{"model":"...","input":[{"content":[{"type":"image_url",
  "image_url":{"url":"data:image/jpeg;base64,..."}}]}]}
```

## 5. 함정 기록

- Ollama `/api/embed`는 `input`이 문자열/문자열 배열뿐 — 이미지 객체 불가.
- Ollama 라이브러리 태그 페이지의 context 256K와 모델 카드 8K가 불일치.
- llama-embedding CLI에는 mmproj 옵션이 없음 — 이미지는 `llama-server`
  `/v1/embeddings`의 **중첩 content** 형식만 동작(구 `image_data` 형식은 200을
  주고 조용히 무시).
- 모델 프리픽스는 `search_query:`가 아니라 `task: search result | query: ...` /
  `title: ... | text: ...` (E5/BGE 관례와 다름).
- FP16 금지(카드 명시) — CPU는 FP32, 폰은 Q8/BF16.
- 폰 테스트 산출물(1.4GB)은 측정 후 삭제; PC 산출물은 `engine/tmp/eg2/`(gitignore).
