# 125. 오케스트레이션 최소 코어 MVP (2026-12-10)

> 근거: docs/107 §6 권고 2 — "자체 제작 최소 코어 5축(에이전트 스폰·수명주기 /
> 결정적 파이프라인 / JSON 스키마 강제 / runId 재개 / 결정 원장)이 실전 가치의
> 대부분". 파일럿(docs/107 §9)은 ruflo 도입의 대가(51초 콜드, 전역 설정 개조,
> unsigned 플러그인의 셸/네트워크 권한)를 실측했다. 이 문서는 그 5축 중
> **코드로 남길 수 있는 4축**을 순수 라이브러리 `include/orch/JKOrchCore.h`로
> 착지시킨 기록이다.

> 관련: 이 코어는 docs/107 §6 권고 2의 후속이다 — 파일럿(§9)의 대가 실측은
> 그 문서가 소유하고, 여기서는 5축 중 코드로 남길 4축을 구현했다.

## 1. 무엇을 만들었나

| 축 | 구현 | 계약 |
|---|---|---|
| ① 결정적 파이프라인 | `OrchSpec`/`OrchStep`, `ParseOrchSpec` | JSON 입력, 1..64 스텝, id 중복/미지 needs/순환 = 파스 거부(fail-closed) |
| ② 병렬 축 | `Levels()` | 같은 깊이의 독립 스텝 묶음. 실행은 결정론 우선 순차 — 병렬화는 실행기 선택 |
| ③ 출력 계약 | `required_keys` + `expect_contains` | JSON 최소 스키마(필수 키 존재). required가 있으면 출력은 **단일 JSON 값**이어야 한다 |
| ④ runId 재개 | `RunOrch(spec, run_id, state_dir, exec)` | `state/orch/<run_id>.jsonl`의 성공 스텝 재사용. **명세 지문(FNV-1a) 불일치 = 재개 거부** |
| ⑤ 결정 원장 | 원장 JSONL + `LedgerSummary` | 모든 시도/재개의 append-only 기록. 출력 원문은 저장하지 않고 길이·해시만(비밀·로그 유출 방지) |

에이전트 스폰·수명주기는 **엔진 밖**이다 — 실행기(`OrchExecutor`)는 창 서버
스폰, LLM 턴, 스크립트 등 어느 것이든 호출부가 넣는다. 이 코어는 "무엇을 어떤
순서로, 어떤 계약으로, 어디서 재개하고 무엇을 감사하는가"만 고정한다.

## 2. 원장 형식 (`state/orch/<run_id>.jsonl`)

```
{"kind":"run","run_id":"...","spec_sha":"<16hex>","spec":"...","ts":...}
{"kind":"step","step":"a","attempt":2,"status":"ok","ts":...,
 "out_len":123,"out_sha":"<16hex>","err":""}
{"kind":"end","ok":1,"ran":2,"reused":1,"ts":...}
```

- 실패 시도도 남긴다(status:"fail"). `err`는 **생성된 분류어**(missing key k /
  expect mismatch / output not json / exec_failed)만 — 실행기 원문 오류·출력은
  기록하지 않는다(사내 비밀·로그 계약).
- 재개는 "이 스텝 id에 status ok가 한 번이라도 있으면 완료"로 판정한다.
- 원장 append 실패 = 실행 중단(감사 없는 실행 금지 — CLAUDE.md 규율).
- 명세 지문 = name + 각 스텝의 id/needs/run/required/expect/attempts 정준 표기.

## 3. 실행 의미

- 순서: `TopoOrder` — 준비된 스텝 중 **스펙 인덱스가 가장 작은 것**부터(선언
  순서와 무관하게 결정론, 동점은 표기 순서).
- 실패: 해당 스텝의 의존자만 skip(실행 0), 독립 스텝은 계속 실행 — 파이프라인
  전체를 세우지 않으면 감사가 더 완전해진다. 최종 ok = 실패/스킵 0.
