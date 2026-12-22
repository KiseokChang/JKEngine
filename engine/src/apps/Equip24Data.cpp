// Equip24Data.cpp — 2.4G 장비 데이터 매니저 (레거시 UI에서 분리).
#include <apps/Equip24App.h>

#include <apps/AppUtil.h>

#include <fstream>

namespace jk {

// ---------------------------------------------------------------------------
// Equip24DataManager (원본 EQ24DMAN.CPP)
// ---------------------------------------------------------------------------
void Equip24DataManager::Load() {
    names.clear();
    kinds.clear();
    std::ifstream in(fileName);
    if (!in) {
        return;  // 첫 실행: 빈 데이터로 시작
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }
        std::vector<std::string> f = apputil::Split(line);
        if (f[0] == "N" && f.size() >= 5) {
            Name24 n;
            n.division = f[1];
            n.attached = f[2];
            n.name = f[3];
            n.number = f[4];
            names.push_back(n);
        } else if (f[0] == "K" && f.size() >= 9) {
            Kind24 k;
            k.name = f[1];
            k.number = f[2];
            k.inUse = (f[3] == "1");
            k.a = apputil::ParseInt(f[4]);
            k.b = apputil::ParseInt(f[5]);
            k.c = apputil::ParseInt(f[6]);
            k.date = f[7];
            k.nameIndex = apputil::ParseInt(f[8], -1);
            kinds.push_back(k);
        }
    }
}

void Equip24DataManager::Save() const {
    std::ofstream out(fileName);
    for (const Name24& n : names) {
        out << "N|" << n.division << "|" << n.attached << "|"
            << n.name << "|" << n.number << "\n";
    }
    for (const Kind24& k : kinds) {
        out << "K|" << k.name << "|" << k.number << "|"
            << (k.inUse ? "1" : "0") << "|" << k.a << "|" << k.b << "|"
            << k.c << "|" << k.date << "|" << k.nameIndex << "\n";
    }
}

int Equip24DataManager::FindNameIndexByNumber(const std::string& number) const {
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].number == number) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int Equip24DataManager::AddRecord(const Name24& name, const Kind24& kind) {
    int nameIndex = FindNameIndexByNumber(name.number);
    if (nameIndex < 0) {
        names.push_back(name);
        nameIndex = static_cast<int>(names.size()) - 1;
    }
    Kind24 k = kind;
    k.nameIndex = nameIndex;
    kinds.push_back(k);
    return static_cast<int>(kinds.size()) - 1;
}

void Equip24DataManager::UpdateKind(size_t kindIndex, const Kind24& kind) {
    if (kindIndex >= kinds.size()) {
        return;
    }
    Kind24 k = kind;
    k.nameIndex = kinds[kindIndex].nameIndex;
    kinds[kindIndex] = k;
}

void Equip24DataManager::DeleteKind(size_t kindIndex) {
    if (kindIndex < kinds.size()) {
        kinds.erase(kinds.begin() + static_cast<long>(kindIndex));
    }
}

void Equip24DataManager::DeleteName(size_t nameIndex) {
    if (nameIndex >= names.size()) {
        return;
    }
    std::vector<Kind24> keep;
    for (const Kind24& k : kinds) {
        if (k.nameIndex != static_cast<int>(nameIndex)) {
            keep.push_back(k);
        }
    }
    kinds.swap(keep);
    names.erase(names.begin() + static_cast<long>(nameIndex));
    for (Kind24& k : kinds) {
        if (k.nameIndex > static_cast<int>(nameIndex)) {
            --k.nameIndex;
        }
    }
}

void Equip24DataManager::CountTotals(int& totalKinds, int& totalA,
                                     int& totalB, int& totalC) const {
    totalKinds = static_cast<int>(kinds.size());
    totalA = totalB = totalC = 0;
    for (const Kind24& k : kinds) {
        totalA += k.a;
        totalB += k.b;
        totalC += k.c;
    }
}

}  // namespace jk
