// Source-to-shader layout validation: the structured buffer element and constant buffer of shaders/ui.hlsl,
// compiled by the locked FXC with reflection kept (test-only variant), must match gfx::GpuInstance and the
// renderer's 8 root constants. Independently authored. Uses d3dcompiler (D3DReflect) in this test only.
#include <d3d12shader.h>
#include <d3dcompiler.h>

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "gfx_test.h"
#include "motchi/gfx/gpu_types.h"
#include "motchi/platform/com_ptr.h"

using motchi::ComPtr;
using motchi::gfx::GpuInstance;

namespace {

std::vector<char> readFile(const char* path) {
    std::vector<char> data;
    if (FILE* f = std::fopen(path, "rb")) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) data.insert(data.end(), buf, buf + n);
        std::fclose(f);
    }
    return data;
}

ComPtr<ID3D12ShaderReflection> reflect(const char* path) {
    const std::vector<char> bytes = readFile(path);
    ComPtr<ID3D12ShaderReflection> r;
    if (bytes.empty() || FAILED(D3DReflect(bytes.data(), bytes.size(), IID_PPV_ARGS(&r)))) return nullptr;
    return r;
}

}  // namespace

TEST_CASE("vertex shader: StructuredBuffer<Instance> matches GpuInstance member offsets and stride") {
    ComPtr<ID3D12ShaderReflection> r = reflect(MOTCHI_UI_VS_CSO);
    REQUIRE(r != nullptr);
    D3D12_SHADER_INPUT_BIND_DESC bind{};
    REQUIRE(SUCCEEDED(r->GetResourceBindingDescByName("gInstances", &bind)));
    CHECK(bind.Type == D3D_SIT_STRUCTURED);
    CHECK(bind.BindPoint == 0 && bind.Space == 0);
    // The element type of a structured buffer is reflected as a constant buffer named after the resource.
    ID3D12ShaderReflectionConstantBuffer* cb = r->GetConstantBufferByName("gInstances");
    REQUIRE(cb != nullptr);
    D3D12_SHADER_BUFFER_DESC bd{};
    REQUIRE(SUCCEEDED(cb->GetDesc(&bd)));
    CHECK(bd.Type == D3D_CT_RESOURCE_BIND_INFO);
    CHECK(bd.Size == sizeof(GpuInstance));
    ID3D12ShaderReflectionVariable* element = cb->GetVariableByIndex(0);
    REQUIRE(element != nullptr);
    ID3D12ShaderReflectionType* type = element->GetType();
    D3D12_SHADER_TYPE_DESC td{};
    REQUIRE(SUCCEEDED(type->GetDesc(&td)));
    CHECK(td.Members == 7);
    struct Expect {
        const char* name;
        UINT offset;
        UINT columns;
    } expect[] = {{"rect", offsetof(GpuInstance, rect), 4},   {"clip", offsetof(GpuInstance, clip), 4},
                  {"params", offsetof(GpuInstance, params), 4}, {"color0", offsetof(GpuInstance, color0), 1},
                  {"color1", offsetof(GpuInstance, color1), 1}, {"border", offsetof(GpuInstance, border), 1},
                  {"flags", offsetof(GpuInstance, flags), 1}};
    for (UINT m = 0; m < td.Members && m < 7; ++m) {
        D3D12_SHADER_TYPE_DESC md{};
        REQUIRE(SUCCEEDED(type->GetMemberTypeByIndex(m)->GetDesc(&md)));
        CHECK(std::string(type->GetMemberTypeName(m)) == expect[m].name);
        CHECK(md.Offset == expect[m].offset);
        CHECK(md.Columns == expect[m].columns);
    }
}

TEST_CASE("frame constants: b0 holds exactly the renderer's 8 root constants") {
    for (const char* path : {MOTCHI_UI_VS_CSO, MOTCHI_UI_PS_CSO}) {
        ComPtr<ID3D12ShaderReflection> r = reflect(path);
        REQUIRE(r != nullptr);
        ID3D12ShaderReflectionConstantBuffer* cb = r->GetConstantBufferByName("FrameConstants");
        D3D12_SHADER_BUFFER_DESC bd{};
        REQUIRE(SUCCEEDED(cb->GetDesc(&bd)));
        CHECK(bd.Size == 8 * sizeof(float));  // Num32BitValues = 8 in Renderer::createPipeline
        D3D12_SHADER_INPUT_BIND_DESC bind{};
        REQUIRE(SUCCEEDED(r->GetResourceBindingDescByName("FrameConstants", &bind)));
        CHECK(bind.BindPoint == 0 && bind.Type == D3D_SIT_CBUFFER);
    }
}

TEST_CASE("pixel shader: atlas at t1 and the static sampler at s0") {
    ComPtr<ID3D12ShaderReflection> r = reflect(MOTCHI_UI_PS_CSO);
    REQUIRE(r != nullptr);
    D3D12_SHADER_INPUT_BIND_DESC atlas{}, sampler{};
    REQUIRE(SUCCEEDED(r->GetResourceBindingDescByName("gAtlas", &atlas)));
    CHECK(atlas.Type == D3D_SIT_TEXTURE && atlas.BindPoint == 1);
    REQUIRE(SUCCEEDED(r->GetResourceBindingDescByName("gSampler", &sampler)));
    CHECK(sampler.Type == D3D_SIT_SAMPLER && sampler.BindPoint == 0);
    D3D12_SHADER_DESC sd{};
    REQUIRE(SUCCEEDED(r->GetDesc(&sd)));
    CHECK(D3D12_SHVER_GET_MAJOR(sd.Version) == 5 && D3D12_SHVER_GET_MINOR(sd.Version) == 1);
}

MOTCHI_GFX_TEST_MAIN()