- 재시도: `attempts` 1..3(기본 1), 시도마다 원장 1행.

## 4. 검증 (실측)

셀프테스트 **1,170 PASS** (RC=0), orch-1..10:

- orch-1 위상 순서(선언 역순 c,a,b → a,b,c), orch-2 레벨(깊이별).
- orch-3a/b/c 순환·중복 id·미지 needs 파스 거부.
- orch-4a/b 첫 시도 실패 → 재시도 성공(attempts=2), 의존 순서 유지.
- orch-5 required 키 누락 = 실패(출력은 단일 JSON 값 계약).
- orch-6 선행 실패 → 의존 스텝 skip(실행기 호출 0).
- orch-7 재개 — 성공 스텝 재사용(reused=1), 실패 지점만 실행(ran=1).
- orch-8 원장 요약(재개 후 result ok), orch-9 명세 지문 불일치 거부,
  orch-10 run_id 규약(".." 포함 거부)·실행기 부재 거부.

## 5. 이월 (정직)

- **병렬 실행**은 레벨 정보만 제공 — 동시 실행은 실행기/호출부 몫(스레드 풀은
  서버 소유). 결정론 우선 MVP.
- **에이전트 레지스트리**(ruflo의 `agent spawn` = DB 항목)는 만들지 않았다 —
  JKEngine의 스폰/수명주기는 창 서버가 이미 소유한다. 이 코어는 그 위의 실행
  순서·계약·원장 층만 갖는다.
- 학습·메모리·라우팅(ruflo `hooks route`류)은 docs/107 권고대로 MVP 밖.
- APK의 jni/CMakeLists.txt는 엔진 소스 목록을 **사본**으로 흡수한다 — 이
  코어를 폰에서 쓰려면 그 목록에 `src/orch/JKOrchCore.cpp`를 추가해야 한다
  (현재 APK는 이 코어를 링크하지 않는다 — 호출부 없음, 링크 오류 0).
- 서버 도구(`orch_run`/`orch_status`) 노출은 후속 — 도구 계약·권한 매트릭스
  (44종) 개정이 필요해 별도 단계로 둔다.

## 6. 서버 노출 (2026-12-18 3순위)

- `orch_status` 도구 노출(읽기 전용, gate none/allow): `args.runId` →
  `LedgerSummary(StateDir(), runId)` — 원장 부재 = `{"ok":false,"error":"no_ledger"}`.
  권한 매트릭스 44행(day_summary_history·orch_status 신설), 108-3a 갱신.
- `orch_run`은 이월: permission ask 승인 대기(`pendingApprovals_`)의 지연 응답
  배관 — 파이프라인은 임의 길이 명령이라 서버 루프에서 동기 실행하면 전체
  데스크톱이 멈춘다. app_tool의 `deferred`(HandleToolResult가 회송) 같은 지연
  응답 큐가 선행 조건.

## 7. orch_run 구현 (2026-12-19 — §6 이월 소각)

- **도구**: `{"tool":"orch_run","args":{"runId":"...","spec":{...}}}` —
  `spec`은 `ParseOrchSpec` JSON 객체 원문(`GetObjRaw`). `bad_run_id` /
  `bad_spec`는 즉답, 게이트는 `server/ask` 기본(`permissions.json`의
  `orch_run` 값: allow=무승인, deny=거부).
- **승인 페이로드**: kind `orch_run`으로 파킹. `agent.approval_request` 이벤트에
  `runId`·`steps`(스텝 수)·`title`(runId + 스텝 명령 요약, 200B 상한, UTF-8
  경계 절단)을 싣는다. jkchat 승인 스트립은 `[오케스트레이션] <title>`로 표시.
  승인 시점에 게이트 재검사(files_access 선례) 후 실행.
