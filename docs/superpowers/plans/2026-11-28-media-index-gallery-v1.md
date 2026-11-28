# 미디어 인덱스 + 갤러리 v1 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 서버 소유의 비동기 미디어 인덱스를 만들고, 갤러리를 그 인덱스의 뷰어로 재작성한다.

**Architecture:** `jkserver`에 `jk::media` 모듈(모델/저장소/스캐너/스냅샷/썸네일/감시)을 두고, 전용 와이어 메시지로 클라이언트에 쿼리·이벤트를 제공한다. 갤러리 앱은 파일시스템을 직접 만지지 않고 쿼리·이벤트·뮤테이션 API만 소비한다.

**Tech Stack:** C++ (기존 CMake 표준), SDL2/ImGui(앱), 기존 `jk::fs`/`jk::text`/`JKJson`/`LoadImageFile`/`SaveImageFile`, `ReadDirectoryChangesW`(Windows 감시). 새 third-party 없음.

**Spec:** `docs/superpowers/specs/2026-11-28-media-index-gallery-design.md`

## Global Constraints

- Windows 1차. 플랫폼 파일 연산은 `jk::fs`/`jk::process` 경유. Linux/Android는 후속.
- v1에 새 third-party 금지: **SQLite 없음, FFmpeg 없음**.
- 단일 writer: 인덱스 쓰기는 `jk::media`만. 앱은 읽기/구독만, 쓰기는 `MediaMutate` 단일 API.
- UI 스레드 비차단: 스캔·디코드는 워커. UI에는 준비된 결과만.
- 경로는 UTF-8 정본, Windows 파일 접근은 기존 `jk::text` 변환 규약.
- 상태 위치는 `jk::server::state::StateDir()` 아래. 파일 쓰기는 임시+rename 원자적.
- 성능 예산: 스냅샷 콜드 로드 300ms, 쿼리 p95 5ms, 썸네일 1장 150ms, 상태 저장 100ms.
- 셀프테스트 게이트(각 태스크): `cd engine/build && PATH=/c/msys64/ucrt64/bin:$PATH cmake --build . --target jkdesktop -j3` 후 `./jkdesktop.exe test` → `AppSelfTest: 0 failure(s)`.
- 서버 TU 변경 시 `--target jkwinserver`도 재빌드(실행 중 서버가 exe를 잡으면 먼저 종료).
- 커밋은 태스크 단위, 메시지는 기존 관례(`feat(media): ...`).

## Review Focus

- 파일이 스캔 중 사라지거나 잠김(`ENOENT` vs `EACCES/EBUSY/EIO`) — 항목·ID·휴지통을 지우지 않아야 한다. (Task 4)
- 시계 이상(mtime 미래, EXIF TZ 없음, 1970) — 정렬이 흔들리지 않고 크래시가 없어야 한다. (Task 1/2)
- 한글·공백·260자 초과 경로 — 인덱스·썸네일·표시가 동작해야 한다. (Task 4/5)
- 1,000개 파일 일괄 복사 — UI 스톨 없이 이벤트가 한 묶음으로 와야 한다. (Task 8)
- HEIC/깨진 JPEG 등 디코드 불가 파일 — 숨기지 않고 개수로 노출하며 재시도 루프가 없어야 한다. (Task 5/7)

---

### Task 1: 미디어 모델·순수 규칙

**Files:**
- Create: `engine/include/media/JKMediaModel.h`
- Modify: `engine/src/tests/JKSelfTest.cpp` (상단 include + `AppSelfTest: ...` 요약 직전에 케이스 추가)

**Interfaces:**
- Produces:
  - `namespace jk::media`
  - `enum class MediaKind : uint8_t { Image=0, Video=1, Audio=2 };`
  - `enum class CapturedSrc : uint8_t { Exif=0, Container=1, Birth=2, Mtime=3 };`
  - `struct MediaItem { uint64_t id; MediaKind kind; std::string path; uint32_t source_id; uint64_t size; int64_t mtime; int64_t captured_at; CapturedSrc captured_src; int32_t width, height, duration_ms; uint8_t orientation; bool is_trashed; int64_t trashed_at, expires_at; bool is_pending; std::string poster_key; };`
  - `struct MediaSource { uint32_t id; std::string path; bool user; bool enabled; enum class Status : uint8_t { Ok, Scanning, PermissionDenied, Offline, Degraded, Error } status; std::string last_error; uint32_t item_count; uint64_t generation; int64_t last_scan; };`
  - `bool ClassifyMediaPath(const std::string& path, MediaKind* kind, bool* decodable);`
  - `bool IsIgnoredDirName(const std::string& name);`
  - `bool IsIgnoredPath(const std::string& normalizedPath);`
  - `int64_t ChooseCapturedAt(int64_t exif, int64_t container, int64_t birth, int64_t mtime, CapturedSrc* src);`
  - `std::string ThumbCacheKey(uint64_t id, const char* cls, uint64_t stamp);`
  - `int64_t TrashExpiresAt(int64_t now);`

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

`JKSelfTest.cpp` 상단 include 목록에 `#include <media/JKMediaModel.h>`를 넣고, 요약 직전에 추가:

```cpp
{
    using namespace jk::media;
    MediaKind k{}; bool dec = false;
    check(ClassifyMediaPath("a/b/photo.JPG", &k, &dec) && k == MediaKind::Image && dec,
          "media-1a: jpg = image decodable");
    check(ClassifyMediaPath("x.heic", &k, &dec) && k == MediaKind::Image && !dec,
          "media-1a: heic = image not decodable");
    check(ClassifyMediaPath("clip.MP4", &k, &dec) && k == MediaKind::Video && dec,
          "media-1a: mp4 = video");
    check(ClassifyMediaPath("notes.txt", &k, &dec) == false,
          "media-1a: non-media rejected");
    check(IsIgnoredDirName("node_modules") && IsIgnoredDirName("$RECYCLE.BIN") &&
              !IsIgnoredDirName("Pictures"),
          "media-1b: ignore names");
    check(IsIgnoredPath("C:/Windows/Web/x.png") && !IsIgnoredPath("C:/Users/me/Pictures/x.png"),
          "media-1b: ignore path components");
    CapturedSrc src{};
    check(ChooseCapturedAt(100, 200, 300, 400, &src) == 100 && src == CapturedSrc::Exif,
          "media-1c: exif first");
    check(ChooseCapturedAt(0, 200, 300, 400, &src) == 200 && src == CapturedSrc::Container,
          "media-1c: container second");
    check(ChooseCapturedAt(0, 0, 0, 400, &src) == 400 && src == CapturedSrc::Mtime,
          "media-1c: mtime fallback");
    check(ThumbCacheKey(7, "cell", 99) != ThumbCacheKey(7, "view", 99),
          "media-1d: class separates keys");
    check(TrashExpiresAt(1000) == 1000 + 30LL * 24 * 3600,
          "media-1e: 30-day trash expiry");
}
```

