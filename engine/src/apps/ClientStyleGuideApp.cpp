// UI Kit · 디자인 시스템의 살아 있는 견본 (docs/120).
//
// 이 앱의 목적은 "보기 좋은 화면"이 아니라 **계약의 가시화**다.
//  - theme/JKTheme.h 의 37토큰이 어떤 역할을 맡는지 3개 프리셋으로 나란히 보여준다.
//  - include/ui/JKUIKit.h 의 부품을 실제로 그려, 새 앱이 복사할 수 있는 유일한
//    형태를 만든다. 부품이 바뀌면 이 화면이 가장 먼저 달라진다.
//  - 대비(WCAG)를 계산해 PASS/FAIL을 표시한다 · 색을 눈으로만 고르지 않게.
// 출하 앱이 아니라 개발자 토글로만 노출된다(런처 kDevOnlyApps).
#include <apps/ClientStyleGuideApp.h>
#include <JKTextAtlas.h>  // ScaleUiPx/ScaleUiPxF — 화면 배율(docs/130 §7)

#include <imgui_impl_jkwindow.h>
#include <text/JKImGuiFont.h>
#include <theme/JKThemeImGui.h>
#include <ui/JKUIKit.h>

#include <JKWindow.h>
#include <SDL.h>

#include <cstdio>

namespace jk {

namespace {

// 표면 클리어 · 다른 ImGui 앱과 같은 관용구(흰색 플래시 방지).
class StyleGuideRoot : public JKWindow {
public:
    explicit StyleGuideRoot(const std::string& title) : JKWindow(title) {}
    void OnPaintClient(JKDC& dc) override {
        const JKRect client = GetClientRect();
        const auto& t = jk::theme::current();
        dc.SetColor(t.appClearBg.r, t.appClearBg.g, t.appClearBg.b, 255);
        dc.FillRect(client);
    }
};

struct PresetEntry {
    const char* key;
    const char* label;
    const theme::JKTheme* theme;
};

const PresetEntry kPresets[] = {
    { "dark",    "다크 (기본)",  &theme::kDefault },
    { "light",   "라이트",       &theme::kLight },
    { "classic", "클래식",       &theme::kClassic },
};

// 액센트/위험 버튼 색 주입 · 새 리터럴 없이 토큰과 Lighten 파생만.
void PushAccentButton(bool danger) {
    const auto& t = theme::current();
    const SDL_Color bg = danger ? t.chromeCloseHover : t.selectionBg;
    ImGui::PushStyleColor(ImGuiCol_Button, theme::ToImVec4(bg));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          theme::ToImVec4(theme::Lighten(bg, 0.08f)));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          theme::ToImVec4(theme::Lighten(bg, -0.08f)));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::ToImVec4(t.selectionText));
}

void PopAccentButton() { ImGui::PopStyleColor(4); }

// 대비 감사 행 · 색쌍과 최소 기준을 받아 계산값을 그대로 표시한다.
void ContrastRow(const char* pair, SDL_Color fg, SDL_Color bg,
                 float minimum) {
    const float c = ui::KitContrast(fg, bg);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted(pair);
    ImGui::TableSetColumnIndex(1);
    ImGui::Text("%.2f:1", c);
    ImGui::TableSetColumnIndex(2);
    ImGui::Text("%.1f:1", minimum);
    ImGui::TableSetColumnIndex(3);
    ImGui::TextUnformatted(c >= minimum ? "PASS" : "FAIL");
}

}  // namespace

ClientStyleGuideApp::~ClientStyleGuideApp() = default;

void ClientStyleGuideApp::OnInit() {
    auto main = std::make_unique<StyleGuideRoot>("UI Kit");
    main->SetWindowRect(JKRect{ 0, 0, jk::text::ScaleUiPx(1000),
                                   jk::text::ScaleUiPx(700) });
    main->SetAttrFlags(WA_CHROMELESS);  // 서버 크롬(최소화/닫기)만
    SetMainWindow(std::move(main));

    ImGui::CreateContext();
    jk::theme::ApplyImGuiTheme();
    ImGui::GetIO().IniFilename = nullptr;
    // 한국어 아틀라스 — ImGui 기본 아틀라스는 ASCII만이라 라벨이 전부 '?'가
    // 된다(프로브 첫 캡처 실측). 갤러리/설정과 같은 단일 로더를 쓴다.
    (void)jk::text::AddImGuiKoreanFont(ImGui::GetIO().Fonts);
    lastFrame_ = std::chrono::steady_clock::now();
}