- **지연 응답 배관**: `DeferredReply` 큐(`deferredMutex_`)에 워커 스레드가 넣고
  서버 루프 `ProcessPendingMessages`가 `FlushDeferredRepliesUnsafe`로 요청자
  연결에 회송한다(연결 id 저장 — 포인터 금지). allow 경로도 동일하게
  `replied=false` + 워커(서버 루프 비블록).
- **실행기**: `MakeShellExecutor`(`include/orch/JKOrchShell.h`) — 스텝 `run`을
  플랫폼 셸로 실행(Win: `cmd.exe /C`, posix: `/bin/sh -c`). stdout 캡처
  (`maxOutputBytes` 초과 = 실패, 잘린 출력을 성공으로 위장하지 않음),
  stderr는 배수만, 스텝당 120s 타임아웃 + `KILL_ON_JOB_CLOSE` 잡으로 명령
  트리 킬. 성공 = 종료 코드 0.
- **응답**: `{"ok":bool,"runId","resumed","ran","reused","failed_index",
  "error"?,"summary"?}`. 워커는 `StateDir()/orch/<runId>.jsonl` 원장에 기록.
  `Stop()`은 취소 신호 후 워커 join(수명 보장).
- **검증**: 셀프테스트 1,195 PASS(108-3a 45행). 격리 서버 실동작 3경로 —
  allow(지연 응답 ok·ran=2·원장), ask(approval_request 수신 → approve →
  원 요청자에 지연 응답), deny(permission_denied).

## 8. 병렬 스텝 + MCP 도구 노출 (2026-12-19)

- **병렬 실행**: `OrchRunOptions{parallel, maxConcurrency}` (기본 nullptr = 기존
  결정론 순차 동결). `parallel=true`이면 `Levels()`의 같은 깊이 독립 스텝을
  워커 스레드 풀(기본 최대 8)로 동시 실행. 실패 의존 스텝은 순차와 동일하게
  skip, 독립 스텝은 계속. 원장 행은 **레벨 순·스펙 인덱스 오름차순** 결정론
  기록(실행기 출력은 스텝별 시도마다 한 행). 재개·지문·출력 계약 불변.
- **`orch_run` args 확장**: `parallel: 1`(0/1 정수) → 병렬 실행. 승인 파킹
  (`PendingApproval.orchParallel`)도 승인 시점 실행까지 승계.
- **MCP 노출(jkagentd)**: `tools/list` 정적부에 `orch_status`·`orch_run`
  스키마 추가(코어 35종), `IsKnownTool`·`LoadPermissions` 등록, tools/call은
  args 원문 패스스루(orch_run은 서버 ask 게이트+지연 응답 — MCP 호출은 승인
  해소·파이프라인 완료까지 블록). 셀프테스트 동적 합성 기대 행 38로 갱신
  (종전 35는 window_frame 추가 후 미갱신이던 수치 — 실측 38).
- **셀프테스트**: 1,202 PASS 0 failure — orch-11a/b/c(병렬 동시 활성 maxActive=2·
  outcome 순서·원장 순서), orch-12a/b(병렬 실패 의존 skip·독립 계속),
  orch-13(병렬 재개 ran=0). jkagentd `--selftest` 0 failures.
- **실측(격리 서버)**:
  - 병렬: 레벨0 두 스텝이 각각 ~2초(`ping -n 3`) 명령 → 전체 **2,360ms**
    (순차라면 ~4.3초), 원장 a·b 동일 타임스탬프 + c 의존 실행, `ran=3`.
  - MCP 경유: `orch_status` → 원장 요약, `orch_run`(spec 객체 패스스루) →
    지연 응답 `ok:true, ran:1`, 원장 생성 확인.
- 사용 예(도구 args):
  `{"runId":"nightly","parallel":1,"spec":{"name":"demo","steps":[{"id":"a","run":"echo {\"v\":1}","required":["v"]},{"id":"b","run":"echo {\"v\":2}","required":["v"]},{"id":"c","run":"echo done","needs":["a","b"],"expect":"done"}]}}`
