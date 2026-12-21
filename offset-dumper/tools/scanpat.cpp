#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <algorithm>

static std::vector<uint8_t> load_image(const char* path, uint64_t& base, std::vector<std::pair<uint32_t,uint32_t>>& secs) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    size_t fsz = (size_t)f.tellg(); f.seekg(0);
    std::vector<uint8_t> raw(fsz); f.read((char*)raw.data(), fsz);
    auto* dos = (IMAGE_DOS_HEADER*)raw.data();
    auto* nt = (IMAGE_NT_HEADERS64*)(raw.data() + dos->e_lfanew);
    base = nt->OptionalHeader.ImageBase;
    std::vector<uint8_t> img(nt->OptionalHeader.SizeOfImage, 0);
    size_t hdr = std::min<size_t>(nt->OptionalHeader.SizeOfHeaders, fsz);
    memcpy(img.data(), raw.data(), hdr);
    auto* sh = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        uint32_t rs = sh[i].SizeOfRawData, ra = sh[i].PointerToRawData, va = sh[i].VirtualAddress;
        if (ra < fsz && va + rs <= img.size()) memcpy(img.data() + va, raw.data() + ra, std::min<size_t>(rs, fsz - ra));
        secs.push_back({va, va + sh[i].Misc.VirtualSize});
    }
    return img;
}

int main(int argc, char** argv) {
    if (argc < 3) { printf("usage: scanpat <pe> <hex pattern with ??> [maxhits] [before] [after]\n"); return 1; }
    uint64_t base = 0; std::vector<std::pair<uint32_t,uint32_t>> secs;
    auto img = load_image(argv[1], base, secs);
    if (img.empty()) { printf("failed to load\n"); return 1; }
    std::string pat = argv[2]; std::vector<int> bytes; std::vector<bool> wild;
    for (size_t i = 0; i < pat.size();) {
        if (pat[i] == ' ' || pat[i] == '\t') { i++; continue; }
        if (pat[i] == '?') { bytes.push_back(0); wild.push_back(true); i += (i + 1 < pat.size() && pat[i+1]=='?') ? 2 : 1; }
        else { bytes.push_back((int)strtol(pat.substr(i,2).c_str(), nullptr, 16)); wild.push_back(false); i += 2; }
    }
    int maxhits = argc > 3 ? atoi(argv[3]) : 50;
    int before = argc > 4 ? atoi(argv[4]) : 16;
    int after = argc > 5 ? atoi(argv[5]) : 16;
    int hits = 0;
    size_t n = bytes.size();
    for (size_t i = 0; i + n <= img.size(); i++) {
        bool ok = true;
        for (size_t j = 0; j < n; j++) if (!wild[j] && img[i+j] != bytes[j]) { ok = false; break; }
        if (ok) {
            printf("hit RVA 0x%08llX : ", (unsigned long long)i);
            size_t s = i >= (size_t)before ? i - before : 0;
            size_t e = std::min(img.size(), i + n + after);
            for (size_t k = s; k < e; k++) { if (k == i) printf("| "); printf("%02X ", img[k]); }
            printf("\n");
            if (++hits >= maxhits) break;
            i += n - 1;
        }
    }
    printf("total hits shown: %d\n", hits);
    return 0;
}
