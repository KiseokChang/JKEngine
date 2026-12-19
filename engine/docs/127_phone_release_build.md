
## 10. 2026-12-19 — release_11 (배율 창/컬럼·orch_run 포함) 폰 반영

- 빌드: PC 여유 6.5GB에서 `assembleRelease` **4m41s SUCCESS** —
  `app-release.apk` 61,787,263B, 서명 `7897ae23…`(릴리스 키 동일),
  `classes.dex` BUILD_SHA=**257a1e84**, `libjkdesk.so`에 `orch_run` 포함.
- 설치: `/data/local/tmp` push(242s) + `pm install -r` Success
  (`lastUpdateTime 2026-12-19 14:25:14`, 데이터 보존).
- 실기기 검증:
  - logcat `BUILD_SHA=257a1e84`·FATAL 0, `/talk "정리 이력"` →
    `DaySummaryHistory`(기존 이력 보존 원문).
  - exported log(`/sdcard/Download/jk_srv.err.log`) — `media: vectors loaded 51`,
    `[qembed] text llama-server pid=28495 port=18092 model_dir=models/`
    (release_10에서 확인한 벡터·질의 임베딩 스택이 재기동 후에도 유지).
  - **배율 창 실측**: 폰 settings.json `text.font_scale=1.5` 명시 상태에서
    `/talk "갤러리 열어줘"` → `/shot` 캡처에서 갤러리 창이 720x560→**1080x840**
    (1.5배)로 커지고 칩·검색창·버튼·글자가 함께 커져 표시됨(docs/130 §8 실기기 확인).
