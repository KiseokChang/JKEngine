// jk::media 스냅샷 영속성 구현 — 헤더 계약 참조.
//
// 파서 선택(계획 원문 정정): include/json/JKJson.h는 이스케이프만 제공하고
// 파서가 없다. 로드는 서버 허브 선례인 jk::agent::AgentJson(throwaway QuickJS
// 리더)을 쓴다. AgentJson에는 배열 int64 접근자가 없으므로 64비트 항목 값은
// JSON 문자열로 기록하고 strtoull/strtoll로 읽는다(저장도 같은 규약).
// JKJson/AgentJson 자체는 수정하지 않는다.

#include <media/JKMediaSnapshot.h>

#include <agent/JKAgentJson.h>
#include <json/JKJson.h>
#include <port/JKCrtShim.h>  // FopenS — Win/posix 공용 파일 오픈

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <utility>

namespace jk::media {
namespace {

void SetErr(std::string* err, const char* msg) {
    if (err != nullptr) *err = msg;
}

// 32비트 source_id 판독 — 신 스냅샷은 문자열, 구 스냅샷은 bare number.
// GetArrRaw는 문자열을 따옴표 포함 JSON으로, 숫자를 원문으로 돌려준다.
// 부재 = 기본값(0) 유지, 범위 밖/비수치는 corrupt.
bool ReadSourceIdRaw(const agent::AgentJson& doc, int i,
                     std::uint32_t* out) {
    std::string raw;
    if (!doc.GetArrRaw("items", i, "source_id", raw)) return true;  // 부재
    if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"')
        raw = raw.substr(1, raw.size() - 2);
    if (raw.empty() || raw[0] == '-') return false;
    char* end = nullptr;
    const unsigned long long v = std::strtoull(raw.c_str(), &end, 10);
    if (end == raw.c_str() || *end != '\0' || v > 0xFFFFFFFFull) return false;
    if (out != nullptr) *out = static_cast<std::uint32_t>(v);
    return true;
}

// 원자적 쓰기 — MusicDirStore::WriteSettingsAtomic 계약의 복제(같은 폴더
// .tmp 완성 → 교체 rename, UCRT 존재 대상 교체 실패만 .bak 사다리).
bool WriteAtomic(const std::string& path, const std::string& data,
                 std::string* err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    // 대상이 이미 디렉터리면 원자성 사다리의 rename이 그 디렉터리를 .bak로
    // 옮겨버릴 수 있다 — 쓰기 전에 fail-closed로 거부한다.
    if (fs::is_directory(path, ec) && !ec) {
        SetErr(err, "io");
        return false;
    }
    const std::string tmp = path + ".tmp";
    const std::string bak = path + ".bak";
    std::FILE* f = nullptr;
    if (jk::crt::FopenS(&f, tmp.c_str(), "wb") != 0 || f == nullptr) {
        SetErr(err, "io");
        return false;
    }
    const std::size_t w = std::fwrite(data.data(), 1, data.size(), f);
    // 실제 디스크 flush는 fclose에서 일어난다 — 반환값을 반드시 검사한다.
    // flush 실패(디스크 가득·IO 오류)면 잘린 .tmp가 rename으로 진짜 이름에
    // 도달해 마지막 정상 스냅샷을 덮어쓸 수 있다.
    const int close_rc = std::fclose(f);
    if (w != data.size() || close_rc != 0) {
        std::remove(tmp.c_str());
        SetErr(err, "io");
        return false;
    }
    fs::rename(tmp, path, ec);
    if (!ec) return true;
    // 2세대 사다리: 원본을 .bak로 대피해 rename 실패 시 복원한다.
    fs::remove(bak, ec);
    if (ec) {
        std::remove(tmp.c_str());
        SetErr(err, "io");
        return false;
    }
    ec.clear();
    fs::rename(path, bak, ec);
    if (ec) {
        std::remove(tmp.c_str());
        SetErr(err, "io");
        return false;
    }
    ec.clear();
    fs::rename(tmp, path, ec);
    if (ec) {
        std::error_code rec;
        fs::rename(bak, path, rec);  // 원본 복원 시도 — 실패도 io로 정직 표기
        std::remove(tmp.c_str());
        SetErr(err, "io");
        return false;
    }
    std::error_code bc;
    fs::remove(bak, bc);
    return true;
}

bool ReadAll(const std::string& path, std::string* out) {
    // 손상/악의 스냅샷이 수 GB가 되어도 서버가 OOM으로 죽지 않게 상한을 둔다.
    constexpr std::size_t kMaxBytes = 64u * 1024u * 1024u;
    std::FILE* f = nullptr;
    if (jk::crt::FopenS(&f, path.c_str(), "rb") != 0 || f == nullptr)
        return false;
    char buf[4096];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out->append(buf, n);
        if (out->size() > kMaxBytes) {
            std::fclose(f);
            out->clear();
            return false;
        }
    }
    const bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok;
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

}  // namespace

bool SaveMediaSnapshot(const MediaSnapshot& s, const std::string& path,
                       std::string* err) {
    std::string out;
    out.reserve(160 + s.items.size() * 256);
    out += "{\"schema\":";
    out += std::to_string(s.schema);
    // 64비트 top-level 값도 문자열 정본(와이어/항목과 같은 규약). 판독기는
    // QuickJS GetInt64가 숫자 문자열을 수용하므로 구 bare-number 스냅샷과
    // 같은 경로로 읽는다.
    out += ",\"epoch\":\"";
    out += std::to_string(s.epoch);
    out += "\",\"generation\":\"";
    out += std::to_string(s.generation);
    out += "\",\"items\":[";
    for (std::size_t i = 0; i < s.items.size(); ++i) {
        const MediaItem& it = s.items[i];
        if (i != 0) out += ',';
        // 64비트 항목 값 = 문자열(AgentJson 배열 int64 접근자 부재).
        out += "{\"id\":\"";
        out += std::to_string(it.id);
        // 정체성(dev, ino)도 64비트 문자열 — 선택 필드(스키마 1 유지).
        out += "\",\"identity_dev\":\"";
        out += std::to_string(it.identity_dev);
        out += "\",\"identity_ino\":\"";
        out += std::to_string(it.identity_ino);
        out += "\",\"kind\":";
        out += std::to_string(static_cast<int>(it.kind));
        out += ",\"path\":";
        out += jk::json::Quote(it.path);
        // 32비트 source_id도 문자열 정본(와이어 계약과 동일) — FNV-1a 32
        // 소스 id는 INT_MAX 위에 흔히 걸린다. 구 스냅샷의 bare number는
        // 판독기가 하위 호환으로 받는다.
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
        // 객체 태그(P2) — 선택 필드(빈 태그/0 소스는 생략).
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
    out += "],\"next_id\":\"";
    out += std::to_string(s.next_id);
    out += "\"}";
    if (!WriteAtomic(path, out, err)) return false;
    if (err != nullptr) err->clear();
    return true;
}

bool LoadMediaSnapshot(const std::string& path, MediaSnapshot* out,
                       std::string* err) {
    if (out == nullptr) {
        SetErr(err, "corrupt");
        return false;
    }
    std::string text;
    if (!ReadAll(path, &text)) {
        SetErr(err, "io");
        return false;
    }
    jk::agent::AgentJson doc(text);
    if (!doc.ok()) {
        SetErr(err, "corrupt");
        return false;
    }
    std::int64_t schema = 0;
    if (!doc.GetInt64("schema", schema)) {
        SetErr(err, "corrupt");
        return false;
    }
    if (schema != static_cast<std::int64_t>(kMediaSnapshotSchema)) {
        SetErr(err, "schema");
        return false;
    }
    std::int64_t epoch = 0;
    std::int64_t generation = 0;
    std::int64_t next_id = 1;
    if (!doc.GetInt64("epoch", epoch) ||
        !doc.GetInt64("generation", generation) ||
        !doc.GetInt64("next_id", next_id)) {
        SetErr(err, "corrupt");
        return false;
    }
    int count = 0;
    if (!doc.GetArraySize("items", count) || count < 0) {
        SetErr(err, "corrupt");
        return false;
    }
    // 성공 시에만 out에 할당한다 — 부분 적용 금지(fail-closed).
    MediaSnapshot loaded;
    loaded.schema = kMediaSnapshotSchema;
    loaded.epoch = static_cast<std::uint64_t>(epoch);
    loaded.generation = static_cast<std::uint64_t>(generation);
    loaded.next_id = static_cast<std::uint64_t>(next_id);
    loaded.items.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        MediaItem it;
        std::string tmp;
        std::uint64_t u = 0;
        std::int64_t sv = 0;
        int iv = 0;
        if (!doc.GetArrStr("items", i, "id", tmp) || !ParseU64(tmp, &u)) {
            SetErr(err, "corrupt");
            return false;
        }
        it.id = u;
        // 정체성은 선택 필드 — 부재/파스 실패 = 0(미상, 경로 키 폴백).
        if (doc.GetArrStr("items", i, "identity_dev", tmp) &&
            ParseU64(tmp, &u))
            it.identity_dev = u;
        if (doc.GetArrStr("items", i, "identity_ino", tmp) &&
            ParseU64(tmp, &u))
            it.identity_ino = u;
        if (!doc.GetArrInt("items", i, "kind", iv) || iv < 0 || iv > 2) {
            SetErr(err, "corrupt");
            return false;
        }
        it.kind = static_cast<MediaKind>(iv);
        if (!doc.GetArrStr("items", i, "path", it.path)) {
            SetErr(err, "corrupt");
            return false;
        }
        std::uint32_t sourceId = 0;
        if (!ReadSourceIdRaw(doc, i, &sourceId)) {
            SetErr(err, "corrupt");
            return false;
        }
        it.source_id = sourceId;
        if (!doc.GetArrStr("items", i, "size", tmp) || !ParseU64(tmp, &u)) {
            SetErr(err, "corrupt");
            return false;
        }
        it.size = u;
        if (!doc.GetArrStr("items", i, "mtime", tmp) || !ParseI64(tmp, &sv)) {
            SetErr(err, "corrupt");
            return false;
        }
        it.mtime = sv;
        if (!doc.GetArrStr("items", i, "captured_at", tmp) ||
            !ParseI64(tmp, &sv)) {
            SetErr(err, "corrupt");
            return false;
        }
        it.captured_at = sv;
        if (!doc.GetArrInt("items", i, "captured_src", iv) || iv < 0 || iv > 3) {
            SetErr(err, "corrupt");
            return false;
        }
        it.captured_src = static_cast<CapturedSrc>(iv);
        if (doc.GetArrInt("items", i, "width", iv)) it.width = iv;
        if (doc.GetArrInt("items", i, "height", iv)) it.height = iv;
        if (doc.GetArrInt("items", i, "duration_ms", iv)) it.duration_ms = iv;
        if (doc.GetArrInt("items", i, "orientation", iv) && iv >= 0 && iv <= 8)
            it.orientation = static_cast<std::uint8_t>(iv);
        if (doc.GetArrInt("items", i, "is_trashed", iv))
            it.is_trashed = (iv != 0);
        if (!doc.GetArrStr("items", i, "trashed_at", tmp) ||
            !ParseI64(tmp, &sv)) {
            SetErr(err, "corrupt");
            return false;
        }
        it.trashed_at = sv;
        if (!doc.GetArrStr("items", i, "expires_at", tmp) ||
            !ParseI64(tmp, &sv)) {
            SetErr(err, "corrupt");
            return false;
        }
        it.expires_at = sv;
        if (doc.GetArrInt("items", i, "is_pending", iv))
            it.is_pending = (iv != 0);
        doc.GetArrStr("items", i, "poster_key", it.poster_key);  // 선택 필드
        // 객체 태그(P2) — 선택 필드.
        std::string tagsRaw;
        if (doc.GetArrRaw("items", i, "tags", tagsRaw)) {
            jk::agent::AgentJson tagDoc("{\"t\":" + tagsRaw + "}");
            int tn = 0;
            if (tagDoc.ok() && tagDoc.GetArraySize("t", tn) && tn >= 0) {
                for (int k = 0; k < tn; ++k) {
                    std::string t;
                    if (tagDoc.GetArrValStr("t", k, t) && !t.empty())
                        it.tags.push_back(t);
                }
            }
        }
        if (doc.GetArrInt("items", i, "tag_source", iv) && iv >= 0)
            it.tag_source = static_cast<std::uint32_t>(iv);
        loaded.items.push_back(std::move(it));
    }
    *out = std::move(loaded);
    if (err != nullptr) err->clear();
    return true;
}

}  // namespace jk::media
