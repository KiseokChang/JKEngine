// include/media/JKVectorBatch.h — 야간/충전 벡터 배치의 결정 정책 (docs/128,
// 2026-12-11 사용자 결정: "갤러리 기능은 폰 안에서", 이미지 임베딩은 야간 배치).
//
// 왜 순수 부품인가: 언제·얼마나 돌릴지는 전원/배터리/시계에 달렸고, 이 판정을
// 워커 스레드 안에 두면 셀프테스트가 닿지 않는다. 정책(창·충전·배터리)과
// 대상 선정(벡터 없는 이미지)을 여기서 고정하고, 워커는 그 결과만 소비한다.
//
// 배치 대상 = 인덱스의 **이미지** 중 벡터가 없는 항목(휴지통 제외), id 오름차순.
// 영상/오디오는 EG2 이미지 임베딩 대상이 아니다.
#ifndef JK_VECTOR_BATCH_H
#define JK_VECTOR_BATCH_H

#include <cstdint>
#include <vector>

#include <media/JKMediaStore.h>

namespace jk {
namespace media {

struct VectorBatchPolicy {
    bool require_charging = true;
    int min_battery_pct = 15;   // 이하 = 중단(배터리 보호)
    int start_hour = 1;         // 로컬 시각 [start, end)
    int end_hour = 6;           // start > end = 자정 넘김(예: 23..5)
    int max_images_per_run = 500;  // 폰 30s/장 ≈ 4.2시간 — 야간 창 안
};

// 지금 배치를 시작해도 되는가(정책 순수 판정).
// local_hour 0..23 밖이면 false(호출부 버그 방어 — 정직).
bool BatchWindowOpen(int local_hour, bool charging, int battery_pct,
                     const VectorBatchPolicy& policy);

// 배치 후보 — 이미지·비휴지통·벡터 없음, id 오름차순, 최대 max_images.
std::vector<std::uint64_t> NextVectorBatch(const MediaStore& store,
                                           std::size_t max_images);

}  // namespace media
}  // namespace jk

#endif  // JK_VECTOR_BATCH_H
