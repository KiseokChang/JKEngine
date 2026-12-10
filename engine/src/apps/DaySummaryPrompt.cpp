// src/apps/DaySummaryPrompt.cpp — 하루 정리 친구 v1 프롬프트 조립(순수 TU).
// 원문 이동: tools/jkweb/main.cpp DaySummaryPrompt()(2026-11-07 착지) —
// 셀프테스트 무접촉이던 부품을 계약 1벌로 승격(어휘/필터 2본 금지).
// [2026-12-10] 기간 회고(지난 N일) + 정리 이력 저장/표시 추가(docs/124).
#include <apps/DaySummaryPrompt.h>

#include <json/JKJson.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace jk {
namespace daysummary {
namespace {

// 파일 전체를 읽어 마지막 maxRows행을 rows에 덧붙인다(행당 400바이트 절단).
// 반환 false = 파일 부재/읽기 실패. 빈 파일 = true(기여 0).
bool GrabTailRows(const std::string& path, std::size_t maxRows,
                  std::vector<std::string>& rows) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::string all;
    if (sz > 0) {
        all.resize(static_cast<std::size_t>(sz));
        const std::size_t n = std::fread(&all[0], 1, all.size(), f);
        all.resize(n);
    }
    std::fclose(f);
    // 행 분해 — 마지막 개행 뒤의 꼬리를 1행으로 센다(부분 행도 원문 증거).
    std::vector<std::string> fileRows;
    std::size_t at = 0;
    while (at < all.size()) {
        const std::size_t nl = all.find('\n', at);
        std::string r = all.substr(
            at, (nl == std::string::npos ? all.size() : nl) - at);
        if (!r.empty() && r.back() == '\r') r.pop_back();
        fileRows.push_back(std::move(r));
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    if (fileRows.empty()) return true;
    const std::size_t take = std::min(fileRows.size(), maxRows);
    for (std::size_t i = fileRows.size() - take; i < fileRows.size(); ++i) {
        std::string r = fileRows[i];
        if (r.size() > 400) r.resize(400);
        rows.push_back(std::move(r));
    }
    return true;
}

// "YYYYMMDD" → 1970-01-01 기준 일수(로컬 TZ 무관, Hinnant civil-from-days).
// 형식 불일치 = false.
bool StampToDay(const std::string& stamp, long long* day) {
    if (stamp.size() != 8) return false;
    for (char c : stamp) {
        if (c < '0' || c > '9') return false;
    }
    const int y = (stamp[0] - '0') * 1000 + (stamp[1] - '0') * 100 +
                  (stamp[2] - '0') * 10 + (stamp[3] - '0');
    const unsigned m = static_cast<unsigned>((stamp[4] - '0') * 10 +
                                              (stamp[5] - '0'));
    const unsigned d = static_cast<unsigned>((stamp[6] - '0') * 10 +
                                              (stamp[7] - '0'));
    if (m < 1 || m > 12 || d < 1 || d > 31) return false;
    int yy = y - (m <= 2 ? 1 : 0);
    const long long era = (yy >= 0 ? yy : yy - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(yy - era * 400);
    // m은 unsigned — -3u 더하기는 랩어라운드다. 부호 있는 중간값으로 계산.
    const unsigned mp = static_cast<unsigned>(
        static_cast<int>(m) + (m > 2 ? -3 : 9));
    const unsigned doy = (153 * mp + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    *day = era * 146097 + static_cast<long long>(doe) - 719468;
    return true;
}

// epoch ms → 로컬 날짜의 일수. 실패 = false.
bool MsToLocalDay(long long ms, long long* day) {
    std::time_t t = static_cast<std::time_t>(ms / 1000);
    std::tm lt{};
#ifdef _WIN32
    if (localtime_s(&lt, &t) != 0) return false;
#else
    if (localtime_r(&t, &lt) == nullptr) return false;
#endif
    char stamp[16];
    std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d", lt.tm_year + 1900,
                  lt.tm_mon + 1, lt.tm_mday);
    return StampToDay(stamp, day);
}

// 저널 1행에서 "ts":<숫자> 를 뽑는다. 없으면 false.
bool JournalTsMs(const std::string& line, long long* ms) {
    const std::size_t at = line.find("\"ts\":");
    if (at == std::string::npos) return false;
    std::size_t p = at + 5;
    const bool neg = p < line.size() && line[p] == '-';
    if (neg) ++p;
    const std::size_t start = p;
    long long v = 0;
    while (p < line.size() && line[p] >= '0' && line[p] <= '9') {
        if (v > (9223372036854775807LL - 9) / 10) return false;
        v = v * 10 + (line[p] - '0');
        ++p;
    }
    if (p == start) return false;
    *ms = neg ? -v : v;
    return true;
}

const char* const kSummaryInstruction =
    "한국어 3부 구성 요약: 1)한 일 2)아직 남은 것 3)내일 추천. "
    "마크다운 금지(코드펜스·헤딩·굵게·백틱), 구두로 읽는다는 전제로 간결하게.";

}  // namespace

std::string TodayStamp(long long nowSec) {
    std::time_t now = static_cast<std::time_t>(nowSec);
    std::tm lt{};
#ifdef _WIN32
    localtime_s(&lt, &now);
#else
    localtime_r(&now, &lt);
#endif
    char stamp[16];
    std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d", lt.tm_year + 1900,
                  lt.tm_mon + 1, lt.tm_mday);
    return std::string(stamp);
}

std::string BuildPrompt(const std::string& stateDir, long long nowSec,
                        std::size_t maxRows) {
    const long long now = nowSec > 0 ? nowSec
                                     : static_cast<long long>(std::time(nullptr));
    const std::string today = TodayStamp(now);
    const std::string dlg = stateDir + "/dialogue";
    const std::string journal = stateDir + "/use_journal.jsonl";

    std::vector<std::string> rows;
    int files = 0;
    std::error_code fsErr;
    for (const auto& f :
         std::filesystem::directory_iterator(std::filesystem::path(dlg),
                                             fsErr)) {
        const std::string name = f.path().filename().string();
        // today(8자)·구분자·".jsonl" 최소 길이 — 스탬프 접두 일치만.
        if (name.rfind(today, 0) == 0 && name.size() > 14 &&
            name.compare(name.size() - 6, 6, ".jsonl") == 0) {
            if (GrabTailRows(f.path().string(), maxRows, rows)) ++files;
        }
    }
    if (GrabTailRows(journal, maxRows, rows)) ++files;
    if (files == 0 || rows.empty()) return "";

    std::string tail;
    const std::size_t take = std::min(rows.size(), maxRows);
    for (std::size_t i = rows.size() - take; i < rows.size(); ++i) {
        tail += rows[i];
        tail += '\n';
    }

    return std::string("[하루 정리 요청] 아래는 오늘(") + today +
           ")의 대화 기록과 도구 사용 저널이다. " + kSummaryInstruction +
           "\n[기록]\n" + tail;
}

std::string BuildRangePrompt(const std::string& stateDir, long long nowSec,
                             int days, std::size_t maxRows) {
    if (days < 1) days = 1;
    const long long now = nowSec > 0 ? nowSec
                                     : static_cast<long long>(std::time(nullptr));
    const std::string today = TodayStamp(now);
    long long todayDay = 0;
    if (!StampToDay(today, &todayDay)) return "";  // 방어 — 실제 발생 불가
    const long long firstDay = todayDay - (days - 1);

    // 대화 파일: 이름 8자리 날짜가 구간에 들면 포함. 이름 정렬 = 결정론.
    struct Group {
        long long day = 0;
        std::string stamp;
        std::vector<std::string> rows;
    };
    std::vector<Group> groups;
    std::error_code fsErr;
    const std::string dlg = stateDir + "/dialogue";
    std::vector<std::filesystem::directory_entry> entries;
    for (const auto& f :
         std::filesystem::directory_iterator(std::filesystem::path(dlg),
                                             fsErr)) {
        if (!f.is_regular_file(fsErr)) continue;
        entries.push_back(f);
    }
    std::sort(entries.begin(), entries.end(),
              [](const std::filesystem::directory_entry& a,
                 const std::filesystem::directory_entry& b) {
                  return a.path().filename().string() <
                         b.path().filename().string();
              });
    for (const auto& f : entries) {
        const std::string name = f.path().filename().string();
        if (name.size() <= 14 ||
            name.compare(name.size() - 6, 6, ".jsonl") != 0)
            continue;
        const std::string stamp = name.substr(0, 8);
        long long day = 0;
        if (!StampToDay(stamp, &day)) continue;
        if (day < firstDay || day > todayDay) continue;
        Group g;
        g.day = day;
        g.stamp = stamp;
        if (!GrabTailRows(f.path().string(), maxRows, g.rows)) continue;
        groups.push_back(std::move(g));
    }
    std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) {
        if (a.day != b.day) return a.day < b.day;
        return a.stamp < b.stamp;
    });

    // 저널: ts가 구간에 드는 행만. ts 없는 행은 기간 판정 불가 = 제외.
    std::vector<std::string> journalRows;
    {
        std::vector<std::string> raw;
        if (GrabTailRows(stateDir + "/use_journal.jsonl", 100000, raw)) {
            for (const std::string& r : raw) {
                long long ms = 0;
                if (!JournalTsMs(r, &ms)) continue;
                long long day = 0;
                if (!MsToLocalDay(ms, &day)) continue;
                if (day < firstDay || day > todayDay) continue;
                journalRows.push_back(r);
            }
        }
    }

    bool any = false;
    for (const Group& g : groups) {
        if (!g.rows.empty()) any = true;
    }
    if (!journalRows.empty()) any = true;
    if (!any) return "";

    // 조립 — 오래된 것부터. 전체 상한은 마지막 maxRows행(꼬리) 유지.
    std::vector<std::string> out;
    out.push_back("[기간 정리 요청] 아래는 최근 " + std::to_string(days) +
                  "일(오늘 " + today +
                  ")의 대화 기록과 도구 사용 저널이다. " + kSummaryInstruction);
    out.push_back("[기록]");
    for (const Group& g : groups) {
        if (g.rows.empty()) continue;
        out.push_back("[" + g.stamp + " 대화]");
        for (const std::string& r : g.rows) out.push_back(r);
    }
    if (!journalRows.empty()) {
        out.push_back("[도구 사용 저널]");
        for (const std::string& r : journalRows) out.push_back(r);
    }
    // 헤더 2행은 고정, 기록 행은 마지막 maxRows행만(오래된 행 제거).
    std::string text;
    text += out[0];
    text += '\n';
    text += out[1];
    text += '\n';
    if (!out.empty() && out.size() > 2) {
        const std::size_t recs = out.size() - 2;
        const std::size_t keep = std::min(recs, maxRows);
        if (keep < recs) {
            text += "[... 오래된 기록 ";
            text += std::to_string(recs - keep);
            text += "행 생략 ...]\n";
        }
        for (std::size_t i = out.size() - keep; i < out.size(); ++i) {
            text += out[i];
            text += '\n';
        }
    }
    return text;
}

