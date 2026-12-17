// jk::media 쿼리/응답 JSON 구현 — 헤더 계약 참조.
//
// 작성: jk::json::Quote(이스케이프 정본, docs/106 §2-5) + std::to_string.
// 판독: 서버 허브 선례 jk::agent::AgentJson(throwaway QuickJS 리더).
// 두 구현 모두 이 파일 안에 두어 필드 이름이 한 곳에만 나타나게 한다.
//
// 엄격도: 배열은 "존재하면 배열이어야 하고, 길이만큼 전부 판독돼야 한다" —
// 원소가 숫자면 GetArrValStr가 false를 돌려 개수 불일치로 거부된다(조용한
// 절단 금지). 없는 필드는 기본값이다. 성공 시에만 out에 할당한다.

#include <media/JKMediaJson.h>

#include <agent/JKAgentJson.h>
#include <json/JKJson.h>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace jk::media {
namespace {

const char* SortName(MediaQuery::Sort s) {
    switch (s) {
        case MediaQuery::Sort::CapturedDesc: return "captured_at_desc";
        case MediaQuery::Sort::CapturedAsc:  return "captured_at_asc";
        case MediaQuery::Sort::NameAsc:      return "name_asc";
        case MediaQuery::Sort::Relevance:    return "relevance";
    }
    return "captured_at_desc";
}

bool ParseSort(const std::string& s, MediaQuery::Sort* out) {
    if (s == "captured_at_desc") { *out = MediaQuery::Sort::CapturedDesc; return true; }
    if (s == "captured_at_asc")  { *out = MediaQuery::Sort::CapturedAsc;  return true; }
    if (s == "name_asc")         { *out = MediaQuery::Sort::NameAsc;      return true; }
    if (s == "relevance")        { *out = MediaQuery::Sort::Relevance;    return true; }
    return false;
}

const char* KindName(MediaKind k) {
    switch (k) {
        case MediaKind::Image: return "image";
        case MediaKind::Video: return "video";
        case MediaKind::Audio: return "audio";
    }
    return "image";
}

bool ParseKind(const std::string& s, MediaKind* out) {
    if (s == "image") { *out = MediaKind::Image; return true; }
    if (s == "video") { *out = MediaKind::Video; return true; }
    if (s == "audio") { *out = MediaKind::Audio; return true; }
    return false;
}

// 64비트 문자열 왕복 — 빈 문자열·불완전 파스·음수(u64)는 false.
bool ParseU64(const std::string& s, std::uint64_t* out) {
    if (s.empty() || s[0] == '-') return false;
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0') return false;
    *out = static_cast<std::uint64_t>(v);
    return true;
}

bool ParseI64(const std::string& s, std::int64_t* out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0') return false;
    *out = static_cast<std::int64_t>(v);
    return true;
}

bool ParseU32(const std::string& s, std::uint32_t* out) {
    std::uint64_t v = 0;
    if (!ParseU64(s, &v) || v > 0xFFFFFFFFull) return false;
    *out = static_cast<std::uint32_t>(v);
    return true;
}

// 필드가 존재하면 bool(또는 0/1)로 읽는다. 부재 = 기본값 유지.
bool ReadBool(const agent::AgentJson& doc, const char* key, bool* out) {
    std::string raw;
    if (!doc.GetRaw(key, raw)) return true;
    int v = 0;
    if (!doc.GetInt(key, v)) return false;
    *out = (v != 0);
    return true;
}

// 필드가 존재하면 u32로 읽는다. 부재 = 기본값 유지. 실패 = false.
// int32 리더가 아니라 int64 + 범위 검사 — 2^31 위의 카운트(대량 라이브러리)를
// 랩어라웃으로 통과시키지 않는다.
bool ReadU32(const agent::AgentJson& doc, const char* key, std::uint32_t* out) {
    std::string raw;
    if (!doc.GetRaw(key, raw)) return true;
    std::int64_t v = 0;
    if (!doc.GetInt64(key, v) || v < 0 || v > 0xFFFFFFFFll) return false;
    *out = static_cast<std::uint32_t>(v);
    return true;
}

bool ReadU64(const agent::AgentJson& doc, const char* key, std::uint64_t* out) {
    std::string raw;
    if (!doc.GetRaw(key, raw)) return true;
    std::int64_t v = 0;
    if (!doc.GetInt64(key, v) || v < 0) return false;
    *out = static_cast<std::uint64_t>(v);
    return true;
}

// 스칼라 문자열 배열(kinds/source_ids/ids) — 존재하면 배열이어야 하고,
// 길이만큼 전부 판독돼야 한다(숫자 원소 = 거부).
bool ReadStringArray(const agent::AgentJson& doc, const char* key,
                     std::vector<std::string>* out) {
    std::string raw;
    if (!doc.GetRaw(key, raw)) return true;  // 부재
    int n = 0;
    if (!doc.GetArraySize(key, n) || n < 0) return false;
    std::vector<std::string> vals;
    vals.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        std::string s;
        if (!doc.GetArrValStr(key, i, s)) return false;
        vals.push_back(std::move(s));
    }
    *out = std::move(vals);
    return true;
}

