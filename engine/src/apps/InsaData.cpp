// InsaData.cpp — 인사 데이터 매니저 (레거시 UI에서 분리).
#include <apps/InsaApp.h>

#include <apps/AppUtil.h>

#include <fstream>
#include <string>

namespace jk {

namespace {
std::string ToLower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}
}  // namespace

// ---------------------------------------------------------------------------
// PersonManager (원본 PERSNMAN.CPP)
// ---------------------------------------------------------------------------
void PersonManager::Load() {
    persons.clear();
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
        if (f[0] == "P" && f.size() >= 8) {
            PersonRec p;
            p.name = f[1];
            p.rank = f[2];
            p.serial = f[3];
            p.unit = f[4];
            p.birth = f[5];
            p.enlist = f[6];
            p.specialty = f[7];
            persons.push_back(p);
        }
    }
}

void PersonManager::Save() const {
    std::ofstream out(fileName);
    for (const PersonRec& p : persons) {
        out << "P|" << p.name << "|" << p.rank << "|" << p.serial << "|"
            << p.unit << "|" << p.birth << "|" << p.enlist << "|"
            << p.specialty << "\n";
    }
}

int PersonManager::FindIndexByName(const std::string& name) const {
    const std::string key = ToLower(name);
    for (size_t i = 0; i < persons.size(); ++i) {
        if (ToLower(persons[i].name).find(key) != std::string::npos) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int PersonManager::FindIndexBySerial(const std::string& serial) const {
    for (size_t i = 0; i < persons.size(); ++i) {
        if (persons[i].serial == serial) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void PersonManager::AddRecord(const PersonRec& rec) {
    persons.push_back(rec);
}

void PersonManager::UpdateRecord(size_t index, const PersonRec& rec) {
    if (index < persons.size()) {
        persons[index] = rec;
    }
}

void PersonManager::DeleteRecord(size_t index) {
    if (index < persons.size()) {
        persons.erase(persons.begin() + static_cast<long>(index));
    }
}

void PersonManager::RankCounts(int& officers, int& ncos, int& enlisted) const {
    officers = ncos = enlisted = 0;
    for (const PersonRec& p : persons) {
        if (p.rank == "Officer") {
            ++officers;
        } else if (p.rank == "NCO") {
            ++ncos;
        } else {
            ++enlisted;
        }
    }
}

}  // namespace jk
