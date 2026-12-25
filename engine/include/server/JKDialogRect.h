// include/server/JKDialogRect.h — 모달 대화상자 배치 순수 계산(docs/131 R1).
//
// 사용자 실측: 시스템 대화상자가 화면 중앙이 아니라 요청 창과 무관한 자리에
// 떠서 "이전 창 위에 모달로 떠야 한다"는 피드백. 서버는 요청자 창의 화면
// 사각형 중앙에 대화상자를 놓고 작업 영역 안으로 클램프한다. 순수 부품으로
// 두어 셀프테스트(108-5)가 같은 산식을 단정한다.
#ifndef JK_DIALOG_RECT_H
#define JK_DIALOG_RECT_H

#include <algorithm>

namespace jk {
namespace server {

struct DialogRect {
    int x = 0;
    int y = 0;
};

// [2026-12-25 사용자 피드백] 공용 시스템 대화상자는 화면(작업 영역) 중앙에
// 배치한다. 요청 창 인자는 ABI 호환용으로 남기되 위치 계산에는 쓰지 않는다.
// 대화상자가 작업 영역보다 크면 좌상단(0,0) 고정(음수 금지).
inline DialogRect CenterDialogRect(int /*reqX*/, int /*reqY*/, int /*reqW*/,
                                   int /*reqH*/, int dlgW, int dlgH,
                                   int workW, int workH) {
    int x = (workW - dlgW) / 2;
    int y = (workH - dlgH) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    return DialogRect{ x, y };
}

}  // namespace server
}  // namespace jk

#endif  // JK_DIALOG_RECT_H
