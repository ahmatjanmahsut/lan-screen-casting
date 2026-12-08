#include "FramePipeline.h"

#include <d3dcompiler.h>

#include <QDebug>
#include <QLoggingCategory>

#include <algorithm>
#include <cstring>

Q_LOGGING_CATEGORY(lcPipeline, "lsc.capture.pipeline")

namespace lsc {
namespace {

constexpr const char* kCursorShader = R"(
cbuffer Params : register(b0)
{
    float4 dst;       // x, y, w, h（像素）
    float2 invSize;   // 1/width, 1/height
    float2 pad;
};

Texture2D cursorTex : register(t0);
SamplerState samp : register(s0);

float2 uvTable(uint i)
{
    if (i == 0) return float2(0.0, 0.0);
    if (i == 1) return float2(1.0, 0.0);
    if (i == 2) return float2(0.0, 1.0);
    if (i == 3) return float2(0.0, 1.0);
    if (i == 4) return float2(1.0, 0.0);
    return float2(1.0, 1.0);
}

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID)
{
    float2 uv = uvTable(vid);
    float2 px = dst.xy + uv * dst.zw;
    float2 ndc = float2(px.x * invSize.x * 2.0 - 1.0, 1.0 - px.y * invSize.y * 2.0);
    VSOut o;
    o.pos = float4(ndc, 0.0, 1.0);
    o.uv = uv;
    return o;
}

float4 PSMain(VSOut i) : SV_Target
{
    return cursorTex.Sample(samp, i.uv);
}
)";

struct CursorParams {
    float dst[4];
    float invSize[2];
    float pad[2];
};

// 将 DXGI 光标形状转为 BGRA（直通 alpha）。
// MONOCHROME / MASKED_COLOR 无法逐像素与桌面做 XOR（GPU 仅做 alpha 混合），
// 这里按常见实现做近似：透明处丢弃，反色处画白。
QByteArray shapeToBgra(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& shape, const QByteArray& data,
                       int* outW, int* outH) {
    const int w = int(shape.Width);
    const int h = int(shape.Height);
    if (w <= 0 || h <= 0) return {};
    *outW = w;
    *outH = h;
    const uchar* src = reinterpret_cast<const uchar*>(data.constData());

    if (shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
        const int need = w * h * 4;
        if (data.size() < need) return {};
        return data.left(need);
    }

    if (shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
        const int pitch = int(shape.Pitch);
        QByteArray out(w * h * 4, Qt::Uninitialized);
        uchar* dst = reinterpret_cast<uchar*>(out.data());
        for (int y = 0; y < h; ++y) {
            const int andRow = y;
            const int xorRow = y + h;
            for (int x = 0; x < w; ++x) {
                const int byteIdx = x / 8;
                const int bitIdx = 7 - (x % 8);
                bool andBit = false;
                bool xorBit = false;
                if (andRow * pitch + byteIdx < data.size())
                    andBit = ((src[andRow * pitch + byteIdx] >> bitIdx) & 1) != 0;
                if (xorRow * pitch + byteIdx < data.size())
                    xorBit = ((src[xorRow * pitch + byteIdx] >> bitIdx) & 1) != 0;
                uchar b = 0, g = 0, r = 0, a = 0;
                if (andBit && !xorBit) {
                    a = 0;  // 透明
                } else if (!andBit && !xorBit) {
                    a = 255;  // 黑
                } else {
                    a = 255;  // 白 / 反色近似
                    b = g = r = 255;
                }
                uchar* p = dst + (y * w + x) * 4;
                p[0] = b;
                p[1] = g;
                p[2] = r;
                p[3] = a;
            }
        }
        return out;
    }

    if (shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
        const int need = w * h * 4;
        if (data.size() < need) return {};
        QByteArray out = data.left(need);
        uchar* dst = reinterpret_cast<uchar*>(out.data());
        for (int i = 0; i < w * h; ++i) {
            uchar* p = dst + i * 4;
            if (p[3] == 0) {
                // XOR 掩码：近似为白色（真正 XOR 需要桌面像素参与，GPU 混合做不到）
                p[0] = 255;
                p[1] = 255;
                p[2] = 255;
                p[3] = 255;
            }
        }
        return out;
    }
    return {};
}

QRect clampRect(const QRect& r, int width, int height) {
    QRect out = r.normalized();
    out &= QRect(0, 0, width, height);
    return out;
}

}  // namespace