bool AppendHistory(const std::string& stateDir, long long nowSec,
                   const std::string& text) {
    if (text.empty()) return false;
    const long long now = nowSec > 0 ? nowSec
                                     : static_cast<long long>(std::time(nullptr));
    const std::string dir = stateDir + "/day_summary";
    std::error_code ec;
    std::filesystem::create_directory(std::filesystem::path(dir), ec);
    const std::string line = "{\"date\":\"" + TodayStamp(now) +
                             "\",\"ts\":" + std::to_string(now * 1000) +
                             ",\"text\":\"" + jk::json::Escape(text) +
                             "\"}\n";
    std::FILE* f = std::fopen((dir + "/history.jsonl").c_str(), "ab");
    if (!f) return false;
    const std::size_t wrote = std::fwrite(line.data(), 1, line.size(), f);
    std::fflush(f);
    std::fclose(f);
    return wrote == line.size();
}

namespace {

// JSON 문자열 본문(닫는 따옴표 앞까지) 언이스케이프 — Escape가 쓰는 집합만
// (\" \\ \n \r \t \b \f \u00XX). 미지 이스케이프는 문자 보존(정직).
std::string UnescapeJsonBody(const std::string& s, std::size_t begin,
                             std::size_t end) {
    std::string out;
    out.reserve(end - begin);
    for (std::size_t i = begin; i < end; ++i) {
        const char c = s[i];
        if (c != '\\' || i + 1 >= end) {
            out += c;
            continue;
        }
        const char e = s[++i];
        switch (e) {
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'u': {
                unsigned v = 0;
                if (i + 4 < end) {
                    bool hex = true;
                    for (int k = 1; k <= 4; ++k) {
                        const char h = s[i + static_cast<std::size_t>(k)];
                        v <<= 4;
                        if (h >= '0' && h <= '9') v |= static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') v |= static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') v |= static_cast<unsigned>(h - 'A' + 10);
                        else { hex = false; break; }
                    }
                    if (hex) {
                        i += 4;
                        if (v < 0x80) {
                            out += static_cast<char>(v);
                        } else if (v < 0x800) {
                            out += static_cast<char>(0xC0 | (v >> 6));
                            out += static_cast<char>(0x80 | (v & 0x3F));
                        } else {
                            out += static_cast<char>(0xE0 | (v >> 12));
                            out += static_cast<char>(0x80 | ((v >> 6) & 0x3F));
                            out += static_cast<char>(0x80 | (v & 0x3F));
                        }
                    } else {
                        out += 'u';
                    }
                } else {
                    out += 'u';
                }
                break;
            }
            default: out += e; break;
        }
    }
    return out;
}

