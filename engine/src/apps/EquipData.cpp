// EquipData.cpp — 장비 재고 데이터 매니저 (레거시 UI에서 분리).
#include <apps/EquipApp.h>

#include <apps/AppUtil.h>

#include <fstream>

namespace jk {

namespace {
constexpr size_t kUnitCount = 4;
}  // namespace

// ---------------------------------------------------------------------------
// BombManager (원본 BOMBMAN.CPP)
// ---------------------------------------------------------------------------
void BombManager::Load() {
    stocks.clear();
    std::ifstream in(fileName);
    if (!in) {
        return;  // 첫 실행: 빈 데이터
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }
        std::vector<std::string> f = apputil::Split(line);
        if (f[0] == "B" && f.size() >= 6) {
            BombStock s;
            s.text = f[1];
            for (size_t i = 0; i < kUnitCount && i + 2 < f.size(); ++i) {
                s.counts[i] = apputil::ParseInt(f[i + 2]);
            }
            stocks.push_back(s);
        }
    }
}

void BombManager::Save() const {
    std::ofstream out(fileName);
    for (const BombStock& s : stocks) {
        out << "B|" << s.text;
        for (int i = 0; i < 4; ++i) {
            out << "|" << s.counts[i];
        }
        out << "\n";
    }
}

int BombManager::FindIndexByText(const std::string& text) const {
    for (size_t i = 0; i < stocks.size(); ++i) {
        if (stocks[i].text == text) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void BombManager::AddRecord(const BombStock& rec) {
    stocks.push_back(rec);
}

void BombManager::UpdateRecord(size_t index, const BombStock& rec) {
    if (index < stocks.size()) {
        stocks[index] = rec;
    }
}

void BombManager::DeleteRecord(size_t index) {
    if (index < stocks.size()) {
        stocks.erase(stocks.begin() + static_cast<long>(index));
    }
}

void BombManager::UnitTotals(int out[4]) const {
    for (int i = 0; i < 4; ++i) {
        out[i] = 0;
    }
    for (const BombStock& s : stocks) {
        for (int i = 0; i < 4; ++i) {
            out[i] += s.counts[i];
        }
    }
}

}  // namespace jk
