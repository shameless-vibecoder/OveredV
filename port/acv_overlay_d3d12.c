#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif
/*
 * Native D3D12 2D batched UI renderer for the OveredV in-window launcher
 * and in-game overlay. Uses rsx_d3d12_backend's public overlay hooks with its
 * own command allocator/list, fence, RTV heap, SRV heap, font atlas, and
 * per-frame upload vertex buffer. Zero ps3recomp/ modifications required.
 */
#include "acv_overlay_d3d12.h"
#include "acv_font.h"
#include "rsx_d3d12_backend.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <d3d12.h>
#  include <dxgi1_4.h>
#  include <d3dcompiler.h>
#elif defined(PS3RECOMP_RSX_D3D12_VKD3D)
#  include "rsx_vkd3d_host.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) || defined(PS3RECOMP_RSX_D3D12_VKD3D)

#define ACV_UI_MAX_BUFFERS 4
#define ACV_UI_MAX_VERTS   (16384 * 6) /* 16,384 quads per frame */
#define ACV_UI_ATLAS_W     512
#define ACV_UI_ATLAS_H     256
#define ACV_UI_WHITE_U     (504.0f / 512.0f)
#define ACV_UI_WHITE_V     (248.0f / 256.0f)
#define ACV_UI_SDF_SPREAD  4.0f

typedef struct {
    float x, y;
    float u, v;
    float r, g, b, a;
} AcvUiVert;

struct AcvUiDraw {
    ID3D12Device*              dev;
    ID3D12CommandQueue*        queue;
    unsigned                   buf_count;

    ID3D12RootSignature*       rs;
    ID3D12PipelineState*       pso_rgba8;
    ID3D12PipelineState*       pso_fp16;

    ID3D12DescriptorHeap*      rtv_heap;
    UINT                       rtv_inc;
    ID3D12Resource*            rt_seen[ACV_UI_MAX_BUFFERS];

    ID3D12DescriptorHeap*      srv_heap;
    ID3D12Resource*            font_tex;
    ID3D12Resource*            font_up;
    int                        font_uploaded;

    ID3D12CommandAllocator*    alloc[ACV_UI_MAX_BUFFERS];
    ID3D12GraphicsCommandList* cl;
    ID3D12Fence*               fence;
    HANDLE                     fence_ev;
    uint64_t                   fence_seq;
    uint64_t                   slot_fence[ACV_UI_MAX_BUFFERS];

    ID3D12Resource*            vb;
    AcvUiVert*                 vb_mapped;

    /* Current frame staging (CPU-side before copying into slot slice) */
    AcvUiVert*                 cpu_verts;
    uint32_t                   vert_n;
    unsigned                   cur_w, cur_h;
};