- [ ] **Step 2: 실패를 확인한다**

Run: `cd engine/build && PATH=/c/msys64/ucrt64/bin:$PATH cmake --build . --target jkdesktop -j3 && ./jkdesktop.exe test > ../tmp/selftest_media1.txt 2> ../tmp/selftest_media1.err.txt; grep -c '^\[FAIL\]' ../tmp/selftest_media1.txt`
Expected: 빌드 실패(헤더 없음) 또는 FAIL ≥ 1.

- [ ] **Step 3: `JKMediaModel.h`를 구현한다**

헤더 전용(인라인). 확장자 표는 스펙 §4.3.1 그대로:
- image decodable: `.png/.jpg/.jpeg`
- image recognized-not-decodable: `.heic/.heif/.webp/.gif/.bmp/.tif/.tiff`
- video decodable(메타): `.mp4/.mov/.m4v`
- video recognized: `.mkv/.webm/.avi`
- ignore 이름: `Windows`, `Program Files*`, `ProgramData`, `AppData`, `$Recycle.Bin`, `System Volume Information`, `node_modules`, `.git`, `.svn`, `__pycache__`, `.cache`, `.gradle`, `.cxx`, `build`, `out`.
- `ChooseCapturedAt`: 0/음수는 미상으로 보고 다음 후보로. 전부 미상이면 mtime, src=Mtime.
- `TrashExpiresAt(now) = now + 30*24*3600`.

- [ ] **Step 4: 통과를 확인한다**

Run: Step 2와 같은 명령. Expected: `AppSelfTest: 0 failure(s)`.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/media/JKMediaModel.h engine/src/tests/JKSelfTest.cpp
git commit -m "feat(media): media model + classification/ignore/captured-at rules"
```

---

### Task 2: 인메모리 저장소·쿼리·세대/diff

**Files:**
- Create: `engine/include/media/JKMediaStore.h`
- Create: `engine/src/media/JKMediaStore.cpp`
- Modify: `engine/CMakeLists.txt` (`jkserver` 소스 목록에 `src/media/JKMediaStore.cpp`)
- Modify: `engine/src/tests/JKSelfTest.cpp`

**Interfaces:**
- Consumes: `jk::media::MediaItem` (Task 1).
- Produces:
  - `struct MediaQuery { std::vector<MediaKind> kinds; std::vector<uint32_t> source_ids; std::vector<uint64_t> ids; bool include_trashed=false; bool resync=false; bool include_sources=false; enum class Sort { CapturedDesc, CapturedAsc, NameAsc } sort=Sort::CapturedDesc; uint64_t cursor=0; uint32_t limit=200; };`
  - `struct MediaQueryResult { std::vector<MediaItem> items; uint64_t next_cursor=0; uint32_t total_estimate=0; uint64_t generation=0; bool scanning=false; uint32_t scanned=0, total_hint=0; std::vector<MediaSource> sources; };`
  - `struct MediaDiff { uint64_t generation=0; std::vector<uint64_t> added, updated, removed; };`
  - `class MediaStore { public: MediaItem* Upsert(MediaItem item); const MediaItem* Get(uint64_t id) const; size_t Size() const; bool SetTrashed(uint64_t id, bool trashed, int64_t now); bool Remove(uint64_t id); MediaQueryResult Query(const MediaQuery& q) const; MediaDiff Since(uint64_t generation) const; uint64_t generation() const; void BumpGeneration(); void SetItemId(MediaItem* item, uint64_t id); uint64_t NextId(); };`

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

```cpp
{
    using namespace jk::media;
    MediaStore st;
    MediaItem a; a.path = "b.png"; a.kind = MediaKind::Image; a.captured_at = 20; a.size = 1;
    a.id = st.NextId(); st.Upsert(a);
    MediaItem b = a; b.path = "a.png"; b.captured_at = 10; b.id = st.NextId(); st.Upsert(b);
    MediaQuery q;
    MediaQueryResult r = st.Query(q);
    check(r.items.size() == 2 && r.items[0].path == "b.png" &&
              r.items[1].path == "a.png",
          "media-2a: captured desc, id tie");
    q.limit = 1;
    r = st.Query(q);
    check(r.items.size() == 1 && r.next_cursor != 0, "media-2b: page limit + cursor");
    q = MediaQuery{}; q.ids = { b.id };
    r = st.Query(q);
    check(r.items.size() == 1 && r.items[0].id == b.id, "media-2c: id query");
    q = MediaQuery{}; q.include_trashed = false;
    st.SetTrashed(b.id, true, 1000);
    check(st.Query(q).items.size() == 1, "media-2d: trashed hidden by default");
    q.include_trashed = true;
    check(st.Query(q).items.size() == 2, "media-2d: trashed shown when asked");
    const uint64_t g0 = st.generation();
    st.BumpGeneration();
    MediaDiff d = st.Since(g0);
    check(d.generation == st.generation() && d.removed.empty(),
          "media-2e: generation monotonic");
}
```

- [ ] **Step 2: 실패를 확인한다**

Step 2 명령과 동일. Expected: `media-2` FAIL 또는 `MediaStore` 미정의 빌드 실패.

- [ ] **Step 3: `JKMediaStore`를 구현한다**

- 항목은 `std::vector<MediaItem>` + `std::unordered_map<uint64_t,size_t>` 인덱스.
- 정렬: `captured_at` desc/asc, 동률은 `id` asc. `NameAsc`는 `path`.
- 페이지: `cursor`는 offset(0부터). `next_cursor = cursor + items.size()`(마지막이면 0).
- `total_estimate` = 필터 후 전체 수(페이지 무관).
- `Since(gen)`: gen 이상 변경을 추적하지 않는 v1 단순형 — `BumpGeneration()` 시 `last_diff_`에 그 사이 added/updated/removed id를 누적하고, `Since`가 그 스냅샷을 반환한다.
- `SetTrashed`: `trashed_at=now`, `expires_at=TrashExpiresAt(now)`.
- CMake `jkserver` 목록에 소스 추가.

- [ ] **Step 4: 통과를 확인한다**

Step 2 명령. Expected: `AppSelfTest: 0 failure(s)`.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/media/JKMediaStore.h engine/src/media/JKMediaStore.cpp engine/CMakeLists.txt engine/src/tests/JKSelfTest.cpp
git commit -m "feat(media): in-memory store with query, paging, generation and diff"
```

---

### Task 3: 스냅샷 영속성·손상 복구

**Files:**
- Create: `engine/include/media/JKMediaSnapshot.h`
- Create: `engine/src/media/JKMediaSnapshot.cpp`
- Modify: `engine/CMakeLists.txt` (`jkserver`)
- Modify: `engine/src/tests/JKSelfTest.cpp`