// MediaItem 한 개 — 필드 이름/순서는 JKMediaSnapshot.cpp의 스냅샷 표기와
// 같다(64비트 = 문자열). 바뀌면 두 곳을 함께 고친다.
void AppendItem(std::string& out, const MediaItem& it) {
    out += "{\"id\":\"";
    out += std::to_string(it.id);
    out += "\",\"identity_dev\":\"";
    out += std::to_string(it.identity_dev);
    out += "\",\"identity_ino\":\"";
    out += std::to_string(it.identity_ino);
    out += "\",\"kind\":";
    out += std::to_string(static_cast<int>(it.kind));
    out += ",\"path\":";
    out += jk::json::Quote(it.path);
    // 32비트 source_id도 다른 64비트 스칼라 계약과 같은 **문자열**이다 —
    // FNV-1a 32 소스 id는 INT_MAX 위에 흔히 걸린다(예: 3849184336).
    out += ",\"source_id\":\"";
    out += std::to_string(it.source_id);
    out += "\",\"size\":\"";
    out += std::to_string(it.size);
    out += "\",\"mtime\":\"";
    out += std::to_string(it.mtime);
    out += "\",\"captured_at\":\"";
    out += std::to_string(it.captured_at);
    out += "\",\"captured_src\":";
    out += std::to_string(static_cast<int>(it.captured_src));
    out += ",\"width\":";
    out += std::to_string(it.width);
    out += ",\"height\":";
    out += std::to_string(it.height);
    out += ",\"duration_ms\":";
    out += std::to_string(it.duration_ms);
    out += ",\"orientation\":";
    out += std::to_string(static_cast<int>(it.orientation));
    out += ",\"is_trashed\":";
    out += it.is_trashed ? "1" : "0";
    out += ",\"trashed_at\":\"";
    out += std::to_string(it.trashed_at);
    out += "\",\"expires_at\":\"";
    out += std::to_string(it.expires_at);
    out += "\",\"is_pending\":";
    out += it.is_pending ? "1" : "0";
    out += ",\"poster_key\":";
    out += jk::json::Quote(it.poster_key);
    // 객체 태그(P2) — 선택 필드: 빈 태그/0 소스는 생략(구 응답과 등호).
    if (!it.tags.empty()) {
        out += ",\"tags\":[";
        for (std::size_t k = 0; k < it.tags.size(); ++k) {
            if (k != 0) out += ',';
            out += jk::json::Quote(it.tags[k]);
        }
        out += ']';
    }
    if (it.tag_source != 0) {
        out += ",\"tag_source\":";
        out += std::to_string(it.tag_source);
    }
    out += '}';
}