void ClientStyleGuideApp::OnClose() {
    if (imguiReady_) {
        ImGui_ImplJKWindow_Shutdown();
        ImGui::DestroyContext();
        imguiReady_ = false;
    }
}

bool ClientStyleGuideApp::PreProcessMessage(const JKEvent& ev) {
    // 입력은 다음 NewFrame 전에 백엔드로 전달(docs/23 §5.2-3).
    ImGui_ImplJKWindow_ProcessJKEvent(ev);
    // 정적 화면 · 이벤트가 있을 때만 다시 그린다(호버/클릭 반응은 이벤트다).
    frameDirty_ = true;
    return true;
}

void ClientStyleGuideApp::OnFrameCommitted() { frameDirty_ = false; }

// 테마 핫스왑(docs/52): 팔레트 재적용 + 1프레임 재페인트.
void ClientStyleGuideApp::OnThemeChanged() {
    jk::theme::ApplyImGuiTheme();
    frameDirty_ = true;
}

void ClientStyleGuideApp::RenderOverlay(SDL_Renderer* renderer, int w, int h) {
    if (!imguiReady_) {
        if (!ImGui_ImplJKWindow_Init(renderer)) return;
        imguiReady_ = true;
    }

    const auto now = std::chrono::steady_clock::now();
    const float dt = std::chrono::duration<float>(now - lastFrame_).count();
    lastFrame_ = now;

    ImGui_ImplJKWindow_NewFrame(dt, w, h);
    ImGui::NewFrame();

    BuildUi(w, h);

    ImGui::Render();
    ImGui_ImplJKWindow_RenderDrawData(ImGui::GetDrawData(), renderer);
}

