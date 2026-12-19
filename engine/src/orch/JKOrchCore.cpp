// src/orch/JKOrchCore.cpp — 결정적 오케스트레이션 최소 코어 구현(docs/125).
// 계약 전문은 include/orch/JKOrchCore.h. 순수 — 스레드·시간 의존 판정 없음.
#include <orch/JKOrchCore.h>

#include <agent/JKAgentJson.h>
#include <json/JKJson.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace jk {
namespace orch {
namespace {

bool IdChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

bool ValidId(const std::string& s) {
    if (s.empty() || s.size() > 64) return false;
    if (s == "." || s == "..") return false;
    for (char c : s) {
        if (!IdChar(c)) return false;
    }
    return true;
}

std::uint64_t Fnv1a(const std::string& s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

std::string Hex64(std::uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(v));
    return std::string(buf);
}

long long NowMs() {
    return static_cast<long long>(std::time(nullptr)) * 1000;
}

// 문자열 배열 필드 원문 파스 — raw는 이미 배열 리터럴("[...]").
bool ParseStrArray(const std::string& raw, std::size_t maxItems,
                   std::size_t maxLen, std::vector<std::string>* out,
                   std::string* err, const char* what) {
    agent::AgentJson doc("{\"k\":" + raw + "}");
    int n = 0;
    if (!doc.ok() || !doc.GetArraySize("k", n)) {
        *err = std::string(what) + " must be a string array";
        return false;
    }
    if (n < 0 || static_cast<std::size_t>(n) > maxItems) {
        *err = std::string(what) + " too many items";
        return false;
    }
    for (int i = 0; i < n; ++i) {
        std::string v;
        if (!doc.GetArrValStr("k", i, v) || v.empty() || v.size() > maxLen) {
            *err = std::string(what) + " item invalid";
            return false;
        }
        out->push_back(std::move(v));
    }
    return true;
}

// 원장 append — 실패 = false + err. 감사 없는 실행 금지 계약의 근간.
bool LedgerAppend(const std::string& path, const std::string& line,
                  std::string* err) {
    std::FILE* f = std::fopen(path.c_str(), "ab");
    if (!f) {
        *err = "ledger open failed";
        return false;
    }
    const std::size_t wrote = std::fwrite(line.data(), 1, line.size(), f);
    std::fflush(f);
    std::fclose(f);
    if (wrote != line.size()) {
        *err = "ledger write failed";
        return false;
    }
    return true;
}

bool ReadAll(const std::string& path, std::string* out, bool* exists) {
    *exists = false;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    *exists = true;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz > 0) {
        out->resize(static_cast<std::size_t>(sz));
        const std::size_t n = std::fread(&(*out)[0], 1, out->size(), f);
        out->resize(n);
    }
    std::fclose(f);
    return true;
}

void SplitLines(const std::string& all, std::vector<std::string>* rows) {
    std::size_t at = 0;
    while (at < all.size()) {
        const std::size_t nl = all.find('\n', at);
        std::string r = all.substr(
            at, (nl == std::string::npos ? all.size() : nl) - at);
        if (!r.empty() && r.back() == '\r') r.pop_back();
        if (!r.empty()) rows->push_back(std::move(r));
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
}

// 출력 검증 — required_keys(JSON 최소 스키마) + expect_contains.
bool VerifyOutput(const OrchStep& step, const std::string& output,
                  std::string* err) {
    if (!step.expect_contains.empty() &&
        output.find(step.expect_contains) == std::string::npos) {
        *err = "expect mismatch";
        return false;
    }
    if (!step.required_keys.empty()) {
        agent::AgentJson doc("{\"o\":" + output + "}");
        if (!doc.ok()) {
            *err = "output not json";
            return false;
        }
        for (const std::string& key : step.required_keys) {
            std::string raw;
            if (!doc.GetObjRaw("o", key.c_str(), raw)) {
                *err = "missing key " + key;
                return false;
            }
        }
    }
    return true;
}

struct LedgerView {
    bool exists = false;
    bool headerOk = false;
    std::string specSha;
    std::set<std::string> done;
};

// 원장 사전 스캔 — 헤더 판정과 성공 스텝 집합. 파손 = false+err.
bool ScanLedger(const std::string& path, LedgerView* view, std::string* err) {
    std::string all;
    if (!ReadAll(path, &all, &view->exists)) return true;  // 부재 = 새 실행
    if (all.empty()) return true;
    std::vector<std::string> rows;
    SplitLines(all, &rows);
    bool headerSeen = false;
    for (const std::string& row : rows) {
        agent::AgentJson doc(row);
        if (!doc.ok()) {
            *err = "ledger corrupt";
            return false;
        }
        std::string kind;
        doc.GetStr("kind", kind);
        if (!headerSeen) {
            if (kind != "run" || !doc.GetStr("spec_sha", view->specSha)) {
                *err = "ledger corrupt";
                return false;
            }
            view->headerOk = true;
            headerSeen = true;
        }
        if (kind == "step") {
            std::string sid;
            std::string status;
            if (!doc.GetStr("step", sid) || !doc.GetStr("status", status)) {
                *err = "ledger corrupt";
                return false;
            }
            if (status == "ok") view->done.insert(sid);
        }
    }
    return true;
}

std::string StepLine(const OrchStep& step, int attempt, bool ok,
                     const std::string& output, const std::string& err) {
    return std::string("{\"kind\":\"step\",\"step\":\"") +
           json::Escape(step.id) + "\",\"attempt\":" +
           std::to_string(attempt) + ",\"status\":\"" +
           (ok ? "ok" : "fail") + "\",\"ts\":" + std::to_string(NowMs()) +
           ",\"out_len\":" + std::to_string(output.size()) +
           ",\"out_sha\":\"" + Hex64(Fnv1a(output)) + "\",\"err\":\"" +
           json::Escape(err) + "\"}\n";
}

}  // namespace

bool ValidRunId(const std::string& run_id) { return ValidId(run_id); }

std::string OrchSpec::Sha() const {
    std::string canon;
    canon += name;
    canon += '\n';
    for (const OrchStep& s : steps) {
        canon += s.id;
        canon += '|';
        for (const std::string& n : s.needs) {
            canon += n;
            canon += ',';
        }
        canon += '|';
        canon += s.run;
        canon += '|';
        for (const std::string& k : s.required_keys) {
            canon += k;
            canon += ',';
        }
        canon += '|';
        canon += s.expect_contains;
        canon += '|';
        canon += std::to_string(s.max_attempts);
        canon += '\n';
    }
    return Hex64(Fnv1a(canon));
}

bool ParseOrchSpec(const std::string& jsonText, OrchSpec* out,
                   std::string* err) {
    if (out == nullptr || err == nullptr) return false;
    *out = OrchSpec{};
    err->clear();
    agent::AgentJson doc(jsonText);
    if (!doc.ok()) {
        *err = "spec not json";
        return false;
    }
    (void)doc.GetStr("name", out->name);  // 없으면 "" — 지문/표기만 영향
    if (out->name.size() > 64) {
        *err = "name too long";
        return false;
    }
    int n = 0;
    if (!doc.GetArraySize("steps", n) || n < 1 || n > 64) {
        *err = "steps must be 1..64";
        return false;
    }
    for (int i = 0; i < n; ++i) {
        OrchStep step;
        if (!doc.GetArrStr("steps", i, "id", step.id) ||
            !ValidId(step.id)) {
            *err = "step id invalid";
            return false;
        }
        if (!doc.GetArrStr("steps", i, "run", step.run) || step.run.empty() ||
            step.run.size() > 4096) {
            *err = "step run invalid";
            return false;
        }
        std::string raw;
        if (doc.GetArrRaw("steps", i, "needs", raw)) {
            if (!ParseStrArray(raw, 32, 64, &step.needs, err, "needs"))
                return false;
        }
        if (doc.GetArrRaw("steps", i, "required", raw)) {
            if (!ParseStrArray(raw, 16, 64, &step.required_keys, err,
                               "required"))
                return false;
        }
        if (doc.GetArrStr("steps", i, "expect", raw) && raw.size() <= 256)
            step.expect_contains = raw;
        int attempts = 0;
        if (doc.GetArrInt("steps", i, "attempts", attempts)) {
            if (attempts < 1 || attempts > 3) {
                *err = "attempts must be 1..3";
                return false;
            }
            step.max_attempts = attempts;
        }
        out->steps.push_back(std::move(step));
    }
    for (std::size_t i = 0; i < out->steps.size(); ++i) {
        for (std::size_t j = i + 1; j < out->steps.size(); ++j) {
            if (out->steps[i].id == out->steps[j].id) {
                *err = "duplicate step id";
                return false;
            }
        }
    }
    for (const OrchStep& s : out->steps) {
        for (const std::string& need : s.needs) {
            bool found = false;
            for (const OrchStep& o : out->steps) {
                if (o.id == need) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                *err = "unknown need " + need;
                return false;
            }
        }
    }
    std::vector<std::size_t> order;
    return TopoOrder(*out, &order, err);
}

bool TopoOrder(const OrchSpec& spec, std::vector<std::size_t>* order,
               std::string* err) {
    if (order == nullptr || err == nullptr) return false;
    order->clear();
    err->clear();
    const std::size_t n = spec.steps.size();
    std::vector<bool> done(n, false);
    while (order->size() < n) {
        bool picked = false;
        for (std::size_t i = 0; i < n; ++i) {
            if (done[i]) continue;
            bool ready = true;
            for (const std::string& need : spec.steps[i].needs) {
                bool needDone = false;
                for (std::size_t j = 0; j < n; ++j) {
                    if (spec.steps[j].id == need) {
                        needDone = done[j];
                        break;
                    }
                }
                if (!needDone) {
                    ready = false;
                    break;
                }
            }
            if (!ready) continue;
            done[i] = true;
            order->push_back(i);
            picked = true;
            break;  // 스펙 인덱스 최소부터 — 결정론
        }
        if (!picked) {
            *err = "cycle in step graph";
            return false;
        }
    }
    return true;
}

bool Levels(const OrchSpec& spec,
            std::vector<std::vector<std::size_t>>* levels, std::string* err) {
    if (levels == nullptr || err == nullptr) return false;
    levels->clear();
    err->clear();
    std::vector<std::size_t> order;
    if (!TopoOrder(spec, &order, err)) return false;
    const std::size_t n = spec.steps.size();
    std::vector<int> depth(n, 0);
    for (std::size_t idx : order) {
        int d = 0;
        for (const std::string& need : spec.steps[idx].needs) {
            for (std::size_t j = 0; j < n; ++j) {
                if (spec.steps[j].id == need) {
                    if (depth[j] + 1 > d) d = depth[j] + 1;
                    break;
                }
            }
        }
        depth[idx] = d;
    }
    int maxDepth = 0;
    for (int d : depth) maxDepth = std::max(maxDepth, d);
    levels->resize(static_cast<std::size_t>(maxDepth + 1));
    for (std::size_t i = 0; i < n; ++i)
        (*levels)[static_cast<std::size_t>(depth[i])].push_back(i);
    return true;
}

OrchRunResult RunOrch(const OrchSpec& spec, const std::string& run_id,
                      const std::string& state_dir,
                      const OrchExecutor& exec,
                      const OrchRunOptions* options) {
    OrchRunResult r;
    std::string err;
    if (!ValidRunId(run_id)) {
        r.error = "invalid run_id";
        return r;
    }
    if (!exec) {
        r.error = "no executor";
        return r;
    }
    std::vector<std::size_t> order;
    if (!TopoOrder(spec, &order, &err)) {
        r.error = err;
        return r;
    }
    const std::string dir = state_dir + "/orch";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(dir), ec);
    if (ec) {
        r.error = "state dir";
        return r;
    }
    const std::string path = dir + "/" + run_id + ".jsonl";
    LedgerView view;
    if (!ScanLedger(path, &view, &err)) {
        r.error = err;
        return r;
    }
    if (view.headerOk && view.specSha != spec.Sha()) {
        r.error = "spec mismatch";
        return r;
    }
    if (!view.headerOk) {
        const std::string header =
            "{\"kind\":\"run\",\"run_id\":\"" + json::Escape(run_id) +
            "\",\"spec_sha\":\"" + spec.Sha() + "\",\"spec\":\"" +
            json::Escape(spec.name) + "\",\"ts\":" +
            std::to_string(NowMs()) + "}\n";
        if (!LedgerAppend(path, header, &err)) {
            r.error = err;
            return r;
        }
    }
    r.resumed = view.headerOk;