// 배열 원소 안의 32비트 스칼라(id/source_id) 판독. 정본 표기는 문자열이지만
// 구 생산자의 숫자 표기도 받는다(GetArrRaw는 문자열을 따옴표 포함으로,
// 숫자를 원문 그대로 돌려준다). 0xFFFFFFFF 초과/음수/비수치는 fail-closed.
// present=false면 필드 부재 — 호출부가 필수/선택을 가른다.
bool ReadU32Field(const agent::AgentJson& doc, const char* array, int i,
                  const char* field, bool* present, std::uint32_t* out) {
    if (present != nullptr) *present = false;
    std::string raw;
    if (!doc.GetArrRaw(array, i, field, raw)) return true;  // 부재
    if (present != nullptr) *present = true;
    std::string token = raw;
    if (token.size() >= 2 && token.front() == '"' && token.back() == '"')
        token = token.substr(1, token.size() - 2);  // 문자열 정본 → 수치
    std::uint64_t v = 0;
    if (!ParseU64(token, &v) || v > 0xFFFFFFFFull) return false;
    if (out != nullptr) *out = static_cast<std::uint32_t>(v);
    return true;
}

// 배열 원소 객체 하나를 판독한다. 코어 필드는 필수(스냅샷 로더와 같은
// 엄격도), 나머지는 부재/불량 시 기본값.
bool ReadItem(const agent::AgentJson& doc, int i, MediaItem* it) {
    std::string tmp;
    std::uint64_t u = 0;
    std::int64_t sv = 0;
    int iv = 0;
    if (!doc.GetArrStr("items", i, "id", tmp) || !ParseU64(tmp, &u)) return false;
    it->id = u;
    if (doc.GetArrStr("items", i, "identity_dev", tmp) && ParseU64(tmp, &u))
        it->identity_dev = u;
    if (doc.GetArrStr("items", i, "identity_ino", tmp) && ParseU64(tmp, &u))
        it->identity_ino = u;
    if (!doc.GetArrInt("items", i, "kind", iv) || iv < 0 || iv > 2) return false;
    it->kind = static_cast<MediaKind>(iv);
    if (!doc.GetArrStr("items", i, "path", it->path)) return false;
    bool hasSourceId = false;
    std::uint32_t sourceId = 0;
    if (!ReadU32Field(doc, "items", i, "source_id", &hasSourceId, &sourceId))
        return false;
    if (hasSourceId) it->source_id = sourceId;
    if (!doc.GetArrStr("items", i, "size", tmp) || !ParseU64(tmp, &u)) return false;
    it->size = u;
    if (!doc.GetArrStr("items", i, "mtime", tmp) || !ParseI64(tmp, &sv)) return false;
    it->mtime = sv;
    if (!doc.GetArrStr("items", i, "captured_at", tmp) || !ParseI64(tmp, &sv))
        return false;
    it->captured_at = sv;
    if (!doc.GetArrInt("items", i, "captured_src", iv) || iv < 0 || iv > 3)
        return false;
    it->captured_src = static_cast<CapturedSrc>(iv);
    if (doc.GetArrInt("items", i, "width", iv)) it->width = iv;
    if (doc.GetArrInt("items", i, "height", iv)) it->height = iv;
    if (doc.GetArrInt("items", i, "duration_ms", iv)) it->duration_ms = iv;
    if (doc.GetArrInt("items", i, "orientation", iv) && iv >= 0 && iv <= 8)
        it->orientation = static_cast<std::uint8_t>(iv);
    if (doc.GetArrInt("items", i, "is_trashed", iv)) it->is_trashed = (iv != 0);
    if (!doc.GetArrStr("items", i, "trashed_at", tmp) || !ParseI64(tmp, &sv))
        return false;
    it->trashed_at = sv;
    if (!doc.GetArrStr("items", i, "expires_at", tmp) || !ParseI64(tmp, &sv))
        return false;
    it->expires_at = sv;
    if (doc.GetArrInt("items", i, "is_pending", iv)) it->is_pending = (iv != 0);
    doc.GetArrStr("items", i, "poster_key", it->poster_key);  // 선택 필드
    // 객체 태그(P2) — 선택 필드. 배열 원소-값 문자열은 GetArrValStr로 읽는다.
    std::string tagsRaw;
    if (doc.GetArrRaw("items", i, "tags", tagsRaw)) {
        jk::agent::AgentJson tagDoc("{\"t\":" + tagsRaw + "}");
        int tn = 0;
        if (tagDoc.ok() && tagDoc.GetArraySize("t", tn) && tn >= 0) {
            for (int k = 0; k < tn; ++k) {
                std::string t;
                if (tagDoc.GetArrValStr("t", k, t) && !t.empty())
                    it->tags.push_back(t);
            }
        }
    }
    if (doc.GetArrInt("items", i, "tag_source", iv) && iv >= 0)
        it->tag_source = static_cast<std::uint32_t>(iv);
    return true;
}

