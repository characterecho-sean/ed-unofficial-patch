// shader_remap: a 334925 game shader's bytecode -> its 337337 form and hash.
//
// Build 337337 removed one row of the game's b1 constant buffer (old rows 211..221); Frontier recompiled every shader that
// reads b1 past it. The recompiled bytecode differs from the old in exactly three things (issue #387, four captured pairs
// rebuilt byte for byte): each cb1 row index N >= 222 (an immediate index, or the immediate part of an immediate+relative
// one) is N-1; the b1 dcl_constantbuffer size is one smaller; and the container checksum follows. This applies those
// three to a 334925 shader and prints its 337337 hash (ED-UP's FNV-1a 64 over the whole bytecode, src/common/log.cpp).
//
// The token walk refuses any instruction whose operands it does not consume to the last dword, and any file whose name
// hash or checksum does not match its bytes, so a shader it cannot read fully is reported, never guessed.
//
//   shader_remap [--out-dir DIR] file.dxbc...      prints: old new edits status  (one line per file);
//                                                  AMBIGUOUS marks a read of rows 211..221, where the removed row is
//   shader_remap --reverse file.dxbc...            a 337337 shader (an advanced.glare_shader_dump file) back to 334925:
//                                                  prints new old ...; AMBIGUOUS marks a read of rows 211..220, whose old
//                                                  row the dump alone cannot tell
//
// Build (VS 2022 x64 prompt, from the repo root):
//   cl /nologo /O2 /EHsc /std:c++17 .agents\build-337337\shader_remap.cpp third_party\dxbc_hash\DxilHash.cpp /Fe:shader_remap.exe
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

void ComputeHashRetail(const BYTE*, UINT, BYTE*);

namespace {

constexpr uint32_t kCut = 222;   // rows >= this move down by one
bool g_reverse = false;          // --reverse: a 337337 shader back to its 334925 form (rows >= 221 up by one)

uint64_t fnv1a64(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

uint32_t rd(const std::vector<uint8_t>& b, size_t at) { uint32_t v; std::memcpy(&v, b.data() + at, 4); return v; }
void wr(std::vector<uint8_t>& b, size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); }

struct Walk {
    std::vector<uint8_t>& blob;
    size_t base;      // byte offset of the program's first token
    uint32_t count;   // tokens in the program
    int edits = 0;
    int ambiguous = 0;   // reads of old rows 211..221 (--reverse: new rows 211..220), where the removed row's place decides the row
    uint32_t tok(uint32_t i) const { if (i >= count) throw std::runtime_error("token past the program"); return rd(blob, base + i * 4); }
    void set(uint32_t i, uint32_t v) { wr(blob, base + i * 4, v); ++edits; }

    void shiftRow(uint32_t i, uint32_t v) {
        if (!g_reverse) { if (v >= kCut) set(i, v - 1); else if (v >= 211) ++ambiguous; return; }
        if (v >= kCut - 1) set(i, v + 1);
        else if (v >= 211) ++ambiguous;
    }

    // One operand at token i; returns the index after it. cbRowShift: shift a cb1 row index (index 1 of a 2D cb operand).
    uint32_t operand(uint32_t i, bool isDcl) {
        const uint32_t t = tok(i++);
        const uint32_t comps = t & 3;
        const uint32_t type = (t >> 12) & 0xFF;
        const uint32_t dim = (t >> 20) & 3;
        uint32_t ext = t;
        while (ext & 0x80000000u) ext = tok(i++);   // extended operand tokens
        if (type == 4) return i + (comps == 1 ? 1 : comps == 2 ? 4 : throw std::runtime_error("immediate32 components"));
        // immediate64: one double (2 dwords), or in the 4-component form two doubles, the pair a dmul or dadd reads (4 dwords)
        if (type == 5) return i + (comps == 1 ? 2 : comps == 2 ? 4 : throw std::runtime_error("immediate64 components"));
        uint32_t slot = 0xFFFFFFFFu;
        for (uint32_t d = 0; d < dim; ++d) {
            const uint32_t rep = (t >> (22 + 3 * d)) & 7;
            const bool cbRow = type == 8 && dim == 2 && d == 1 && slot == 1;
            switch (rep) {
            case 0: {   // immediate32
                const uint32_t v = tok(i);
                if (d == 0) slot = v;
                if (cbRow) shiftRow(i, v);
                i += 1;
                break;
            }
            case 1: i += 2; break;   // immediate64
            case 2: i = operand(i, false); break;   // relative
            case 3: {   // immediate32 + relative
                const uint32_t v = tok(i);
                if (d == 0) slot = v;
                if (cbRow) shiftRow(i, v);
                i = operand(i + 1, false);
                break;
            }
            case 4: i = operand(i + 2, false); break;   // immediate64 + relative
            default: throw std::runtime_error("index representation");
            }
        }
        (void)isDcl;
        return i;
    }

    static bool declaration(uint32_t op) {
        // SM4 declarations 0x58..0x6A, SM5 declarations 0x8F..0xA2, dcl_gs_instance_count 0xCE. (0xA3..0xBE are UAV loads, stores and
        // atomics: instructions with operands, walked like any other.)
        return (op >= 0x58 && op <= 0x6A) || (op >= 0x8F && op <= 0xA2) || op == 0xCE;
    }

