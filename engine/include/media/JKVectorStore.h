// include/media/JKVectorStore.h — 이미지 벡터 sidecar 영속화 (docs/128,
// 2026-12-11 방향: "갤러리 기능은 폰 안에서").
//
// 왜 sidecar인가: 벡터를 미디어 스냅샷(항목 JSON)에 넣으면 10k 장 기준 수십 MB
// 문자열이 매 스캔/변경마다 다시 쓰인다. 벡터는 야간 배치에서만 바뀌므로 별도
// 파일 `state/media_vectors.json`에 두고, 시작 시 로드·배치 종료 시 원자
// 저장한다. 항목 id와 경로를 함께 저장해 경로가 바뀐 stale 벡터는 버린다.
//
// 차원: EG2 MRL 256을 기본 계약으로 권장(768→256: 저장 1/3, 랭킹 손실 작음).
// 파일에 dim을 기록하고 로드 시 불일치 레코드는 버린다(모델 교체 = 재배치).
//
// 형식(JSON, UTF-8):
//   {"schema":1,"dim":256,"items":[{"id":"123","path":"...","v":[0.1,...]},...]}
// id는 문자열(전역 64비트 JSON 계약), v는 개수=dim·유한값.
//
// 실패 규약: 파스 실패/스키마 불일치 = false(+err). 파일 부재 = 성공(0건) —
// 첫 실행은 정상이다. 저장은 원자적(.tmp + rename).
#ifndef JK_VECTOR_STORE_H
#define JK_VECTOR_STORE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <media/JKMediaStore.h>

namespace jk {
namespace media {

struct VectorRecord {
    std::uint64_t id = 0;
    std::string path;  // stale 판정용(로드 시 항목 경로와 대조)
    std::vector<float> vec;
};

// 레코드 → JSON. 전 레코드의 차원이 같고 비어 있지 않아야 한다(아니면 "").
std::string VectorsToJson(const std::vector<VectorRecord>& records);

// JSON → 레코드. dim과 다른 차원/비유한값/형식 위반 = false. out은 성공 시에만
// 채워진다. 중복 id는 마지막 승(스토어 SetVector 동형).
bool VectorsFromJson(const std::string& json, std::size_t dim,
                     std::vector<VectorRecord>* out, std::string* err);

// 스토어의 벡터를 sidecar에 원자 저장. 혼합 차원/빈 벡터 = false(정직 —
// 조용한 부분 저장 금지). vectors 0건이면 파일을 지우지 않고 빈 파일을 쓰지
// 않는다 — 호출부가 ClearVectors로 의도적 소거한 경우 `RemoveVectorFile`.
bool SaveVectorsFromStore(const std::string& stateDir, const MediaStore& store);

// sidecar → 스토어. 항목이 없거나 경로가 달라진 레코드(휴지통 이동/재스캔)는
// 버린다. 반환 = 적용 건수. 파일 부재 = 0(성공).
int LoadVectorsIntoStore(const std::string& stateDir, MediaStore* store);

// 파일 삭제(있다면). 모델 교체/프라이버시 소거용.
bool RemoveVectorFile(const std::string& stateDir);

// 파일 경로 규약(테스트·진단 공용).
std::string VectorFilePath(const std::string& stateDir);

}  // namespace media
}  // namespace jk

#endif  // JK_VECTOR_STORE_H