// history 1행 → date/text. 파스 실패 = false.
bool ParseHistoryRow(const std::string& line, std::string* date,
                     std::string* text) {
    const std::size_t dAt = line.find("\"date\":\"");
    if (dAt != std::string::npos && dAt + 8 + 8 <= line.size())
        *date = line.substr(dAt + 8, 8);
    else
        date->clear();
    const std::size_t tAt = line.find("\"text\":\"");
    if (tAt == std::string::npos) return false;
    const std::size_t begin = tAt + 8;
    std::size_t i = begin;
    while (i < line.size()) {
        if (line[i] == '\\') { i += 2; continue; }
        if (line[i] == '"') break;
        ++i;
    }
    if (i >= line.size()) return false;
    *text = UnescapeJsonBody(line, begin, i);
    return true;
}

}  // namespace

std::string RecentHistory(const std::string& stateDir, std::size_t limit) {
    if (limit == 0) return "";
    std::vector<std::string> rows;
    if (!GrabTailRows(stateDir + "/day_summary/history.jsonl", limit, rows))
        return "";
    std::vector<std::string> blocks;
    for (auto it = rows.rbegin(); it != rows.rend(); ++it) {  // 최신순
        std::string date;
        std::string text;
        if (!ParseHistoryRow(*it, &date, &text) || text.empty()) continue;
        std::string pretty = date;
        if (pretty.size() == 8) {
            pretty = pretty.substr(0, 4) + "-" + pretty.substr(4, 2) + "-" +
                     pretty.substr(6, 2);
        }
        blocks.push_back("[" + pretty + "]\n" + text);
        if (blocks.size() >= limit) break;
    }
    std::string out;
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        if (i > 0) out += "\n";
        out += blocks[i];
        out += '\n';
    }
    if (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

}  // namespace daysummary
}  // namespace jk
