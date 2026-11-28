#ifndef JKMEDIASOURCES_H
#define JKMEDIASOURCES_H

// jk::server::BuildMediaSources — 서버 미디어 인덱스의 소스(루트 폴더) 발견
// (스펙 2026-11-28-media-index-gallery-design §4.3/§4.4, Task 7).
//
// 계약:
//  - 기본 소스: Windows `%USERPROFILE%` / posix `$HOME` 아래 Pictures·Videos·
//    Downloads, 그리고 `stateDir/screenshots`(shot 앱의 촬영 원전). 존재하지
//    않는 기본 폴더는 조용히 건너뛴다 — 없는 폴더를 소스로 세우면 UI가 매번
//    Offline을 표시한다.
//  - 사용자 소스: `stateDir/settings.json`의 **평면 키** `"gallery.dirs"`
//    (ClientGalleryApp::AddGalleryDir가 쓰는 형식) 배열. 존재 여부와 무관하게
//    포함하고, 없으면 `MediaSource::Status::Offline`으로 정직하게 남긴다.
//  - 경로 정규화: `std::filesystem` generic 표기('/'), 뒤 구분자 제거, 빈
//    성분 제거. 중복은 첫 등장만 유지(대소문자 무시 접기 금지 — 폰/WSL의
//    대소문자 구분 파일시스템).
//  - id = FNV-1a 32(normalized_path). 경로 문자열만의 함수라 재시작·축 간에
//    안정적이다(스냅샷의 source_id가 재시작 뒤에도 같은 폴더를 가리킨다).
//
// stateDir 인코딩: 서버 StateDir() 계약(네이티브 경로 바이트열 —
// Windows=ACP, posix=UTF-8)을 그대로 받는다. 설정 파일은 네이티브 바이트열로
// 열고, 소스 경로는 UTF-8 정본으로 승격해 돌려준다(Windows는 AnsiToUtf8).
//
// 이 TU는 파일 시스템 열거를 하지 않는다(존재 확인만 한다) — 스캔은
// MediaScanner가, 소비는 MediaService가 맡는다.

#include <cstdint>
#include <string>
#include <vector>

#include <media/JKMediaModel.h>

namespace jk::server {

std::vector<media::MediaSource> BuildMediaSources(const std::string& stateDir);

// settings.json 텍스트의 평면 "gallery.dirs" 배열만 JSON-aware로 교체한다
// (Task 9 rider). 문자열 리터럴을 존중해 배열 경계를 찾으므로 경로 안의
// '['/']'가 배열 끝으로 오인되지 않고, 다른 키·중첩 객체·주석은 바이트 그대로
// 보존된다. 키의 값이 배열이 아니면(문자열/객체) false — 부분 수정 없이
// 텍스트를 그대로 둔다. 키가 없으면 최상위 객체의 닫는 '}' 앞에 삽입한다.
// 실패 시 *text는 변경되지 않는다(호출자가 원자 쓰기 여부를 결정).
bool RewriteGalleryDirsText(std::string* text,
                            const std::vector<std::string>& dirs);

}  // namespace jk::server

#endif  // JKMEDIASOURCES_H