    void run() {
        uint32_t i = 2;   // version, length
        while (i < count) {
            const uint32_t t = tok(i);
            const uint32_t op = t & 0x7FF;
            uint32_t len = (t >> 24) & 0x7F;
            if (op == 0x35) { len = tok(i + 1); if (len < 2) throw std::runtime_error("customdata length"); i += len; continue; }
            if (!len) throw std::runtime_error("zero-length instruction");
            const uint32_t end = i + len;
            if (end > count) throw std::runtime_error("instruction past the program");
            if (op == 0x59) {   // dcl_constantbuffer cbN[size]
                const uint32_t ot = tok(i + 1);
                if (((ot >> 12) & 0xFF) != 8 || ((ot >> 20) & 3) != 2 || ((ot >> 22) & 0x3F) != 0) throw std::runtime_error("dcl_constantbuffer operand");
                if (tok(i + 2) == 1 && !g_reverse && tok(i + 3) > kCut) set(i + 3, tok(i + 3) - 1);
                if (tok(i + 2) == 1 && tok(i + 3) > 211 && tok(i + 3) <= (g_reverse ? kCut - 1 : kCut)) ++ambiguous;   // the buffer ends where the row was removed
                if (tok(i + 2) == 1 && g_reverse && tok(i + 3) >= kCut) set(i + 3, tok(i + 3) + 1);
                i = end;
                continue;
            }
            if (declaration(op)) { i = end; continue; }
            uint32_t j = i + 1;
            uint32_t e = t;
            while (e & 0x80000000u) e = tok(j++);   // extended opcode tokens
            if (op == 0x78) ++j;   // fcall: the function-table index precedes its operand
            while (j < end) j = operand(j, false);
            if (j != end) throw std::runtime_error("operands do not end the instruction (opcode " + std::to_string(op) + ")");
            i = end;
        }
        if (i != count) throw std::runtime_error("program length");
    }
};

std::string hex16(uint64_t v) { char s[20]; std::snprintf(s, sizeof s, "%016llX", static_cast<unsigned long long>(v)); return s; }

}  // namespace

int main(int argc, char** argv) {
    std::string outDir;
    int bad = 0;
    for (int a = 1; a < argc; ++a) {
        std::string path = argv[a];
        if (path == "--out-dir" && a + 1 < argc) { outDir = argv[++a]; continue; }
        if (path == "--reverse") { g_reverse = true; continue; }
        std::string name = path.substr(path.find_last_of("/\\") + 1);
        try {
            std::ifstream f(path, std::ios::binary);
            std::vector<uint8_t> blob((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (blob.size() < 32 || std::memcmp(blob.data(), "DXBC", 4) || rd(blob, 24) != blob.size()) throw std::runtime_error("not a DXBC container");
            BYTE digest[16];
            ComputeHashRetail(blob.data() + 20, static_cast<UINT>(blob.size() - 20), digest);
            if (std::memcmp(digest, blob.data() + 4, 16)) throw std::runtime_error("input checksum");
            const uint64_t oldHash = fnv1a64(blob.data(), blob.size());
            const size_t us = name.find('_'), dot = name.rfind('.');
            if (us != std::string::npos && dot != std::string::npos && dot > us + 1) {
                const std::string want = name.substr(us + 1, dot - us - 1);
                if (want.size() == 16 && _stricmp(want.c_str(), hex16(oldHash).c_str())) throw std::runtime_error("file name hash " + want + " is not the bytes' " + hex16(oldHash));
            }
            const uint32_t chunks = rd(blob, 28);
            int programs = 0, edits = 0, ambiguous = 0;
            for (uint32_t c = 0; c < chunks; ++c) {
                const uint32_t off = rd(blob, 32 + c * 4);
                const uint32_t tag = rd(blob, off), size = rd(blob, off + 4);
                if (tag != 0x58454853u && tag != 0x52444853u) continue;   // SHEX / SHDR
                if (size < 8 || (size & 3) || rd(blob, off + 12) * 4 != size) throw std::runtime_error("program header");
                Walk w{blob, off + 8, size / 4};
                w.run();
                edits += w.edits;
                ambiguous += w.ambiguous;
                ++programs;
            }
            if (programs != 1) throw std::runtime_error("program chunk count");
            if (edits) ComputeHashRetail(blob.data() + 20, static_cast<UINT>(blob.size() - 20), blob.data() + 4);
            const uint64_t newHash = fnv1a64(blob.data(), blob.size());
            std::printf("%s %s %d %s%s\n", hex16(oldHash).c_str(), hex16(newHash).c_str(), edits, edits ? "shifted" : "unchanged",
                        ambiguous ? " AMBIGUOUS(reads the rows around the removed one)" : "");
            if (!outDir.empty() && edits) {
                const std::string prefix = us != std::string::npos ? name.substr(0, us) : std::string("shader");
                std::ofstream o(outDir + "\\" + prefix + "_" + hex16(newHash) + ".dxbc", std::ios::binary);
                o.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
            }
        } catch (const std::exception& e) {
            std::printf("%s ERROR %s\n", name.c_str(), e.what());
            ++bad;
        }
    }
    return bad ? 1 : 0;
}