static const char s_ui_vs[] =
    "cbuffer UiCB : register(b0) { float2 inv_size; float ui_scale; float hdr_srgb; };\n"
    "struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "VSOut main(VSIn i) {\n"
    "    VSOut o;\n"
    "    float2 ndc = i.pos * inv_size * float2(2.0, -2.0) + float2(-1.0, 1.0);\n"
    "    o.pos = float4(ndc, 0.0, 1.0);\n"
    "    o.uv = i.uv;\n"
    "    o.col = i.col;\n"
    "    return o;\n"
    "}\n";

static const char s_ui_ps[] =
    "Texture2D<float> atlas : register(t0);\n"
    "SamplerState smp : register(s0);\n"
    "cbuffer UiCB : register(b0) { float2 inv_size; float ui_scale; float hdr_mode; };\n"
    "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "float3 srgb_to_lin(float3 c) {\n"
    "    return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 0.0), 2.4);\n"
    "}\n"
    "float4 main(PSIn i) : SV_Target {\n"
    "    float d = atlas.SampleLevel(smp, i.uv, 0);\n"
    "    float w = clamp(fwidth(d) * 0.65, 0.014, 0.24);\n"
    "    float cov = smoothstep(0.502 - w, 0.502 + w, d);\n"
    "    float3 rgb = i.col.rgb;\n"
    "    if (hdr_mode > 1.5) rgb = srgb_to_lin(rgb) * ui_scale;\n"
    "    else if (hdr_mode > 0.5) rgb = pow(max(rgb, 0.0), 2.2) * ui_scale;\n"
    "    return float4(rgb, i.col.a * cov);\n"
    "}\n";

static int acv_ui_wait_fence(AcvUiDraw* ui, uint64_t val, DWORD timeout_ms)
{
    if (val == 0) return 1;
    if (!ui || !ui->fence || !ui->fence_ev || val == UINT64_MAX) return 0;
    if (ui->fence->lpVtbl->GetCompletedValue(ui->fence) >= val) return 1;
    if (FAILED(ui->fence->lpVtbl->SetEventOnCompletion(ui->fence, val, ui->fence_ev)))
        return 0;
    WaitForSingleObject(ui->fence_ev, timeout_ms);
    return ui->fence->lpVtbl->GetCompletedValue(ui->fence) >= val ? 1 : 0;
}

static void acv_ui_unpack_rgba(uint32_t rgba, float out[4])
{
    out[0] = (float)((rgba >> 24) & 0xFFu) / 255.0f;
    out[1] = (float)((rgba >> 16) & 0xFFu) / 255.0f;
    out[2] = (float)((rgba >>  8) & 0xFFu) / 255.0f;
    out[3] = (float)((rgba >>  0) & 0xFFu) / 255.0f;
}

static void acv_ui_push_quad(AcvUiDraw* ui,
                             float x0, float y0, float x1, float y1,
                             float u0, float v0, float u1, float v1,
                             const float ct[4], const float cb[4])
{
    if (!ui || !ui->cpu_verts || ui->vert_n + 6 > ACV_UI_MAX_VERTS) return;
    AcvUiVert* v = &ui->cpu_verts[ui->vert_n];
    v[0] = (AcvUiVert){ x0, y0, u0, v0, ct[0], ct[1], ct[2], ct[3] };
    v[1] = (AcvUiVert){ x1, y0, u1, v0, ct[0], ct[1], ct[2], ct[3] };
    v[2] = (AcvUiVert){ x1, y1, u1, v1, cb[0], cb[1], cb[2], cb[3] };
    v[3] = (AcvUiVert){ x0, y0, u0, v0, ct[0], ct[1], ct[2], ct[3] };
    v[4] = (AcvUiVert){ x1, y1, u1, v1, cb[0], cb[1], cb[2], cb[3] };
    v[5] = (AcvUiVert){ x0, y1, u0, v1, cb[0], cb[1], cb[2], cb[3] };
    ui->vert_n += 6;
}

static int acv_ui_build_pipelines(AcvUiDraw* ui)
{
    ID3DBlob *vb = NULL, *pb = NULL, *rsb = NULL, *err = NULL;
    HRESULT hr = D3DCompile(s_ui_vs, sizeof(s_ui_vs) - 1, "acv_ui_vs", NULL, NULL,
                            "main", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vb, &err);
    if (SUCCEEDED(hr)) {
        if (err) { err->lpVtbl->Release(err); err = NULL; }
        hr = D3DCompile(s_ui_ps, sizeof(s_ui_ps) - 1, "acv_ui_ps", NULL, NULL,
                        "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pb, &err);
    }
    if (FAILED(hr)) {
        fprintf(stderr, "[ACV-UI] shader compile failed: %s\n",
                err ? (const char*)err->lpVtbl->GetBufferPointer(err) : "?");
        goto fail;
    }

    D3D12_DESCRIPTOR_RANGE range = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0,
                                     D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
    D3D12_ROOT_PARAMETER rp[2];
    memset(rp, 0, sizeof rp);
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp[0].Constants.ShaderRegister = 0;
    rp[0].Constants.Num32BitValues = 4;
    rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp[1].DescriptorTable.NumDescriptorRanges = 1;
    rp[1].DescriptorTable.pDescriptorRanges = &range;
    rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_STATIC_SAMPLER_DESC smp;
    memset(&smp, 0, sizeof smp);
    smp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    smp.MaxLOD = D3D12_FLOAT32_MAX;
    smp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rsd;
    memset(&rsd, 0, sizeof rsd);
    rsd.NumParameters = 2;
    rsd.pParameters = rp;
    rsd.NumStaticSamplers = 1;
    rsd.pStaticSamplers = &smp;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    if (err) { err->lpVtbl->Release(err); err = NULL; }
    hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err);
    if (SUCCEEDED(hr))
        hr = ui->dev->lpVtbl->CreateRootSignature(ui->dev, 0,
            rsb->lpVtbl->GetBufferPointer(rsb), rsb->lpVtbl->GetBufferSize(rsb),
            &IID_ID3D12RootSignature, (void**)&ui->rs);
    if (FAILED(hr)) goto fail;

    static const D3D12_INPUT_ELEMENT_DESC il[3] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd;
    memset(&pd, 0, sizeof pd);
    pd.pRootSignature = ui->rs;
    pd.VS.pShaderBytecode = vb->lpVtbl->GetBufferPointer(vb);
    pd.VS.BytecodeLength  = vb->lpVtbl->GetBufferSize(vb);
    pd.PS.pShaderBytecode = pb->lpVtbl->GetBufferPointer(pb);
    pd.PS.BytecodeLength  = pb->lpVtbl->GetBufferSize(pb);
    pd.InputLayout.pInputElementDescs = il;
    pd.InputLayout.NumElements = 3;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.DepthClipEnable = TRUE;
    pd.BlendState.RenderTarget[0].BlendEnable = TRUE;
    pd.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
    pd.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    pd.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    pd.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    pd.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    pd.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = UINT_MAX;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pd.SampleDesc.Count = 1;

    hr = ui->dev->lpVtbl->CreateGraphicsPipelineState(ui->dev, &pd,
        &IID_ID3D12PipelineState, (void**)&ui->pso_rgba8);
    if (FAILED(hr)) goto fail;

    pd.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (FAILED(ui->dev->lpVtbl->CreateGraphicsPipelineState(ui->dev, &pd,
            &IID_ID3D12PipelineState, (void**)&ui->pso_fp16))) {
        ui->pso_fp16 = NULL;
    }

    vb->lpVtbl->Release(vb);
    pb->lpVtbl->Release(pb);
    rsb->lpVtbl->Release(rsb);
    if (err) err->lpVtbl->Release(err);
    return 1;

fail:
    if (vb) vb->lpVtbl->Release(vb);
    if (pb) pb->lpVtbl->Release(pb);
    if (rsb) rsb->lpVtbl->Release(rsb);
    if (err) err->lpVtbl->Release(err);
    return 0;
}

static int acv_ui_build_font_atlas(AcvUiDraw* ui)
{
    uint8_t* pixels = (uint8_t*)calloc((size_t)ACV_UI_ATLAS_W * ACV_UI_ATLAS_H, 1);
    if (!pixels) return 0;

    /* Copy precomputed 8x-supersampled 8-bit SDF glyphs directly into the 512x256 atlas. */
    for (int g = 0; g < ACV_FONT_COUNT; g++) {
        int gx = (g % 16) * ACV_FONT_CELL;
        int gy = (g / 16) * ACV_FONT_CELL;
        const uint8_t* src = g_acv_font_sdf[g];
        for (int y = 0; y < ACV_FONT_CELL; y++) {
            memcpy(pixels + (size_t)(gy + y) * ACV_UI_ATLAS_W + (size_t)gx,
                   src + (size_t)y * ACV_FONT_CELL,
                   ACV_FONT_CELL);
        }
    }
    /* Solid white 16x16 block in bottom-right corner (d = 1.0 -> exact cov = 1.0) */
    for (int y = ACV_UI_ATLAS_H - 16; y < ACV_UI_ATLAS_H; y++) {
        for (int x = ACV_UI_ATLAS_W - 16; x < ACV_UI_ATLAS_W; x++) {
            pixels[(size_t)y * ACV_UI_ATLAS_W + (size_t)x] = 255u;
        }
    }

    D3D12_HEAP_PROPERTIES hp;
    memset(&hp, 0, sizeof hp);
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC td;
    memset(&td, 0, sizeof td);
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = ACV_UI_ATLAS_W;
    td.Height = ACV_UI_ATLAS_H;
    td.DepthOrArraySize = 1;
    td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hp, D3D12_HEAP_FLAG_NONE, &td,
            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&ui->font_tex))) {
        free(pixels);
        return 0;
    }

    const UINT row_pitch = ACV_UI_ATLAS_W; /* 512, aligned to D3D12_TEXTURE_DATA_PITCH_ALIGNMENT (256) */
    D3D12_HEAP_PROPERTIES hu;
    memset(&hu, 0, sizeof hu);
    hu.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd;
    memset(&bd, 0, sizeof bd);
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = (UINT64)row_pitch * ACV_UI_ATLAS_H;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hu, D3D12_HEAP_FLAG_NONE, &bd,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&ui->font_up))) {
        free(pixels);
        return 0;
    }

    void* mp = NULL;
    D3D12_RANGE nr = { 0, 0 };
    if (FAILED(ui->font_up->lpVtbl->Map(ui->font_up, 0, &nr, &mp)) || !mp) {
        free(pixels);
        return 0;
    }
    for (int y = 0; y < ACV_UI_ATLAS_H; y++) {
        memcpy((uint8_t*)mp + (size_t)y * row_pitch,
               pixels + (size_t)y * ACV_UI_ATLAS_W, ACV_UI_ATLAS_W);
    }
    ui->font_up->lpVtbl->Unmap(ui->font_up, 0, NULL);
    free(pixels);

    D3D12_DESCRIPTOR_HEAP_DESC shd;
    memset(&shd, 0, sizeof shd);
    shd.NumDescriptors = 1;
    shd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    shd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(ui->dev->lpVtbl->CreateDescriptorHeap(ui->dev, &shd,
            &IID_ID3D12DescriptorHeap, (void**)&ui->srv_heap)))
        return 0;

    D3D12_SHADER_RESOURCE_VIEW_DESC sv;
    memset(&sv, 0, sizeof sv);
    sv.Format = DXGI_FORMAT_R8_UNORM;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    D3D12_CPU_DESCRIPTOR_HANDLE sh;
    ui->srv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(ui->srv_heap, &sh);
    ui->dev->lpVtbl->CreateShaderResourceView(ui->dev, ui->font_tex, &sv, sh);
    return 1;
}