    // [2026-12-19 docs/125 §8] 병렬 실행 — Levels()의 같은 깊이 독립 스텝을
    // 동시에 돌리고, 원장 행은 레벨 순·인덱스 오름차순으로 결정론 기록한다.
    // 실패 의존자는 skip(순차와 같은 의미), 독립 스텝은 계속 실행.
    if (options != nullptr && options->parallel) {
        std::vector<std::vector<std::size_t>> levels;
        if (!Levels(spec, &levels, &err)) {
            r.error = err;
            return r;
        }
        std::set<std::string> failed;
        int cap = options->maxConcurrency > 0 ? options->maxConcurrency : 8;
        if (cap > 8) cap = 8;
        for (const std::vector<std::size_t>& level : levels) {
            const std::size_t n = level.size();
            std::vector<bool> blocked(n, false);
            std::vector<bool> runnable(n, false);
            for (std::size_t k = 0; k < n; ++k) {
                const OrchStep& step = spec.steps[level[k]];
                bool blk = false;
                for (const std::string& need : step.needs) {
                    if (failed.count(need) != 0) {
                        blk = true;
                        break;
                    }
                }
                if (blk) {
                    blocked[k] = true;
                } else if (view.done.count(step.id) == 0) {
                    runnable[k] = true;
                }
            }
            // 워커 풀 — 레벨 내 실행 가능 스텝을 cap개 스레드로 분배.
            std::vector<std::vector<std::string>> lines(n);
            std::vector<OrchStepOutcome> ocs(n);
            std::vector<std::size_t> todo;
            for (std::size_t k = 0; k < n; ++k)
                if (runnable[k]) todo.push_back(k);
            if (!todo.empty()) {
                std::atomic<std::size_t> next{0};
                const std::size_t workers =
                    std::min<std::size_t>(todo.size(),
                                          static_cast<std::size_t>(cap));
                auto work = [&]() {
                    for (;;) {
                        const std::size_t j = next.fetch_add(1);
                        if (j >= todo.size()) break;
                        const std::size_t k = todo[j];
                        const std::size_t idx = level[k];
                        const OrchStep& step = spec.steps[idx];
                        OrchStepOutcome oc;
                        oc.index = idx;
                        bool ok = false;
                        std::string category;
                        for (int attempt = 1;
                             attempt <= step.max_attempts && !ok;
                             ++attempt) {
                            oc.attempts = attempt;
                            std::string output;
                            std::string execErr;
                            const bool ran = exec(step, &output, &execErr);
                            category.clear();
                            if (!ran) {
                                category = "exec_failed";
                            } else if (!VerifyOutput(step, output,
                                                     &category)) {
                                // category 이미 사유 표기
                            } else {
                                ok = true;
                            }
                            lines[k].push_back(
                                StepLine(step, attempt, ok, output, category));
                        }
                        oc.ok = ok;
                        if (!ok) oc.error = category;
                        ocs[k] = std::move(oc);
                    }
                };
                std::vector<std::thread> threads;
                threads.reserve(workers);
                for (std::size_t w = 0; w < workers; ++w)
                    threads.emplace_back(work);
                for (auto& t : threads) t.join();
            }
            // 결정론 기록 — 레벨 안 스펙 인덱스 오름차순(level은 인덱스 정렬).
            for (std::size_t k = 0; k < n; ++k) {
                const std::size_t idx = level[k];
                const OrchStep& step = spec.steps[idx];
                OrchStepOutcome oc;
                oc.index = idx;
                if (blocked[k]) {
                    oc.skipped = true;
                    oc.error = "dependency";
                    failed.insert(step.id);
                    if (r.failed_index < 0)
                        r.failed_index = static_cast<int>(idx);
                    r.outcomes.push_back(std::move(oc));
                    continue;
                }
                if (view.done.count(step.id) != 0) {
                    oc.ok = true;
                    oc.reused = true;
                    ++r.reused;
                    r.outcomes.push_back(std::move(oc));
                    continue;
                }
                ++r.ran;
                for (const std::string& ln : lines[k]) {
                    if (!LedgerAppend(path, ln, &err)) {
                        r.error = err;
                        r.ok = false;
                        return r;
                    }
                }
                if (!ocs[k].ok) {
                    failed.insert(step.id);
                    if (r.failed_index < 0)
                        r.failed_index = static_cast<int>(idx);
                }
                r.outcomes.push_back(std::move(ocs[k]));
            }
        }
        r.ok = (r.failed_index < 0);
        const std::string endLine =
            "{\"kind\":\"end\",\"ok\":" + std::string(r.ok ? "1" : "0") +
            ",\"ran\":" + std::to_string(r.ran) + ",\"reused\":" +
            std::to_string(r.reused) + ",\"ts\":" + std::to_string(NowMs()) +
            "}\n";
        if (!LedgerAppend(path, endLine, &err)) {
            r.error = err;
            r.ok = false;
            return r;
        }
        return r;
    }