FramePipeline::~FramePipeline() { shutdown(); }

bool FramePipeline::initialize(ID3D11Device* device, ID3D11DeviceContext* context, int outWidth,
                               int outHeight) {
    if (!device || !context) return false;
    m_device = device;
    m_context = context;
    m_outWidth = std::max(16, outWidth & ~1);
    m_outHeight = std::max(16, outHeight & ~1);

    if (FAILED(device->QueryInterface(__uuidof(ID3D11VideoDevice),
                                      reinterpret_cast<void**>(&m_videoDevice)))) {
        m_lastError = QStringLiteral("设备不支持 ID3D11VideoDevice");
        return false;
    }
    if (FAILED(context->QueryInterface(__uuidof(ID3D11VideoContext),
                                       reinterpret_cast<void**>(&m_videoContext)))) {
        m_lastError = QStringLiteral("设备不支持 ID3D11VideoContext");
        return false;
    }
    return true;
}

void FramePipeline::shutdown() {
    releaseViews();
    for (int i = 0; i < kPoolSize; ++i) {
        if (m_nv12[i]) {
            m_nv12[i]->Release();
            m_nv12[i] = nullptr;
        }
        m_outputViews[i] = nullptr;
    }
    if (m_desktopCopy) {
        m_desktopCopy->Release();
        m_desktopCopy = nullptr;
    }
    if (m_videoProcessor) {
        m_videoProcessor->Release();
        m_videoProcessor = nullptr;
    }
    if (m_vpEnum) {
        m_vpEnum->Release();
        m_vpEnum = nullptr;
    }
    if (m_videoContext) {
        m_videoContext->Release();
        m_videoContext = nullptr;
    }
    if (m_videoDevice) {
        m_videoDevice->Release();
        m_videoDevice = nullptr;
    }
    if (m_cursorSrv) {
        m_cursorSrv->Release();
        m_cursorSrv = nullptr;
    }
    if (m_cursorTexture) {
        m_cursorTexture->Release();
        m_cursorTexture = nullptr;
    }
    if (m_cursorParams) {
        m_cursorParams->Release();
        m_cursorParams = nullptr;
    }
    if (m_cursorVs) {
        m_cursorVs->Release();
        m_cursorVs = nullptr;
    }
    if (m_cursorPs) {
        m_cursorPs->Release();
        m_cursorPs = nullptr;
    }
    if (m_alphaBlend) {
        m_alphaBlend->Release();
        m_alphaBlend = nullptr;
    }
    if (m_linearSampler) {
        m_linearSampler->Release();
        m_linearSampler = nullptr;
    }
    m_shaderReady = false;
    m_nv12W = m_nv12H = 0;
    m_desktopW = m_desktopH = 0;
}

void FramePipeline::releaseViews() {
    if (m_inputView) {
        m_inputView->Release();
        m_inputView = nullptr;
    }
    for (int i = 0; i < kPoolSize; ++i) {
        if (m_outputViews[i]) {
            m_outputViews[i]->Release();
            m_outputViews[i] = nullptr;
        }
    }
}

bool FramePipeline::setOutputSize(int width, int height) {
    width = std::max(16, width & ~1);
    height = std::max(16, height & ~1);
    if (width == m_outWidth && height == m_outHeight) return true;
    m_outWidth = width;
    m_outHeight = height;
    releaseViews();
    for (int i = 0; i < kPoolSize; ++i) {
        if (m_nv12[i]) {
            m_nv12[i]->Release();
            m_nv12[i] = nullptr;
        }
    }
    m_nv12W = m_nv12H = 0;
    return true;
}

bool FramePipeline::setSourceRect(const QRect& rect) {
    if (m_sourceRect == rect) return true;
    m_sourceRect = rect;
    releaseViews();
    if (m_desktopCopy) {
        m_desktopCopy->Release();
        m_desktopCopy = nullptr;
        m_desktopW = m_desktopH = 0;
    }
    return true;
}

void FramePipeline::setCursorEnabled(bool enabled) { m_cursorEnabled = enabled; }