AcvUiDraw* acv_ui_create(void* device, void* queue, unsigned buffer_count)
{
    if (!device || !queue || buffer_count == 0) return NULL;
    if (buffer_count > ACV_UI_MAX_BUFFERS) buffer_count = ACV_UI_MAX_BUFFERS;

    AcvUiDraw* ui = (AcvUiDraw*)calloc(1, sizeof *ui);
    if (!ui) return NULL;
    ui->dev = (ID3D12Device*)device;
    ui->queue = (ID3D12CommandQueue*)queue;
    ui->buf_count = buffer_count;

    ui->cpu_verts = (AcvUiVert*)malloc((size_t)ACV_UI_MAX_VERTS * sizeof(AcvUiVert));
    if (!ui->cpu_verts) { acv_ui_destroy(ui); return NULL; }

    D3D12_DESCRIPTOR_HEAP_DESC rhd;
    memset(&rhd, 0, sizeof rhd);
    rhd.NumDescriptors = buffer_count;
    rhd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    if (FAILED(ui->dev->lpVtbl->CreateDescriptorHeap(ui->dev, &rhd,
            &IID_ID3D12DescriptorHeap, (void**)&ui->rtv_heap))) {
        acv_ui_destroy(ui); return NULL;
    }
    ui->rtv_inc = ui->dev->lpVtbl->GetDescriptorHandleIncrementSize(
        ui->dev, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    for (unsigned i = 0; i < buffer_count; i++) {
        if (FAILED(ui->dev->lpVtbl->CreateCommandAllocator(ui->dev, D3D12_COMMAND_LIST_TYPE_DIRECT,
                &IID_ID3D12CommandAllocator, (void**)&ui->alloc[i]))) {
            acv_ui_destroy(ui); return NULL;
        }
    }
    if (FAILED(ui->dev->lpVtbl->CreateCommandList(ui->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            ui->alloc[0], NULL, &IID_ID3D12GraphicsCommandList, (void**)&ui->cl))) {
        acv_ui_destroy(ui); return NULL;
    }
    ui->cl->lpVtbl->Close(ui->cl);

    if (FAILED(ui->dev->lpVtbl->CreateFence(ui->dev, 0, D3D12_FENCE_FLAG_NONE,
            &IID_ID3D12Fence, (void**)&ui->fence))) {
        acv_ui_destroy(ui); return NULL;
    }
    ui->fence_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!ui->fence_ev) { acv_ui_destroy(ui); return NULL; }

    D3D12_HEAP_PROPERTIES hu;
    memset(&hu, 0, sizeof hu);
    hu.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC vbd;
    memset(&vbd, 0, sizeof vbd);
    vbd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    vbd.Width = (UINT64)buffer_count * ACV_UI_MAX_VERTS * sizeof(AcvUiVert);
    vbd.Height = 1;
    vbd.DepthOrArraySize = 1;
    vbd.MipLevels = 1;
    vbd.SampleDesc.Count = 1;
    vbd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hu, D3D12_HEAP_FLAG_NONE, &vbd,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&ui->vb))) {
        acv_ui_destroy(ui); return NULL;
    }
    D3D12_RANGE nr = { 0, 0 };
    if (FAILED(ui->vb->lpVtbl->Map(ui->vb, 0, &nr, (void**)&ui->vb_mapped)) || !ui->vb_mapped) {
        acv_ui_destroy(ui); return NULL;
    }

    if (!acv_ui_build_pipelines(ui) || !acv_ui_build_font_atlas(ui)) {
        acv_ui_destroy(ui); return NULL;
    }
    return ui;
}