**Interfaces:**
- Consumes: `MediaStore`, `MediaItem` (Task 2/1).
- Produces:
  - `struct MediaSnapshot { uint32_t schema=1; uint64_t epoch=0; uint64_t generation=0; std::vector<MediaItem> items; uint64_t next_id=1; };`
  - `bool SaveMediaSnapshot(const MediaSnapshot& s, const std::string& path, std::string* err);`
  - `bool LoadMediaSnapshot(const std::string& path, MediaSnapshot* out, std::string* err);` — 손상/구스키마 = false + err(`corrupt`/`schema`).

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

```cpp
{
    using namespace jk::media;
    const std::string p = "test_media_snapshot.json";
    std::remove(p.c_str());
    MediaSnapshot s; s.generation = 5; s.next_id = 9;
    MediaItem it; it.id = 3; it.path = "사진 1.png"; it.kind = MediaKind::Image;
    it.captured_at = 123; it.size = 7;
    s.items.push_back(it);
    std::string err;
    check(SaveMediaSnapshot(s, p, &err), "media-3a: snapshot save");
    MediaSnapshot out;
    check(LoadMediaSnapshot(p, &out, &err) && out.generation == 5 &&
              out.items.size() == 1 && out.items[0].path == "사진 1.png" &&
              out.next_id == 9,
          "media-3a: snapshot roundtrip (UTF-8 path)");
    { std::FILE* f = std::fopen(p.c_str(), "wb"); std::fputs("{broken", f); std::fclose(f); }
    check(!LoadMediaSnapshot(p, &out, &err) && err == "corrupt",
          "media-3b: corrupt snapshot rejected");
    std::FILE* f2 = std::fopen(p.c_str(), "wb");
    std::fputs("{\"schema\":99,\"epoch\":0,\"generation\":0,\"items\":[],\"next_id\":1}", f2);
    std::fclose(f2);
    check(!LoadMediaSnapshot(p, &out, &err) && err == "schema",
          "media-3c: unknown schema rejected");
    std::remove(p.c_str());
}
```

- [ ] **Step 2: 실패를 확인한다**

Step 2 명령. Expected: 빌드 실패/FAIL.

- [ ] **Step 3: 구현한다**

- 저장: `path + ".tmp"`에 쓰고 `std::filesystem::rename`으로 교체. 문자열은 `jk::json::Quote`.
- 로드: **`jk::agent::AgentJson`**(throwaway QuickJS 리더 — 서버 허브 선례,
  `include/agent/JKAgentJson.h`). `ok()`, `GetInt64`, `GetArraySize`, `GetArrStr`.
  `JKJson.h`는 이스케이프만 제공하고 파서가 없다(계획 원문 정정).
  배열 항목의 64비트 값(`id`, `size`, `mtime`, `captured_at`, `trashed_at`,
  `expires_at`)은 **JSON 문자열로 기록**하고 `strtoull/strtoll`로 읽는다
  (AgentJson에 배열 int64 접근자가 없음). bool은 0/1 정수.
- 손상 = `parse_fail`. 스키마 불일치 = `schema`. `next_id` 보존(재시작 후 ID 재사용 방지).

- [ ] **Step 4: 통과를 확인한다**

Step 2 명령. Expected: `0 failure(s)`.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/media/JKMediaSnapshot.h engine/src/media/JKMediaSnapshot.cpp engine/CMakeLists.txt engine/src/tests/JKSelfTest.cpp
git commit -m "feat(media): atomic snapshot with corrupt/schema recovery"
```

---

### Task 4A: 촬영시각 메타데이터 파서

**Files:**
- Create: `engine/include/media/JKMediaMeta.h`
- Create: `engine/src/media/JKMediaMeta.cpp`
- Modify: `engine/CMakeLists.txt` (`jkserver`)
- Modify: `engine/src/tests/JKSelfTest.cpp`

**Interfaces:**
- Produces:
  - `bool ParseExifDateString(const char* s, int64_t* out);` — `"YYYY:MM:DD HH:MM:SS"` → Unix 초(UTC 해석).
  - `bool ParseExifDateTimeOriginal(const uint8_t* data, size_t n, int64_t* out);` — TIFF 헤더에서 tag `0x9003`.
  - `bool ParseMp4CreationTime(const uint8_t* data, size_t n, int64_t* out);` — 박스 보행으로 `mvhd`의 creation_time(1904 epoch) → Unix 초.

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

```cpp
{
    using namespace jk::media;
    int64_t t = -1;
    check(ParseExifDateString("1970:01:01 00:00:00", &t) && t == 0,
          "media-4a1: exif string epoch (UTC)");
    check(ParseExifDateString("2024:05:06 07:08:09", &t) && t > 1700000000,
          "media-4a1: exif string valid");
    check(!ParseExifDateString("garbage", &t), "media-4a1: exif string rejects garbage");
    uint8_t tiff[] = {
        'I','I',42,0, 8,0,0,0,
        1,0,
        0x03,0x90, 2,0, 20,0,0,0, 26,0,0,0,
        0,0,0,0,
        '1','9','7','0',':','0','1',':','0','1',' ','0','0',':','0','0',':','0','0',0
    };
    check(ParseExifDateTimeOriginal(tiff, sizeof tiff, &t) && t == 0,
          "media-4a2: exif TIFF walk finds DateTimeOriginal");
    uint8_t bad[] = { 1,2,3,4 };
    check(!ParseExifDateTimeOriginal(bad, sizeof bad, &t),
          "media-4a2: exif garbage rejected");
    const uint32_t creation = 2082844800u + 1700000000u;  // 1904 epoch + unix
    uint8_t mp4[16] = { 0,0,0,16, 'm','v','h','d', 0,0,0,0,
        (uint8_t)(creation>>24), (uint8_t)(creation>>16),
        (uint8_t)(creation>>8), (uint8_t)creation };
    check(ParseMp4CreationTime(mp4, sizeof mp4, &t) && t == 1700000000,
          "media-4a3: mp4 mvhd creation_time");
    check(!ParseMp4CreationTime(bad, sizeof bad, &t), "media-4a3: mp4 garbage rejected");
}
```

- [ ] **Step 2: 실패를 확인한다**

Run: `cd engine/build && PATH=/c/msys64/ucrt64/bin:$PATH cmake --build . --target jkdesktop -j3 && ./jkdesktop.exe test > ../tmp/selftest_media4a.txt 2> ../tmp/selftest_media4a.err.txt; grep -c '^\[FAIL\]' ../tmp/selftest_media4a.txt`
Expected: 빌드 실패/FAIL.

- [ ] **Step 3: 구현한다**

- EXIF 문자열: `sscanf`로 6필드, 실패 시 false. `timegm`(UTC) 사용 — TZ 없는 소스의 정렬 일관성 계약.
- TIFF walk: `II`/`MM` + 42 매직, IFD offset, 엔트리 순회, tag `0x9003`, type ASCII, 값이 4바이트 이내면 인라인, 아니면 offset. 경계 검사 실패 = false.
- MP4: `[size:4][type:4]` 반복, `moov`/`trak` 재귀, `mvhd` version 0(4바이트)·1(8바이트) creation_time. `creation - 2082844800` 반환.

- [ ] **Step 4: 통과를 확인한다**

Step 2 명령. Expected: `AppSelfTest: 0 failure(s)`.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/media/JKMediaMeta.h engine/src/media/JKMediaMeta.cpp engine/CMakeLists.txt engine/src/tests/JKSelfTest.cpp
git commit -m "feat(media): exif/mp4 capture-time parsers"
```

