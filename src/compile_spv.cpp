#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include <string>

#include "slang-glslang.h"

static void on_diag(void const* data, size_t size, void* user) {
    (void)user;
    fwrite(data, 1, size, stderr);
}

static void on_output(void const* data, size_t size, void* user) {
    std::vector<unsigned char>* out = (std::vector<unsigned char>*)user;
    const unsigned char* p = (const unsigned char*)data;
    out->insert(out->end(), p, p + size);
}

int main(int argc, char** argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: compile_spv <dll> <stage> <entry> <in> <out>\n");
        return 2;
    }
    const char* dllPath = argv[1];
    const char* stageStr = argv[2];
    const char* entry = argv[3];
    const char* inPath = argv[4];
    const char* outPath = argv[5];

    int stage = 0;
    if (strcmp(stageStr, "raygen") == 0) stage = 7;
    else if (strcmp(stageStr, "miss") == 0) stage = 11;
    else if (strcmp(stageStr, "closesthit") == 0) stage = 10;
    else if (strcmp(stageStr, "intersection") == 0) stage = 8;
    else if (strcmp(stageStr, "anyhit") == 0) stage = 9;
    else if (strcmp(stageStr, "callable") == 0) stage = 12;
    else { fprintf(stderr, "unknown stage %s\n", stageStr); return 2; }

    FILE* f = NULL;
    if (fopen_s(&f, inPath, "rb") != 0 || !f) { fprintf(stderr, "cannot open %s\n", inPath); return 2; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string src;
    src.resize((size_t)len);
    if (len > 0) fread(&src[0], 1, (size_t)len, f);
    fclose(f);

    HMODULE mod = LoadLibraryA(dllPath);
    if (!mod) { fprintf(stderr, "LoadLibrary failed: %lu\n", GetLastError()); return 2; }
    glslang_CompileFunc_1_3 compile13 = (glslang_CompileFunc_1_3)GetProcAddress(mod, "glslang_compile_1_3");
    glslang_CompileFunc_1_2 compile12 = (glslang_CompileFunc_1_2)GetProcAddress(mod, "glslang_compile_1_2");
    if (!compile13 && !compile12) { fprintf(stderr, "no glslang compile export\n"); return 2; }

    std::vector<unsigned char> out;
    glslang_CompileRequest_1_3 req;
    memset(&req, 0, sizeof(req));
    req.sizeInBytes = sizeof(req);
    req.sourcePath = inPath;
    req.inputBegin = src.data();
    req.inputEnd = src.data() + src.size();
    req.diagnosticFunc = on_diag;
    req.outputFunc = on_output;
    req.outputUserData = &out;
    req.slangStage = stage;
    req.action = GLSLANG_ACTION_COMPILE_GLSL_TO_SPIRV;
    req.optimizationLevel = 0;
    req.debugInfoType = 0;
    req.spirvTargetName = "1.4";
    req.spirvVersion.major = 1;
    req.spirvVersion.minor = 4;
    req.spirvVersion.patch = 0;
    req.entryPointName = entry;

    int err = -1;
    if (compile13) err = compile13(&req);
    else {
        glslang_CompileRequest_1_2 r12 = req;
        r12.sizeInBytes = sizeof(r12);
        err = compile12(&r12);
    }
    if (err != 0) { fprintf(stderr, "compile failed err=%d\n", err); return 1; }
    FILE* of = NULL;
    if (fopen_s(&of, outPath, "wb") != 0 || !of) { fprintf(stderr, "cannot write %s\n", outPath); return 2; }
    fwrite(out.data(), 1, out.size(), of);
    fclose(of);
    printf("wrote %s (%llu bytes)\n", outPath, (unsigned long long)out.size());
    return 0;
}