void acv_ui_destroy(AcvUiDraw* ui)
{
    if (!ui) return;
    int gpu_idle = 1;
    if (ui->fence && ui->fence_seq > 0) {
        gpu_idle = acv_ui_wait_fence(ui, ui->fence_seq, 5000);
        if (!gpu_idle && ui->dev &&
            ui->dev->lpVtbl->GetDeviceRemovedReason(ui->dev) != S_OK) {
            gpu_idle = 1; /* device removed: safe to release host objects */
        }
    }
    if (gpu_idle) {
        if (ui->vb) {
            if (ui->vb_mapped) ui->vb->lpVtbl->Unmap(ui->vb, 0, NULL);
            ui->vb->lpVtbl->Release(ui->vb);
        }
        if (ui->font_up)   ui->font_up->lpVtbl->Release(ui->font_up);
        if (ui->font_tex)  ui->font_tex->lpVtbl->Release(ui->font_tex);
        if (ui->srv_heap)  ui->srv_heap->lpVtbl->Release(ui->srv_heap);
        if (ui->rtv_heap)  ui->rtv_heap->lpVtbl->Release(ui->rtv_heap);
        if (ui->pso_fp16)  ui->pso_fp16->lpVtbl->Release(ui->pso_fp16);
        if (ui->pso_rgba8) ui->pso_rgba8->lpVtbl->Release(ui->pso_rgba8);
        if (ui->rs)        ui->rs->lpVtbl->Release(ui->rs);
        if (ui->cl)        ui->cl->lpVtbl->Release(ui->cl);
        for (unsigned i = 0; i < ACV_UI_MAX_BUFFERS; i++)
            if (ui->alloc[i]) ui->alloc[i]->lpVtbl->Release(ui->alloc[i]);
        if (ui->fence)     ui->fence->lpVtbl->Release(ui->fence);
        if (ui->fence_ev)  CloseHandle(ui->fence_ev);
    }
    free(ui->cpu_verts);
    free(ui);
}