void AppendSource(std::string& out, const MediaSource& s) {
    // id는 32비트지만 FNV-1a 32 값이 INT_MAX를 넘는다 — 문자열 정본.
    out += "{\"id\":\"";
    out += std::to_string(s.id);
    out += "\",\"path\":";
    out += jk::json::Quote(s.path);
    out += ",\"user\":";
    out += s.user ? "true" : "false";
    out += ",\"enabled\":";
    out += s.enabled ? "true" : "false";
    out += ",\"status\":";
    out += std::to_string(static_cast<int>(s.status));
    out += ",\"last_error\":";
    out += jk::json::Quote(s.last_error);
    out += ",\"item_count\":";
    out += std::to_string(s.item_count);
    // 배열 원소 안의 64비트 값 = 문자열(헤더 계약).
    out += ",\"generation\":\"";
    out += std::to_string(s.generation);
    out += "\",\"last_scan\":\"";
    out += std::to_string(s.last_scan);
    out += "\"}";
}

bool ReadSource(const agent::AgentJson& doc, int i, MediaSource* s) {
    std::string tmp;
    int iv = 0;
    bool hasId = false;
    std::uint32_t sourceId = 0;
    if (!ReadU32Field(doc, "sources", i, "id", &hasId, &sourceId) || !hasId)
        return false;
    s->id = sourceId;
    if (!doc.GetArrStr("sources", i, "path", s->path)) return false;
    if (doc.GetArrInt("sources", i, "user", iv)) s->user = (iv != 0);
    if (doc.GetArrInt("sources", i, "enabled", iv)) s->enabled = (iv != 0);
    if (doc.GetArrInt("sources", i, "status", iv)) {
        if (iv < 0 || iv > 5) return false;
        s->status = static_cast<MediaSource::Status>(iv);
    }
    doc.GetArrStr("sources", i, "last_error", s->last_error);  // 선택 필드
    // count도 uint32 계약 — int 캐스트로 2^31 이상이 음수 절단되지 않게.
    if (!ReadU32Field(doc, "sources", i, "item_count", nullptr, &s->item_count))
        return false;
    std::uint64_t u = 0;
    if (doc.GetArrStr("sources", i, "generation", tmp) && ParseU64(tmp, &u))
        s->generation = u;
    std::int64_t sv = 0;
    if (doc.GetArrStr("sources", i, "last_scan", tmp) && ParseI64(tmp, &sv))
        s->last_scan = sv;
    return true;
}

}  // namespace

std::string MediaQueryToJson(const MediaQuery& q) {
    std::string out;
    out.reserve(192 + q.kinds.size() * 8 + q.source_ids.size() * 8 +
                q.ids.size() * 8);
    out += "{\"kinds\":[";
    for (std::size_t i = 0; i < q.kinds.size(); ++i) {
        if (i != 0) out += ',';
        out += jk::json::Quote(KindName(q.kinds[i]));
    }
    out += "],\"source_ids\":[";
    for (std::size_t i = 0; i < q.source_ids.size(); ++i) {
        if (i != 0) out += ',';
        out += jk::json::Quote(std::to_string(q.source_ids[i]));
    }
    out += "],\"ids\":[";
    for (std::size_t i = 0; i < q.ids.size(); ++i) {
        if (i != 0) out += ',';
        out += jk::json::Quote(std::to_string(q.ids[i]));
    }
    out += "],\"include_trashed\":";
    out += q.include_trashed ? "true" : "false";
    out += ",\"resync\":";
    out += q.resync ? "true" : "false";
    out += ",\"include_sources\":";
    out += q.include_sources ? "true" : "false";
    if (!q.text.empty()) {
        // 부재 = 빈 검색(하위 호환). 256B 상한은 파서가 fail-closed로 검사.
        out += ",\"text\":";
        out += jk::json::Quote(q.text);
    }
    if (!q.semantic.empty()) {
        // [2026-12-18] 검색어 원문(질의 임베딩 요청) — 선택 필드.
        out += ",\"semantic\":";
        out += jk::json::Quote(q.semantic);
    }
    if (!q.vec.empty()) {
        // 질의 벡터(P3) — 선택 필드. 부재 = 벡터 채널 없음.
        out += ",\"vec\":[";
        char num[32];
        for (std::size_t k = 0; k < q.vec.size(); ++k) {
            if (k != 0) out += ',';
            std::snprintf(num, sizeof(num), "%.6g",
                          static_cast<double>(q.vec[k]));
            out += num;
        }
        out += ']';
    }
    out += ",\"sort\":";
    out += jk::json::Quote(SortName(q.sort));
    out += ",\"cursor\":";
    out += jk::json::Quote(std::to_string(q.cursor));  // 64비트 = 문자열
    out += ",\"limit\":";
    out += std::to_string(q.limit);
    out += '}';
    return out;
}

