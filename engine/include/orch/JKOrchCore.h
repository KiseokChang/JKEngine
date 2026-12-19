// include/orch/JKOrchCore.h — 결정적 오케스트레이션 최소 코어 (docs/107 §6
// 권고안 ②~⑤, docs/125). ruflo 실기동 파일럿(docs/107 §9)의 결론 — "학습·
// 메모리는 후속, 실전 가치의 대부분은 ①~⑤" — 을 우리 코드 안에서 다시
// 구현하는 대신 **필요한 다섯 축만** 순수 라이브러리로 갖는다:
//
//   ① 결정 파이프라인 정의 — OrchSpec/OrchStep, JSON 입력.
//   ② 병렬 축 — Levels()가 같은 깊이의 독립 스텝 묶음을 준다(실행은 결정론
//      우선으로 순차 — 병렬화는 호출부의 실행기 선택).
//   ③ 출력 계약 — required_keys(JSON 최소 스키마) + expect_contains.
//   ④ runId 재개 — state/orch/<run_id>.jsonl 이력에서 성공 스텝을 건너뛴다.
//   ⑤ 결정 원장 — 모든 시도/재개를 append-only JSONL로 남긴다(출력 원문은
//      남기지 않는다 — 길이/해시만: 비밀·로그 유출 방지).
//
// 에이전트 스폰/수명주기는 이 코어의 밖이다 — 실행기는 호출부가 넣는다
// (창 서버 spawn/LLM 턴/스크립트 — 어떤 것이든 std::function 하나).
//
// 순수 계약: 파일 I/O는 원장·이력에만. 스레드·시간 의존 없음(ts는 호출
// 시각을 기록할 뿐 판정에 쓰지 않는다). 예외 없음(오류는 문자열/코드).
#ifndef JK_ORCH_CORE_H
#define JK_ORCH_CORE_H

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace jk {
namespace orch {

struct OrchStep {
    std::string id;  // [A-Za-z0-9._-]{1,64}, 스펙 내 유일
    std::string run; // 실행 명령/프롬프트 원문 — 해석은 실행기 소관
    std::vector<std::string> needs;         // 선행 스텝 id(≤32)
    std::vector<std::string> required_keys; // 출력 JSON 필수 키(≤16)
    std::string expect_contains;            // 출력 부분 문자열(비면 생략)
    int max_attempts = 1;                   // 1..3
};

struct OrchSpec {
    std::string name;  // ≤64, 비면 run 파일명 표기용으로 "spec"
    std::vector<OrchStep> steps;  // 1..64

    // 명세 지문 — 재개 판정용(FNV-1a 64bit, 16 hex). 같은 run_id에 다른
    // 명세로 이어붙이는 사고를 막는다.
    std::string Sha() const;
};

// JSON → OrchSpec. 형식 위반·중복 id·미지 needs·순환은 전부 false+err
// (fail-closed). 예상 JSON:
// {"name":"x","steps":[{"id":"a","run":"...","needs":["b"],"required":["k"],
//   "expect":"ok","attempts":2}, ...]}
bool ParseOrchSpec(const std::string& json, OrchSpec* out, std::string* err);

// 결정론적 위상 순서 — 준비된 스텝 중 스펙 인덱스가 가장 작은 것부터.
// 순환/미지 참조 = false.
bool TopoOrder(const OrchSpec& spec, std::vector<std::size_t>* order,
               std::string* err);

// 병렬 축 — 레벨별 독립 스텝 묶음. 레벨 안은 스펙 인덱스 오름차순.
bool Levels(const OrchSpec& spec, std::vector<std::vector<std::size_t>>* levels,
            std::string* err);

struct OrchStepOutcome {
    std::size_t index = 0;
    int attempts = 0;
    bool ok = false;
    bool reused = false;   // 이력에서 성공 확인 — 실행 안 함
    bool skipped = false;  // 선행 실패로 실행 불가
    std::string error;
};

struct OrchRunResult {
    bool ok = false;
    bool resumed = false;      // 기존 원장에 이어 실행했나
    int ran = 0;               // 이번 실행에서 돌린 스텝 수
    int reused = 0;            // 이력에서 재사용한 스텝 수
    int failed_index = -1;     // 첫 실패/스킵 인덱스(-1 = 없음)
    std::string error;        // 실행 자체 불가 사유(원장/명세)
    std::vector<OrchStepOutcome> outcomes;
};

// 실행기 — 성공 여부와 함께 출력(검증용)을 돌려준다. 출력 원문은 원장에
// 저장하지 않는다(길이/해시만).
using OrchExecutor =
    std::function<bool(const OrchStep& step, std::string* output,
                       std::string* error)>;

// [2026-12-19 docs/125 §8] 실행 옵션 — 기본(nullptr)은 기존 결정론 순차
// 동결(하위 호환). parallel = Levels()의 같은 레벨 독립 스텝을 동시 실행
// (원장 행은 레벨 순·스펙 인덱스 오름차순으로 결정론 기록 — 실행기 출력은
// 실행 순서와 무관하게 각 스텝의 시도마다 그대로 한 행).
struct OrchRunOptions {
    bool parallel = false;
    int maxConcurrency = 0;  // 0 = 레벨 크기 전체, 상한 8(호출부 폭주 방지)
};

// run_id 규약: [A-Za-z0-9._-]{1,64}, "."/".." 금지. state_dir 아래 orch/
// 에 원장을 둔다(부모 폴더는 호출부가 보장). 기존 원장이 있고 명세 지문이
// 다르면 실행 거부(ok=false, error에 "spec"). 원장 쓰기 실패도 거부 —
// 감사 없는 실행은 하지 않는다.
OrchRunResult RunOrch(const OrchSpec& spec, const std::string& run_id,
                      const std::string& state_dir,
                      const OrchExecutor& exec,
                      const OrchRunOptions* options = nullptr);

// 원장 요약(감사 표면) — 마지막 실행의 스텝 상태 표를 사람이 읽는 한 덩어리로.
// 원장 부재/파손 = 빈 문자열(호출부 정직 안내).
std::string LedgerSummary(const std::string& state_dir,
                          const std::string& run_id);

// run_id 규약 검사(호출부·테스트 공용).
bool ValidRunId(const std::string& run_id);

}  // namespace orch
}  // namespace jk

#endif  // JK_ORCH_CORE_H