    std::set<std::string> failed;
    for (std::size_t idx : order) {
        const OrchStep& step = spec.steps[idx];
        OrchStepOutcome oc;
        oc.index = idx;
        bool blocked = false;
        for (const std::string& need : step.needs) {
            if (failed.count(need) != 0) {
                blocked = true;
                break;
            }
        }
        if (blocked) {
            oc.skipped = true;
            oc.error = "dependency";
            failed.insert(step.id);
            if (r.failed_index < 0)
                r.failed_index = static_cast<int>(idx);
            r.outcomes.push_back(std::move(oc));
            continue;
        }
        if (view.done.count(step.id) != 0) {
            oc.ok = true;
            oc.reused = true;
            ++r.reused;
            r.outcomes.push_back(std::move(oc));
            continue;
        }
        bool ok = false;
        std::string category;
        std::string output;
        for (int attempt = 1; attempt <= step.max_attempts && !ok; ++attempt) {
            oc.attempts = attempt;
            output.clear();
            std::string execErr;
            const bool ran = exec(step, &output, &execErr);
            category.clear();
            if (!ran) {
                category = "exec_failed";
            } else if (!VerifyOutput(step, output, &category)) {
                // category 이미 사유 표기
            } else {
                ok = true;
            }
            if (!LedgerAppend(path, StepLine(step, attempt, ok, output,
                                             category),
                              &err)) {
                r.error = err;
                return r;
            }
        }
        ++r.ran;
        oc.ok = ok;
        if (!ok) {
            oc.error = category;
            failed.insert(step.id);
            if (r.failed_index < 0)
                r.failed_index = static_cast<int>(idx);
        }
        r.outcomes.push_back(std::move(oc));
    }
    r.ok = (r.failed_index < 0);
    const std::string endLine =
        "{\"kind\":\"end\",\"ok\":" + std::string(r.ok ? "1" : "0") +
        ",\"ran\":" + std::to_string(r.ran) + ",\"reused\":" +
        std::to_string(r.reused) + ",\"ts\":" + std::to_string(NowMs()) +
        "}\n";
    if (!LedgerAppend(path, endLine, &err)) {
        r.error = err;
        r.ok = false;
        return r;
    }
    return r;
}