bool FramePipeline::ensureResources(int desktopWidth, int desktopHeight) {
    const QRect src = m_sourceRect.isEmpty() ? QRect(0, 0, desktopWidth, desktopHeight)
                                             : clampRect(m_sourceRect, desktopWidth, desktopHeight);
    if (src.isEmpty()) {
        m_lastError = QStringLiteral("源区域越界");
        return false;
    }

    if (!m_desktopCopy || m_desktopW != src.width() || m_desktopH != src.height()) {
        if (m_desktopCopy) {
            m_desktopCopy->Release();
            m_desktopCopy = nullptr;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(src.width());
        desc.Height = UINT(src.height());
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_desktopCopy))) {
            m_lastError = QStringLiteral("创建中间纹理失败");
            return false;
        }
        m_desktopW = src.width();
        m_desktopH = src.height();
    }

    if (!m_nv12[0] || m_nv12W != m_outWidth || m_nv12H != m_outHeight) {
        for (int i = 0; i < kPoolSize; ++i) {
            if (m_nv12[i]) {
                m_nv12[i]->Release();
                m_nv12[i] = nullptr;
            }
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = UINT(m_outWidth);
        desc.Height = UINT(m_outHeight);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        for (int i = 0; i < kPoolSize; ++i) {
            if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_nv12[i]))) {
                m_lastError = QStringLiteral("创建 NV12 纹理失败（显卡不支持 NV12 渲染目标）");
                return false;
            }
        }
        m_nv12W = m_outWidth;
        m_nv12H = m_outHeight;
        m_poolIndex = 0;
    }

    const bool needRebuild = !m_videoProcessor || !m_vpEnum ||
                             m_srcSizeForProcessor != src.size() ||
                             m_outSizeForProcessor != QSize(m_outWidth, m_outHeight);
    if (needRebuild) {
        if (!rebuildVideoProcessor()) return false;
        m_srcSizeForProcessor = src.size();
        m_outSizeForProcessor = QSize(m_outWidth, m_outHeight);
    }

    if (!m_inputView) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
        ivd.FourCC = 0;
        ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        ivd.Texture2D.MipSlice = 0;
        ivd.Texture2D.ArraySlice = 0;
        if (FAILED(m_videoDevice->CreateVideoProcessorInputView(m_desktopCopy, m_vpEnum, &ivd,
                                                                &m_inputView))) {
            m_lastError = QStringLiteral("创建视频处理器输入视图失败");
            return false;
        }
    }
    return true;
}

bool FramePipeline::rebuildVideoProcessor() {
    releaseViews();
    if (m_videoProcessor) {
        m_videoProcessor->Release();
        m_videoProcessor = nullptr;
    }
    if (m_vpEnum) {
        m_vpEnum->Release();
        m_vpEnum = nullptr;
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputWidth = UINT(m_desktopW);
    content.InputHeight = UINT(m_desktopH);
    content.OutputWidth = UINT(m_outWidth);
    content.OutputHeight = UINT(m_outHeight);
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if (FAILED(m_videoDevice->CreateVideoProcessorEnumerator(&content, &m_vpEnum))) {
        m_lastError = QStringLiteral("创建视频处理器枚举器失败");
        return false;
    }
    if (FAILED(m_videoDevice->CreateVideoProcessor(m_vpEnum, 0, &m_videoProcessor))) {
        m_lastError = QStringLiteral("创建视频处理器失败");
        return false;
    }

    m_videoContext->VideoProcessorSetStreamFrameFormat(m_videoProcessor, 0,
                                                       D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    RECT srcRect{0, 0, LONG(m_desktopW), LONG(m_desktopH)};
    m_videoContext->VideoProcessorSetStreamSourceRect(m_videoProcessor, 0, TRUE, &srcRect);
    RECT dstRect{0, 0, LONG(m_outWidth), LONG(m_outHeight)};
    m_videoContext->VideoProcessorSetStreamDestRect(m_videoProcessor, 0, TRUE, &dstRect);
    m_videoContext->VideoProcessorSetOutputTargetRect(m_videoProcessor, FALSE, nullptr);

    for (int i = 0; i < kPoolSize; ++i) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
        ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ovd.Texture2D.MipSlice = 0;
        if (FAILED(m_videoDevice->CreateVideoProcessorOutputView(m_nv12[i], m_vpEnum, &ovd,
                                                                 &m_outputViews[i]))) {
            m_lastError = QStringLiteral("创建视频处理器输出视图失败");
            return false;
        }
    }
    m_poolIndex = 0;
    return true;
}

bool FramePipeline::buildCursorShader() {
    if (m_shaderReady) return true;
    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    ID3DBlob* err = nullptr;
    UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    HRESULT hr = D3DCompile(kCursorShader, strlen(kCursorShader), "cursor.hlsl", nullptr, nullptr,
                            "VSMain", "vs_5_0", flags, 0, &vsBlob, &err);
    if (FAILED(hr)) {
        qCWarning(lcPipeline) << "光标顶点着色器编译失败:" << (err ? (const char*)err->GetBufferPointer() : "");
        if (err) err->Release();
        return false;
    }
    hr = D3DCompile(kCursorShader, strlen(kCursorShader), "cursor.hlsl", nullptr, nullptr, "PSMain",
                    "ps_5_0", flags, 0, &psBlob, &err);
    if (FAILED(hr)) {
        qCWarning(lcPipeline) << "光标像素着色器编译失败:" << (err ? (const char*)err->GetBufferPointer() : "");
        if (err) err->Release();
        vsBlob->Release();
        return false;
    }
    const HRESULT vsHr = m_device->CreateVertexShader(vsBlob->GetBufferPointer(),
                                                      vsBlob->GetBufferSize(), nullptr, &m_cursorVs);
    const HRESULT psHr = m_device->CreatePixelShader(psBlob->GetBufferPointer(),
                                                     psBlob->GetBufferSize(), nullptr, &m_cursorPs);
    vsBlob->Release();
    psBlob->Release();
    if (FAILED(vsHr) || FAILED(psHr)) return false;

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(CursorParams);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_cursorParams))) return false;

    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable = TRUE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(m_device->CreateBlendState(&blend, &m_alphaBlend))) return false;

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(m_device->CreateSamplerState(&samp, &m_linearSampler))) return false;

    m_shaderReady = true;
    return true;
}