---

### Task 4: 스캐너(열거·제외·정체성·pending)

**Files:**
- Create: `engine/include/media/JKMediaScanner.h`
- Create: `engine/src/media/JKMediaScanner.cpp`
- Modify: `engine/CMakeLists.txt` (`jkserver`)
- Modify: `engine/src/tests/JKSelfTest.cpp`

**Interfaces:**
- Consumes: `MediaStore`, `MediaItem`, `ClassifyMediaPath`, `IsIgnoredDirName`, `ParseExifDateTimeOriginal`/`ParseMp4CreationTime` (Task 4A).
- Produces:
  - `struct ScanStats { uint32_t files=0, indexable=0, skipped=0, errors=0; };`
  - `struct FileIdentity { uint64_t dev=0, ino=0; };`
  - `bool FileIdentityOf(const std::string& path, FileIdentity* out);`
  - `class MediaScanner { public: static bool ScanRoot(const std::string& root, uint32_t source_id, int max_depth, MediaStore& store, ScanStats* stats, std::function<bool()> cancel, std::string* err); };`

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

임시 트리를 만든다(`std::filesystem::create_directories`):

```cpp
{
    using namespace jk::media;
    namespace fs = std::filesystem;
    const fs::path root = "test_media_scan";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "sub" / "node_modules", ec);
    fs::create_directories(root / "deep", ec);
    auto touch = [](const fs::path& p) { std::FILE* f = std::fopen(p.string().c_str(), "wb");
        if (f) { std::fputs("x", f); std::fclose(f); } };
    touch(root / "a.png");
    touch(root / "note.txt");
    touch(root / "sub" / "b.mp4");
    touch(root / "sub" / "node_modules" / "c.png");
    MediaStore st; ScanStats stats; std::string err;
    check(MediaScanner::ScanRoot(root.string(), 1, 16, st, &stats, nullptr, &err),
          "media-4a: scan returns true");
    check(st.Size() == 2, "media-4b: only media outside ignore list");
    MediaQuery q; MediaQueryResult r = st.Query(q);
    bool sawPng = false, sawMp4 = false;
    for (auto& it : r.items) { sawPng |= it.path.find("a.png") != std::string::npos;
                               sawMp4 |= it.path.find("b.mp4") != std::string::npos; }
    check(sawPng && sawMp4, "media-4b: nested media found");
    MediaStore st0;
    MediaScanner::ScanRoot(root.string(), 1, 0, st0, &stats, nullptr, &err);
    check(st0.Size() == 1, "media-4c: depth 0 indexes root files only");
    int calls = 0;
    MediaScanner::ScanRoot(root.string(), 1, 16, st, &stats, [&calls] { return ++calls > 0; }, &err);
    check(calls > 0, "media-4d: cancel callback consulted");
    fs::remove_all(root, ec);
}
```

- [ ] **Step 2: 실패를 확인한다**

Step 2 명령. Expected: 빌드 실패/FAIL.

- [ ] **Step 3: 구현한다**

- 재귀 열거, 깊이 상한, `IsIgnoredDirName`으로 디렉터리 스킵.
- 디렉터리 방문 집합 `(dev,ino)`로 순환 절단(Windows는 `GetFileInformationByHandle`의 volume+index, 실패 시 경로 문자열).
- 파일: `ClassifyMediaPath` 성공만 항목화. `mtime`/`size`는 `std::filesystem`으로.
- 정체성: 같은 `(dev,ino)` 항목이 이미 있으면 **ID 유지 + path 갱신**, 없으면 `NextId()`.
- `captured_at`: 파일 머리 64KiB를 읽어 kind별로 `ParseExifDateTimeOriginal`(jpg/jpeg) /
  `ParseMp4CreationTime`(mp4/mov/m4v) → `ChooseCapturedAt(exif, container, 0, mtime, &src)`.
  파싱 실패는 mtime 폴백(`captured_src=Mtime`).
- 취소 콜백은 디렉터리 경계마다 1회.
- `ENOENT` = 항목 제거 후보, `EACCES/EBUSY/EIO` = `stats->errors++` + 보존.

- [ ] **Step 4: 통과를 확인한다**

