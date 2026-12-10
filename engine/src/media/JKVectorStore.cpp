// src/media/JKVectorStore.cpp — 이미지 벡터 sidecar(계약: JKVectorStore.h).
#include <media/JKVectorStore.h>

#include <agent/JKAgentJson.h>
#include <json/JKJson.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace jk {
namespace media {
namespace {

constexpr std::size_t kMaxRecords = 200000;
constexpr std::size_t kMaxPath = 4096;
constexpr std::size_t kMaxDim = 1024;

bool ReadFile(const std::string& path, std::string* out, bool* exists) {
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

// "v" 원문 배열 파싱 — strtod + 엄격 구분자, 유한값·범위·개수 검사.
bool ParseFloatArray(const std::string& raw, std::size_t dim,
                     std::vector<float>* out, std::string* err) {
    out->clear();
    const char* p = raw.c_str();
    auto skipWs = [&p]() {
        while (*p == 32 || *p == 9 || *p == 10 || *p == 13) ++p;
    };
    skipWs();
    if (*p != '[') {
        *err = "v not array";
        return false;
    }
    ++p;
    for (;;) {
        skipWs();
        if (*p == ']') break;
        char* end = nullptr;
        const double v = std::strtod(p, &end);
        if (end == p || !std::isfinite(v) || v < -1e6 || v > 1e6) {
            *err = "v value invalid";
            return false;
        }
        out->push_back(static_cast<float>(v));
        if (out->size() > dim) {
            *err = "v too long";
            return false;
        }
        p = end;
        skipWs();
        if (*p == ',') {
            ++p;
            continue;
        }
        if (*p == ']') break;
        *err = "v delimiter";
        return false;
    }
    ++p;
    skipWs();
    if (*p != 0) {
        *err = "v trailing";
        return false;
    }
    if (out->size() != dim) {
        *err = "v dim mismatch";
        return false;
    }
    return true;
}

bool ParseId(const std::string& s, std::uint64_t* id) {
    if (s.empty() || s.size() > 20) return false;
    std::uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const std::uint64_t d = static_cast<std::uint64_t>(c - '0');
        if (v > (18446744073709551615ULL - d) / 10) return false;
        v = v * 10 + d;
    }
    if (v == 0) return false;  // 0 = 미할당 id
    *id = v;
    return true;
}

bool AtomicWrite(const std::string& path, const std::string& body) {
    const std::string tmp = path + ".tmp";
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const std::size_t wrote = std::fwrite(body.data(), 1, body.size(), f);
    std::fflush(f);
    std::fclose(f);
    if (wrote != body.size()) {
        std::error_code rmEc;
        std::filesystem::remove(std::filesystem::path(tmp), rmEc);
        return false;
    }
    std::error_code ec;
    std::filesystem::rename(std::filesystem::path(tmp),
                            std::filesystem::path(path), ec);
    if (!ec) return true;
    // Windows: 대상이 있으면 rename 실패 — 지우고 한 번 더.
    std::error_code rmEc;
    std::filesystem::remove(std::filesystem::path(path), rmEc);
    ec.clear();
    std::filesystem::rename(std::filesystem::path(tmp),
                            std::filesystem::path(path), ec);
    if (ec) std::filesystem::remove(std::filesystem::path(tmp), rmEc);
    return !ec;
}

}  // namespace

std::string VectorFilePath(const std::string& stateDir) {
    return stateDir + "/media_vectors.json";
}

std::string VectorsToJson(const std::vector<VectorRecord>& records) {
    if (records.empty()) return "{}";
    const std::size_t dim = records.front().vec.size();
    if (dim == 0 || dim > kMaxDim) return "";
    for (const VectorRecord& r : records) {
        if (r.id == 0 || r.path.size() > kMaxPath || r.vec.size() != dim)
            return "";
        for (float v : r.vec) {
            if (!std::isfinite(v) || v < -1e6f || v > 1e6f) return "";
        }
    }
    std::string out = "{\"schema\":1,\"dim\":" + std::to_string(dim) +
                      ",\"items\":[";
    char num[32];
    for (std::size_t i = 0; i < records.size(); ++i) {
        const VectorRecord& r = records[i];
        if (i > 0) out += ',';
        out += "{\"id\":\"" + std::to_string(r.id) + "\",\"path\":\"" +
               jk::json::Escape(r.path) + "\",\"v\":[";
        for (std::size_t k = 0; k < r.vec.size(); ++k) {
            if (k > 0) out += ',';
            std::snprintf(num, sizeof(num), "%.8g",
                          static_cast<double>(r.vec[k]));
            out += num;
        }
        out += "]}";
    }
    out += "]}";
    return out;
}

bool VectorsFromJson(const std::string& json, std::size_t dim,
                     std::vector<VectorRecord>* out, std::string* err) {
    if (out == nullptr || err == nullptr) return false;
    out->clear();
    err->clear();
    if (dim == 0 || dim > kMaxDim) {
        *err = "bad dim";
        return false;
    }
    agent::AgentJson doc(json);
    if (!doc.ok()) {
        *err = "not json";
        return false;
    }
    int schema = 0;
    int fileDim = 0;
    if (!doc.GetInt("schema", schema) || schema != 1) {
        *err = "bad schema";
        return false;
    }
    if (!doc.GetInt("dim", fileDim) || fileDim <= 0 || fileDim > 1024) {
        *err = "bad file dim";
        return false;
    }
    if (static_cast<std::size_t>(fileDim) != dim) {
        *err = "dim mismatch";
        return false;
    }
    int n = 0;
    if (!doc.GetArraySize("items", n) || n < 0 ||
        static_cast<std::size_t>(n) > kMaxRecords) {
        *err = "bad items";
        return false;
    }
    std::vector<VectorRecord> recs;
    recs.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        VectorRecord r;
        std::string idStr;
        if (!doc.GetArrStr("items", i, "id", idStr) ||
            !ParseId(idStr, &r.id)) {
            *err = "bad id";
            return false;
        }
        if (!doc.GetArrStr("items", i, "path", r.path) || r.path.empty() ||
            r.path.size() > kMaxPath) {
            *err = "bad path";
            return false;
        }
        std::string raw;
        if (!doc.GetArrRaw("items", i, "v", raw) ||
            !ParseFloatArray(raw, dim, &r.vec, err)) {
            if (err->empty()) *err = "bad v";
            return false;
        }
        recs.push_back(std::move(r));
    }
    *out = std::move(recs);
    return true;
}