bool MediaQueryFromJson(const std::string& json, MediaQuery* out) {
    if (out == nullptr) return false;
    agent::AgentJson doc(json);
    if (!doc.ok()) return false;

    MediaQuery q;  // 기본값에서 시작 — 부재 필드는 기본 유지.
    std::vector<std::string> names;
    if (!ReadStringArray(doc, "kinds", &names)) return false;
    for (const std::string& name : names) {
        MediaKind k;
        if (!ParseKind(name, &k)) return false;  // enum 밖 = fail-closed
        q.kinds.push_back(k);
    }
    std::vector<std::string> scalars;
    if (!ReadStringArray(doc, "source_ids", &scalars)) return false;
    for (const std::string& s : scalars) {
        std::uint32_t v = 0;
        if (!ParseU32(s, &v)) return false;
        q.source_ids.push_back(v);
    }
    if (!ReadStringArray(doc, "ids", &scalars)) return false;
    for (const std::string& s : scalars) {
        std::uint64_t v = 0;
        if (!ParseU64(s, &v)) return false;
        q.ids.push_back(v);
    }

    std::string raw;
    if (!ReadBool(doc, "include_trashed", &q.include_trashed)) return false;
    if (!ReadBool(doc, "resync", &q.resync)) return false;
    if (!ReadBool(doc, "include_sources", &q.include_sources)) return false;
    if (doc.GetRaw("text", raw)) {
        std::string text;
        if (!doc.GetStr("text", text) || text.size() > 256) return false;
        q.text = std::move(text);
    }
    if (doc.GetRaw("semantic", raw)) {
        std::string sem;
        if (!doc.GetStr("semantic", sem) || sem.size() > 256) return false;
        q.semantic = std::move(sem);
    }
    // 질의 벡터(P3) — [num,...], 최대 1024, 유한값. 실수 배열 접근자가 없어
    // 원문을 수동 파스한다(strtod + 엄격 구분자).
    std::string vecRaw;
    if (doc.GetRaw("vec", vecRaw)) {
        const char* p = vecRaw.c_str();
        auto skipWs = [&p]() {
            // 공백 판정은 수치로 한다 -- 이 파일은 한 번 문자 리터럴이
            // 개행에 깨진 적이 있어(12-10) 이스케이프를 쓰지 않는다.
            while (*p == 32 || *p == 9 || *p == 10 || *p == 13) ++p;
        };
        skipWs();
        if (*p != '[') return false;
        ++p;
        for (;;) {
            skipWs();
            if (*p == ']') break;
            char* end = nullptr;
            const double v = std::strtod(p, &end);
            if (end == p || !std::isfinite(v) || v < -1e6 || v > 1e6)
                return false;
            q.vec.push_back(static_cast<float>(v));
            if (q.vec.size() > 1024) return false;
            p = end;
            skipWs();
            if (*p == ',') {
                ++p;
                continue;
            }
            if (*p == ']') break;
            return false;
        }
        ++p;  // ']'
        skipWs();
        if (*p != 0) return false;  // 배열 뒤 잔여물 금지
    }
    if (doc.GetRaw("sort", raw)) {
        std::string name;
        if (!doc.GetStr("sort", name) || !ParseSort(name, &q.sort)) return false;
    }
    if (!ReadU64(doc, "cursor", &q.cursor)) return false;

    // limit 부재 = 미지정. ids 직접 조회면 500 상한 안에서 ids 크기로 올린다
    // (기본 200이 이벤트 보강 배치를 자르지 않게 — Task 2 캐리).
    // MediaQueryToJson은 항상 limit을 쓰므로 "미지정"은 부재뿐 아니라
    // **기본값과 같은 200/0**도 포함한다 — 아니면 자체 직렬화를 거친 ids
    // 쿼리가 다시 200에서 잘려 규칙이 무력해진다.
    constexpr std::uint32_t kDefaultLimit = 200;  // MediaQuery::limit 기본값
    const bool limit_set = doc.GetRaw("limit", raw);
    if (limit_set) {
        std::int64_t v = 0;
        if (!doc.GetInt64("limit", v) || v < 0 || v > 0xFFFFFFFFll) return false;
        q.limit = static_cast<std::uint32_t>(v);
    }
    if (!q.ids.empty() && (!limit_set || q.limit == 0 || q.limit == kDefaultLimit)) {
        const std::size_t n = q.ids.size() < 500 ? q.ids.size() : 500;
        q.limit = static_cast<std::uint32_t>(n);
    }

    *out = std::move(q);
    return true;
}

