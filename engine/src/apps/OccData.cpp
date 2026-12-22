// OccData.cpp — OCC 목표/유닛/사격 데이터 매니저 (레거시 UI에서 분리).
#include <apps/OccUI.h>

#include <apps/AppUtil.h>

#include <fstream>

namespace jk {

// ---------------------------------------------------------------------------
// OccDataManager (원본 POSDTMAN.CPP)
// ---------------------------------------------------------------------------
void OccDataManager::Load() {
    targets.clear();
    std::ifstream in(fileName);
    if (!in) {
        return;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }
        std::vector<std::string> f = apputil::Split(line);
        if (f[0] == "T" && f.size() >= 5) {
            OccTarget t;
            t.name = f[1];
            t.type = f[2];
            t.x = apputil::ParseInt(f[3]);
            t.y = apputil::ParseInt(f[4]);
            targets.push_back(t);
        }
    }
}

void OccDataManager::Save() const {
    std::ofstream out(fileName);
    for (const OccTarget& t : targets) {
        out << "T|" << t.name << "|" << t.type << "|" << t.x << "|" << t.y << "\n";
    }
}

int OccDataManager::AddRecord(const OccTarget& rec) {
    targets.push_back(rec);
    return static_cast<int>(targets.size()) - 1;
}

void OccDataManager::UpdateRecord(size_t index, const OccTarget& rec) {
    if (index < targets.size()) {
        targets[index] = rec;
    }
}

void OccDataManager::DeleteRecord(size_t index) {
    if (index < targets.size()) {
        targets.erase(targets.begin() + static_cast<long>(index));
    }
}

// ---------------------------------------------------------------------------
// OccUnitManager / OccFireManager (Phase 2 persistence)
// Format: pipe-delimited text lines with a leading record tag.
//   OCCUNIT.DAT: U|name|type|status|ammo|x|y
//   OCCFIRE.DAT: F|unitName|targetName|targetType|fireType|time
// ---------------------------------------------------------------------------
void OccUnitManager::Load() {
    units.clear();
    std::ifstream in(fileName);
    if (!in) {
        return;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }
        std::vector<std::string> f = apputil::Split(line);
        if (f[0] == "U" && f.size() >= 7) {
            OccUnit u;
            u.name = f[1];
            u.type = f[2];
            u.status = apputil::ParseInt(f[3]);
            u.ammo = apputil::ParseInt(f[4]);
            u.x = apputil::ParseInt(f[5]);
            u.y = apputil::ParseInt(f[6]);
            units.push_back(u);
        }
    }
}

void OccUnitManager::Save() const {
    std::ofstream out(fileName);
    for (const OccUnit& u : units) {
        out << "U|" << u.name << "|" << u.type << "|" << u.status << "|"
            << u.ammo << "|" << u.x << "|" << u.y << "\n";
    }
}

int OccUnitManager::AddUnit(const OccUnit& unit) {
    units.push_back(unit);
    return static_cast<int>(units.size()) - 1;
}

void OccUnitManager::UpdateUnit(size_t index, const OccUnit& unit) {
    if (index < units.size()) {
        units[index] = unit;
    }
}

void OccUnitManager::DeleteUnit(size_t index) {
    if (index < units.size()) {
        units.erase(units.begin() + static_cast<long>(index));
    }
}

void OccFireManager::Load() {
    orders.clear();
    std::ifstream in(fileName);
    if (!in) {
        return;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) {
            continue;
        }
        std::vector<std::string> f = apputil::Split(line);
        if (f[0] == "F" && f.size() >= 6) {
            OccFireOrder o;
            o.unitName = f[1];
            o.targetName = f[2];
            o.targetType = apputil::ParseInt(f[3]);
            o.fireType = apputil::ParseInt(f[4]);
            o.time = apputil::ParseInt(f[5]);
            orders.push_back(o);
        }
    }
}

void OccFireManager::Save() const {
    std::ofstream out(fileName);
    for (const OccFireOrder& o : orders) {
        out << "F|" << o.unitName << "|" << o.targetName << "|" << o.targetType
            << "|" << o.fireType << "|" << o.time << "\n";
    }
}

int OccFireManager::AddOrder(const OccFireOrder& order) {
    orders.push_back(order);
    return static_cast<int>(orders.size()) - 1;
}

void OccFireManager::UpdateOrder(size_t index, const OccFireOrder& order) {
    if (index < orders.size()) {
        orders[index] = order;
    }
}

void OccFireManager::DeleteOrder(size_t index) {
    if (index < orders.size()) {
        orders.erase(orders.begin() + static_cast<long>(index));
    }
}

}  // namespace jk
