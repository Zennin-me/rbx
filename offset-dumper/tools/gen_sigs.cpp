#define NOMINMAX
#include <windows.h>
#include <capstone/capstone.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>

struct Sec { std::string name; uint32_t va, vs, ra, rs; };

static double entropy(const uint8_t* p, size_t n) {
    int cnt[256]{}; for (size_t i = 0; i < n; i++) cnt[p[i]]++;
    double e = 0; for (int i = 0; i < 256; i++) if (cnt[i]) { double q = (double)cnt[i] / n; e -= q * std::log2(q); } return e;
}

int main(int argc, char** argv) {
    if (argc < 3) { printf("usage: gen_sigs <decrypted_flat_pe> <targets.tsv> [out_cpp]\n"); return 1; }
    std::ifstream f(argv[1], std::ios::binary | std::ios::ate);
    if (!f) { printf("cannot open image\n"); return 1; }
    size_t sz = (size_t)f.tellg(); f.seekg(0); std::vector<uint8_t> img(sz); f.read((char*)img.data(), sz);
    auto* dos = (IMAGE_DOS_HEADER*)img.data(); auto* nt = (IMAGE_NT_HEADERS64*)(img.data() + dos->e_lfanew);
    std::vector<Sec> secs; auto* sh = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) { char n[9]{}; memcpy(n, sh[i].Name, 8); secs.push_back({n, sh[i].VirtualAddress, sh[i].Misc.VirtualSize, sh[i].PointerToRawData, sh[i].SizeOfRawData}); }
    auto text = secs[0]; for (auto& s : secs) if (s.name == ".text") text = s;
    uint64_t image_base = nt->OptionalHeader.ImageBase;
    auto map_rva = [&](uint64_t r) -> uint64_t { if (r < nt->OptionalHeader.SizeOfHeaders) return r; for (auto& s : secs) if (r >= s.va && r < (uint64_t)s.va + std::max(s.vs, s.rs)) return s.ra + (r - s.va); return UINT64_MAX; };

    csh h; cs_open(CS_ARCH_X86, CS_MODE_64, &h); cs_option(h, CS_OPT_DETAIL, CS_OPT_ON);
    std::ifstream tf(argv[2]); std::string line; bool first = true;
    std::ofstream out; if (argc > 3) out.open(argv[3]);
    int count = 0;
    while (std::getline(tf, line)) {
        if (line.empty()) continue;
        std::istringstream iss(line); std::string ns, name, rvah;
        if (!(iss >> ns >> name >> rvah)) continue;
        if (ns == "ns") continue;
        uint64_t rva = strtoull(rvah.c_str(), nullptr, 16);
        uint64_t off = map_rva(rva);
        if (off == UINT64_MAX || off >= img.size()) { printf("MISS %s.%s 0x%llX oob\n", ns.c_str(), name.c_str(), (unsigned long long)rva); continue; }
        uint64_t page_off = map_rva(rva & ~0xFFFULL);
        if (page_off != UINT64_MAX && page_off + 0x1000 <= img.size()) {
            double e = entropy(img.data() + page_off, 0x1000);
            if (e > 7.2) { printf("SKIP %s.%s 0x%llX encrypted(ent=%.2f)\n", ns.c_str(), name.c_str(), (unsigned long long)rva, e); continue; }
        }
        cs_insn* insn = nullptr;
        size_t n = cs_disasm(h, img.data() + off, std::min<size_t>(0x200, text.va + text.vs - rva), rva, 80, &insn);
        if (!n) { printf("SKIP %s.%s 0x%llX nodisasm\n", ns.c_str(), name.c_str(), (unsigned long long)rva); continue; }
        std::vector<int> pat; // -1 = wildcard
        std::vector<size_t> boundaries;
        for (size_t i = 0; i < n; i++) {
            const auto& in = insn[i];
            std::vector<bool> wild(in.size, false);
            if (in.detail) {
                const auto& enc = in.detail->x86.encoding;
                // wildcard RIP-relative displacements
                bool has_rip = false;
                for (int k = 0; k < in.detail->x86.op_count; k++) {
                    auto& op = in.detail->x86.operands[k];
                    if (op.type == X86_OP_MEM && op.mem.base == X86_REG_RIP) has_rip = true;
                }
                if (has_rip && enc.disp_size > 0) for (int b = 0; b < enc.disp_size; b++) if (enc.disp_offset + b < in.size) wild[enc.disp_offset + b] = true;
                // wildcard relative branch/call immediates and large immediates
                std::string mn = in.mnemonic;
                bool is_rel = (mn[0] == 'j' || mn == "call");
                if (enc.imm_size >= 4) {
                    for (int b = 0; b < enc.imm_size; b++) if (enc.imm_offset + b < in.size) wild[enc.imm_offset + b] = true;
                }
                (void)is_rel;
            }
            for (int b = 0; b < in.size; b++) pat.push_back(wild[b] ? -1 : (int)in.bytes[b]);
            boundaries.push_back(pat.size());
            if (pat.size() >= 200) break;
        }
        cs_free(insn, n);
        // find shortest boundary-valid pattern with unique match (min 12 bytes)
        auto scan_count = [&](const std::vector<int>& p, std::vector<uint32_t>* hits) -> int {
            int cnt = 0; size_t plen = p.size();
            uint64_t toc = map_rva(text.va);
            size_t rs = (size_t)text.ra, re = (size_t)std::min<uint64_t>((uint64_t)text.ra + text.rs, img.size());
            for (size_t i = rs; i + plen <= re; i++) {
                bool ok = true;
                for (size_t j = 0; j < plen; j++) if (p[j] >= 0 && img[i + j] != (uint8_t)p[j]) { ok = false; break; }
                if (ok) { if (hits) { hits->push_back(text.va + (uint32_t)(i - text.ra)); if (hits->size() > 16) return 17; } cnt++; if (!hits && cnt > 1) return cnt; }
            }
            return cnt;
        };
        std::vector<int> chosen; int matches = -1; size_t chosen_len = 0;
        for (size_t bi = 0; bi < boundaries.size(); bi++) {
            if (boundaries[bi] < 12) continue;
            std::vector<int> p(pat.begin(), pat.begin() + boundaries[bi]);
            std::vector<uint32_t> hits; int c = scan_count(p, &hits);
            if (c == 1 && hits.size() == 1 && hits[0] == rva) { chosen = p; matches = 1; chosen_len = p.size(); break; }
            if (bi + 1 == boundaries.size()) { chosen = p; matches = c; chosen_len = p.size(); }
        }
        if (chosen.empty()) { chosen = pat; matches = scan_count(pat, nullptr); chosen_len = chosen.size(); }
        std::string hex;
        char buf[8];
        for (size_t i = 0; i < chosen.size(); i++) { if (i) hex += ' '; if (chosen[i] < 0) hex += "??"; else { snprintf(buf, sizeof(buf), "%02X", chosen[i]); hex += buf; } }
        printf("PAT %-28s %-30s rva=0x%08llX len=%zu matches=%d : %s\n", (ns + "." + name).c_str(), name.c_str(), (unsigned long long)rva, chosen_len, matches, hex.c_str());
        if (matches > 1) {
            std::vector<uint32_t> hits; scan_count(chosen, &hits);
            printf("    hits:");
            for (auto hh : hits) printf(" 0x%X", hh);
            printf("\n");
        }
        if (out) {
            out << "{\"" << ns << "\", \"" << name << "\", 0x" << std::hex << rva << std::dec << ", \"" << hex << "\"},\n";
        }
        count++;
    }
    cs_close(&h);
    fprintf(stderr, "generated %d signatures\n", count);
    return 0;
}