void ClientStyleGuideApp::BuildUi(int w, int h) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(static_cast<float>(w),
                                    static_cast<float>(h)));
    if (ImGui::Begin("styleguide", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove)) {
        const auto& t = theme::current();
        ImGui::TextUnformatted("JKDesktop UI Kit");
        ImGui::SameLine();
        ImGui::TextDisabled("앱이 공유하는 표면: 테마 × 컴포넌트 × 규칙");
        ImGui::SameLine(ImGui::GetWindowWidth() - 150.0f);
        ImGui::TextDisabled("v1 · %s", theme::PresetName(&t));
        ImGui::Separator();

        if (ImGui::BeginChild("##kit-scroll", ImVec2(0, 0))) {
            // ------------------------------------------------------------
            // 1. 테마 프리셋
            // ------------------------------------------------------------
            ui::SectionHeader("테마 프리셋 · 색 역할 · 대비");
            if (ImGui::Button("다음 테마 적용 (theme.json · 전 앱 핫스왑)")) {
                if (!theme::ApplyNextPreset()) {
                    std::fprintf(stderr,
                                 "[styleguide] theme.json write failed\n");
                    std::fflush(stderr);
                }
                frameDirty_ = true;
            }
            ImGui::TextDisabled(
                "프리셋은 서버·클라 공용. 앱은 preset 이름이 아니라 토큰만 쓴다.");

            if (ImGui::BeginTable("##presets", 3,
                                  ImGuiTableFlags_BordersInnerV |
                                      ImGuiTableFlags_SizingStretchSame)) {
                ImGui::TableNextRow();
                for (int i = 0; i < 3; ++i) {
                    ImGui::TableSetColumnIndex(i);
                    const theme::JKTheme& p = *kPresets[i].theme;
                    const bool active = (&p == &t);
                    if (active) {
                        ImGui::TextUnformatted(kPresets[i].label);
                        ImGui::SameLine();
                        ImGui::TextDisabled("(현재)");
                    } else {
                        ImGui::TextUnformatted(kPresets[i].label);
                    }
                    ui::Swatch(p.windowClientBg, "windowClientBg · 표면");
                    ui::Swatch(p.widgetText, "widgetText · 본문");
                    ui::Swatch(p.selectionBg, "selectionBg · 액센트");
                    ui::Swatch(p.chromeCloseHover, "chromeCloseHover · 위험");
                    ui::Swatch(p.taskbarBg, "taskbarBg · 셸");
                    ImGui::Text("본문 대비 %.2f:1", ui::KitContrast(
                                                       p.widgetText,
                                                       p.windowClientBg));
                }
                ImGui::EndTable();
            }

            // ------------------------------------------------------------
            // 2. 타입 스케일 (권장값 · 현행 ImGui 단일 아틀라스)
            // ------------------------------------------------------------
            ui::SectionHeader("타입 스케일");
            if (ImGui::BeginTable("##type", 4,
                                  ImGuiTableFlags_BordersInnerV |
                                      ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("역할");
                ImGui::TableSetupColumn("크기");
                ImGui::TableSetupColumn("줄높이");
                ImGui::TableSetupColumn("쓰임");
                ImGui::TableHeadersRow();
                const struct {
                    const char* role;
                    const char* size;
                    const char* line;
                    const char* usage;
                } kType[] = {
                    { "디스플레이", "28px", "34px", "빈 상태 제목" },
                    { "제목",       "20px", "26px", "섹션 헤더" },
                    { "본문",       "13px", "18px", "목록·라벨" },
                    { "보조",       "11px", "16px", "힌트·메타" },
                };
                for (const auto& row : kType) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(row.role);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(row.size);
                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextUnformatted(row.line);
                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextDisabled("%s", row.usage);
                }
                ImGui::EndTable();
            }

            // ------------------------------------------------------------
            // 3. 버튼 · 액센트/기본/위험/비활성
            // ------------------------------------------------------------
            ui::SectionHeader("버튼 · 액센트 · 기본 · 위험 · 비활성");
            PushAccentButton(false);
            ImGui::Button("저장");
            PopAccentButton();
            ImGui::SameLine();
            ImGui::Button("취소");
            ImGui::SameLine();
            PushAccentButton(true);
            ImGui::Button("삭제");
            PopAccentButton();
            ImGui::SameLine();
            ImGui::BeginDisabled();
            ImGui::Button("불가");
            ImGui::EndDisabled();
            ImGui::TextDisabled(
                "액센트 = selectionBg/selectionText · 위험 = chromeCloseHover · "
                "파괴 동작은 2단 확인(5초)");

            // ------------------------------------------------------------
            // 4. 칩 · 필터/토글. 32px 시각, 44px 히트.
            // ------------------------------------------------------------
            ui::SectionHeader("칩 · 필터 · 토글 (44px 히트)");
            static bool chipOn = true;
            if (ui::Chip("전체", chipOn)) chipOn = !chipOn;
            ImGui::SameLine();
            if (ui::Chip("사진", !chipOn)) chipOn = !chipOn;
            ImGui::SameLine();
            if (ui::Chip("영상", false)) { /* 견본 · 상태 없음 */ }
            ImGui::SameLine();
            if (ui::Chip("휴지통", false)) { /* 견본 · 상태 없음 */ }

            // ------------------------------------------------------------
            // 5. 리스트 행
            // ------------------------------------------------------------
            ui::SectionHeader("리스트 행 · 52px, 선택 = selectionBg");
            static int selectedRow = 0;
            if (ui::ListRow("state/screenshots", "1,204개 항목 · 방금 스캔",
                            selectedRow == 0))
                selectedRow = 0;
            if (ui::ListRow("D:\\Pictures", "3,881개 항목 · 2분 전",
                            selectedRow == 1))
                selectedRow = 1;
            if (ui::ListRow("휴지통", "12개 · 30일 후 만료", selectedRow == 2))
                selectedRow = 2;
            ui::SecondaryText(
                "보조 텍스트 · 본문 알파 150 — 경로·개수·힌트에만 쓴다");
            ui::SecondaryTextF("%d곡 · %s", 128, "방금 스캔");

            // ------------------------------------------------------------
            // 6. 빈 상태
            // ------------------------------------------------------------
            ui::SectionHeader("빈 상태 · 아이콘 · 제목 · 힌트 · 행동");
            ui::EmptyState("사진이 없습니다", "폴더를 추가하면 자동으로 채워집니다",
                           "폴더 추가");

            // ------------------------------------------------------------
            // 7. 결과 배너
            // ------------------------------------------------------------
            ui::SectionHeader("결과 배너 · 정보 · 성공 · 경고 · 오류");
            ui::BannerStrip("다시 스캔합니다", ui::BannerKind::Info);
            ui::BannerStrip("5개 항목을 휴지통으로 이동했습니다",
                            ui::BannerKind::Ok);
            ui::BannerStrip("일부 폴더를 읽을 수 없습니다",
                            ui::BannerKind::Warn);
            ui::BannerStrip("소스가 오프라인입니다 · 변경하지 않았습니다",
                            ui::BannerKind::Err);

            // ------------------------------------------------------------
            // 8. 셸 표면 · 창 크롬 / 작업표시줄 / 갤러리 셀
            // ------------------------------------------------------------
            ui::SectionHeader("셸 표면 · 창 크롬 · 작업표시줄 · 갤러리 셀");
            BuildChromeMock(ImGui::GetContentRegionAvail().x);
            BuildTaskbarMock(ImGui::GetContentRegionAvail().x);
            BuildGalleryCellMock();

            // ------------------------------------------------------------
            // 9. 대비 감사 · 현재 테마 실측
            // ------------------------------------------------------------
            ui::SectionHeader("대비 감사 (현재 테마 · WCAG)");
            if (ImGui::BeginTable("##contrast", 4,
                                  ImGuiTableFlags_BordersInnerV |
                                      ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("색쌍");
                ImGui::TableSetupColumn("측정");
                ImGui::TableSetupColumn("기준");
                ImGui::TableSetupColumn("판정");
                ImGui::TableHeadersRow();
                ContrastRow("본문 · widgetText / windowClientBg",
                            t.widgetText, t.windowClientBg, 4.5f);
                ContrastRow("선택 · selectionText / selectionBg",
                            t.selectionText, t.selectionBg, 4.5f);
                ContrastRow("창 제목 · chromeTitleText / chromeTitleBg",
                            t.chromeTitleText, t.chromeTitleBg, 4.5f);
                ContrastRow("작업표시줄 · taskbarTextNormal / taskbarBg",
                            t.taskbarTextNormal, t.taskbarBg, 4.5f);
                ContrastRow("버튼 · widgetText / widgetFace",
                            t.widgetText, t.widgetFace, 4.5f);
                ContrastRow("포커스 링 · focusRing / windowClientBg",
                            t.focusRing, t.windowClientBg, 3.0f);
                ImGui::EndTable();
            }

            // ------------------------------------------------------------
            // 10. 규칙
            // ------------------------------------------------------------
            ui::SectionHeader("규칙 (앱이 지키는 계약)");
            ImGui::BulletText(
                "색은 theme::current() 토큰만 · 리터럴 금지. 상태 변주는 "
                "theme::Lighten 파생.");
            ImGui::BulletText(
                "기하: 칩 32px 시각/44px 히트 · 행 52px · 간격 8pt 그리드.");
            ImGui::BulletText(
                "대비: 본문 4.5:1, 큰 글자·UI 경계 3:1 · 이 화면의 감사표로 확인.");
            ImGui::BulletText(
                "포커스/호버/선택 3상태를 컴포넌트가 표현 · 앱이 다시 칠하지 않는다.");
            ImGui::BulletText(
                "빈 상태는 4종(무항목·무소스·검색 0건·휴지통 비움)을 구분해 "
                "힌트와 행동을 각각 둔다.");
            ImGui::BulletText(
                "부품이 부족하면 include/ui/JKUIKit.h에 추가하고 이 화면에서 "
                "3개 테마로 검증 · 앱별 복제 금지.");
            ImGui::Spacing();
            ImGui::TextDisabled(
                "부품 계약: engine/include/ui/JKUIKit.h · 토큰: "
                "engine/include/theme/JKTheme.h");
        }
        ImGui::EndChild();
    }
    ImGui::End();
}

