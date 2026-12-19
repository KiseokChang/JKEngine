// src/orch/JKOrchShell.cpp — docs/125 §6 후속 셸 실행기 본체.
// 파이프 배수·킬 규약은 JKLlmEngine.cpp의 턴 루프 선례를 그대로 따른다:
// stdout/stderr 동시 배수(파이프 만석 교착 방지), KILL_ON_JOB_CLOSE 잡으로
// 손자 프로세스까지 회수(파이프를 쥔 손자가 남으면 Read가 영원히 안 끝난다).
#include "../../include/orch/JKOrchShell.h"

#include <chrono>
#include <string>
#include <thread>
#include <utility>

#include "../../include/process/JKProcess.h"

namespace jk {
namespace orch {

namespace {

constexpr int kErrBrokenPipe = 109;  // ERROR_BROKEN_PIPE (어댑터 관측 계약)
constexpr int kErrNoData = 232;      // ERROR_NO_DATA (파이프 닫힘)

}  // namespace

OrchExecutor MakeShellExecutor(const ShellExecOptions& opt,
                               std::shared_ptr<std::atomic<bool>> cancel) {
    ShellExecOptions o = opt;
    return [o, cancel](const OrchStep& step, std::string* output,
                       std::string* error) -> bool {
        if (output) output->clear();
        auto fail = [&](const char* e) {
            if (error) *error = e;
            return false;
        };
        if (step.run.empty()) return fail("empty_run");
        if (cancel && cancel->load()) return fail("cancelled");

        jk::process::SpawnOptions so;
#ifdef _WIN32
        so.commandLineUtf8 = "cmd.exe /C " + step.run;
#else
        // posix Spawn이 /bin/sh -c로 감싼다 — run을 그대로 명령 문자열로.
        so.commandLineUtf8 = step.run;
#endif
        so.workingDir = o.workingDir;
        so.hideWindow = true;
        so.inheritedStdioPipes = true;
        const jk::process::SpawnResult sp = jk::process::Spawn(so);
        if (!sp.ok) return fail("spawn_failed");

        void* readOut = sp.stdoutRead;
        void* readErr = sp.stderrRead;
        void* jobTree = jk::process::CreateKillOnCloseJob();
        if (jobTree) jk::process::AssignToJob(jobTree, sp);

        const auto started = std::chrono::steady_clock::now();
        const auto timeout =
            std::chrono::milliseconds(o.timeoutMs > 0 ? o.timeoutMs : 1);
        bool outOpen = true, errOpen = true;
        bool killed = false;
        bool truncated = false;
        std::string captured;
        char chunk[4096];
        while (outOpen || errOpen) {
            bool progressed = false;
            if (outOpen) {
                uint32_t avail = 0;
                int broken = 0;
                if (jk::process::PeekPipeAvail(readOut, &avail, &broken) &&
                    avail > 0) {
                    const int got = jk::process::ReadPipeData(
                        readOut, chunk, sizeof(chunk));
                    if (got > 0) {
                        progressed = true;
                        if (output) {
                            const size_t room =
                                captured.size() < o.maxOutputBytes
                                    ? o.maxOutputBytes - captured.size()
                                    : 0;
                            if (static_cast<size_t>(got) > room) {
                                truncated = true;
                                captured.append(chunk, room);
                            } else {
                                captured.append(chunk,
                                                 static_cast<size_t>(got));
                            }
                        }
                    } else {
                        outOpen = false;  // EOF / 오류 — 이 파이프 종료
                    }
                } else if (broken == kErrBrokenPipe ||
                           broken == kErrNoData) {
                    outOpen = false;
                }
            }
            if (errOpen) {
                // stderr는 버린다 — 파이프 만석 교착 방지용 배수만.
                uint32_t avail = 0;
                int broken = 0;
                if (jk::process::PeekPipeAvail(readErr, &avail, &broken) &&
                    avail > 0) {
                    const int got = jk::process::ReadPipeData(
                        readErr, chunk, sizeof(chunk));
                    if (got > 0) {
                        progressed = true;
                    } else {
                        errOpen = false;
                    }
                } else if (broken == kErrBrokenPipe ||
                           broken == kErrNoData) {
                    errOpen = false;
                }
            }
            if (cancel && cancel->load()) {
                if (jobTree) jk::process::TerminateJobTree(jobTree, 1);
                killed = true;
                break;
            }
            if (std::chrono::steady_clock::now() - started >= timeout) {
                if (jobTree) jk::process::TerminateJobTree(jobTree, 1);
                killed = true;
                break;
            }
            if (!progressed) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        jk::process::CloseHandleLike(readOut);
        jk::process::CloseHandleLike(readErr);
        jk::process::WaitForExit(sp.process, 5000);
        uint32_t exitCode = 0;
        const bool haveExit = jk::process::GetExitCode(sp.process, &exitCode);
        jk::process::CloseHandleLike(sp.process);
        if (jobTree) jk::process::CloseHandleLike(jobTree);  // 닫힘 = 트리 킬

        if (killed) {
            const bool cancelled = cancel && cancel->load();
            return fail(cancelled ? "cancelled" : "timeout");
        }
        if (truncated) return fail("output_too_large");
        if (!haveExit || exitCode != 0) return fail("nonzero_exit");
        if (output) *output = std::move(captured);
        return true;
    };
}

}  // namespace orch
}  // namespace jk
