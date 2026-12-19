// include/orch/JKOrchShell.h — RunOrch용 셸 실행기 (docs/125 §6 후속).
// 각 스텝의 run 문자열을 플랫폼 셸로 실행한다(Windows: cmd.exe /C,
// posix: /bin/sh -c — jk::process::Spawn 경유). 성공 = 종료 코드 0,
// 출력 = 캡처한 stdout(상한 maxOutputBytes 초과 = 실패, 잘린 출력을 성공으로
// 위장하지 않는다). 출력 계약(required/expect) 검증은 RunOrch 몫.
#ifndef JK_ORCH_SHELL_H
#define JK_ORCH_SHELL_H

#include <atomic>
#include <cstddef>
#include <memory>
#include <string>

#include "JKOrchCore.h"

namespace jk {
namespace orch {

struct ShellExecOptions {
    std::size_t maxOutputBytes = 64 * 1024;  // stdout 캡처 상한
    int timeoutMs = 120 * 1000;              // 스텝당 총 제한 시간(명령 트리 킬)
    std::string workingDir;                  // 빈 문자열 = 상속
};

// cancel이 true가 되면 실행 중인 명령 트리를 종료하고 실패로 돌아온다
// (서버 종료 시 워커 join 대기 폭주 방지). nullptr = 취소 없음.
OrchExecutor MakeShellExecutor(const ShellExecOptions& opt,
                               std::shared_ptr<std::atomic<bool>> cancel);

}  // namespace orch
}  // namespace jk

#endif  // JK_ORCH_SHELL_H
