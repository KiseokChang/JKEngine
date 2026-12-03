# 갤러리 벤치마크 리서치 — 시스템 미디어 인덱스의 뷰어로서의 갤러리

작성 2026-11-28. 목적: JKEngine Gallery를 "전체 미디어를 스캔하는 미들웨어 + 결과만 표시하는 앱"으로
재설계하기 위한 플랫폼 1차 문서 조사. 모든 사실 주장에 출처 태그를 달았고, 추론은 **INFERENCE**로 표시했다.
1차 문서를 못 찾은 항목은 "문서 미확인"으로 남겼다(추정으로 메우지 않음).

---

## 1. 한 줄 결론

Android(MediaStore)·iOS(PhotoKit)·GNOME(Tracker)은 모두 **"시스템이 소유한 인덱스 + 앱은 쿼리 클라이언트"**
구조이고, 계약의 핵심은 ①안정 ID ②단조 증가 세대(generation) ③증분 변경 diff ④크기·취소를 받는 썸네일
서비스 ⑤부분 권한(가시 집합이 전체의 부분집합일 수 있음) ⑥휴지통을 인덱스 상태로 소유 — 이 6개다.
JKEngine 현행 갤러리는 이 6개를 전부 앱 안에서 즉석으로 하고 있어(열기 시점 동기 디렉터리 스캔, mtime 정렬,
경로 해시 썸네일 캐시) 구조적으로 같은 결함 계열(docs/87 §4 G2)을 반복할 수밖에 없다.

---

## 2. 플랫폼별 기능 매트릭스 (앱 UX 기준)

범례: 지원 = 1차 문서에 기능 서술 있음 / 부분 = 문서에 언급은 있으나 절차·범위 불명 / 미확인 = 조사한 1차
문서에 없음(없다는 뜻이 아니라 **내가 확인하지 못했다**는 뜻). 대괄호는 §6 출처 ID.

| 기능 | Samsung Gallery (One UI) | Google Photos (Android) | Apple Photos (iOS) | Windows Photos | GNOME Photos |
|---|---|---|---|---|---|
| 타임라인/날짜 그룹 | 부분 — "Pictures" 탭은 있으나 날짜 그룹 서술 없음 [S1] | 지원 — "all the photos and videos … newest capture near the top" [G1] | 지원 — Years/Months/Days 뷰 + "tap All" 전체 보기 [I8] | 지원 — "one timeline, with the newest photos first" [W6] | 미확인 (Tracker 쿼리 기반) [N1] |
| 앨범/컬렉션 | 지원 — Album / Auto-updating album / Group / Shared album / Shared family album [S1] | 지원 — Albums 언급(관리 세부 없음) [G1] | 지원 — PHAssetCollection(.album) / 스마트 앨범 [I7] | 지원 — personal 계정 Albums, 신앱은 Folders로 대체 [W6][W7] | 미확인 |
| 영상 혼합 표시 | 지원 — 삭제/휴지통 절차가 "pictures or videos" 공통 [S2] | 지원 — "photos and videos" 단일 타임라인 [G1] | 지원 — 라이브러리가 사진+비디오, 스마트 앨범 `.smartAlbumVideos` [I7][I8] | 부분 — Filter의 media type 항목 [W6] | 미확인 |
| 자동재생/미리보기 | 미확인 | 미확인 | 미확인 (Live Photo는 PhotoKit 문서에 별도 주제) [I1] | 미확인 | 미확인 |
| 즐겨찾기 | 지원 — 하단 "set it as a favorite" [S1] | 미확인 | 지원 — `.smartAlbumFavorites` (API 레벨) [I7] | 지원 — Filter의 favorites + Favorites [W6] | 미확인 |
| 검색/필터 | 지원 — Search 아이콘: 태그·앨범명·기타 [S1] | 지원 — "beach", "dog" 등 주제어 + 제안 [G1] | 미확인 (가이드 목차에 "Search for photos and videos") [I10] | 지원 — 설명/파일명/태그/날짜/유형, Filter 6종 [W6][W7] | 미확인 (Tracker 검색) [N1] |
| 축소(연/월) 뷰 | 미확인 | 미확인 | 지원 — Years/Months/Days, "tap All"로 전체 [I8] | 미확인 | 미확인 |
| 다중 선택 | 지원 — 탭 선택 후 Delete [S2] | 지원 — 길게 눌러 드래그/탭 [G1] | 지원 — Select 후 다중 삭제/복구 [I9] | 미확인 | 미확인 |
| 삭제/휴지통/복원 | 지원 — Trash 30일, Restore / Restore all [S2] | 지원 — Trash 30일, Restore [G1][G2] | 지원 — Recently Deleted 30일, Recover / Recover All [I9] | 미확인 | 미확인 |
| 숨김/비공개 | 지원 — "Private album" + 보안 잠금 [S1] | 미확인 | 미확인 (`.smartAlbumAllHidden` API는 존재) [I7] | 미확인 | 미확인 |
| 편집 | 지원 — Edit 연필 [S1] | 미확인 | 미확인 | 지원 — 재작성된 Editor [W8] | 미확인 |
| 공유 | 지원 — Quick Share / Private Share 등 [S1] | 미확인 | 미확인 | 미확인 | 미확인 |
| 슬라이드쇼 | 부분 — 이미지 설명에만 "start a slideshow" [S1] | 미확인 | 미확인 | 미확인 | 미확인 |
| TV/캐스트 | 미확인 | 미확인 | 미확인 | 미확인 | 미확인 |
| 백그라운드 스캔/자동 갱신 | 부분 — OneDrive 동기화(스캔 아님) [S1] | 지원 — backup 설정 시 타 기기와 휴지통 동기 [G1] | 지원 — iCloud Photos (PhotoKit 접근 범위에 iCloud 포함) [I1] | 지원 — OneDrive/iCloud 소스 통합 [W6] | 지원 — Tracker miner가 상시 감시 [N1] |
| 빈 상태 | 미확인 | 미확인 | 미확인 | 미확인 | 미확인 |
| 권한 플로우 | Android 런타임 권한 상속 [A1][A3] | 계정/백업 기반 [G1] | 부분 — Limited Photos Access [I5] | 폴더 접근 + MS 계정 [W6] | 미확인 |