void acv_ui_begin(AcvUiDraw* ui, unsigned win_w, unsigned win_h)
{
    if (!ui) return;
    ui->vert_n = 0;
    ui->cur_w = win_w ? win_w : 1280u;
    ui->cur_h = win_h ? win_h : 720u;
}

void acv_ui_rect(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t rgba)
{
    float c[4];
    acv_ui_unpack_rgba(rgba, c);
    acv_ui_push_quad(ui, x, y, x + w, y + h,
                     ACV_UI_WHITE_U, ACV_UI_WHITE_V, ACV_UI_WHITE_U, ACV_UI_WHITE_V, c, c);
}

void acv_ui_rect_grad_v(AcvUiDraw* ui, float x, float y, float w, float h,
                        uint32_t top_rgba, uint32_t bot_rgba)
{
    float ct[4], cb[4];
    acv_ui_unpack_rgba(top_rgba, ct);
    acv_ui_unpack_rgba(bot_rgba, cb);
    acv_ui_push_quad(ui, x, y, x + w, y + h,
                     ACV_UI_WHITE_U, ACV_UI_WHITE_V, ACV_UI_WHITE_U, ACV_UI_WHITE_V, ct, cb);
}

void acv_ui_rect_grad_h(AcvUiDraw* ui, float x, float y, float w, float h,
                        uint32_t left_rgba, uint32_t right_rgba)
{
    if (!ui || !ui->cpu_verts || ui->vert_n + 6 > ACV_UI_MAX_VERTS) return;
    float cl[4], cr[4];
    acv_ui_unpack_rgba(left_rgba, cl);
    acv_ui_unpack_rgba(right_rgba, cr);
    const float u = ACV_UI_WHITE_U, v = ACV_UI_WHITE_V;
    const float x1 = x + w, y1 = y + h;
    AcvUiVert* out = &ui->cpu_verts[ui->vert_n];
    out[0] = (AcvUiVert){ x,  y,  u, v, cl[0], cl[1], cl[2], cl[3] };
    out[1] = (AcvUiVert){ x1, y,  u, v, cr[0], cr[1], cr[2], cr[3] };
    out[2] = (AcvUiVert){ x1, y1, u, v, cr[0], cr[1], cr[2], cr[3] };
    out[3] = (AcvUiVert){ x,  y,  u, v, cl[0], cl[1], cl[2], cl[3] };
    out[4] = (AcvUiVert){ x1, y1, u, v, cr[0], cr[1], cr[2], cr[3] };
    out[5] = (AcvUiVert){ x,  y1, u, v, cl[0], cl[1], cl[2], cl[3] };
    ui->vert_n += 6;
}

void acv_ui_tri(AcvUiDraw* ui, float x0, float y0, float x1, float y1,
                float x2, float y2, uint32_t rgba)
{
    if (!ui || !ui->cpu_verts || ui->vert_n + 3 > ACV_UI_MAX_VERTS) return;
    float c[4];
    acv_ui_unpack_rgba(rgba, c);
    const float u = ACV_UI_WHITE_U, v = ACV_UI_WHITE_V;
    AcvUiVert* out = &ui->cpu_verts[ui->vert_n];
    out[0] = (AcvUiVert){ x0, y0, u, v, c[0], c[1], c[2], c[3] };
    out[1] = (AcvUiVert){ x1, y1, u, v, c[0], c[1], c[2], c[3] };
    out[2] = (AcvUiVert){ x2, y2, u, v, c[0], c[1], c[2], c[3] };
    ui->vert_n += 3;
}