// 창 크롬 견본 · 서버가 그리는 최소화/최대화/닫기 표면과 같은 토큰.
void ClientStyleGuideApp::BuildChromeMock(float width) {
    const auto& t = theme::current();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = 30.0f;
    const float w = width < 560.0f ? width : 560.0f;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h),
                       ui::KitColor(t.chromeTitleBg), 8.0f);
    // 다크 프리셋은 크롬 배경과 표면이 같은 값이라 테두리 없이는 바가 보이지
    // 않는다(첫 캡처) — chromeBorder로 경계를 드러낸다.
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), ui::KitColor(t.chromeBorder),
                8.0f);
    const char* title = "갤러리 · 창 크롬 견본";
    const ImVec2 ts = ImGui::CalcTextSize(title);
    dl->AddText(ImVec2(p.x + 12.0f, p.y + (h - ts.y) * 0.5f),
                ui::KitColor(t.chromeTitleText), title);
    float bx = p.x + w - 3 * 20.0f - 8.0f;
    for (int i = 0; i < 3; ++i) {
        const ImVec2 a{ bx + i * 20.0f, p.y + (h - 12.0f) * 0.5f };
        dl->AddRectFilled(a, ImVec2(a.x + 12.0f, a.y + 12.0f),
                           ui::KitColor(t.chromeButtonFace), 3.0f);
        dl->AddRect(a, ImVec2(a.x + 12.0f, a.y + 12.0f),
                    ui::KitColor(t.chromeButtonGlyph), 3.0f);
    }
    ImGui::Dummy(ImVec2(w, h + 8.0f));
}

