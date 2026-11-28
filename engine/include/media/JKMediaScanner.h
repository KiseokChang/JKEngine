#ifndef JKMEDIASCANNER_H
#define JKMEDIASCANNER_H

// jk::media::MediaScanner — 소스 루트 폴더의 재귀 스캐너 (스펙
// 2026-11-28-media-index-gallery-design §4.3). 열거·제외·깊이·정체성·pending을
// 한 패스로 처리하고 MediaStore를 채운다. 스캐너는 UI/전역 상태가 없다 —
// 호출자(이후 태스크의 워커)가 스레드를 소유하고, MediaStore의 단일 작성자
// 계약을 지키기 위해 호출 시점에 다른 작성자가 없어야 한다.
//
// 깊이 계약: max_depth = 0은 루트 폴더의 파일만(하위 디렉터리 미진입),
// max_depth = 1은 루트 + 바로 아래 자식 디렉터리의 파일까지. 즉 깊이 d
// 디렉터리에서 자식(d+1)으로 내려가는 조건은 d < max_depth다. 음수는 0으로
// 본다.
//
// 정체성: 파일/디렉터리 정체성은 (dev, ino)다. Windows는
// GetFileInformationByHandle의 volume serial + file index, POSIX는
// (st_dev, st_ino). 파일 index를 얻지 못하면(0 포함) 경로 문자열 키로
// 폴백한다 — 실패해도 크래시하지 않는다. 획득한 정체성은
// MediaItem::identity_dev/identity_ino에 실려 스냅샷까지 영속되며, 스캔
// 시작 시 저장소 항목의 그 필드에서 정체성→id 맵을 재구성한다(경로를 다시
// 열지 않는다). 그래서 이름이 바뀐 파일도 같은 정체성이면 id를 유지하고
// path만 갱신한다(이동 계약). identity가 0인 구스냅샷 항목은 첫 재스캔의
// 경로 일치로 id를 잇고 그때 값이 채워진다.
//
// 삭제 계약: 패스 동안 본(보존/신규 배정) id를 모아 두고, 오류 0이고 취소되지
// 않은 완전한 패스에서만 MediaStore::RemoveUnseen으로 같은 source의 미관측
// 항목을 제거한다 — 열거/개방의 일시 오류가 삭제로 오인되지 않게.
//
// 오류 계약: ENOENT는 항목 제거 후보(경로로 기존 id를 알면 제거), 그 밖의
// 일시 오류(EACCES/EBUSY/EIO 등)는 stats->errors를 올리고 기존 항목을
// 보존한다(부분 갱신 금지). OneDrive 등 클라우드 자리표시자(reparse +
// OFFLINE/RECALL_ON_DATA_ACCESS)는 데이터를 열지 않고 skipped로 센다
// (수화 유발 금지) — 기존 항목은 보존된다.

#include <cstdint>
#include <functional>
#include <string>

#include <media/JKMediaModel.h>
#include <media/JKMediaStore.h>

namespace jk::media {

// 한 스캔 패스의 계수. 호출자가 넘긴 값에 누적된다(여러 소스를 한 stats로
// 합산할 수 있게) — 0으로 시작한 지역 변수를 넘기면 패스 단위 계수가 된다.
struct ScanStats {
    std::uint32_t files = 0;      // 열거한 일반 파일 수(미디어 여부 무관)
    std::uint32_t indexable = 0;  // 미디어로 인식되어 저장소에 반영된 파일 수
    std::uint32_t skipped = 0;    // 미디어가 아니어서 건너뛴 파일 수
    std::uint32_t errors = 0;     // 일시 오류(접근 거부·잠김·I/O) 수
};

// 파일/디렉터리 정체성. ino == 0이면 "정체성 미상"으로 보고 경로 키를 쓴다.
struct FileIdentity {
    std::uint64_t dev = 0;
    std::uint64_t ino = 0;
};

// path의 정체성을 얻는다. 실패(또는 ino == 0)면 false — 호출자는 경로 키로
// 폴백한다. out은 null이 아니어야 한다(실패 시 0으로 초기화).
bool FileIdentityOf(const std::string& path, FileIdentity* out);

class MediaScanner {
public:
    // root를 재귀 열거해 store를 갱신한다. store는 호출 시점의 기존 항목을
    // 읽어 정체성 맵을 재구성하고, 같은 정체성/경로의 항목은 id를 유지한 채
    // path를 갱신한다. cancel이 true를 돌려주면 디렉터리 경계에서 멈추고
    // true를 돌려준다(부분 결과는 이미 store에 반영된 상태 — 호출자가 폐기
    // 여부를 결정). 실패(루트 없음/접근 불가)면 false + err에 짧은 코드
    // ("not_found" / "denied" / "io")를 쓴다. err은 null 허용.
    static bool ScanRoot(const std::string& root, std::uint32_t source_id,
                         int max_depth, MediaStore& store, ScanStats* stats,
                         std::function<bool()> cancel, std::string* err);

    // 단일 경로 증분 반영(Task 9 감시·NotifyWritten). 존재하는 미디어 파일이면
    // 정체성/메타를 다시 읽어 Upsert한다(정체성/경로로 기존 id 유지 — 전체
    // 패스와 같은 규칙). 사라졌으면 경로로 기존 항목을 Remove하고, 미디어가
    // 아니게 바뀌었으면 기존 항목을 정리한다. stable=true는 pending(500ms
    // 안정화) 판정을 끈다 — 내부 캡처는 이미 안정본으로 확정한다.
    //
    // 제외/깊이 계약: Windows 감시는 하위 트리 전체를 보고하므로 전체 스캐너가
    // 절대 들어가지 않는 경로(node_modules/build/$Recycle.Bin 등 제외 이름,
    // 깊이 16 초과)가 통지될 수 있다. scanRoot가 주어지면 루트 기준 구성요소로
    // 전체 스캐너와 같은 판정을 하고, 초과 경로는 인덱스에 넣지 않는다.
    // scanRoot가 비면(루트 미상) 제외 이름 검사만 수행하고 깊이는 보수적으로
    // 판정하지 않는다.
    //
    // 반환: 일시 접근 실패(EACCES/잠김/I/O)면 false(기존 항목 보존). 정리/
    // 갱신/제외 스킵 성공은 true.
    static bool ScanPath(const std::string& path, std::uint32_t source_id,
                         MediaStore& store, ScanStats* stats, std::string* err,
                         bool stable = false,
                         const std::string& scanRoot = std::string());
};

}  // namespace jk::media

#endif  // JKMEDIASCANNER_H
