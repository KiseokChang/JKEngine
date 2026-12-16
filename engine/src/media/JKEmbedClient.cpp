// src/media/JKEmbedClient.cpp — llama-server /v1/embeddings 클라이언트(계약:
// include/media/JKEmbedClient.h).
#include <media/JKEmbedClient.h>

#include <agent/JKAgentJson.h>
#include <agent/JKLlmTurnHttp.h>
#include <json/JKJson.h>
#include <net/JKNet.h>

#include <cstring>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace jk {
namespace media {
namespace {

constexpr const char* kModel = "embeddinggemma-2";

bool ParseFloatArrayStrict(const std::string& raw, std::vector<float>* out,
                           std::string* err) {
    out->clear();
    const char* p = raw.c_str();
    auto skipWs = [&p]() {
        while (*p == 32 || *p == 9 || *p == 10 || *p == 13) ++p;
    };
    skipWs();
    if (*p != '[') {
        *err = "embedding not array";
        return false;
    }
    ++p;
    for (;;) {
        skipWs();
        if (*p == ']') break;
        char* end = nullptr;
        const double v = std::strtod(p, &end);
        if (end == p || !std::isfinite(v) || v < -1e6 || v > 1e6) {
            *err = "embedding value invalid";
            return false;
        }
        out->push_back(static_cast<float>(v));
        if (out->size() > 4096) {
            *err = "embedding too long";
            return false;
        }
        p = end;
        skipWs();
        if (*p == ',') {
            ++p;
            continue;
        }
        if (*p == ']') break;
        *err = "embedding delimiter";
        return false;
    }
    if (out->empty()) {
        *err = "empty embedding";
        return false;
    }
    return true;
}

}  // namespace

std::string Base64Encode(const unsigned char* data, std::size_t size) {
    static const char kB64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    std::size_t i = 0;
    for (; i + 2 < size; i += 3) {
        const unsigned v = (static_cast<unsigned>(data[i]) << 16) |
                           (static_cast<unsigned>(data[i + 1]) << 8) |
                           static_cast<unsigned>(data[i + 2]);
        out += kB64[(v >> 18) & 63];
        out += kB64[(v >> 12) & 63];
        out += kB64[(v >> 6) & 63];
        out += kB64[v & 63];
    }
    if (i + 1 == size) {
        const unsigned v = static_cast<unsigned>(data[i]) << 16;
        out += kB64[(v >> 18) & 63];
        out += kB64[(v >> 12) & 63];
        out += "==";
    } else if (i + 2 == size) {
        const unsigned v = (static_cast<unsigned>(data[i]) << 16) |
                           (static_cast<unsigned>(data[i + 1]) << 8);
        out += kB64[(v >> 18) & 63];
        out += kB64[(v >> 12) & 63];
        out += kB64[(v >> 6) & 63];
        out += '=';
    }
    return out;
}

std::string BuildEmbedTextQueryJson(const std::string& query) {
    // docs/121 §5: EG2 프리픽스 — E5/BGE 관례("search_query:") 아님.
    const std::string text = "task: search result | query: " + query;
    return std::string("{\"model\":\"") + kModel + "\",\"input\":\"" +
           jk::json::Escape(text) + "\"}";
}

std::string BuildEmbedImageJson(const std::string& base64,
                                const std::string& mime) {
    // docs/121 §5: 이미지는 input 항목 content 안의 image_url만 동작한다.
    const std::string url = "data:" + mime + ";base64," + base64;
    return std::string("{\"model\":\"") + kModel +
           "\",\"input\":[{\"content\":[{\"type\":\"image_url\","
           "\"image_url\":{\"url\":\"" +
           jk::json::Escape(url) + "\"}}]}]}";
}

bool ParseEmbedReply(const std::string& body, std::vector<float>* vec,
                     std::string* err) {
    if (vec == nullptr || err == nullptr) return false;
    vec->clear();
    err->clear();
    agent::AgentJson doc(body);
    if (!doc.ok()) {
        *err = "reply not json";
        return false;
    }
    int n = 0;
    if (!doc.GetArraySize("data", n) || n < 1) {
        *err = "no data";
        return false;
    }
    std::string raw;
    if (!doc.GetArrRaw("data", 0, "embedding", raw)) {
        *err = "no embedding";
        return false;
    }
    return ParseFloatArrayStrict(raw, vec, err);
}

bool Base64EncodeFile(const std::string& path, std::string* b64,
                      std::string* mime, std::string* err) {
    if (b64 == nullptr || mime == nullptr || err == nullptr) return false;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        *err = "open failed";
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 32 * 1024 * 1024) {  // 32MB 상한(이미지 1장)
        std::fclose(f);
        *err = "size invalid";
        return false;
    }
    std::vector<unsigned char> data(static_cast<std::size_t>(sz));
    if (sz > 0) {
        const std::size_t got = std::fread(data.data(), 1, data.size(), f);
        data.resize(got);
    }
    std::fclose(f);
    if (data.empty()) {
        *err = "empty file";
        return false;
    }
    const std::size_t dot = path.find_last_of('.');
    const std::string ext =
        dot == std::string::npos ? std::string() : path.substr(dot + 1);
    if (ext == "png" || ext == "PNG") {
        *mime = "image/png";
    } else if (ext == "webp" || ext == "WEBP") {
        *mime = "image/webp";
    } else {
        *mime = "image/jpeg";
    }
    *b64 = Base64Encode(data.data(), data.size());
    return true;
}

bool EmbedRequest(std::uint16_t port, const std::string& bodyJson,
                  int timeoutMs, std::vector<float>* vec, std::string* err) {
    if (vec == nullptr || err == nullptr) return false;
    err->clear();
    const agent::LlmHttpPostResult res = agent::HttpPostPlain(
        "127.0.0.1", port, "/v1/embeddings", bodyJson,
        timeoutMs > 0 ? timeoutMs : 180000);
    if (!res.ok) {
        // [2026-12-16 진단] 상태+본문 앞부분(서버 오류 사유 원문).
        std::string snippet = res.body.substr(0, 200);
        for (char& c : snippet) {
            if (c == '\n' || c == '\r') c = ' ';
        }
        *err = "http " + res.status + " " + snippet;
        return false;
    }
    return ParseEmbedReply(res.body, vec, err);
}

bool EmbedServerReady(std::uint16_t port) {
    jk::net::Startup();
    jk::net::Socket s = jk::net::ConnectTcp("127.0.0.1", port);
    if (s == jk::net::kInvalidSocket) return false;
    jk::net::SetTimeouts(s, 2000);
    const char req[] =
        "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    jk::net::Send(s, req, static_cast<int>(sizeof(req) - 1));
    std::string resp;
    char buf[1024];
    for (;;) {
        const int n = jk::net::Recv(s, buf, static_cast<int>(sizeof(buf)));
        if (n <= 0) break;
        resp.append(buf, static_cast<std::size_t>(n));
        if (resp.size() > 4096) break;
    }
    jk::net::Close(s);
    return resp.rfind("HTTP/1.1 200", 0) == 0;
}

}  // namespace media
}  // namespace jk