std::string MediaItemsToJson(const MediaQueryResult& r) {
    std::string out;
    out.reserve(256 + r.items.size() * 320 + r.sources.size() * 160);
    out += "{\"items\":[";
    for (std::size_t i = 0; i < r.items.size(); ++i) {
        if (i != 0) out += ',';
        AppendItem(out, r.items[i]);
    }
    out += "],\"next_cursor\":";
    out += jk::json::Quote(std::to_string(r.next_cursor));  // 64비트 = 문자열
    out += ",\"total_estimate\":";
    out += std::to_string(r.total_estimate);
    out += ",\"generation\":";
    out += jk::json::Quote(std::to_string(r.generation));  // 64비트 = 문자열
    out += ",\"scanning\":";
    out += r.scanning ? "true" : "false";
    out += ",\"scanned\":";
    out += std::to_string(r.scanned);
    out += ",\"total_hint\":";
    out += std::to_string(r.total_hint);
    // sources는 요청 시(=result.sources가 채워졌을 때)만 싣는다.
    if (!r.sources.empty()) {
        out += ",\"sources\":[";
        for (std::size_t i = 0; i < r.sources.size(); ++i) {
            if (i != 0) out += ',';
            AppendSource(out, r.sources[i]);
        }
        out += ']';
    }
    out += '}';
    return out;
}

bool MediaItemsFromJson(const std::string& json, MediaQueryResult* out) {
    if (out == nullptr) return false;
    agent::AgentJson doc(json);
    if (!doc.ok()) return false;
    int count = 0;
    if (!doc.GetArraySize("items", count) || count < 0) return false;

    MediaQueryResult loaded;
    loaded.items.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        MediaItem it;
        if (!ReadItem(doc, i, &it)) return false;
        loaded.items.push_back(std::move(it));
    }

    if (!ReadU64(doc, "next_cursor", &loaded.next_cursor)) return false;
    if (!ReadU32(doc, "total_estimate", &loaded.total_estimate)) return false;
    if (!ReadU64(doc, "generation", &loaded.generation)) return false;
    if (!ReadBool(doc, "scanning", &loaded.scanning)) return false;
    if (!ReadU32(doc, "scanned", &loaded.scanned)) return false;
    if (!ReadU32(doc, "total_hint", &loaded.total_hint)) return false;

    std::string raw;
    if (doc.GetRaw("sources", raw)) {
        int sn = 0;
        if (!doc.GetArraySize("sources", sn) || sn < 0) return false;
        loaded.sources.reserve(static_cast<std::size_t>(sn));
        for (int i = 0; i < sn; ++i) {
            MediaSource s;
            if (!ReadSource(doc, i, &s)) return false;
            loaded.sources.push_back(std::move(s));
        }
    }

    *out = std::move(loaded);
    return true;
}

}  // namespace jk::media
