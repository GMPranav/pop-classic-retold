#include "../../src/gpu/xenos_shader.h"
#include <cstdio>
#include <vector>
#include <cstring>
int main(int argc, char** argv) {
    uint32_t vsMask = 0;
    for (int i = 1; i < argc; i++) {
        FILE* f = fopen(argv[i], "rb");
        if (!f) { printf("cannot open %s\n", argv[i]); continue; }
        std::vector<uint32_t> w; uint32_t v;
        while (fread(&v, 4, 1, f) == 1) w.push_back(__builtin_bswap32(v));
        fclose(f);
        bool ps = strstr(argv[i], "ps_") != nullptr;
        XenosTranslatedShader out;
        bool ok = XenosTranslateShader(w.data(), (uint32_t)w.size(), ps, ps ? 0xFF : 0, out);
        printf("//////// %s : %s %s\n", argv[i], ok ? "OK" : "FAIL", out.error.c_str());
        if (ok) puts(out.source.c_str());
    }
}