Step 2 명령. Expected: `0 failure(s)`.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/media/JKMediaScanner.h engine/src/media/JKMediaScanner.cpp engine/CMakeLists.txt engine/src/tests/JKSelfTest.cpp
git commit -m "feat(media): scanner with ignore rules, depth, identity and cancel"
```

---

### Task 5: 썸네일 키·렌디션·방향

**Files:**
- Create: `engine/include/media/JKMediaThumb.h`
- Create: `engine/src/media/JKMediaThumb.cpp`
- Modify: `engine/include/media/JKMediaMeta.h` / `engine/src/media/JKMediaMeta.cpp` (orientation parser)
- Modify: `engine/src/media/JKMediaScanner.cpp` (stamp `MediaItem.orientation`)
- Modify: `engine/CMakeLists.txt` (`jkserver`)
- Modify: `engine/src/tests/JKSelfTest.cpp`

**Interfaces:**
- Produces:
  - `struct ThumbFit { int w=0, h=0; };`
  - `ThumbFit FitCell(int srcW, int srcH, int cellW, int cellH);`
  - `ThumbFit FitView(int srcW, int srcH, int capLong = 2560);`
  - `std::string ThumbPath(const std::string& stateDir, uint64_t id, const char* cls, uint64_t stamp);`
  - `uint64_t MediaStamp(uint64_t size, int64_t mtime);`
  - `bool ParseExifOrientation(const uint8_t* data, size_t n, uint8_t* out);` (TIFF tag 0x0112, 1..8)
  - `ThumbFit RotateDims(int srcW, int srcH, uint8_t orientation);` (5..8 swap)
  - `bool ApplyOrientation(std::vector<uint8_t>* rgba, int* w, int* h, uint8_t orientation);` (RGBA8 in place)
  - `struct ThumbRequest { uint64_t id; std::string path; uint64_t stamp; std::string cls; int w, h; };`
  - `struct ThumbReady { uint64_t id; std::string cls; std::string cache_path; int w, h; bool ok; };`
  - `class ThumbService { public: void Start(const std::string& stateDir, int workers = 1); void Stop(); void SetWanted(const std::vector<ThumbRequest>&); void PollReady(std::vector<ThumbReady>*); };`
    (`SetWanted` = 최신 배치로 대체. 이전 배치 잔여는 폐기.)

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

```cpp
{
    using namespace jk::media;
    ThumbFit c = FitCell(4000, 2000, 160, 120);
    check(c.w == 160 && c.h == 80, "media-5a: cell fit keeps aspect");
    ThumbFit v = FitView(6000, 4000, 2560);
    check(v.w == 2560 && v.h == 1706, "media-5b: view long edge capped");
    check(FitView(1000, 500, 2560).w == 1000, "media-5b: no upscale");
    check(ThumbPath("state", 7, "cell", 42) != ThumbPath("state", 7, "view", 42),
          "media-5c: class in path");
    check(MediaStamp(10, 20) != MediaStamp(11, 20), "media-5c: stamp changes with size");
    // synthetic TIFF: 1 entry, tag 0x0112 (Orientation), SHORT, count 1, inline value 6
    uint8_t tiff[] = {
        'I','I',42,0, 8,0,0,0,
        1,0,
        0x12,0x01, 3,0, 1,0,0,0, 6,0,0,0,
        0,0,0,0
    };
    uint8_t o = 0;
    check(ParseExifOrientation(tiff, sizeof tiff, &o) && o == 6,
          "media-5d: exif orientation tag");
    check(!ParseExifOrientation((const uint8_t*)"x", 1, &o),
          "media-5d: orientation garbage rejected");
    check(RotateDims(4000, 2000, 6).w == 2000 && RotateDims(4000, 2000, 6).h == 4000,
          "media-5e: orientation 5-8 swaps dims");
    check(RotateDims(4000, 2000, 1).w == 4000, "media-5e: orientation 1 unchanged");
    std::vector<uint8_t> px = { 1,0,0,255, 2,0,0,255, 3,0,0,255, 4,0,0,255 };  // 2x2 RGBA
    int pw = 2, ph = 2;
    check(ApplyOrientation(&px, &pw, &ph, 3) && pw == 2 && ph == 2 &&
              px[0] == 4 && px[12] == 1,
          "media-5f: orientation 3 reverses pixels");
}
```

- [ ] **Step 2: 실패를 확인한다**

Step 2 명령. Expected: FAIL/빌드 실패.

- [ ] **Step 3: 구현한다**

- `FitCell`/`FitView`: 비율 유지, `FitView`는 긴 변만 상한, 업스케일 없음, 정수 내림.
- `ThumbPath`: `stateDir + "/media/thumbs/" + id + "_" + cls + "_" + stamp + ".png"`.
- `MediaStamp`: FNV-1a(size, mtime) — 기존 `ThumbKey` 선례.
- `ParseExifOrientation`: `ParseExifDateTimeOriginal`의 TIFF walk를 재사용해 tag **0x0112**
  (SHORT) 값을 읽는다. 1..8만 유효, 그 외/실패 = false.
- 스캐너: jpg/jpeg 머리에서 orientation을 파싱해 `item.orientation`에 스탬프(실패=0).
- `RotateDims`: 5..8은 w/h 교환, 1..4는 그대로.
- `ApplyOrientation`: RGBA8 버퍼를 임시 버퍼로 8방향 변환(2/4/5/7 거울 포함).
  0/범위 밖 = false(호출자는 원본 유지).
- `ThumbService`: 워커 스레드가 `SetWanted` 최신 배치를 소비. 배치에 없는 진행 요청은 버린다.
  캐시 파일이 있으면 재생성 생략. 없으면 `LoadImageFile(path)` → `ApplyOrientation` →
  `FitCell`/`FitView` 축소 → `jk::SaveImageFile(cachePath)` → `ThumbReady`.
  디코드 실패 = `ok=false`(1회 재시도 금지 — 서비스 수준에서 금지, 앱은 기본 타일).

- [ ] **Step 4: 통과를 확인한다**

Step 2 명령. Expected: `0 failure(s)`.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/media/JKMediaThumb.h engine/src/media/JKMediaThumb.cpp engine/include/media/JKMediaMeta.h engine/src/media/JKMediaMeta.cpp engine/src/media/JKMediaScanner.cpp engine/CMakeLists.txt engine/src/tests/JKSelfTest.cpp
git commit -m "feat(media): thumbnail keys, cell/view fit, orientation and service"
```

---

### Task 6: JSON 계약 + 와이어 메시지 + 클라 API

**Files:**
- Create: `engine/include/media/JKMediaJson.h`
- Create: `engine/src/media/JKMediaJson.cpp`
- Modify: `engine/CMakeLists.txt` (`jkserver` — 또는 `jkcore`에 순수 TU로)
- Modify: `engine/include/ipc/JKWireProtocol.h`
- Modify: `engine/include/client/JKClientSurface.h`
- Modify: `engine/src/client/JKClientSurface.cpp`
- Modify: `engine/include/JKEvent.h`
- Modify: `engine/src/tests/JKSelfTest.cpp`

**Interfaces:**
- Consumes: `MediaQuery`, `MediaItem`, `MediaSource` (Task 2/1).
- Produces:
  - `std::string MediaQueryToJson(const MediaQuery&);`
  - `bool MediaQueryFromJson(const std::string&, MediaQuery*);`
  - `std::string MediaItemsToJson(const MediaQueryResult&);`
  - `bool MediaItemsFromJson(const std::string&, MediaQueryResult*);`
  - `MsgType::MediaQuery=26`(C→S), `MediaReply=27`(S→C), `MediaEventSubscribe=28`(C→S), `MediaEvent=29`(S→C), `MediaMutate=30`(C→S), `MediaThumbWanted=31`(C→S), `MediaThumbReady=32`(S→C).
  - `struct MediaReplyMsg { uint32_t queryId; bool ok; std::string json; };`
  - `struct MediaThumbReadyMsg { uint64_t id; std::string cls; std::string cachePath; int w, h; bool ok; };`
  - `JKClientSurface::SendMediaQuery(uint32_t queryId, const std::string& json)`, `SendMediaEventSubscribe(bool)`, `SendMediaMutate(uint32_t reqId, const std::string& json)`, `SendMediaThumbWanted(const std::string& json)`, `PollMediaReply(MediaReplyMsg&)`, `PollMediaThumbReady(MediaThumbReadyMsg&)`, `DrainMediaEvents(std::vector<std::string>&)`.
  - `JKEventType::MediaReply`, `JKEventType::MediaThumbReady`.

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

