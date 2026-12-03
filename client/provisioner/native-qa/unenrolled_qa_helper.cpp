// Standalone QA endpoint for an unenrolled host. It has no enrollment or staging backend.
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include "motchi/startup_pipe_v2.h"

namespace {
using Byte = std::uint8_t;
template<class T>
T little(const Byte* bytes) {
    T value{};
    std::memcpy(&value, bytes, sizeof(value)); // Windows x64 is little endian.
    return value;
}

bool transfer(HANDLE pipe, std::span<Byte> bytes, bool writing) {
    while (!bytes.empty()) {
        DWORD done{};
        const DWORD size = static_cast<DWORD>(bytes.size());
        const BOOL ok = writing ? WriteFile(pipe, bytes.data(), size, &done, nullptr)
                                : ReadFile(pipe, bytes.data(), size, &done, nullptr);
        if (!ok || done == 0 || done > size) return false;
        bytes = bytes.subspan(done);
    }
    return true;
}

using Header = std::array<Byte, MOTCHI_SP_V2_HEADER_SIZE>;
Header header(std::uint16_t type, Byte sequence, Byte generation, Byte size) {
    return {'M','T','S','P', MOTCHI_SP_V2_MAJOR, MOTCHI_SP_V2_MINOR,
            static_cast<Byte>(type), static_cast<Byte>(type >> 8), 0,0,0,0,
            sequence,0,0,0, generation,0,0,0, size,0,0,0};
}

bool pair(HANDLE in, HANDLE out) {
    std::array<Byte,68> ack{};
    if (!transfer(in, std::span(ack).first<60>(), false)) return false;
    const auto start = little<ULONGLONG>(&ack[8]);
    const auto deadline = little<ULONGLONG>(&ack[16]);
    const auto now = GetTickCount64();
    if (std::memcmp(ack.data(), "MTSC", 4) || little<WORD>(&ack[4]) != 1 ||
        little<WORD>(&ack[6]) != 60 || !start || deadline <= start ||
        deadline-start > 120000 || now < start || now >= deadline ||
        !little<ULONGLONG>(&ack[24]) || !little<DWORD>(&ack[32]) ||
        little<DWORD>(&ack[36]) != 1 || little<DWORD>(&ack[56]) ||
        std::all_of(ack.begin()+40, ack.begin()+56, [](Byte b){return b == 0;})) return false;
    std::memcpy(ack.data(), "MTHA", 4);
    ack[6] = static_cast<Byte>(ack.size());
    const DWORD pid = GetCurrentProcessId();
    std::memcpy(&ack[56], &pid, sizeof(pid));
    const bool sent = transfer(out, ack, true);
    SecureZeroMemory(ack.data(), ack.size());
    return sent;
}

bool serve(HANDLE in, HANDLE out) {
    Header frame{};
    std::array<Byte,4> payload{};
    if (!pair(in,out) || !transfer(in,frame,false) ||
        frame != header(MOTCHI_SP_V2_HELLO,1,0,4) ||
        !transfer(in,payload,false) || payload != std::array<Byte,4>{}) return false;
    frame = header(MOTCHI_SP_V2_HELLO_ACK,1,0,8);
    std::array<Byte,8> caps{};
    if (!transfer(out,frame,true) || !transfer(out,caps,true) || !transfer(in,frame,false)) return false;
    if (frame == header(MOTCHI_SP_V2_SHUTDOWN,2,0,0)) return true;
    if (frame != header(MOTCHI_SP_V2_DEVICE_AUTH,2,1,4) || !transfer(in,payload,false)) return false;
    if ((payload[0] != 1 && payload[0] != 2) || payload[1] > 1 ||
        (payload[0] == 2 && payload[1]) || payload[2] || payload[3]) return false;
    frame = header(MOTCHI_SP_V2_ERROR,2,1,MOTCHI_SP_V2_PAYLOAD_ERROR);
    constexpr WORD unavailable = 602;
    std::array<Byte,MOTCHI_SP_V2_PAYLOAD_ERROR> error{static_cast<Byte>(unavailable & 255),
        static_cast<Byte>(unavailable >> 8),1,2};
    return transfer(out,frame,true) && transfer(out,error,true);
}
} // namespace

int main() {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    return GetFileType(in) == FILE_TYPE_PIPE && GetFileType(out) == FILE_TYPE_PIPE && serve(in,out) ? 0 : 1;
}