추가 관찰(매트릭스 밖, 문서 확인분):

- Samsung: 유사 이미지 자동 그룹 + 썸네일 위 장수 배지, "Ungroup similar images"로 해제 [S1].
- Samsung: "Select essential albums"로 Albums 탭을 지정 앨범만 남김 [S1]. 중복 정리 "Clean out → Delete duplicate pictures" [S1].
- Apple: 스마트 앨범 taxonomy가 API로 노출됨 — panoramas/videos/favorites/timelapses/hidden/recently added/
  bursts/slomo/self portraits/screenshots/depth effect/live photos/animated/long exposures/RAW/cinematic/
  screen recordings/spatial [I7]. 즉 **분류를 앱이 계산하지 않고 인덱스가 태그로 제공**한다.
- Windows: work/school 계정은 Albums/Moments/People 불가, Gallery·파일명/태그 검색·Favorites만 [W6].
- Google Photos: 같은 Help Center 안에서 휴지통 보존이 30일/60일로 엇갈림 — 내가 직접 연 두 페이지는 모두
  30일 [G1][G2]. **문서 내 불일치**로 기록.

---

## 3. 미들웨어 계약 비교

| 축 | Android MediaProvider | iOS PhotoKit | Windows (WinRT Storage + Shell 썸네일) | GNOME (Tracker) | JKEngine 현행 (docs/87) |
|---|---|---|---|---|---|
| 인덱스 소유자 | 시스템 media provider — "optimized index into media collections, called the media store" [A1], "indexed collection of common media types … from any attached storage devices" [A5] | Photos 라이브러리 DB (PHPhotoLibrary) — PhotoKit이 "assets that the Photos app manages" 접근 제공 [I1] | 통합 미디어 DB 없음. 폴더 쿼리 + Shell 썸네일 캐시의 조합 (INFERENCE: 문서상 단일 인덱스 주체 없음) [W1][W3] | tracker-miner-fs가 파일시스템을 크롤·감시, "Photos uses Tracker as its metadata cache" [N1] | 앱 자신 (GalleryDirList + ListImageFiles) — 순수 헤더, 열기 시점 스캔 [docs/87 §1] |
| 스캔 트리거 | 파일 생성자는 MediaStore insert(IS_PENDING) 또는 `MediaScannerConnection.scanFile`로 스캐너에 위임 [A1][A8]; 부팅/볼륨 마운트 스캔은 시스템 몫(문서에 스캐너 상태 URI `getMediaScannerUri`) [A5] | 시스템/Photos 앱/타 앱의 변경을 시스템이 반영. 앱이 스캔을 트리거하는 API는 문서에 없음 [I6] | 앱이 쿼리를 실행할 때 인덱서/파일시스템에서 열거 [W1]; 서버 SKU는 인덱서 구성요소 필요 [W1] | miner가 상시 감시, `index-recursive-directories`만 재귀 감시 [N1] | 열기/새로고침 시점 스냅샷, 워처 없음 (docs/87 §4 G2) |
| 이벤트/변경 통지 | `ContentResolver.registerContentObserver(uri, notifyForDescendants, observer)` [A7]; `MediaStore.getGeneration(context, volume)`가 볼륨별 **단조 증가** 세대 [A1] | `PHPhotoLibraryChangeObserver.photoLibraryDidChange(_:)`, `PHChange.changeDetails(for:)` → `fetchResultAfterChanges` [I6] | 문서화된 변경 이벤트 없음 — 앱이 재쿼리 (미확인) | Tracker D-Bus/쿼리 (문서는 SPARQL 질의 예만) [N1] | 없음 |
| 썸네일 | `ContentResolver.loadThumbnail(uri, Size, CancellationSignal)` — 크기 지정 + 취소 [A1][A7]; 구 `MediaStore.Images.Thumbnails`는 API 29 deprecated, loadThumbnail로 이관 권고 [A9] | `PHCachingImageManager.startCachingImages(for:targetSize:contentMode:options:)` / `stopCachingImages` / `cancelImageRequest`; "preload images in batches" [I3][I4] | `StorageFile.GetThumbnailAsync(ThumbnailMode, requestedSize, ThumbnailOptions)` → `StorageItemThumbnail` 스트림; PicturesView는 190px·0.7 종횡비 권장 [W3][W4] | 미확인 | 앱 내 `MakeThumb`(nearest) + 디스크 PNG 캐시(FNV-1a of path|size|mtime) + LRU 96 [docs/87] |
| 권한 | Android 13+: READ_MEDIA_IMAGES / READ_MEDIA_VIDEO / READ_MEDIA_AUDIO [A2]; Android 14+: READ_MEDIA_VISUAL_USER_SELECTED로 **부분 접근**, 미대응 시 시스템 compat mode [A3]; Photo Picker는 권한 없이 URI 부여, grant 상한 5,000 [A4] | `PHAuthorizationStatus.limited` — "limited photo library access", `presentLimitedLibraryPicker(from:)` [I5] | 앱 capability(picturesLibrary) + 사용자 폴더 선택 [W5][W6] | 샌드박스 그래프 접근(Tracker 3) — 조사 범위 밖 [N2] | 없음(파일 경로 직접 읽기). 폰에서 권한 없으면 빈 목록이 정상 [docs/87 §3 #14] |
| 페이징/쿼리 | `query(uri, projection, Bundle queryArgs, CancellationSignal)` + `QUERY_ARG_LIMIT` / `QUERY_ARG_OFFSET` / `QUERY_ARG_SORT_COLUMNS` / `QUERY_ARG_SORT_DIRECTION` [A7]; 실무 가이드는 Paging 라이브러리 권장 [A3] | `PHFetchResult` — "dynamically loads its contents … as needed", `count`는 fetch 후 불변, `localIdentifier` 안정, 최근 접근 배치만 캐시 [I2] | `GetFilesAsync(startIndex, maxNumberOfItems)` — "virtualized view … only the necessary subset" [W2] | SPARQL [N1] | 전량 열거 후 앱 정렬(mtime desc, tie name desc) [GalleryModel.h ListImageFiles] |
| 안정 ID | `_ID` + `ContentUris.withAppendedId(collectionUri, id)` [A1] | `localIdentifier` — fetch 후 불변 [I2] | 경로/StorageFile (안정 ID 계약 문서 없음) [W1] | URN (SPARQL `?urn`) [N1] | 파일명(경로 아님) — 동명 파일·이동에 취약 |
| 메타데이터 컬럼 | DATE_ADDED(추가 시각), DATE_TAKEN(EXIF/MediaMetadataRetriever 유래), DATE_MODIFIED, BUCKET_ID/BUCKET_DISPLAY_NAME, DURATION, WIDTH/HEIGHT, MIME_TYPE, RELATIVE_PATH, IS_PENDING, IS_TRASHED, GENERATION_MODIFIED [A6] | PHAsset 메타데이터(문서 개요만) [I1] | QueryOptions(파일형 필터·정렬), StorageFile 속성 [W1] | nmm:Photo 등 온톨로지 [N1] | 파일명·원본 픽셀 크기(메타 행), mtime |

계약상 특히 중요한 3가지 (모두 1차 문서 명시):

1. **세대(generation)가 날짜 컬럼보다 신뢰도가 높다.** MediaStore 문서는 `getGeneration()`이
   DATE_ADDED/DATE_MODIFIED보다 견고하다고 명시한다 — "those media column values can change when an app calls
   setLastModified() or when the user changes the system clock". 세대가 바뀌면 전체 재동기화 패스 [A1].
2. **인덱스는 부분집합일 수 있고, 그 부분집합은 만료된다.** "Treat URI access as temporary", "Don't store the
   permission state permanently", "Refresh the results when your app goes through the onResume" [A3].
3. **휴지통은 파일 삭제가 아니라 인덱스 상태다.** `IS_TRASHED` 플래그 + `DATE_EXPIRES`(기본 trashed 만료
   "typically 30 days", pending 만료 "typically 7 days") [A6]; Android 11+ 앱은 `createTrashRequest()` /
   `createDeleteRequest()`로 사용자 승인 배치 삭제 [A1]. Apple 30일 [I9], Samsung 30일 [S2], Google 30일 [G1][G2].

---

## 4. UX 관찰

### 4.1 타임라인과 "큐레이션 vs 전체" 이중 구조

- Apple Photos는 **Years/Months/Days** 큐레이션 뷰와 **All** 전체 뷰를 분리한다. Days는 "summary of the best
  photos from the day"를 보여주고 "tap Show All"로 그날 전체를 연다 [I8]. 검색 요약 단계에서 확인된 서술로는
  Years/Months가 스크린샷·영수증 같은 잡음을 숨긴다(이 문장은 본문 인용으로 확보하지 못함 — 부분 확인).
- 시사점: 타임라인은 "정렬된 전량"이 아니라 **2계층(요약/전체)** 이다. 요약 계층은 인덱스가 계산한 점수·태그가
  있어야 성립한다.

### 4.2 앨범 = 사용자 큐레이션 + 시스템 스마트 앨범

- iOS 스마트 앨범은 17종 이상의 시스템 분류를 API로 제공 [I7]. Samsung은 유사 이미지 자동 그룹(배지+해제),
  Auto-updating album, 공유/가족/비공개 앨범을 둔다 [S1].
- Windows 신 Photos는 앨범을 **폴더**로 대체했다("collecting them in folders (like your other Windows files)
  rather than albums") [W7]. 즉 앨범을 앱 DB로 소유할지 파일시스템에 맡길지가 플랫폼마다 갈린다.

### 4.3 영상

- Android 인덱스는 Video를 1급 컬렉션으로 두고 DURATION·WIDTH/HEIGHT를 컬럼으로 제공한다 [A5][A6].
- iOS는 `PHAsset`이 photo/video/Live Photo를 포괄하고 `.smartAlbumVideos`가 존재한다 [I1][I7].
- 앱 UX 수준의 자동재생/포스터 프레임 규약은 조사한 1차 문서에서 확인하지 못했다(문서 미확인).

### 4.4 삭제/휴지통/복원

- 3사 모두 30일 보존 + Restore/Restore all + 영구 삭제 확인의 동일한 형태 [S2][I9][G2].
- Samsung은 "Move to Trash" → Trash → Empty → Delete의 2단 확인 [S2]. Apple은 Face ID 잠금이 걸린
  Recently Deleted 앨범 [I9]. Google은 백업 여부와 무관하게 30일로 안내(다른 페이지와 불일치) [G1][G2].

### 4.5 검색

- Google Photos: 주제어("beach", "dog") + 제안 탭 [G1]. Windows: personal OneDrive는 설명 검색, Copilot+ PC는
  로컬 인덱스 검색, work/school은 파일명/태그만 [W6]. Samsung: 태그·앨범명 [S1].
- 공통점: 검색은 **인덱스 측 기능**이지 앱이 파일명을 훑는 기능이 아니다.

### 4.6 확대/축소, 빈 상태, 권한

- 확대/축소(연 단위 축소)는 Apple만 1차 문서로 확인 [I8].
- 빈 상태 문구·일러스트 규약은 5개 앱 모두 1차 문서에서 확인 불가.
- 권한: Android 14의 부분 접근은 **앱이 "빈 라이브러리"로 오판하면 안 된다**고 명시한다 — "your app
  shouldn't assume that the device's photo library is empty, and should allow the user to grant more files" [A3].
  iOS limited도 동일 계열 [I5].

### 4.7 TV/대형 화면/DeX

- 조사한 1차 문서 어디에도 갤러리의 TV·DeX·대형 화면 동작 서술이 없다(문서 미확인). Samsung DeX 관련
  갤러리 서술도 확보 실패. **INFERENCE**: DeX는 "해상도만 커진 동일 앱"이므로(docs/105 환경 원장의 전제)
  갤러리도 셀 수·열 수만 늘어나는 배치가 되기 쉽고, 원격/키보드 포커스 모델은 별도 계약이 필요하다.

---

## 5. JKEngine 갤러리에 주는 시사점

### 5.1 우리 미들웨어가 반드시 가져야 할 계약 후보

| # | 계약 | 근거 | JKEngine 구체안 |
|---|---|---|---|
| C1 | **소유권 분리** — 인덱스는 서버 측 1개 스레드/TU가 소유, 앱은 쿼리 클라이언트. 앱 프로세스는 파일시스템을 열거하지 않는다 | MediaStore [A1][A5], PhotoKit [I1][I2], Tracker [N1] | jkwinserver(또는 별도 `jkmedia` 모듈)가 스캔·색인, 갤러리는 IPC/모듈 API로 질의. 현행 `ListImageFiles`는 앱에서 제거 |
| C2 | **안정 ID** — 경로·파일명이 아닌 불변 ID(예: 볼륨+inode/생성시각 해시, 또는 인덱스 부여 64bit) | `_ID` [A1], `localIdentifier` [I2] | 이름 변경·이동·동명 파일에 목록이 흔들리지 않아야 함. 현행 파일명 목록은 이 계약 위반 |
| C3 | **세대(generation)** — 루트별 단조 증가 카운터. 앱은 세대 비교만으로 재조회 여부 결정 | `MediaStore.getGeneration` "monotonically increases" [A1] | `MediaIndex::generation(root)`; 스캔 패스 완료 시 +1. DATE/mtime 신뢰 금지 근거로도 사용 |
| C4 | **증분 diff** — `since(gen) → {added, updated, removed}` | `PHChange.changeDetails` / `fetchResultAfterChanges` [I6] | 앱이 매번 전량을 받지 않게. 현행 docs/87 G2(증분 재스캔 부재)의 정공법 |
| C5 | **쿼리 푸시다운** — 정렬·필터·limit/offset을 인덱스가 수행 | `QUERY_ARG_LIMIT/OFFSET/SORT_*` [A7], `GetFilesAsync(start,max)` [W2] | 앱은 뷰포트에 보이는 구간만 요청. 정렬 키는 인덱스 소유 |
| C6 | **썸네일 서비스** — 요청 크기 + 취소 토큰 + 2단 캐시(메모리/디스크) + 회전 반영 | `loadThumbnail(uri, Size, CancellationSignal)` [A1][A7], `PHCachingImageManager` targetSize/cancel [I3], `GetThumbnailAsync(mode,size,options)` [W3] | 현행 `MakeThumb`+경로해시 캐시는 **미들웨어로 승격**. 캐시 키는 경로가 아니라 ID+원본 스탬프 |
| C7 | **부분 가시성** — "전체/선택/거부" 3상태, 선택 집합은 만료 가능, 앱은 상태를 영구 캐시하지 않음 | Android 14 [A3], PHAuthorizationStatus.limited [I5] | 폰 leg에서 /sdcard 권한 없음 = 빈 목록(docs/87 §3 #14)을 **"빈 라이브러리"와 구분되는 상태**로 승격 |
| C8 | **휴지통 = 상태** — `is_trashed` + `expires_at`, 삭제는 상태 전이 | IS_TRASHED/DATE_EXPIRES [A6], createTrashRequest [A1], 30일 3사 공통 [S2][I9][G2] | 파일 unlink 직접 수행 금지. 복원/영구삭제를 인덱스 오퍼레이션으로 |
| C9 | **단일 시간축** — `sort_time = taken ?? added ?? modified`, 타임존 규약 명시 | DATE_TAKEN의 EXIF 유래 [A6], DATE_ADDED vs DATE_MODIFIED 구분 [A6] | 촬영시각 없는 스크린샷·다운로드 파일의 정렬 규약을 먼저 정한다 |
| C10 | **미디어 타입 통합 + 준비중 상태** — photo/video 한 스트림, `is_pending` 항목은 숨김/플레이스홀더 | Video 컬렉션·DURATION [A5][A6], IS_PENDING [A6] | v1은 png/jpg만 디코드하지만 인덱스 스키마는 video를 처음부터 포함 |
| C11 | **분류 태그** — favorite/hidden/screenshot/selfie 등은 인덱스가 산출, 스마트 앨범은 쿼리 | iOS 스마트 앨범 17종+ [I7], Samsung 유사 이미지 그룹 [S1] | "앨범"을 앱 로직이 아니라 태그 쿼리로. 유사 이미지 그룹은 후순위 |
| C12 | **진행/부분 결과 노출** — 스캔 중 상태, 부분 결과 플래그, 진행률 | Android compat mode의 임시 부여 [A3], Tracker 상시 감시 [N1] | 첫 프레임에 "스캔 중 n/m"을 표시할 수 있어야 함 |

### 5.2 앱이 하지 말아야 할 것

1. **열기 시점 동기 디렉터리 열거 + 전량 정렬** — 현행 `ListImageFiles`가 정확히 이 형태다. 대형 폴더에서
   첫 프레임이 스캔 시간에 종속된다. 플랫폼 3사 모두 인덱스에 위임한다 [A1][I2][N1].
2. **mtime을 정렬 근거로 사용** — MediaStore 문서가 명시적으로 경고한다(setLastModified·시계 변경) [A1].
   현행 코드는 mtime을 **캐시 키**로만 쓰므로 그 용도는 안전하지만, 목록 정렬 기준으로 승격하면 안 된다.
3. **권한/인덱스 상태의 영구 캐시** — "Don't store the permission state permanently" [A3].
4. **앱 소유 썸네일 디스크 캐시를 경로 해시로 키잉** — 파일 이동 시 캐시가 미아가 되고, 같은 내용 중복 저장.
   ID+generation 기반으로.
5. **빈 목록을 "사진 없음"으로 단정** — 권한 없음 / 스캔 중 / 필터 결과 0 / 인덱스 미준비를 구분해야 한다 [A3].
6. **삭제를 파일 unlink로 직접 수행** — 휴지통·복원·만료 계약을 깬다 [A6][A1].
7. **가시 셀 밖 썸네일 요청** — 이미 2g-j로 봉합된 계약(docs/87 §3 #3). 유지.
8. **LRU 상한 초과 시 조용한 placeholder** — 2g-j에서 계약화했지만, 인덱스 페이징이 들어오면 상한 자체를
   "뷰포트 ± 프리페치"로 재정의해야 한다 (PHCachingImageManager의 start/stop 패턴 [I3]).

### 5.3 전략적 함정 (설계 전에 결정해야 함)

- **Android 배포 경로**: `READ_MEDIA_IMAGES`/`READ_MEDIA_VIDEO`는 Google Play 정책상 용도 제한이 있고, 공식
  문서가 "photo picker를 쓰라"고 권고한다 [A1]. "시스템 전체 인덱스 뷰어"는 정당한 예외에 해당할 수 있으나
  **정책 판정은 별도 확인 필요**(문서 미확인). JKEngine은 현재 APK를 사이드로드하므로 당장은 무관하지만,
  Play 배포를 염두에 두면 이 제약이 설계 상한이 된다.
- **폰 leg의 인덱스 주체**: 현행 폰 갤러리는 `/sdcard` 경로를 직접 읽는다(docs/87). Android에서 진짜 시스템
  인덱스를 쓰려면 MediaStore를 JNI로 호출해야 하는데, 이는 "JKEngine 미들웨어"와 "Android MediaProvider"가
  이중 인덱스가 되는 문제를 만든다. **INFERENCE**: 폰에서는 MediaProvider를 업스트림 소스로 삼고 우리
  인덱스는 캐시/정규화 계층으로 두는 2층 구조가 자연스럽다. 데스크톱(Win/posix)은 우리 인덱스가 유일 소스.
- **Windows에는 대응물이 없다**: WinRT는 폴더 쿼리 + Shell 썸네일만 제공하고 통합 미디어 DB가 없다
  [W1][W3]. 따라서 우리 미들웨어의 계약은 "플랫폼 인덱스가 있을 때 그것을 흡수하고, 없을 때 스스로
  인덱스가 되는" 이중 모드여야 한다.

---

## 6. 출처 목록

### Android (developer.android.com)

- [A1] Media store 가이드 — https://developer.android.com/training/data-storage/shared/media
  (media store 정의, loadThumbnail, IS_PENDING, createTrashRequest/createDeleteRequest, getGeneration, 성능 절)
- [A2] Android 13 behavior changes — https://developer.android.com/about/versions/13/behavior-changes-13
  (Granular media permissions 절)
- [A3] Android 14 Selected Photos Access — https://developer.android.com/about/versions/14/changes/partial-photo-video-access
- [A4] Photo picker — https://developer.android.com/training/data-storage/shared/photo-picker
- [A5] `MediaStore` — https://developer.android.com/reference/android/provider/MediaStore
- [A6] `MediaStore.MediaColumns` — https://developer.android.com/reference/android/provider/MediaStore.MediaColumns
- [A7] `ContentResolver` — https://developer.android.com/reference/android/content/ContentResolver
- [A8] `MediaScannerConnection` — https://developer.android.com/reference/android/media/MediaScannerConnection
- [A9] `MediaStore.Images.Thumbnails` (API 29 deprecated) — https://developer.android.com/reference/android/provider/MediaStore.Images.Thumbnails

문서 버전/날짜: 위 페이지들은 본문에 개정일을 노출하지 않음. Android 13(API 33)/14(API 34) 동작 변경 문서 기준.

### Apple (developer.apple.com, support.apple.com)

- [I1] PhotoKit — https://developer.apple.com/documentation/photokit
  ("Work with image and video assets that the Photos app manages…")
- [I2] `PHFetchResult` — https://developer.apple.com/documentation/photokit/phfetchresult
- [I3] `PHCachingImageManager` — https://developer.apple.com/documentation/photokit/phcachingimagemanager
- [I4] Loading and Caching Assets and Thumbnails — https://developer.apple.com/documentation/photokit/loading-and-caching-assets-and-thumbnails
- [I5] `PHAuthorizationStatus.limited` — https://developer.apple.com/documentation/photokit/phauthorizationstatus/limited (iOS 14.0+)
- [I6] `PHPhotoLibraryChangeObserver` — https://developer.apple.com/documentation/photokit/phphotolibrarychangeobserver
- [I7] `PHAssetCollectionSubtype` — https://developer.apple.com/documentation/photokit/phassetcollectionsubtype
- [I8] Apple Support, "Find photos and videos by date on iPhone" (iOS 가이드) — https://support.apple.com/guide/iphone/find-photos-and-videos-by-date-iph0ea0234e0/ios
- [I9] Apple Support, "Delete photos on your iPhone or iPad" — https://support.apple.com/en-us/104967
- [I10] Apple Support, "Get started with Photos on iPhone" — https://support.apple.com/guide/iphone/get-started-with-photos-iphc259d0ac7/ios

### Windows (learn.microsoft.com, support.microsoft.com)

- [W1] `StorageFolder.CreateFileQueryWithOptions(QueryOptions)` — https://learn.microsoft.com/en-us/uwp/api/windows.storage.storagefolder.createfilequerywithoptions
  (ms.date 2017-02-08, 페이지 updated 2025-11-21)
- [W2] `StorageFileQueryResult.GetFilesAsync` — https://learn.microsoft.com/en-us/uwp/api/windows.storage.search.storagefilequeryresult.getfilesasync
- [W3] `StorageItemThumbnail` — https://learn.microsoft.com/en-us/uwp/api/windows.storage.fileproperties.storageitemthumbnail
- [W4] Guidelines for thumbnail images in WinUI apps — https://learn.microsoft.com/en-us/windows/apps/develop/files/thumbnails (ms.date 2026-11-16)
- [W5] `KnownFolders.PicturesLibrary` — https://learn.microsoft.com/en-us/uwp/api/windows.storage.knownfolders.pictureslibrary
- [W6] Microsoft Support, "Browse and manage your photos on Windows" — https://support.microsoft.com/en-us/onedrive/windows/browse-your-photos-on-windows
- [W7] Microsoft Support, "Changes in the new Photos app" — https://support.microsoft.com/en-us/windows/apps/photos/changes-in-the-new-photos-app
- [W8] Windows Experience Blog, "Meet the new Photos app on Windows 11" (2026-10-15) — https://blogs.windows.com/windowsexperience/2026/10/15/meet-the-new-photos-app-on-windows-11/

### Samsung (samsung.com — 제조사 1차)

- [S1] Samsung US Support, "Use the Gallery app on your Galaxy phone or tablet" — https://www.samsung.com/us/support/answer/ANS10002535/
- [S2] Samsung CA Support, "Use the trash feature of the Gallery app…" — https://www.samsung.com/ca/support/mobile-devices/use-the-trash-feature-of-the-gallery-app-on-your-samsung-galaxy-device/

### Google Photos (support.google.com — 제품 1차)

- [G1] "Get started with Google Photos — Android" — https://support.google.com/photos/answer/6220402
- [G2] "Delete photos & videos — Android" — https://support.google.com/photos/answer/6128858
- [G3] "Organize your Photos view — Android" — https://support.google.com/photos/answer/14169846
  (검색 결과 요약으로만 접근; 본문 인용은 미확보 → 본문 주장에 사용하지 않음)

### GNOME

- [N1] GNOME Wiki Archive, "Apps/Photos/Debugging" — https://wiki.gnome.org/Apps/Photos/Debugging
  (Tracker = metadata cache, XDG_DESKTOP_DIR/XDG_DOWNLOAD_DIR/XDG_PICTURES_DIR, SPARQL)
- [N2] GNOME Wiki Archive, "Tracker Documentation/GettingStarted" — https://wiki.gnome.org/Attic(2f)Tracker(2f)Documentation(2f)GettingStarted.html
  (tracker-store / tracker-miner-fs / tracker-extract 구성)

### JKEngine 내부 근거

- docs/87_gallery_asbuilt.md — 현행 갤러리 구조·deferred(G1 회전/확대, G2 증분 재스캔, G6 폰 권한), 함정 원장
- engine/include/apps/GalleryModel.h — `GalleryDirList`, `ListImageFiles`(mtime desc 전량 정렬), `ThumbKey`(path|size|mtime), `PickLruVictim`, `ThumbRowVisible`, `kThumbPoolMax=96`

### 6.1 확인하지 못한 것 (정직 기록)

1. **TV/대형 화면/DeX 갤러리 동작** — 5개 플랫폼 모두 1차 문서 없음. Samsung DeX 지원 페이지 접근 실패(연결 거부).
2. **자동재생/미리보기 규약**(영상 포스터 프레임, 라이브 포토 자동재생) — 앱 UX 레벨 문서 미확인.
3. **빈 상태 문구/일러스트 규약** — 전 플랫폼 미확인.
4. **Android `ACTION_MEDIA_SCANNER_SCAN_FILE`의 deprecated 문구 원문** — 참조 페이지가 잘려 확보 실패.
   (일반적으로 API 29 deprecated, `MediaScannerConnection.scanFile` 권고로 알려져 있으나 **원문 미확인**.)
5. **Windows의 시스템 미디어 인덱스 존재 여부** — "없다"는 부정 명제는 문서로 증명 불가. 조사한 WinRT
   표면(폴더 쿼리·썸네일·KnownFolders)에 통합 미디어 DB가 없다는 것만 확인.
6. **Google Photos 휴지통 60일설** — 검색 요약에는 60일이 있었으나 내가 연 1차 페이지는 30일. 60일은 채택하지 않음.
7. **Apple Photos의 Favorites/Hidden/편집/공유 UI** — 가이드 목차에 존재하나 본문 인용 미확보(문서 미확인으로 표기).
8. **Android TV(Leanback) 갤러리 UX** — 조사 범위에서 1차 문서 미발견.