```cpp
{
    using namespace jk::media;
    MediaQuery q; q.kinds = { MediaKind::Image, MediaKind::Video };
    q.source_ids = { 1, 2 }; q.sort = MediaQuery::Sort::CapturedAsc; q.limit = 50;
    MediaQuery back;
    check(MediaQueryFromJson(MediaQueryToJson(q), &back) &&
              back.limit == 50 && back.source_ids.size() == 2 &&
              back.sort == MediaQuery::Sort::CapturedAsc,
          "media-6a: query JSON roundtrip");
    MediaQueryResult r; MediaItem it; it.id = 4; it.path = "가 나.png";
    it.kind = MediaKind::Image; it.captured_at = 77; r.items.push_back(it);
    r.generation = 3; r.next_cursor = 1;
    MediaQueryResult r2;
    check(MediaItemsFromJson(MediaItemsToJson(r), &r2) && r2.items.size() == 1 &&
              r2.items[0].path == "가 나.png" && r2.generation == 3,
          "media-6b: items JSON roundtrip (UTF-8 path)");
}
```

- [ ] **Step 2: 실패를 확인한다**

Step 2 명령. Expected: 빌드 실패/FAIL.

- [ ] **Step 3: 구현한다**

- JSON은 `JKJson` 4계약(이스케이프) 사용. 필드명은 스펙 그대로(`kinds`, `source_ids`, `ids`, `include_trashed`, `resync`, `include_sources`, `sort`, `cursor`, `limit`). 응답에는 요청 시 `sources` 배열을 포함.
- 와이어 페이로드: `MediaQueryHeader { uint32_t queryId; uint32_t jsonLen; }` + 본문.
  `MediaReplyHeader { uint32_t queryId; uint32_t ok; uint32_t jsonLen; }` + 본문.
  `MediaEventSubscribeHeader { uint32_t subscribe; }`.
  `MediaEvent { uint32_t jsonLen; }` + 본문.
  `MediaMutateHeader { uint32_t reqId; uint32_t jsonLen; }` + 본문.
  `MediaThumbWantedHeader { uint32_t jsonLen; }` + 본문(ids/class/gen).
  `MediaThumbReadyHeader { uint64_t id; uint32_t ok; uint32_t w, h; uint32_t clsLen; uint32_t pathLen; }` + cls + path.
- `JKClientSurface` read loop: `MediaReply` → `JKEventType::MediaReply` 큐, `MediaEvent` → 문자열 큐(AgentEvent 선례).
- 서버 수신 분기는 Task 7에서 연결(이 태스크는 프로토콜/클라 표면까지).

- [ ] **Step 4: 통과를 확인한다**

Step 2 명령 + `--target jkclient jkwinserver` 빌드. Expected: `0 failure(s)`, 빌드 RC=0.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/media/JKMediaJson.h engine/src/media/JKMediaJson.cpp engine/include/ipc/JKWireProtocol.h engine/include/client/JKClientSurface.h engine/src/client/JKClientSurface.cpp engine/include/JKEvent.h engine/CMakeLists.txt engine/src/tests/JKSelfTest.cpp
git commit -m "feat(media): query/items JSON + wire messages + client surface API"
```

---

### Task 7: 서버 미디어 서비스 배선

**Files:**
- Create: `engine/include/server/JKMediaService.h`
- Create: `engine/src/server/JKMediaService.cpp`
- Create: `engine/include/server/JKMediaSources.h`
- Create: `engine/src/server/JKMediaSources.cpp`
- Modify: `engine/CMakeLists.txt` (`jkserver`)
- Modify: `engine/src/server/JKWindowServer.cpp` (`#include`, 멤버, `ProcessClientMessage` 분기)
- Modify: `engine/include/server/JKWindowServer.h` (멤버)

**Interfaces:**
- Consumes: `MediaStore`, `MediaScanner`, `JKMediaSnapshot`, `JKClientSurface` 와이어 타입 (Task 2-6).
- Produces:
  - `std::vector<MediaSource> BuildMediaSources(const std::string& stateDir);` — 기본 시스템 폴더 + `settings.json`의 `gallery.dirs`, 경로 정규화 후 중복 제거, `id = FNV32(normalized_path)`(재시작 간 안정).
  - `class MediaService { public: void Start(const std::string& stateDir); void Stop(); void HandleQuery(const std::string& json, std::string* reply); void HandleMutate(const std::string& json, std::string* reply); void HandleThumbWanted(const std::string& json); void PollThumbReady(std::vector<ThumbReady>* out); bool NotifyWritten(const std::string& path); void SetStoreForTest(MediaStore* store); };`
  - `JKWindowServer::media_` 멤버(`std::unique_ptr<MediaService>`).

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

스냅샷 로드 → 쿼리 → 응답 JSON 왕복을 서비스 수준에서 단정:

```cpp
{
    jk::media::MediaStore st;
    jk::media::MediaItem it; it.id = st.NextId(); it.path = "x.png";
    it.kind = jk::media::MediaKind::Image; it.captured_at = 5; st.Upsert(it);
    std::string reply;
    jk::server::MediaService svc;  // 상태 없는 쿼리 경로만 단정
    svc.SetStoreForTest(&st);
    svc.HandleQuery("{\"limit\":10}", &reply);
    jk::media::MediaQueryResult r;
    check(jk::media::MediaItemsFromJson(reply, &r) && r.items.size() == 1,
          "media-7a: service query returns item");
}
{
    namespace fs = std::filesystem;
    const std::string dir = "test_media_sources";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    std::FILE* f = std::fopen((dir + "/settings.json").c_str(), "wb");
    std::fputs("{\"gallery.dirs\":[\"X:/pics_a\",\"X:/pics_b\"]}", f);
    std::fclose(f);
    auto src = jk::server::BuildMediaSources(dir);
    int found = 0;
    for (const auto& s : src)
        if (s.path == "X:/pics_a" || s.path == "X:/pics_b") ++found;
    check(found == 2, "media-7b: gallery.dirs become sources");
    auto src2 = jk::server::BuildMediaSources(dir);
    check(src.size() == src2.size() && src[0].id == src2[0].id,
          "media-7b: source ids deterministic");
    fs::remove_all(dir, ec);
}
```

- [ ] **Step 2: 실패를 확인한다**

Step 2 명령. Expected: 빌드 실패/FAIL.

- [ ] **Step 3: 구현한다**

- `BuildMediaSources`: 기본 시스템 폴더(Windows: `%USERPROFILE%/Pictures`, `Videos`, `Downloads` +
  `stateDir/screenshots`; posix: `$HOME` 동형) + `settings.json`의 `gallery.dirs`
  (`jk::agent::AgentJson`의 `GetArraySize("gallery.dirs")` + `GetArrValStr`).
  경로 구분자 정규화 후 중복 제거, `id = FNV32(normalized_path)`. 기본 폴더가 없으면 건너뛰고,
  **사용자가 등록한 폴더가 없으면 `status=Offline`으로 유지**(UI가 정직하게 표시).
- `Start`: `BuildMediaSources(StateDir())` → 스냅샷 로드(손상 시 무시+로그) →
  각 소스를 워커에서 `ScanRoot`(루트 전체·기본 깊이·제외 규칙 동일) → status/item_count/generation
  갱신 → 스냅샷 원자 저장. `Stop()`은 워커 join + 저장.
