#include "process_info.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <unistd.h>

using namespace process_info;

int main() {
    // 1. /proc/<pid>/stat starttime parsing (handles spaces/parens in comm)
    {
        const std::string_view line =
            "12345 (foo (bar) baz) S 1 12345 12345 0 -1 4194304 100 0 0 0 10 5 0 0 20 0 4 0 987654321 1024 10";
        const auto st = parse_proc_stat_starttime(line);
        assert(st.has_value());
        assert(*st == 987654321ULL);
        assert(!parse_proc_stat_starttime("broken").has_value());
    }

    // 2. ELF x86_64 and x86 detection
    {
        std::array<uint8_t, 64> elf64{};
        elf64[0] = 0x7F; elf64[1] = 'E'; elf64[2] = 'L'; elf64[3] = 'F';
        elf64[4] = 2; elf64[5] = 1;
        elf64[18] = 0x3E; elf64[19] = 0x00;
        assert(detect_binary_arch_from_bytes(elf64) == "x86_64");

        std::array<uint8_t, 64> elf32{};
        elf32[0] = 0x7F; elf32[1] = 'E'; elf32[2] = 'L'; elf32[3] = 'F';
        elf32[4] = 1; elf32[5] = 1;
        elf32[18] = 0x03; elf32[19] = 0x00;
        assert(detect_binary_arch_from_bytes(elf32) == "x86");
    }

    // 3. PE32+ (x86_64) and PE32 (x86) detection
    {
        std::array<uint8_t, 128> pe64{};
        pe64[0] = 'M'; pe64[1] = 'Z';
        pe64[0x3C] = 0x40;
        pe64[0x40] = 'P'; pe64[0x41] = 'E';
        pe64[0x44] = 0x64; pe64[0x45] = 0x86;
        assert(detect_binary_arch_from_bytes(pe64) == "x86_64");

        std::array<uint8_t, 128> pe32{};
        pe32[0] = 'M'; pe32[1] = 'Z';
        pe32[0x3C] = 0x40;
        pe32[0x40] = 'P'; pe32[0x41] = 'E';
        pe32[0x44] = 0x4C; pe32[0x45] = 0x01;
        assert(detect_binary_arch_from_bytes(pe32) == "x86");
    }

    // 4. OS release, CPU model, Proton version, WineSync classification
    {
        assert(parse_os_release_pretty_name("NAME=\"CachyOS\"\nPRETTY_NAME=\"CachyOS Linux\"\n") == "CachyOS Linux");
        assert(clean_cpu_model_name("Intel(R) Core(TM) i5-6500 CPU @ 3.20GHz") == "Intel Core i5-6500 CPU @ 3.20GHz");
        assert(parse_proton_version_text("1730000000 proton-experimental-9.0\n") == "Proton experimental-9.0");
        assert(parse_proton_version_text("1730000000 GE-Proton9-20\n") == "Proton GE-Proton9-20");
        assert(classify_winesync_link("/dev/ntsync") == "NTsync");
        assert(classify_winesync_link("anon_inode:[esync]") == "Esync");
        assert(!classify_winesync_link("socket:[12345]").has_value());
    }

    // 5. Live non-Wine process query (self PID): WINESYNC=NONE, WINE_VERSION=nullopt, zero forks
    {
        ProcessInfoProvider provider;
        const pid_t self = getpid();
        assert(provider.get("KERNEL", self).value.has_value());
        assert(provider.get("CPU_NAME", self).value.has_value());
        const auto exe = provider.get("CLIENT_EXE", self);
        assert(exe.handled && exe.value.has_value());
        const auto arch = provider.get("ARCH", self);
        assert(arch.handled && arch.value == "x86_64");
        const auto wv = provider.get("WINE_VERSION", self);
        assert(wv.handled && !wv.value.has_value());
        const auto ws = provider.get("WINESYNC", self);
        assert(ws.handled && ws.value == "NONE");
        const auto gm = provider.get("GAMEMODE", self);
        assert(gm.handled && (gm.value == "ON" || gm.value == "OFF"));
        const auto media = provider.get("MEDIA_TITLE", self);
        assert(!media.handled);
        provider.prune_clients({});
    }
    return 0;
}