void acv_ui_line(AcvUiDraw* ui, float x0, float y0, float x1, float y1,
                 float thickness, uint32_t rgba)
{
    if (!ui || !ui->cpu_verts || ui->vert_n + 6 > ACV_UI_MAX_VERTS || thickness <= 0.0f) return;
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-4f) return;
    const float nx = (-dy / len) * (thickness * 0.5f);
    const float ny = ( dx / len) * (thickness * 0.5f);
    float c[4];
    acv_ui_unpack_rgba(rgba, c);
    const float u = ACV_UI_WHITE_U, v = ACV_UI_WHITE_V;
    AcvUiVert* out = &ui->cpu_verts[ui->vert_n];
    out[0] = (AcvUiVert){ x0 + nx, y0 + ny, u, v, c[0], c[1], c[2], c[3] };
    out[1] = (AcvUiVert){ x1 + nx, y1 + ny, u, v, c[0], c[1], c[2], c[3] };
    out[2] = (AcvUiVert){ x1 - nx, y1 - ny, u, v, c[0], c[1], c[2], c[3] };
    out[3] = (AcvUiVert){ x0 + nx, y0 + ny, u, v, c[0], c[1], c[2], c[3] };
    out[4] = (AcvUiVert){ x1 - nx, y1 - ny, u, v, c[0], c[1], c[2], c[3] };
    out[5] = (AcvUiVert){ x0 - nx, y0 - ny, u, v, c[0], c[1], c[2], c[3] };
    ui->vert_n += 6;
}

void acv_ui_border(AcvUiDraw* ui, float x, float y, float w, float h,
                   float thickness, uint32_t rgba)
{
    if (thickness <= 0.0f) return;
    acv_ui_rect(ui, x, y, w, thickness, rgba);
    acv_ui_rect(ui, x, y + h - thickness, w, thickness, rgba);
    acv_ui_rect(ui, x, y + thickness, thickness, h - 2.0f * thickness, rgba);
    acv_ui_rect(ui, x + w - thickness, y + thickness, thickness, h - 2.0f * thickness, rgba);
}

static int acv_glyph_index(unsigned char ch)
{
    if (ch < ACV_FONT_FIRST || ch >= ACV_FONT_FIRST + ACV_FONT_COUNT)
        ch = '?';
    return (int)(ch - ACV_FONT_FIRST);
}

static float acv_glyph_advance(int g, float scale)
{
    return ((float)g_acv_font_adv16[g] / 16.0f) * scale;
}

static void acv_push_glyph(AcvUiDraw* ui, int g, float cx, float y, float scale, const float c[4])
{
    if (g <= 0) return;
    const float cell_px = ((float)ACV_FONT_CELL / (float)ACV_FONT_INNER) * (float)ACV_FONT_H * scale;
    const float pad_px  = ((float)ACV_FONT_PAD  / (float)ACV_FONT_INNER) * (float)ACV_FONT_H * scale;
    const float xoff_px = ((float)g_acv_font_xoff16[g] / 16.0f) * scale;

    /* Snap glyph quad origin to integer pixels so stems stay sharp and evenly weighted. */
    const float gx0 = floorf(cx - xoff_px + 0.5f);
    const float gy0 = floorf(y - pad_px + 0.5f);
    const float gx1 = gx0 + cell_px;
    const float gy1 = gy0 + cell_px;

    const float tx = (float)((g % 16) * ACV_FONT_CELL);
    const float ty = (float)((g / 16) * ACV_FONT_CELL);
    const float u0 = (tx + 0.5f) / (float)ACV_UI_ATLAS_W;
    const float v0 = (ty + 0.5f) / (float)ACV_UI_ATLAS_H;
    const float u1 = (tx + (float)ACV_FONT_CELL - 0.5f) / (float)ACV_UI_ATLAS_W;
    const float v1 = (ty + (float)ACV_FONT_CELL - 0.5f) / (float)ACV_UI_ATLAS_H;
    acv_ui_push_quad(ui, gx0, gy0, gx1, gy1, u0, v0, u1, v1, c, c);
}

float acv_ui_text_width(const char* text, float scale)
{
    if (!text || scale <= 0.0f) return 0.0f;
    float w = 0.0f;
    for (const unsigned char* p = (const unsigned char*)text; *p; p++) {
        w += acv_glyph_advance(acv_glyph_index(*p), scale);
    }
    return w;
}