// 작업표시줄 견본 · 뒤(내비) + 창 버튼(활성/비활성).
void ClientStyleGuideApp::BuildTaskbarMock(float width) {
    const auto& t = theme::current();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = 52.0f;
    const float w = width < 560.0f ? width : 560.0f;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ui::KitColor(t.taskbarBg),
                       8.0f);
    const char* labels[] = { "뒤", "갤러리", "터미널", "UI 키트" };
    float x = p.x + 10.0f;
    for (int i = 0; i < 4; ++i) {
        const bool active = (i == 3);
        const ImVec2 ts = font->CalcTextSizeA(13.0f, FLT_MAX, 0.0f, labels[i]);
        const float bw = ts.x + 24.0f;
        const ImVec2 a{ x, p.y + 6.0f };
        const ImVec2 q{ x + bw, p.y + h - 6.0f };
        dl->AddRectFilled(a, q,
                           ui::KitColor(active ? t.taskbarFaceActive
                                               : t.taskbarFaceNormal),
                           6.0f);
        dl->AddText(font, 13.0f,
                    ImVec2(a.x + (bw - ts.x) * 0.5f,
                           a.y + (q.y - a.y - ts.y) * 0.5f),
                    ui::KitColor(active ? t.taskbarTextActive
                                        : t.taskbarTextNormal),
                    labels[i]);
        x += bw + 6.0f;
    }
    ImGui::Dummy(ImVec2(w, h + 8.0f));
}

// 갤러리 셀 견본 · 120x90 셀 + 18px 라벨, 영상 배지. 그림이 없으므로 액센트
// 옅은 면으로 자리만 표시한다(셀 계약은 크기·간격·라벨).
void ClientStyleGuideApp::BuildGalleryCellMock() {
    const auto& t = theme::current();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float cellW = 120.0f;
    const float cellH = 90.0f;
    const float gap = 10.0f;
    const char* names[] = { "IMG_20261129_101500.jpg",
                            "VID_20261128_2201.mp4",
                            "스크린샷 2026-11-27.png" };
    for (int i = 0; i < 3; ++i) {
        const ImVec2 p{ origin.x + i * (cellW + gap), origin.y };
        dl->AddRectFilled(p, ImVec2(p.x + cellW, p.y + cellH),
                           ui::KitColor(t.launcherCellFace), 8.0f);
        dl->AddRectFilled(ImVec2(p.x + 8.0f, p.y + 8.0f),
                           ImVec2(p.x + cellW - 8.0f, p.y + cellH - 8.0f),
                           ui::KitColor(t.selectionBg, 64), 6.0f);
        if (i == 1) {  // 영상 배지 · 크롬 토큰 파생(신규 리터럴 없음)
            const ImVec2 b{ p.x + cellW - 48.0f, p.y + cellH - 24.0f };
            dl->AddRectFilled(b, ImVec2(b.x + 40.0f, b.y + 17.0f),
                               ui::KitColor(t.chromeTitleBg, 200), 4.0f);
            dl->AddText(ImVec2(b.x + 5.0f, b.y + 1.0f),
                        ui::KitColor(t.chromeTitleText), "1:23");
        }
        dl->PushClipRect(ImVec2(p.x, p.y + cellH + 2.0f),
                         ImVec2(p.x + cellW, p.y + cellH + 20.0f), true);
        dl->AddText(font, 12.0f, ImVec2(p.x + 2.0f, p.y + cellH + 3.0f),
                    ui::KitColor(t.widgetText), names[i]);
        dl->PopClipRect();
    }
    ImGui::Dummy(ImVec2(3 * cellW + 2 * gap, cellH + 26.0f));
}

}  // namespace jk