- `HandleQuery`: JSON → `MediaQuery` → `MediaStore::Query` → `MediaItemsToJson`.
- `HandleMutate`: `op=trash|restore|empty` 파싱. `trash/restore`는 상태 전이, `empty`는 명시 ids만 unlink + `Remove`.
- `JKWindowServer::ProcessClientMessage`:
  - `MediaQuery` → `media_->HandleQuery` → `MediaReply` 송신.
  - `MediaMutate` → `HandleMutate` → `MediaReply`(op 결과).
  - `MediaEventSubscribe` → 서브스크라이버 집합 등록(연결 id).
  - `MediaThumbWanted` → `media_->HandleThumbWanted(json)` (최신 배치 교체).
  - 서버 프레임/주기마다 `media_->PollThumbReady(&v)` → 각 항목을 `MediaThumbReady`로 송신.
- 서버 종료/시작은 `jkdesktop`/`jkwinserver` 양쪽에서 동작해야 한다.

- [ ] **Step 4: 통과를 확인한다**

Step 2 명령 + `--target jkwinserver` 빌드. Expected: `0 failure(s)`, RC=0.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/server/JKMediaService.h engine/src/server/JKMediaService.cpp engine/include/server/JKMediaSources.h engine/src/server/JKMediaSources.cpp engine/src/server/JKWindowServer.cpp engine/include/server/JKWindowServer.h engine/CMakeLists.txt engine/src/tests/JKSelfTest.cpp
git commit -m "feat(media): server media service wiring (query/mutate/subscribe)"
```

---

### Task 8: 갤러리 타임라인 재작성 (읽기 전용)

**Files:**
- Create: `engine/include/apps/GalleryTimeline.h`
- Create: `engine/src/apps/GalleryTimeline.cpp`
- Modify: `engine/include/apps/ClientGalleryApp.h`
- Modify: `engine/src/apps/ClientGalleryApp.cpp`
- Modify: `engine/src/apps/JKAppModule_gallery.cpp` (meta 720×560)
- Modify: `engine/include/server/JKMediaService.h` / `engine/src/server/JKMediaService.cpp` (`reload_sources`/`rescan` ops, source list for include_sources)
- Modify: `engine/CMakeLists.txt` (jkapp_gallery 소스에 `GalleryTimeline.cpp`)
- Modify: `engine/src/tests/JKSelfTest.cpp`

**Interfaces:**
- Consumes: media 클라 API(Task 6), `MediaItem`.
- Produces:
  - `namespace jk::apps`
  - `struct TimelineRow { int64_t day=0; std::vector<MediaItem> items; };`
  - `std::vector<TimelineRow> BuildTimeline(const std::vector<MediaItem>&);`
  - `void MergeTimelinePage(std::vector<MediaItem>* all, const std::vector<MediaItem>& page);`
  - `ClientGalleryApp` public: `void OnMediaReply(const MediaQueryResult&); void OnMediaEvent(const std::string&);`

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

```cpp
{
    using namespace jk::media;
    MediaItem a; a.id=1; a.path="a.png"; a.captured_at = 1700000000;  // day A
    MediaItem b; b.id=2; b.path="b.png"; b.captured_at = 1700000000 + 86400;
    std::vector<MediaItem> in{ a, b };
    auto rows = jk::apps::BuildTimeline(in);
    check(rows.size() == 2 && rows[0].day > rows[1].day,
          "media-8a: timeline groups by newer day first");
    std::vector<MediaItem> all{ a };
    MergeTimelinePage(&all, { b });
    check(all.size() == 2 && all[1].id == b.id, "media-8b: page merge appends");
    MergeTimelinePage(&all, { a });
    check(all.size() == 2, "media-8b: merge dedupes by id");
}
```

- [ ] **Step 2: 실패를 확인한다**

Step 2 명령. Expected: 빌드 실패/FAIL.

- [ ] **Step 3: 구현한다**

- `BuildTimeline`: `captured_at`을 로컬 날짜로 내림해 그룹, 최신 날짜 먼저.
- `ClientGalleryApp`: 기존 `ResolveDirs/AddGalleryDir/RefreshFiles/FillThumbSlot/ThumbSlot/LRU` 삭제.
  `Surface()`(JKClientApplication 공개 접근자)로 연결 직후 `SendMediaQuery`(`include_sources=true`) +
  `SendMediaEventSubscribe`, 프레임 루프에서 `PollMediaReply`/`DrainMediaEvents`/
  `PollMediaThumbReady`. 매 프레임 보이는 셀 id 집합을 **id 오름차순 고정 순서**로
  `SendMediaThumbWanted` 한 번 보낸다(순서가 흔들리면 Task 5의 배치 교체가 라이벌크).
- 폴더 추가/제거: 앱은 settings.json을 직접 고치지 않는다(설계 §4.3/§5.3).
  `MediaMutate{op:"add_source"|"remove_source", path}`를 보내면 **서버가** `gallery.dirs`를
  원자적으로 갱신하고 `BuildMediaSources`를 다시 실행한 뒤 재스캔한다. [새로고침]은 `op:"rescan"`.
  (Task 7 v1은 소스를 Start에서만 읽으므로 이 op가 없으면 재시작 전까지 반영되지 않는다.)
- 스캔 중 표시: `scanning`이면 "스캔 중 n"(total_hint=0인 v1 한계) — m을 가장하지 않는다.
- 메타 크기 720×560.
- UI: **스펙 §13 디자인 계약을 그대로 따른다** — 창 720×560, 상단 칩(32 높이·히트 44),
  셀 120×90 + 18px 라벨, 날짜 헤더 20sp, 영상 배지, 빈 상태 4종, 전체 보기 레이아웃,
  테마 토큰만 사용(리터럴 색 금지), 모션은 배너 페이드만.
  셀은 `ThumbWanted` 배치(보이는 셀 id만), `ThumbReady` 경로를 `LoadImageFile`로
  텍스처 업로드(이미지 파일 로드는 허용 — **원본 미디어 파일이 아니라 인덱스 렌디션**).
- 영상 셀: 기본 타일 + `duration_ms` 배지(포스터 없음).
- 빈 상태 4종: 소스 없음/권한 없음/스캔 중/결과 0.
- 전체 보기: `view` 클래스 렌디션 요청.

- [ ] **Step 4: 통과를 확인한다**

Step 2 명령 + `--target jkapp_gallery` 빌드. Expected: `0 failure(s)`, RC=0.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/apps/GalleryTimeline.h engine/src/apps/GalleryTimeline.cpp engine/include/apps/ClientGalleryApp.h engine/src/apps/ClientGalleryApp.cpp engine/src/apps/JKAppModule_gallery.cpp engine/include/server/JKMediaService.h engine/src/server/JKMediaService.cpp engine/CMakeLists.txt engine/src/tests/JKSelfTest.cpp
git commit -m "feat(gallery): timeline view over media index (no app-side scan/decode)"
```

