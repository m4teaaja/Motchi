// Single-pipeline UI shader: every primitive (rounded rects, gradients, shadows/glow,
// glyphs, colour-picker fields) is one instanced quad, so a whole frame is one draw call.

#define KIND_RECT 0
#define KIND_GLYPH 1
#define KIND_CHECKER 2
#define KIND_HUE 3
#define KIND_SATVAL 4

struct Instance {
    float4 rect;    // x, y, w, h (viewport px)
    float4 clip;    // l, t, r, b (viewport px)
    float4 params;  // radius, border, blur, extra | glyph uv0.xy uv1.xy
    uint color0;
    uint color1;
    uint border;
    uint flags;     // kind | gradient << 4 | opacity << 8
};

cbuffer FrameConstants : register(b0) {
    float2 gTargetSize;  // render target size in px
    float2 gOrigin;      // viewport-space position of the render target's top-left corner
    float2 gInvAtlasSize;
    float gTextGamma;
    float gPad;
};

StructuredBuffer<Instance> gInstances : register(t0);
Texture2D<float> gAtlas : register(t1);
SamplerState gSampler : register(s0);

struct VSOut {
    float4 pos : SV_Position;
    float2 local : LOCAL;  // px relative to the rect centre
    float2 uv : UV;        // atlas uv (glyphs) or 0..1 across the rect
    nointerpolation float2 halfSize : HALFSIZE;
    nointerpolation float4 params : PARAMS;
    nointerpolation float4 clip : CLIP;
    nointerpolation float4 color0 : COLOR0;
    nointerpolation float4 color1 : COLOR1;
    nointerpolation float4 border : COLOR2;
    nointerpolation uint flags : FLAGS;
};

float4 unpackColor(uint c) {
    return float4(c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, c >> 24) * (1.0 / 255.0);
}

VSOut VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    Instance inst = gInstances[iid];
    uint kind = inst.flags & 0xF;
    float2 corner = float2(vid & 1, vid >> 1);
    // Analytic shapes grow by their blur radius plus one pixel of anti-aliasing.
    float grow = (kind == KIND_GLYPH) ? 0.0 : inst.params.z + 1.0;
    float2 p = inst.rect.xy - grow + corner * (inst.rect.zw + 2.0 * grow);

    VSOut o;
    float2 ndc = (p - gOrigin) / gTargetSize;
    o.pos = float4(ndc.x * 2.0 - 1.0, 1.0 - ndc.y * 2.0, 0.0, 1.0);
    float2 halfSize = inst.rect.zw * 0.5;
    o.local = p - (inst.rect.xy + halfSize);
    o.halfSize = halfSize;
    if (kind == KIND_GLYPH)
        o.uv = lerp(inst.params.xy, inst.params.zw, corner);
    else
        o.uv = (p - inst.rect.xy) / max(inst.rect.zw, 1e-4);
    o.params = inst.params;
    o.clip = inst.clip;
    o.color0 = unpackColor(inst.color0);
    o.color1 = unpackColor(inst.color1);
    o.border = unpackColor(inst.border);
    o.flags = inst.flags;
    return o;
}

float roundedBoxSdf(float2 p, float2 halfSize, float r) {
    r = min(r, min(halfSize.x, halfSize.y));
    float2 q = abs(p) - halfSize + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

float3 hsvToRgb(float h, float s, float v) {
    float3 k = saturate(abs(frac(h + float3(1.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
    return v * lerp(float3(1.0, 1.0, 1.0), k, s);
}

float4 premul(float4 c) { return float4(c.rgb * c.a, c.a); }

float4 PSMain(VSOut i) : SV_Target {
    float2 sp = i.pos.xy + gOrigin;
    if (sp.x < i.clip.x || sp.y < i.clip.y || sp.x >= i.clip.z || sp.y >= i.clip.w) discard;

    uint kind = i.flags & 0xF;
    float opacity = ((i.flags >> 8) & 0xFF) * (1.0 / 255.0);

    if (kind == KIND_GLYPH) {
        float cov = pow(saturate(gAtlas.SampleLevel(gSampler, i.uv, 0)), gTextGamma);
        return premul(float4(i.color0.rgb, i.color0.a * cov * opacity));
    }

    float4 fill;
    uint gradient = (i.flags >> 4) & 0x3;
    if (kind == KIND_HUE) {
        fill = float4(hsvToRgb(saturate(i.uv.x), 1.0, 1.0), 1.0);
    } else if (kind == KIND_SATVAL) {
        fill = float4(hsvToRgb(i.params.w, saturate(i.uv.x), 1.0 - saturate(i.uv.y)), 1.0);
    } else if (kind == KIND_CHECKER) {
        float2 cell = floor((i.local + i.halfSize) / max(i.params.w, 1.0));
        fill = (fmod(cell.x + cell.y, 2.0) < 1.0) ? i.color0 : i.color1;
    } else if (gradient == 1) {
        fill = lerp(i.color0, i.color1, saturate(i.uv.x));
    } else if (gradient == 2) {
        fill = lerp(i.color0, i.color1, saturate(i.uv.y));
    } else {
        fill = i.color0;
    }

    float d = roundedBoxSdf(i.local, i.halfSize, i.params.x);
    float blur = i.params.z;
    if (blur > 0.0) {
        // Soft shadow / glow.
        float a = 1.0 - smoothstep(-blur, blur, d);
        return premul(float4(fill.rgb, fill.a * a * opacity));
    }

    float coverage = saturate(0.5 - d);
    float4 c = premul(fill);
    float borderWidth = i.params.y;
    if (borderWidth > 0.0) {
        float inner = saturate(0.5 - (d + borderWidth));
        c = lerp(premul(i.border), c, inner);
    }
    return c * (coverage * opacity);
}
