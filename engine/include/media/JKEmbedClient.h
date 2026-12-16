// include/media/JKEmbedClient.h — 폰 llama-server 임베딩 HTTP 클라이언트
// (docs/128 야간 배치 런타임, 2026-12-16).
//
// 왜: 야간/충전 배치 워커가 폰 안 llama-server(llama.cpp PR #30054
// gemma-embedding2)에 이미지/텍스트 임베딩을 요청한다. 프로토콜 함정
// (docs/121 §5)은 이 한 곳에 격리한다:
//  - 이미지는 input 항목 content 안의 image_url(data URL) — 최상위 image_data는
//    200을 주고 조용히 무시된다.
//  - 질의 프리픽스는 "task: search result | query: ..." (E5/BGE 관례 아님).
//  - 응답은 OpenAI 유사 {"data":[{"embedding":[...]}]}.
// 순수 부품(Build/Parse/Base64)과 단발 HTTP 호출(agent::HttpPostPlain 재용)을
// 분리해 셀프테스트가 오프라인으로 프로토콜을 단정한다.
#ifndef JK_EMBED_CLIENT_H
#define JK_EMBED_CLIENT_H

#include <cstdint>
#include <string>
#include <vector>

namespace jk {
namespace media {

// 텍스트 질의 요청 JSON — 프리픽스 "task: search result | query: " 자동 부착.
std::string BuildEmbedTextQueryJson(const std::string& query);

// 이미지 요청 JSON — base64 + mime("image/jpeg" 등).
std::string BuildEmbedImageJson(const std::string& base64,
                                const std::string& mime);

// 응답 파스: data[0].embedding → vec. 형식 위반/비유한값/빈 벡터 = false.
bool ParseEmbedReply(const std::string& body, std::vector<float>* vec,
                     std::string* err);

// 파일 → base64(+확장자로 MIME 추정). 읽기 실패 = false.
bool Base64EncodeFile(const std::string& path, std::string* b64,
                      std::string* mime, std::string* err);

// 순수 base64 인코더(테스트 공용).
std::string Base64Encode(const unsigned char* data, std::size_t size);

// 127.0.0.1:port/v1/embeddings 단발 POST → 벡터. timeoutMs 기본 180000
// (이미지 1장 실측 최대 74초 — 여유 2배). 실패 사유 = err.
bool EmbedRequest(std::uint16_t port, const std::string& bodyJson,
                  int timeoutMs, std::vector<float>* vec, std::string* err);

// [2026-12-16] llama-server /health 단발 확인 — HTTP 200 = 모델 로드 완료.
// TCP 리슨만 보고 요청하면 로드 중 400이 온다(폰 실측). 연결 실패/비200 = false.
bool EmbedServerReady(std::uint16_t port);

}  // namespace media
}  // namespace jk

#endif  // JK_EMBED_CLIENT_H
