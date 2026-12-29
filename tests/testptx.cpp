#include "ptx.hpp"
#include "glslang/Public/ShaderLang.h"
#include "glslang/Public/ResourceLimits.h"
#include "SPIRV/GlslangToSpv.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
static std::string slurp(const std::string& f) {
    std::ifstream i(f, std::ios::binary);
    std::stringstream s;
    s << i.rdbuf();
    return s.str();
}
int main(int argc, char** argv) {
    glslang::InitializeProcess();
    std::string dir = argv[1], outd = argv[2];
    auto P = [&](const char* f, const char* e) { return ProgramInfo::create(PtxModule::parse(f, slurp(dir + "/" + f)), e); };
    int bad = 0, n = 0;
    for (int i = 3; i < argc; i++) {
        std::string f = argv[i];
        try {
            auto m = PtxModule::parse(f, slurp(dir + "/" + f));
            LinkInput in;
            in.floatControls = true;
            if (m->entries.count("_Z6oxMainv") == 0) {
                printf("skip %s\n", f.c_str());
                continue;
            }
            auto p = ProgramInfo::create(m, "oxMain");
            HitKind k;
            k.attrib = P("attrib_trimeshTexLODTranslucent.ptx", "interpolate");
            bool hitprog = f.compare(0, 2, "la") == 0 || f.compare(0, 4, "clip") == 0 || f.compare(0, 4, "shad") == 0;
            in.miss = {P("miss.ptx", "oxMain"), P("miss.ptx", "oxMain")};
            HitKind h;
            h.triangles = false;
            h.isect = P("heightfieldTex.ptx", "intersect");
            in.raygen = hitprog ? P("lmSkyTranslucent.ptx", "oxMain") : p;
            auto sh = P("shadow3_rtx.ptx", "oxMain");
            if (f.compare(0, 2, "la") == 0) {
                in.raygen = P("lmTexGI.ptx", "oxMain");
                k.closestHit = {p, nullptr};
                h.closestHit = {p, nullptr};
                k.anyHit = {nullptr, sh};
                h.anyHit = {nullptr, sh};
            } else {
                k.anyHit = {hitprog ? p : sh, hitprog ? p : sh};
                h.anyHit = k.anyHit;
            }
            in.kinds = {k, h};
            LinkOutput o = linkPrograms(in);
            std::ofstream(outd + "/" + f + ".comp") << o.glsl;
            glslang::TShader s(EShLangCompute);
            const char* src = o.glsl.c_str();
            s.setStrings(&src, 1);
            s.setEnvInput(glslang::EShSourceGlsl, EShLangCompute, glslang::EShClientVulkan, 460);
            s.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
            s.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
            n++;
            if (!s.parse(GetDefaultResources(), 460, false, EShMsgDefault)) {
                printf("GLSL %s: %.600s\n", f.c_str(), s.getInfoLog());
                bad++;
                continue;
            }
            glslang::TProgram pr;
            pr.addShader(&s);
            pr.link(EShMsgDefault);
            std::vector<unsigned> spv;
            glslang::GlslangToSpv(*pr.getIntermediate(EShLangCompute), spv);
            FILE* w = fopen((outd + "/" + f + ".spv").c_str(), "wb");
            fwrite(spv.data(), 4, spv.size(), w);
            fclose(w);
        } catch (std::exception& e) {
            printf("FAIL %s: %s\n", f.c_str(), e.what());
            bad++;
        }
    }
    printf("%d compiled, %d bad\n", n, bad);
}