---

### Task 9: 감시·이벤트·pending 즉시 확정

**Files:**
- Create: `engine/include/media/JKMediaWatcher.h`
- Create: `engine/src/media/JKMediaWatcher.cpp`
- Modify: `engine/CMakeLists.txt` (`jkserver`)
- Modify: `engine/src/server/JKMediaService.cpp` (감시 → 스캔/이벤트, `NotifyWritten`)
- Modify: `engine/src/tests/JKSelfTest.cpp`

**Interfaces:**
- Produces:
  - `class MediaWatcher { public: bool Start(const std::vector<std::string>& roots, std::function<void(const std::string&)> onChange); void Stop(); };`
  - `class DebounceQueue { public: explicit DebounceQueue(int windowMs); void Push(const std::string& path, int64_t nowMs); void TakeReady(int64_t nowMs, std::vector<std::string>* out); };`
  - `MediaService::NotifyWritten(const std::string& path)` — 내부 캡처 즉시 확정.

- [ ] **Step 1: 실패하는 셀프테스트를 추가한다**

```cpp
{
    using namespace jk::media;
    // 디바운스 큐 순수 부품
    std::vector<std::string> out;
    jk::media::DebounceQueue q(200);
    q.Push("a.png", 1000); q.Push("a.png", 1100); q.Push("b.png", 1200);
    q.TakeReady(1300, &out);
    check(out.size() == 1 && out[0] == "a.png", "media-9a: debounce holds young path");
    out.clear();
    q.TakeReady(1500, &out);
    check(out.size() == 1 && out[0] == "b.png", "media-9a: debounce releases settled path");
}
```

> 단위 테스트는 디바운스 규칙만 단정한다. 실제 1초 반영·대량 폭주는 Task 10 프로브가 판정한다.

- [ ] **Step 2: 실패를 확인한다**

Step 2 명령. Expected: 빌드 실패.

- [ ] **Step 3: 구현한다**

- Windows: `ReadDirectoryChangesW`(overlapped, 64KB 버퍼), 루트별 스레드. `ERROR_NOTIFY_ENUM_DIR` → 해당 루트 재스캔 예약.
- posix: 3-5초 폴링(디렉터리 mtime + 목록 비교) 폴백.
- 디바운스: 200-500ms, 경로 집합. 준비되면 해당 경로만 증분 스캔 → `BumpGeneration` → `MediaEvent` 송신(200ms 코얼레싱).
- `NotifyWritten`: 내부 캡처 경로 즉시 `Upsert` + 이벤트.
- 소비자 없으면 주기 재조정 정지(감시는 유지).

- [ ] **Step 4: 통과를 확인한다**

Step 2 명령 + `--target jkwinserver`. Expected: `0 failure(s)`, RC=0.

- [ ] **Step 5: 커밋**

```bash
git add engine/include/media/JKMediaWatcher.h engine/src/media/JKMediaWatcher.cpp engine/src/server/JKMediaService.cpp engine/CMakeLists.txt engine/src/tests/JKSelfTest.cpp
git commit -m "feat(media): watcher, debounced incremental updates and notify-written"
```

---

### Task 10: 프로브·문서·회귀

**Files:**
- Create: `engine/tools/probes/probe_media_index.ps1`
- Create: `engine/tools/probes/probe_gallery_media.ps1`
- Create: `docs/119_media_index_asbuilt.md`
- Modify: `docs/116_app_improvement_plan.md` (진행 현황 1행)

**Interfaces:**
- Consumes: 완성된 서버·갤러리.
- Produces: 재현 가능한 e2e 판정과 as-built 기록.

- [ ] **Step 1: `probe_media_index.ps1`을 작성한다**

PS5.1 ASCII-only, UTF-8 BOM. 시나리오:
1. 서버 기동(없으면) → `agentctl`로 gallery 스폰.
2. 임시 폴더에 png 3장 생성 → 인덱스가 **폴링으로(최대 2초)** 3장 반환. 고정 sleep 금지.
3. 파일 1장 이름 변경 → 같은 id 유지.
4. 1,000개 복사 → 2초 내 이벤트 1묶음, UI 워치독 로그 0.
5. 삭제 → 30일 휴지통, 복원.

- [ ] **Step 2: 프로브를 실행해 실패를 확인한다**

Run: `powershell -NoProfile -ExecutionPolicy Bypass -File engine/tools/probes/probe_media_index.ps1`
Expected: 구현 전이면 FAIL(스캔/이벤트 미동작) 또는 서버 부재.

- [ ] **Step 3: 프로브가 통과하도록 남은 결함을 고친다**

- 실패 항목별로 해당 태스크의 코드만 수정한다(계약 변경 금지).

- [ ] **Step 4: `probe_gallery_media.ps1` + 전체 회귀**

`probe_media_index.ps1` ×2, `probe_gallery_media.ps1` ×2, 기존 `jkdesktop.exe test` 0 failure, `probe_app_tools` 1회.

**배포 게이트(레슨 18)**: 앱 DLL을 바꾼 뒤에는 반드시 `--target jkx_packages`로 재팩하고
`apps/gallery.jkx` mtime > `jkapp_gallery.dll` mtime을 확인한다. 재팩 없이 프로브를 돌리면
구 MODL이 스폰되어 "픽스 실패"로 오판한다(이번 Task 8 실측).

- [ ] **Step 5: as-built 문서 + 커밋**

`docs/119_media_index_asbuilt.md`에 결정·실측·레슨 기록.

```bash
git add engine/tools/probes/probe_media_index.ps1 engine/tools/probes/probe_gallery_media.ps1 docs/119_media_index_asbuilt.md docs/116_app_improvement_plan.md
git commit -m "docs(media): media index + gallery v1 as-built, probes and regression"
```

---

## Self-Review

- 스펙 커버리지: 모델(1) · 저장소/쿼리/세대/diff(2) · 스냅샷(3) · 촬영시각 파서(4A) · 스캐너/제외/정체성(4) · 썸네일(5) · 와이어/JSON(6) · 서버 서비스(7) · 갤러리(8) · 감시/pending(9) · 프로브/문서(10).
- 스펙 §4.4 `Sources()`·`resync`·`ids`는 Task 2/6/7에 포함. §4.5 이벤트 보강은 Task 8 앱 배선.
- 스펙 §4.2 `captured_at` 파서는 Task 4A(EXIF TIFF walk + MP4 mvhd), 스캐너(Task 4)가 소비.
- 타입 일관성: `MediaQuery`/`MediaQueryResult`/`MediaItem` 이름을 Task 2-8에서 동일 사용.
- Review Focus 5항목: 잠김/사라짐 = Task 4(`EACCES` 보존), 시계 = Task 1c/2a/4A, 한글 경로 = Task 3a/4b, 1,000개 폭주 = Task 9/10, 미지원/깨짐 = Task 1a/5/8.