bool SaveVectorsFromStore(const std::string& stateDir, const MediaStore& store) {
    const std::vector<std::uint64_t> ids = store.VectorIds();
    if (ids.empty()) return true;  // 빈 sidecar를 쓰지 않는다(계약)
    std::vector<VectorRecord> recs;
    recs.reserve(ids.size());
    std::size_t dim = 0;
    for (std::uint64_t id : ids) {
        const MediaItem* item = store.Get(id);
        const std::vector<float>* vec = store.GetVector(id);
        if (item == nullptr || vec == nullptr || vec->empty()) continue;
        if (dim == 0) dim = vec->size();
        if (vec->size() != dim) return false;  // 혼합 차원 = 정직 실패
        VectorRecord r;
        r.id = id;
        r.path = item->path;
        r.vec = *vec;
        recs.push_back(std::move(r));
    }
    if (recs.empty()) return true;
    const std::string body = VectorsToJson(recs);
    if (body.empty()) return false;
    return AtomicWrite(VectorFilePath(stateDir), body);
}

int LoadVectorsIntoStore(const std::string& stateDir, MediaStore* store) {
    if (store == nullptr) return 0;
    std::string body;
    bool exists = false;
    if (!ReadFile(VectorFilePath(stateDir), &body, &exists) || !exists)
        return 0;
    // dim은 파일이 정본 — 먼저 헤더만 보고 파싱한다.
    agent::AgentJson probe(body);
    int dim = 0;
    if (!probe.ok() || !probe.GetInt("dim", dim) || dim <= 0 || dim > 1024)
        return 0;
    std::vector<VectorRecord> recs;
    std::string err;
    if (!VectorsFromJson(body, static_cast<std::size_t>(dim), &recs, &err))
        return 0;  // 파손 = 무시(다음 배치가 다시 만든다 — 스냅샷 원존)
    int applied = 0;
    for (VectorRecord& r : recs) {
        const MediaItem* item = store->Get(r.id);
        if (item == nullptr || item->path != r.path) continue;  // stale
        if (store->SetVector(r.id, std::move(r.vec))) ++applied;
    }
    return applied;
}

bool RemoveVectorFile(const std::string& stateDir) {
    std::error_code ec;
    return std::filesystem::remove(
        std::filesystem::path(VectorFilePath(stateDir)), ec);
}

}  // namespace media
}  // namespace jk