bool FramePipeline::rebuildCursorTexture(int width, int height) {
    if (m_cursorSrv) {
        m_cursorSrv->Release();
        m_cursorSrv = nullptr;
    }
    if (m_cursorTexture) {
        m_cursorTexture->Release();
        m_cursorTexture = nullptr;
    }
    m_cursorTexW = m_cursorTexH = 0;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(width);
    desc.Height = UINT(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_cursorTexture))) return false;
    m_cursorTexW = width;
    m_cursorTexH = height;
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = desc.Format;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    if (FAILED(m_device->CreateShaderResourceView(m_cursorTexture, &srv, &m_cursorSrv))) return false;
    return true;
}

void FramePipeline::updateCursor(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& shape, const QByteArray& data,
                                 QPoint position, bool visible) {
    m_cursorPos = position;
    m_cursorVisible = visible;
    if (data.isEmpty() && shape.Width == 0) {
        m_cursorDirty = false;
        return;
    }
    const bool shapeChanged = shape.Width != m_cursorShape.Width ||
                              shape.Height != m_cursorShape.Height || shape.Type != m_cursorShape.Type;
    m_cursorShape = shape;
    if (shapeChanged || data.size() > 0) {
        int w = 0, h = 0;
        const QByteArray bgra = shapeToBgra(shape, data, &w, &h);
        if (bgra.isEmpty()) {
            m_cursorDirty = false;
            return;
        }
        if (!m_shaderReady && !buildCursorShader()) {
            m_cursorDirty = false;
            return;
        }
        if (!m_cursorTexture || m_cursorTexW != w || m_cursorTexH != h) {
            if (!rebuildCursorTexture(w, h)) {
                m_cursorDirty = false;
                return;
            }
        }
        const D3D11_BOX box{0, 0, 0, UINT(w), UINT(h), 1};
        m_context->UpdateSubresource(m_cursorTexture, 0, &box, bgra.constData(), UINT(w * 4), 0);
        m_cursorDirty = true;
    }
}

void FramePipeline::moveCursor(QPoint position, bool visible) {
    m_cursorPos = position;
    m_cursorVisible = visible;
}