void acv_ui_text_clipped(AcvUiDraw* ui, float x, float y, float scale, float max_w,
                         uint32_t rgba, const char* text)
{
    if (!ui || !text || scale <= 0.0f) return;
    float c[4];
    acv_ui_unpack_rgba(rgba, c);

    const float dot_adv = acv_glyph_advance(acv_glyph_index('.'), scale);
    const float ellip_w = dot_adv * 3.0f;
    const int need_clip = (max_w > 0.0f && acv_ui_text_width(text, scale) > max_w + 0.5f);
    const float limit = need_clip ? (max_w > ellip_w ? (max_w - ellip_w) : max_w) : 0.0f;

    float cx = x;
    int clipped = 0;
    for (const unsigned char* p = (const unsigned char*)text; *p; p++) {
        int g = acv_glyph_index(*p);
        float adv = acv_glyph_advance(g, scale);
        if (need_clip && (cx + adv - x) > limit) {
            clipped = 1;
            break;
        }
        acv_push_glyph(ui, g, cx, y, scale, c);
        cx += adv;
    }
    if (clipped && max_w > ellip_w) {
        int dg = acv_glyph_index('.');
        for (int i = 0; i < 3; i++) {
            acv_push_glyph(ui, dg, cx, y, scale, c);
            cx += dot_adv;
        }
    }
}

void acv_ui_text(AcvUiDraw* ui, float x, float y, float scale, uint32_t rgba, const char* text)
{
    acv_ui_text_clipped(ui, x, y, scale, 0.0f, rgba, text);
}

void acv_ui_end_and_submit(AcvUiDraw* ui, void* back_buffer, unsigned index,
                           unsigned win_w, unsigned win_h)
{
    if (!ui || !back_buffer || ui->vert_n == 0 || !win_w || !win_h) return;
    const unsigned slot = index % ui->buf_count;
    if (!acv_ui_wait_fence(ui, ui->slot_fence[slot], 5000)) return;

    ID3D12Resource* bb = (ID3D12Resource*)back_buffer;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    ui->rtv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(ui->rtv_heap, &rtv);
    rtv.ptr += (SIZE_T)slot * ui->rtv_inc;
    if (ui->rt_seen[slot] != bb) {
        ui->dev->lpVtbl->CreateRenderTargetView(ui->dev, bb, NULL, rtv);
        ui->rt_seen[slot] = bb;
    }

    AcvUiVert* dst = ui->vb_mapped + (size_t)slot * ACV_UI_MAX_VERTS;
    memcpy(dst, ui->cpu_verts, (size_t)ui->vert_n * sizeof(AcvUiVert));

    if (FAILED(ui->alloc[slot]->lpVtbl->Reset(ui->alloc[slot]))) return;
    if (FAILED(ui->cl->lpVtbl->Reset(ui->cl, ui->alloc[slot], NULL))) return;

    int uploading_font = 0;
    if (!ui->font_uploaded) {
        D3D12_TEXTURE_COPY_LOCATION dloc, sloc;
        memset(&dloc, 0, sizeof dloc);
        memset(&sloc, 0, sizeof sloc);
        dloc.pResource = ui->font_tex;
        dloc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        sloc.pResource = ui->font_up;
        sloc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        sloc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8_UNORM;
        sloc.PlacedFootprint.Footprint.Width = ACV_UI_ATLAS_W;
        sloc.PlacedFootprint.Footprint.Height = ACV_UI_ATLAS_H;
        sloc.PlacedFootprint.Footprint.Depth = 1;
        sloc.PlacedFootprint.Footprint.RowPitch = ACV_UI_ATLAS_W;
        ui->cl->lpVtbl->CopyTextureRegion(ui->cl, &dloc, 0, 0, 0, &sloc, NULL);

        D3D12_RESOURCE_BARRIER fb;
        memset(&fb, 0, sizeof fb);
        fb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        fb.Transition.pResource = ui->font_tex;
        fb.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        fb.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        fb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &fb);
        uploading_font = 1;
    }

    D3D12_RESOURCE_BARRIER br;
    memset(&br, 0, sizeof br);
    br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    br.Transition.pResource = bb;
    br.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    br.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    br.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &br);

    const unsigned fmt = rsx_d3d12_back_buffer_format();
    ID3D12PipelineState* pso = (fmt == (unsigned)DXGI_FORMAT_R16G16B16A16_FLOAT)
                             ? ui->pso_fp16 : ui->pso_rgba8;
    if (!pso) {
        br.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        br.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &br);
        ui->cl->lpVtbl->Close(ui->cl);
        return;
    }
    float ui_scale = 1.0f;
    int srgb = 0;
    const int hdr = rsx_d3d12_hdr(&ui_scale, &srgb);
    const float cb[4] = {
        1.0f / (float)win_w,
        1.0f / (float)win_h,
        hdr ? ui_scale : 1.0f,
        hdr ? (srgb ? 2.0f : 1.0f) : 0.0f
    };

    const D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)win_w, (float)win_h, 0.0f, 1.0f };
    const D3D12_RECT sc = { 0, 0, (LONG)win_w, (LONG)win_h };
    ui->cl->lpVtbl->OMSetRenderTargets(ui->cl, 1, &rtv, FALSE, NULL);
    ui->cl->lpVtbl->RSSetViewports(ui->cl, 1, &vp);
    ui->cl->lpVtbl->RSSetScissorRects(ui->cl, 1, &sc);
    ui->cl->lpVtbl->SetGraphicsRootSignature(ui->cl, ui->rs);
    ui->cl->lpVtbl->SetPipelineState(ui->cl, pso);
    ui->cl->lpVtbl->SetDescriptorHeaps(ui->cl, 1, &ui->srv_heap);
    ui->cl->lpVtbl->SetGraphicsRoot32BitConstants(ui->cl, 0, 4, cb, 0);
    D3D12_GPU_DESCRIPTOR_HANDLE gh;
    ui->srv_heap->lpVtbl->GetGPUDescriptorHandleForHeapStart(ui->srv_heap, &gh);
    ui->cl->lpVtbl->SetGraphicsRootDescriptorTable(ui->cl, 1, gh);

    D3D12_VERTEX_BUFFER_VIEW vbv;
    vbv.BufferLocation = ui->vb->lpVtbl->GetGPUVirtualAddress(ui->vb)
                       + (UINT64)slot * ACV_UI_MAX_VERTS * sizeof(AcvUiVert);
    vbv.SizeInBytes = ui->vert_n * (UINT)sizeof(AcvUiVert);
    vbv.StrideInBytes = (UINT)sizeof(AcvUiVert);
    ui->cl->lpVtbl->IASetVertexBuffers(ui->cl, 0, 1, &vbv);
    ui->cl->lpVtbl->IASetPrimitiveTopology(ui->cl, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ui->cl->lpVtbl->DrawInstanced(ui->cl, ui->vert_n, 1, 0, 0);

    br.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    br.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &br);

    if (SUCCEEDED(ui->cl->lpVtbl->Close(ui->cl))) {
        ID3D12CommandList* lists[1] = { (ID3D12CommandList*)ui->cl };
        ui->queue->lpVtbl->ExecuteCommandLists(ui->queue, 1, lists);
        if (uploading_font) ui->font_uploaded = 1;
        const uint64_t next_seq = ui->fence_seq + 1;
        if (SUCCEEDED(ui->queue->lpVtbl->Signal(ui->queue, ui->fence, next_seq))) {
            ui->fence_seq = next_seq;
            ui->slot_fence[slot] = next_seq;
        } else {
            ui->slot_fence[slot] = UINT64_MAX;
        }
    }
}

