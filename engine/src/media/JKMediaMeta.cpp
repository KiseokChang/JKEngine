// jk::media 촬영시각 메타데이터 파서 구현 — 헤더 계약 참조.
//
// 시간 변환은 mktime(로컬 TZ)도 timegm/_mkgmtime(플랫폼 가용성)도 쓰지 않고
// Howard Hinnant의 civil-days 알고리즘으로 UTC 초를 직접 계산한다. EXIF
// 문자열 계약이 UTC이고, 셀프테스트는 Windows MinGW 한 플랫폼에서
// "1970:01:01 00:00:00" == 0을 단정한다 — TZ 환경변수에 결과가 흔들리면
// 정렬 계약이 깨진다.
//
// 세 파서 모두 fail-closed: 경계·형식 검사 중 하나라도 실패하면 false를
// 돌려주고 *out은 쓰지 않는다.

#include <media/JKMediaMeta.h>

#include <cstdio>
#include <cstring>

namespace jk::media {
namespace {

// --- 공용 바이트 읽기 -----------------------------------------------------
// TIFF는 II/MM 두 바이트 순서를 모두 허용하고, MP4는 항상 빅엔디언이다.

std::uint16_t ReadU16(const std::uint8_t* p, bool bigEndian) {
    if (bigEndian)
        return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
    return static_cast<std::uint16_t>((p[1] << 8) | p[0]);
}

std::uint32_t ReadU32(const std::uint8_t* p, bool bigEndian) {
    if (bigEndian)
        return (static_cast<std::uint32_t>(p[0]) << 24) |
               (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) |
               static_cast<std::uint32_t>(p[3]);
    return (static_cast<std::uint32_t>(p[3]) << 24) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           static_cast<std::uint32_t>(p[0]);
}

std::uint32_t ReadU32BE(const std::uint8_t* p) {
    return ReadU32(p, true);
}

std::uint64_t ReadU64BE(const std::uint8_t* p) {
    const std::uint64_t hi = ReadU32(p, true);
    const std::uint64_t lo = ReadU32(p + 4, true);
    return (hi << 32) | lo;
}

// --- EXIF 날짜 문자열 -----------------------------------------------------

// 1970-01-01 = 0인 UTC 일수. Hinnant civil_from_days의 역함수.
std::int64_t DaysFromCivil(int y, int m, int d) {
    y -= (m <= 2) ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy =
        static_cast<unsigned>((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

int DaysInMonth(int y, int m) {
    static const int kDays[12] = {31, 28, 31, 30, 31, 30,
                                  31, 31, 30, 31, 30, 31};
    if (m == 2) {
        const bool leap = (y % 4 == 0) && (y % 100 != 0 || y % 400 == 0);
        return leap ? 29 : 28;
    }
    return kDays[m - 1];
}

}  // namespace

bool ParseExifDateString(const char* s, std::int64_t* out) {
    if (s == nullptr || out == nullptr) return false;

    // EXIF 고정 배치: "YYYY:MM:DD HH:MM:SS" 19자. 뒤에는 공백 패딩만 허용한다.
    // sscanf에 먼저 맡기면 "%d"가 부호·공백을 삼켜 형식이 느슨해진다 — 구조
    // 검사를 앞세워 fail-closed로 만든다.
    std::size_t len = 0;
    while (s[len] != '\0') ++len;
    if (len < 19) return false;
    for (std::size_t i = 19; i < len; ++i) {
        if (s[i] != ' ' && s[i] != '\t') return false;
    }
    if (s[4] != ':' || s[7] != ':' || s[10] != ' ' || s[13] != ':' ||
        s[16] != ':')
        return false;
    for (std::size_t i = 0; i < 19; ++i) {
        if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16) continue;
        if (s[i] < '0' || s[i] > '9') return false;
    }

    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (std::sscanf(s, "%4d:%2d:%2d %2d:%2d:%2d", &y, &mo, &d, &h, &mi,
                    &se) != 6)
        return false;
    if (y < 0 || y > 9999) return false;
    if (mo < 1 || mo > 12) return false;
    if (d < 1 || d > DaysInMonth(y, mo)) return false;
    if (h < 0 || h > 23 || mi < 0 || mi > 59 || se < 0 || se > 59)
        return false;

    const std::int64_t days = DaysFromCivil(y, mo, d);
    *out = days * 86400 + static_cast<std::int64_t>(h) * 3600 +
           static_cast<std::int64_t>(mi) * 60 + se;
    return true;
}

namespace {

// IFD 하나에서 want 태그의 12바이트 엔트리 시작 포인터를 돌려준다. 엔트리
// 배열이 선언 개수만큼 파일 안에 없으면 손상으로 보고 nullptr. 태그 부재도
// nullptr(호출부는 둘 다 fail-closed).
const std::uint8_t* FindIfdEntry(const std::uint8_t* data, std::size_t n,
                                 std::uint32_t ifdOff, bool bigEndian,
                                 std::uint16_t want) {
    // 첫 IFD는 TIFF 헤더(8바이트) 뒤에 온다 — 그보다 앞을 가리키면 손상.
    if (ifdOff < 8 || ifdOff > n || n - ifdOff < 2) return nullptr;
    const std::uint16_t entries = ReadU16(data + ifdOff, bigEndian);
    // 개수를 신뢰하지 않는다: 12*entries가 남은 바이트를 넘으면 손상.
    if (entries > (n - ifdOff - 2) / 12) return nullptr;
    for (std::uint16_t i = 0; i < entries; ++i) {
        const std::uint8_t* e =
            data + ifdOff + 2 + static_cast<std::size_t>(i) * 12;
        if (ReadU16(e, bigEndian) == want) return e;
    }
    return nullptr;
}

}  // namespace

bool ParseExifDateTimeOriginal(const std::uint8_t* data, std::size_t n,
                               std::int64_t* out) {
    if (data == nullptr || out == nullptr || n < 8) return false;

    bool bigEndian = false;
    if (data[0] == 'I' && data[1] == 'I') {
        bigEndian = false;
    } else if (data[0] == 'M' && data[1] == 'M') {
        bigEndian = true;
    } else {
        return false;
    }
    if (ReadU16(data + 2, bigEndian) != 42) return false;
    const std::uint32_t ifd0 = ReadU32(data + 4, bigEndian);

    const std::uint8_t* entry = FindIfdEntry(data, n, ifd0, bigEndian, 0x9003);
    if (entry == nullptr) {
        // DateTimeOriginal은 보통 Exif SubIFD에 있다. IFD0의 tag 0x8769
        // (Exif IFD pointer, type LONG, count 1)를 한 단계만 따라간다 —
        // 순환 방지를 위해 깊이를 늘리지 않는다.
        const std::uint8_t* ptr = FindIfdEntry(data, n, ifd0, bigEndian, 0x8769);
        if (ptr == nullptr) return false;
        if (ReadU16(ptr + 2, bigEndian) != 4 ||
            ReadU32(ptr + 4, bigEndian) != 1)
            return false;
        const std::uint32_t sub = ReadU32(ptr + 8, bigEndian);
        entry = FindIfdEntry(data, n, sub, bigEndian, 0x9003);
        if (entry == nullptr) return false;
    }

    const std::uint16_t type = ReadU16(entry + 2, bigEndian);
    const std::uint32_t count = ReadU32(entry + 4, bigEndian);
    if (type != 2 || count < 2) return false;  // ASCII, 최소 1자 + NUL

    const std::uint8_t* str = nullptr;
    if (count <= 4) {
        str = entry + 8;  // 4바이트 이하 값은 엔트리 안에 인라인
    } else {
        const std::uint32_t off = ReadU32(entry + 8, bigEndian);
        if (off > n || count > n - off) return false;
        str = data + off;
    }
    // count 안에서 NUL 종료를 확인한다 — 다음 IFD 바이트를 문자열로 읽지 않게.
    if (std::memchr(str, 0, count) == nullptr) return false;
    return ParseExifDateString(reinterpret_cast<const char*>(str), out);
}

bool ParseExifOrientation(const std::uint8_t* data, std::size_t n,
                          std::uint8_t* out) {
    if (data == nullptr || out == nullptr || n < 8) return false;

    bool bigEndian = false;
    if (data[0] == 'I' && data[1] == 'I') {
        bigEndian = false;
    } else if (data[0] == 'M' && data[1] == 'M') {
        bigEndian = true;
    } else {
        return false;
    }
    if (ReadU16(data + 2, bigEndian) != 42) return false;
    const std::uint32_t ifd0 = ReadU32(data + 4, bigEndian);

    const std::uint8_t* entry =
        FindIfdEntry(data, n, ifd0, bigEndian, 0x0112);
    if (entry == nullptr) {
        // Orientation은 표준상 IFD0에 있지만, 일부 작성기는 Exif SubIFD에
        // 둔다 — 날짜 파서와 같은 한 단계 폴백(순환 방지로 깊이 고정).
        const std::uint8_t* ptr = FindIfdEntry(data, n, ifd0, bigEndian, 0x8769);
        if (ptr == nullptr) return false;
        if (ReadU16(ptr + 2, bigEndian) != 4 ||
            ReadU32(ptr + 4, bigEndian) != 1)
            return false;
        entry = FindIfdEntry(data, n, ReadU32(ptr + 8, bigEndian), bigEndian,
                             0x0112);
        if (entry == nullptr) return false;
    }

    // SHORT(3), count 1 — 2바이트 값은 엔트리 안(오프셋 +8)에 인라인.
    if (ReadU16(entry + 2, bigEndian) != 3) return false;
    if (ReadU32(entry + 4, bigEndian) != 1) return false;
    const std::uint16_t value = ReadU16(entry + 8, bigEndian);
    if (value < 1 || value > 8) return false;
    *out = static_cast<std::uint8_t>(value);
    return true;
}

namespace {

bool BoxTypeIs(const std::uint8_t* p, const char* lit) {
    return p[0] == static_cast<std::uint8_t>(lit[0]) &&
           p[1] == static_cast<std::uint8_t>(lit[1]) &&
           p[2] == static_cast<std::uint8_t>(lit[2]) &&
           p[3] == static_cast<std::uint8_t>(lit[3]);
}

// mvhd에서 뽑은 표시 메타. creation = 1904 epoch 초(원값), timescale/dutation
// = 길이 계산 입력. found=false면 mvhd 부재.
struct MvhdInfo {
    bool found = false;
    std::uint64_t creation = 0;
    std::uint32_t timescale = 0;
    std::uint64_t duration = 0;
};

// [begin,end) 구간의 상자를 순회한다. mvhd를 찾으면 out을 채우고 true.
// 컨테이너(moov/trak/mdia)는 재귀. 손상(크기 8 미만·구간 초과·자투리
// 바이트)은 false — fail-closed.
bool WalkMp4Boxes(const std::uint8_t* data, std::size_t begin,
                  std::size_t end, int depth, MvhdInfo* out) {
    if (depth > 8) return false;
    std::size_t pos = begin;
    while (pos < end) {
        if (end - pos < 8) return false;
        std::uint64_t size = ReadU32BE(data + pos);
        const std::uint8_t* type = data + pos + 4;
        std::size_t header = 8;
        if (size == 1) {  // largesize: type 뒤 8바이트 64비트 크기
            if (end - pos < 16) return false;
            size = ReadU64BE(data + pos + 8);
            header = 16;
        } else if (size == 0) {  // 부모 구간 끝까지
            size = end - pos;
        }
        if (size < header || size > end - pos) return false;

        if (BoxTypeIs(type, "mvhd")) {
            const std::uint8_t* p = data + pos + header;
            const std::size_t payload = static_cast<std::size_t>(size) - header;
            if (payload < 4) return false;
            const std::uint8_t version = p[0];
            // creation_time만 필요하면 짧은 mvhd도 유효하다(구 셀프테스트의
            // 8바이트 payload). timescale/duration은 그 필드가 실제로 있을
            // 때만 읽는다 — duration 파서는 timescale==0을 실패로 본다.
            if (version == 0) {
                // version/flags(4) + creation(4) + modification(4) +
                // timescale(4) + duration(4)
                if (payload < 8) return false;
                out->creation = ReadU32BE(p + 4);
                if (payload >= 20) {
                    out->timescale = ReadU32BE(p + 12);
                    out->duration = ReadU32BE(p + 16);
                }
            } else if (version == 1) {
                // version/flags(4) + creation(8) + modification(8) +
                // timescale(4) + duration(8)
                if (payload < 12) return false;
                out->creation = ReadU64BE(p + 4);
                if (payload >= 32) {
                    out->timescale = ReadU32BE(p + 20);
                    out->duration = ReadU64BE(p + 24);
                }
            } else {
                return false;
            }
            out->found = true;
            return true;
        }
        if (BoxTypeIs(type, "moov") || BoxTypeIs(type, "trak") ||
            BoxTypeIs(type, "mdia")) {
            if (!WalkMp4Boxes(data, pos + header, pos + size, depth + 1, out))
                return false;
            if (out->found) return true;
        }
        pos += static_cast<std::size_t>(size);
    }
    return true;
}

}  // namespace

bool ParseMp4CreationTime(const std::uint8_t* data, std::size_t n,
                          std::int64_t* out) {
    if (data == nullptr || out == nullptr || n < 8) return false;
    MvhdInfo info;
    if (!WalkMp4Boxes(data, 0, n, 0, &info)) return false;
    if (!info.found) return false;
    // 1904-01-01 → 1970-01-01 차이. int64 표현을 넘는 값은 손상으로 본다.
    constexpr std::uint64_t kUnixFrom1904 = 2082844800ULL;
    if (info.creation > static_cast<std::uint64_t>(INT64_MAX)) return false;
    *out = static_cast<std::int64_t>(info.creation) -
           static_cast<std::int64_t>(kUnixFrom1904);
    return true;
}

bool ParseMp4DurationMs(const std::uint8_t* data, std::size_t n,
                        std::int64_t* out) {
    if (data == nullptr || out == nullptr || n < 8) return false;
    MvhdInfo info;
    if (!WalkMp4Boxes(data, 0, n, 0, &info)) return false;
    if (!info.found || info.timescale == 0) return false;
    // duration * 1000 오버플로 가드. timescale로 나눈 ms가 int64를 넘으면
    // 손상으로 본다(항목 필드는 int32 — 아래에서 포화).
    if (info.duration > UINT64_MAX / 1000ULL) return false;
    const std::uint64_t ms =
        (info.duration * 1000ULL) / static_cast<std::uint64_t>(info.timescale);
    if (ms > static_cast<std::uint64_t>(INT64_MAX)) return false;
    *out = static_cast<std::int64_t>(ms);
    return true;
}

bool ParsePngDimensions(const std::uint8_t* data, std::size_t n,
                        std::int32_t* width, std::int32_t* height) {
    if (data == nullptr || width == nullptr || height == nullptr || n < 24)
        return false;
    static const std::uint8_t kSig[8] = {0x89, 'P', 'N', 'G',
                                         '\r', '\n', 0x1A, '\n'};
    if (std::memcmp(data, kSig, sizeof kSig) != 0) return false;
    // 첫 청크는 길이 13의 IHDR이어야 한다(스펙 고정).
    if (!(data[8] == 0 && data[9] == 0 && data[10] == 0 && data[11] == 13))
        return false;
    if (!(data[12] == 'I' && data[13] == 'H' && data[14] == 'D' &&
          data[15] == 'R'))
        return false;
    const std::uint32_t w = ReadU32BE(data + 16);
    const std::uint32_t h = ReadU32BE(data + 20);
    if (w == 0 || h == 0 || w > static_cast<std::uint32_t>(INT32_MAX) ||
        h > static_cast<std::uint32_t>(INT32_MAX))
        return false;
    *width = static_cast<std::int32_t>(w);
    *height = static_cast<std::int32_t>(h);
    return true;
}

bool ParseJpegDimensions(const std::uint8_t* data, std::size_t n,
                         std::int32_t* width, std::int32_t* height) {
    if (data == nullptr || width == nullptr || height == nullptr || n < 4)
        return false;
    if (data[0] != 0xFF || data[1] != 0xD8) return false;
    std::size_t pos = 2;
    while (pos < n) {
        if (data[pos] != 0xFF) return false;  // 마커 정렬 깨짐 = 손상
        std::size_t markerPos = pos;
        while (markerPos + 1 < n && data[markerPos + 1] == 0xFF) ++markerPos;
        if (markerPos + 1 >= n) return false;
        const std::uint8_t marker = data[markerPos + 1];
        // 길이 없는 스탠드얼론 마커.
        if (marker == 0xD8 || marker == 0x01 ||
            (marker >= 0xD0 && marker <= 0xD7)) {
            pos = markerPos + 2;
            continue;
        }
        // SOS(0xDA) 전에 프레임 헤더가 없으면 크기를 알 수 없다.
        if (marker == 0xD9 || marker == 0xDA) return false;
        if (markerPos + 4 > n) return false;
        const std::size_t segLen =
            (static_cast<std::size_t>(data[markerPos + 2]) << 8) |
            data[markerPos + 3];
        if (segLen < 2 || markerPos + 2 + segLen > n) return false;
        // SOF0..SOF15 중 DHT(0xC4)/JPG(0xC8)/DAC(0xCC)는 프레임 헤더가 아니다.
        const bool isSof = marker >= 0xC0 && marker <= 0xCF &&
                           marker != 0xC4 && marker != 0xC8 &&
                           marker != 0xCC;
        if (isSof) {
            // payload = length(2) + precision(1) + height(2) + width(2) + ...
            if (segLen < 7) return false;
            const std::uint32_t h =
                (static_cast<std::uint32_t>(data[markerPos + 5]) << 8) |
                data[markerPos + 6];
            const std::uint32_t w =
                (static_cast<std::uint32_t>(data[markerPos + 7]) << 8) |
                data[markerPos + 8];
            if (w == 0 || h == 0 || w > static_cast<std::uint32_t>(INT32_MAX) ||
                h > static_cast<std::uint32_t>(INT32_MAX))
                return false;
            *width = static_cast<std::int32_t>(w);
            *height = static_cast<std::int32_t>(h);
            return true;
        }
        pos = markerPos + 2 + segLen;
    }
    return false;
}

}  // namespace jk::media
