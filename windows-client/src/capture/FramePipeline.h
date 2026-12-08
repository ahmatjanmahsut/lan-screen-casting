#pragma once
// 帧处理流水线：BGRA → (光标合成) → NV12（含区域裁剪/缩放）
//
// 与架构 §7 “GPUCONVERT/缩放 1-2ms” 对应：
//   ID3D11VideoProcessor 完成 BGRA→NV12 与缩放；光标用简单 shader 合成到中间纹理。
// 纹理池默认 3 帧，超出由上游丢弃最旧帧（背压在编码队列完成）。

#include "capture/CaptureTypes.h"

#include <dxgi1_2.h>

#include <QByteArray>
#include <QRect>
#include <QSize>
#include <QtGlobal>

namespace lsc {

class FramePipeline {
public:
    FramePipeline() = default;
    ~FramePipeline();

    bool initialize(ID3D11Device* device, ID3D11DeviceContext* context, int outWidth, int outHeight);
    void shutdown();

    bool setOutputSize(int width, int height);
    bool setSourceRect(const QRect& rect);   // 桌面坐标；空矩形 = 使用整屏
    void setCursorEnabled(bool enabled);

    // 光标形状变化时调用（可以是每次 Acquire 的增量）。
    void updateCursor(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& shape, const QByteArray& data,
                      QPoint position, bool visible);
    // 光标位置/可见性变化（形状不变时调用，避免重复上传纹理）
    void moveCursor(QPoint position, bool visible);

    // 处理一帧：成功返回 NV12 纹理，失败返回 nullptr。
    TexturePtr process(ID3D11Texture2D* desktop, int desktopWidth, int desktopHeight,
                       quint64 frameId, qint64 ptsUs);

    int outputWidth() const { return m_outWidth; }
    int outputHeight() const { return m_outHeight; }
    const QRect& sourceRect() const { return m_sourceRect; }
    QString lastError() const { return m_lastError; }

private:
    bool ensureResources(int desktopWidth, int desktopHeight);
    bool rebuildVideoProcessor();
    bool rebuildCursorTexture(int width, int height);
    bool buildCursorShader();
    bool drawCursor(ID3D11Texture2D* target, int desktopWidth, int desktopHeight);
    void releaseViews();

    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;

    int m_outWidth = 1920;
    int m_outHeight = 1080;
    QRect m_sourceRect;
    bool m_cursorEnabled = true;
    QString m_lastError;

    // 中间桌面纹理（可写入）
    ID3D11Texture2D* m_desktopCopy = nullptr;
    int m_desktopW = 0;
    int m_desktopH = 0;

    // NV12 输出池
    static constexpr int kPoolSize = 3;
    ID3D11Texture2D* m_nv12[kPoolSize] = {nullptr, nullptr, nullptr};
    int m_poolIndex = 0;
    int m_nv12W = 0;
    int m_nv12H = 0;

    // 视频处理器
    ID3D11VideoDevice* m_videoDevice = nullptr;
    ID3D11VideoContext* m_videoContext = nullptr;
    ID3D11VideoProcessorEnumerator* m_vpEnum = nullptr;
    ID3D11VideoProcessor* m_videoProcessor = nullptr;
    ID3D11VideoProcessorInputView* m_inputView = nullptr;
    ID3D11VideoProcessorOutputView* m_outputViews[kPoolSize] = {nullptr, nullptr, nullptr};
    QSize m_srcSizeForProcessor;
    QSize m_outSizeForProcessor;

    // 光标
    DXGI_OUTDUPL_POINTER_SHAPE_INFO m_cursorShape{};
    QPoint m_cursorPos;
    bool m_cursorVisible = false;
    bool m_cursorDirty = false;
    ID3D11Texture2D* m_cursorTexture = nullptr;
    ID3D11ShaderResourceView* m_cursorSrv = nullptr;
    int m_cursorTexW = 0;
    int m_cursorTexH = 0;
    ID3D11Buffer* m_cursorParams = nullptr;
    ID3D11VertexShader* m_cursorVs = nullptr;
    ID3D11PixelShader* m_cursorPs = nullptr;
    ID3D11BlendState* m_alphaBlend = nullptr;
    ID3D11SamplerState* m_linearSampler = nullptr;
    bool m_shaderReady = false;
};

}  // namespace lsc