#else
AcvUiDraw* acv_ui_create(void* d, void* q, unsigned n) { (void)d; (void)q; (void)n; return NULL; }
void acv_ui_destroy(AcvUiDraw* ui) { (void)ui; }
void acv_ui_begin(AcvUiDraw* ui, unsigned w, unsigned h) { (void)ui; (void)w; (void)h; }
void acv_ui_rect(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t c)
{ (void)ui; (void)x; (void)y; (void)w; (void)h; (void)c; }
void acv_ui_rect_grad_v(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t t, uint32_t b)
{ (void)ui; (void)x; (void)y; (void)w; (void)h; (void)t; (void)b; }
void acv_ui_rect_grad_h(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t l, uint32_t r)
{ (void)ui; (void)x; (void)y; (void)w; (void)h; (void)l; (void)r; }
void acv_ui_tri(AcvUiDraw* ui, float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c)
{ (void)ui; (void)x0; (void)y0; (void)x1; (void)y1; (void)x2; (void)y2; (void)c; }
void acv_ui_line(AcvUiDraw* ui, float x0, float y0, float x1, float y1, float t, uint32_t c)
{ (void)ui; (void)x0; (void)y0; (void)x1; (void)y1; (void)t; (void)c; }
void acv_ui_border(AcvUiDraw* ui, float x, float y, float w, float h, float t, uint32_t c)
{ (void)ui; (void)x; (void)y; (void)w; (void)h; (void)t; (void)c; }
void acv_ui_text(AcvUiDraw* ui, float x, float y, float s, uint32_t c, const char* t)
{ (void)ui; (void)x; (void)y; (void)s; (void)c; (void)t; }
void acv_ui_text_clipped(AcvUiDraw* ui, float x, float y, float s, float m, uint32_t c, const char* t)
{ (void)ui; (void)x; (void)y; (void)s; (void)m; (void)c; (void)t; }
float acv_ui_text_width(const char* t, float s) { (void)t; (void)s; return 0.0f; }
void acv_ui_end_and_submit(AcvUiDraw* ui, void* bb, unsigned i, unsigned w, unsigned h)
{ (void)ui; (void)bb; (void)i; (void)w; (void)h; }
#endif