bool FramePipeline::drawCursor(ID3D11Texture2D* target, int desktopWidth, int desktopHeight) {
    Q_UNUSED(desktopWidth)
    Q_UNUSED(desktopHeight)
    if (!m_shaderReady || !m_cursorTexture || !m_cursorSrv || !m_cursorVisible) return true;

    const int cw = int(m_cursorShape.Width);
    const int ch = int(m_cursorShape.Height);
    if (cw <= 0 || ch <= 0) return true;

    QPoint pos = m_cursorPos;
    if (!m_sourceRect.isEmpty()) pos -= m_sourceRect.topLeft();
    if (pos.x() + cw <= 0 || pos.y() + ch <= 0 || pos.x() >= m_desktopW || pos.y() >= m_desktopH) {
        return true;
    }

    CursorParams params{};
    params.dst[0] = float(pos.x());
    params.dst[1] = float(pos.y());
    params.dst[2] = float(cw);
    params.dst[3] = float(ch);
    params.invSize[0] = 1.0f / float(m_desktopW);
    params.invSize[1] = 1.0f / float(m_desktopH);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_context->Map(m_cursorParams, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    std::memcpy(mapped.pData, &params, sizeof(params));
    m_context->Unmap(m_cursorParams, 0);

    D3D11_VIEWPORT vp{0.0f, 0.0f, float(m_desktopW), float(m_desktopH), 0.0f, 1.0f};
    m_context->RSSetViewports(1, &vp);
    // 通过 RTV 临时包装目标纹理
    D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    rtvDesc.Texture2D.MipSlice = 0;
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(m_device->CreateRenderTargetView(target, &rtvDesc, &rtv))) return false;

    const float blendFactor[4] = {0, 0, 0, 0};
    m_context->OMSetRenderTargets(1, &rtv, nullptr);
    m_context->OMSetBlendState(m_alphaBlend, blendFactor, 0xFFFFFFFF);
    m_context->VSSetShader(m_cursorVs, nullptr, 0);
    m_context->PSSetShader(m_cursorPs, nullptr, 0);
    m_context->PSSetConstantBuffers(0, 1, &m_cursorParams);
    m_context->PSSetShaderResources(0, 1, &m_cursorSrv);
    m_context->PSSetSamplers(0, 1, &m_linearSampler);
    m_context->IASetInputLayout(nullptr);
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->Draw(6, 0);

    ID3D11RenderTargetView* nullRtv = nullptr;
    m_context->OMSetRenderTargets(1, &nullRtv, nullptr);
    rtv->Release();
    m_cursorDirty = false;
    return true;
}

TexturePtr FramePipeline::process(ID3D11Texture2D* desktop, int desktopWidth, int desktopHeight,
                                  quint64 frameId, qint64 ptsUs) {
    Q_UNUSED(frameId)
    Q_UNUSED(ptsUs)
    if (!desktop) return nullptr;
    if (!ensureResources(desktopWidth, desktopHeight)) return nullptr;
    if (!m_videoProcessor) return nullptr;

    const QRect src = m_sourceRect.isEmpty() ? QRect(0, 0, desktopWidth, desktopHeight)
                                             : clampRect(m_sourceRect, desktopWidth, desktopHeight);
    if (src.isEmpty()) return nullptr;

    D3D11_BOX box{};
    box.left = UINT(src.left());
    box.top = UINT(src.top());
    box.front = 0;
    box.right = UINT(src.left() + src.width());
    box.bottom = UINT(src.top() + src.height());
    box.back = 1;
    m_context->CopySubresourceRegion(m_desktopCopy, 0, 0, 0, 0, desktop, 0, &box);

    if (m_cursorEnabled && m_cursorVisible && m_cursorTexture) {
        if (!buildCursorShader()) {
            m_lastError = QStringLiteral("光标着色器不可用");
        } else {
            drawCursor(m_desktopCopy, desktopWidth, desktopHeight);
        }
    }

    const int idx = m_poolIndex;
    m_poolIndex = (m_poolIndex + 1) % kPoolSize;
    if (!m_outputViews[idx]) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
        ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ovd.Texture2D.MipSlice = 0;
        if (FAILED(m_videoDevice->CreateVideoProcessorOutputView(m_nv12[idx], m_vpEnum, &ovd,
                                                                 &m_outputViews[idx]))) {
            m_lastError = QStringLiteral("创建输出视图失败");
            return nullptr;
        }
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.OutputIndex = 0;
    stream.InputFrameOrField = 0;
    stream.PastFrames = 0;
    stream.FutureFrames = 0;
    stream.pInputSurface = m_inputView;

    const HRESULT hr = m_videoContext->VideoProcessorBlt(m_videoProcessor, m_outputViews[idx], 0, 1,
                                                        &stream);
    if (FAILED(hr)) {
        m_lastError = QStringLiteral("VideoProcessorBlt 失败 0x%1").arg(quint32(hr), 8, 16);
        return nullptr;
    }
    m_nv12[idx]->AddRef();
    return makeTexturePtr(m_nv12[idx]);
}

}  // namespace lsc