std::string LedgerSummary(const std::string& state_dir,
                          const std::string& run_id) {
    if (!ValidRunId(run_id)) return "";
    std::string all;
    bool exists = false;
    if (!ReadAll(state_dir + "/orch/" + run_id + ".jsonl", &all, &exists) ||
        !exists)
        return "";
    std::vector<std::string> rows;
    SplitLines(all, &rows);
    std::string out;
    int ran = 0;
    int reused = 0;
    bool ok = false;
    for (const std::string& row : rows) {
        agent::AgentJson doc(row);
        if (!doc.ok()) return "";
        std::string kind;
        doc.GetStr("kind", kind);
        if (kind == "run") {
            std::string sha;
            std::string name;
            doc.GetStr("spec_sha", sha);
            doc.GetStr("spec", name);
            out += "run " + run_id + " spec " + name + " (" + sha + ")\n";
        } else if (kind == "step") {
            std::string sid;
            std::string status;
            std::string serr;
            int attempt = 0;
            doc.GetStr("step", sid);
            doc.GetStr("status", status);
            doc.GetStr("err", serr);
            doc.GetInt("attempt", attempt);
            out += "  " + sid + "  " + status + "  attempt " +
                   std::to_string(attempt);
            if (!serr.empty()) out += "  (" + serr + ")";
            out += "\n";
        } else if (kind == "end") {
            int v = 0;
            doc.GetInt("ok", v);
            ok = (v != 0);
            doc.GetInt("ran", ran);
            doc.GetInt("reused", reused);
        }
    }
    out += std::string("result ") + (ok ? "ok" : "fail") +
           "  ran=" + std::to_string(ran) +
           " reused=" + std::to_string(reused) + "\n";
    return out;
}

}  // namespace orch
}  // namespace jk
