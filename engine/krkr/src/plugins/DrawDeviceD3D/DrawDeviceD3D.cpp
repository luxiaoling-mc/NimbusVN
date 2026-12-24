#include "DrawDeviceD3D.h"

#include "Platform.h"
#include "PlatformAutoTest.h"
#include "D3DEmotePlayer.h"
#include "LayerManager.h"
#include "TVPWindow.h"
#include "tjsNativeLayer.h"
#include "TVPSystem.h"
#include "TVPDebug.h"

#include <algorithm>


//---------------------------------------------------------------------------
// DrawDeviceD3D 实现
//---------------------------------------------------------------------------
namespace drawdevice
{

// 后端混合模式映射（Layer.type 常量 → 后端 SetBlend）
static int MapLayerTypeToBlendMode(int type)
{
    switch (type)
    {
        case 0: // ltBinder
        case 1: // ltOpaque
            return 2; // 覆盖
        case 2: // ltAlpha
            return 0;
        case 3: // ltAdditive
            return 3;
        case 5: // ltMultiplicative
            return 1;
        case 12: // ltAddAlpha
            return 3;
        default:
            return 0; // 其余类型近似 alpha（正确性由软件回退保证的场景极少）
    }
}

// Layer 合成方法 → 2D 网格混合模式（仿射四边形走 DrawMesh 时使用）
static int LayerToMeshBlendMode(int lbm)
{
    using namespace krkr;
    switch (lbm)
    {
        case iTVPRenderBackend::BM_COPY:
        case iTVPRenderBackend::BM_ALPHA:
        case iTVPRenderBackend::BM_CONSTALPHA:
            return 0;
        case iTVPRenderBackend::BM_ADD_RM:
            return 3;
        case iTVPRenderBackend::BM_MUL_RM:
        case iTVPRenderBackend::BM_MUL_HDA:
            return 1;
        default:
            return 0;
    }
}

// ===========================================================================
// 构造 / 析构
// ===========================================================================
DrawDeviceD3D::DrawDeviceD3D(tjs_int w, tjs_int h) : Width(w), Height(h)
{
    ScreenW = w;
    ScreenH = h;
    EnsureBackend();
    TVPAddImportantLog(ttstr("DrawDevice: DrawDeviceD3D created (") + ttstr(w) + TJS_N("x") + ttstr(h) + TJS_N(")"));

    // 注意：不切换全局渲染管理器——Layer 树保持完全软渲染
    // （tjsNativeLayer 无 GPU 路径），以保证与渲染基准一致；
    // GPU 加速只发生在独立 D3D 层（D3DLayer）与合成目标上。
}

DrawDeviceD3D::~DrawDeviceD3D()
{
    krkr::TVPClearDirectRedrawCallback(this);
    // 解除窗口 sprite 对合成目标纹理的借用（由窗口侧管理，不再直接操作 sprite）；
    // Window 析构时已经 SetWindowInterface(nullptr) 解除引用，此处安全
    if (Window)
        Window->ReleaseBorrowedTexture();
    if (Backend)
    {
        if (ScratchTexture)
            Backend->DestroyTexture(ScratchTexture);
        ScratchTexture = nullptr;
        ScratchTextureWidth = ScratchTextureHeight = 0;
        LayerCacheManager = nullptr;
        if (PrevCompositeTarget)
            Backend->DestroyTarget(PrevCompositeTarget);
    }
    for (auto& mi : Managers)
    {
        if (mi.Manager)
            mi.Manager->Release();
    }
    Managers.clear();
}

void DrawDeviceD3D::Destruct()
{
    delete this;
}

void DrawDeviceD3D::EnsureBackend()
{
    if (!Backend)
        Backend = krkr::TVPGetRenderBackend();
}

// ===========================================================================
// iTVPDrawDevice —— 窗口 / 输入转发
// ===========================================================================
void DrawDeviceD3D::SetWindowInterface(TVPWindow* window)
{
    Window = window;
}

void DrawDeviceD3D::AddLayerManager(iTVPLayerManager* manager)
{
    InvalidateLayerCache();
    ManagerInfo info;
    info.Manager = manager;
    info.Primary = manager->GetPrimaryLayer();
    manager->AddRef();
    manager->SetDesiredLayerType(ltOpaque);
    Managers.push_back(info);

    // 目标页在管理器创建前就被请求过（首次打开系统页面）：现在补上并补发输入
    if (PendingLayerManagerIndex >= 0 &&
        PendingLayerManagerIndex < (tjs_int)Managers.size())
    {
        LayerManagerIndex = PendingLayerManagerIndex;
        PendingLayerManagerIndex = -1;
        InvalidateLayerCache();
        InputResyncPending = true;
    }
}

void DrawDeviceD3D::RemoveLayerManager(iTVPLayerManager* manager)
{
    InvalidateLayerCache();
    for (auto it = Managers.begin(); it != Managers.end(); ++it)
    {
        if (it->Manager == manager)
        {
            it->Manager->Release();
            Managers.erase(it);
            break;
        }
    }
}

void DrawDeviceD3D::GetSrcSize(tjs_int& w, tjs_int& h)
{
    w = Width;
    h = Height;
}

void DrawDeviceD3D::NotifyLayerResize(iTVPLayerManager* manager)
{
    InvalidateLayerCache();
    if (Window)
        Window->NotifySrcResize();
}

void DrawDeviceD3D::NotifyLayerImageChange(iTVPLayerManager* manager)
{
    // 层内容变化 → 请求窗口更新（与 tTVPBasicDrawDevice 行为一致），
    // 否则 UpdateContent 不会触发，画面不会刷新
    if (RequestingComposition)
        return;
    InvalidateLayerCache();
    if (Window)
        Window->RequestUpdate();
}

void DrawDeviceD3D::OnClick(tjs_int x, tjs_int y)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyClick(x, y);
}
void DrawDeviceD3D::OnDoubleClick(tjs_int x, tjs_int y)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyDoubleClick(x, y);
}
void DrawDeviceD3D::OnMouseDown(tjs_int x, tjs_int y, tTVPMouseButton mb, tjs_uint32 flags)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyMouseDown(x, y, mb, flags);
}
void DrawDeviceD3D::OnMouseUp(tjs_int x, tjs_int y, tTVPMouseButton mb, tjs_uint32 flags)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyMouseUp(x, y, mb, flags);
}
void DrawDeviceD3D::OnMouseMove(tjs_int x, tjs_int y, tjs_uint32 flags)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyMouseMove(x, y, flags);
}
void DrawDeviceD3D::OnReleaseCapture()
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->ReleaseCapture();
}
void DrawDeviceD3D::OnMouseOutOfWindow()
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyMouseOutOfWindow();
}
void DrawDeviceD3D::OnKeyDown(tjs_uint key, tjs_uint32 shift)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyKeyDown(key, shift);
}
void DrawDeviceD3D::OnKeyUp(tjs_uint key, tjs_uint32 shift)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyKeyUp(key, shift);
}
void DrawDeviceD3D::OnKeyPress(tjs_uint16 key)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyKeyPress(key);
}
void DrawDeviceD3D::OnMouseWheel(tjs_uint32 shift, tjs_int delta, tjs_int x, tjs_int y)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyMouseWheel(shift, delta, x, y);
}
void DrawDeviceD3D::OnTouchDown(tjs_real x, tjs_real y, tjs_real cx, tjs_real cy, tjs_uint32 id)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyTouchDown(x, y, cx, cy, id);
}
void DrawDeviceD3D::OnTouchUp(tjs_real x, tjs_real y, tjs_real cx, tjs_real cy, tjs_uint32 id)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyTouchUp(x, y, cx, cy, id);
}
void DrawDeviceD3D::OnTouchMove(tjs_real x, tjs_real y, tjs_real cx, tjs_real cy, tjs_uint32 id)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyTouchMove(x, y, cx, cy, id);
}
void DrawDeviceD3D::OnTouchScaling(tjs_real startdist, tjs_real curdist, tjs_real cx, tjs_real cy, tjs_int flag)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyTouchScaling(startdist, curdist, cx, cy, flag);
}
void DrawDeviceD3D::OnTouchRotate(tjs_real startangle, tjs_real curangle, tjs_real dist, tjs_real cx, tjs_real cy, tjs_int flag)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyTouchRotate(startangle, curangle, dist, cx, cy, flag);
}
void DrawDeviceD3D::OnMultiTouch()
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyMultiTouch();
}
void DrawDeviceD3D::RecheckInputState()
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->RecheckInputState();
}
void DrawDeviceD3D::SetDefaultMouseCursor(iTVPLayerManager* manager)
{
    if (Window)
        Window->SetDefaultMouseCursor();
}
void DrawDeviceD3D::SetMouseCursor(iTVPLayerManager* manager, tjs_int cursor)
{
    if (Window)
        Window->SetMouseCursor(cursor);
}
void DrawDeviceD3D::GetCursorPos(iTVPLayerManager* manager, tjs_int& x, tjs_int& y)
{
    if (Window)
        Window->GetCursorPos(x, y);
}
void DrawDeviceD3D::SetCursorPos(iTVPLayerManager* manager, tjs_int x, tjs_int y)
{
    if (Window)
        Window->SetCursorPos(x, y);
}
void DrawDeviceD3D::SetHintText(iTVPLayerManager* manager, iTJSDispatch2* sender, const ttstr& text)
{
    if (Window)
        Window->SetHintText(sender, text);
}
void DrawDeviceD3D::WindowReleaseCapture(iTVPLayerManager* manager)
{
    if (Window)
        Window->WindowReleaseCapture();
}
void DrawDeviceD3D::SetAttentionPoint(iTVPLayerManager* manager, tTJSNI_BaseLayer* layer, tjs_int l, tjs_int t)
{
    if (Window)
        Window->SetAttentionPoint(layer, l, t);
}
void DrawDeviceD3D::DisableAttentionPoint(iTVPLayerManager* manager)
{
    if (Window)
        Window->DisableAttentionPoint();
}
void DrawDeviceD3D::SetImeMode(iTVPLayerManager* manager, tTVPImeMode mode)
{
    if (Window)
        Window->SetImeMode(mode);
}
void DrawDeviceD3D::ResetImeMode(iTVPLayerManager* manager)
{
    if (Window)
        Window->ResetImeMode();
}
tTJSNI_BaseLayer* DrawDeviceD3D::GetPrimaryLayer()
{
    if (LayerManagerIndex < Managers.size())
        return Managers[LayerManagerIndex].Primary;
    return nullptr;
}
tTJSNI_BaseLayer* DrawDeviceD3D::GetFocusedLayer()
{
    if (LayerManagerIndex < Managers.size())
        return Managers[LayerManagerIndex].Manager->GetFocusedLayer();
    return nullptr;
}
void DrawDeviceD3D::SetFocusedLayer(tTJSNI_BaseLayer* layer)
{
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->SetFocusedLayer(layer);
}

void DrawDeviceD3D::setLayerManagerIndex(tjs_int i)
{
    if (i < 0)
        return;
    // 首次进入鉴赏/设置等系统页面时，目标层管理器（uibase）可能还没创建，
    // 此时先记下索引，等 AddLayerManager 后再生效并补发输入；
    // 索引未变也要补发——同一 manager 内换了 UI，旧 hover 目标已失效。
    PendingLayerManagerIndex = i;
    if (i < (tjs_int)Managers.size())
    {
        if (i != LayerManagerIndex)
        {
            // 换页：此后的鼠标抬起会落到新页面的管理器上，旧页面按下的捕获永远
            // 等不到抬起。若不释放，旧页面再次成为活动页时 PrimaryMouseMove 会
            // 一直沿用 CaptureOwner（不再做命中判定），表现为「第一次进入该页面
            // hover 全部失效，点一下鼠标才恢复」。
            for (size_t m = 0; m < Managers.size(); ++m)
                if (Managers[m].Manager)
                    Managers[m].Manager->ReleaseCapture();
        }
        LayerManagerIndex = i;
        InvalidateLayerCache();
        InputResyncPending = true;
    }
}
void DrawDeviceD3D::DumpLayerStructure()
{
    for (auto& mi : Managers)
        if (mi.Manager)
            mi.Manager->DumpLayerStructure();
}

// ===========================================================================
// 合成与呈现
// ===========================================================================
void DrawDeviceD3D::DrawQuadTo(void* target,
                               void* srcTexture,
                               float x,
                               float y,
                               float w,
                               float h,
                               int blendMode,
                               float opacity,
                               const float matrix[16])
{
    if (!Backend || !target || !srcTexture)
        return;
    float l = x, t = y, r = x + w, b = y + h;
    float cx0 = l, cy0 = t, cx1 = r, cy1 = t, cx2 = r, cy2 = b, cx3 = l, cy3 = b;
    if (matrix)
    {
        // 2D 仿射：x' = m0*x + m4*y + m12; y' = m1*x + m5*y + m13
        cx0 = matrix[0] * l + matrix[4] * t + matrix[12];
        cy0 = matrix[1] * l + matrix[5] * t + matrix[13];
        cx1 = matrix[0] * r + matrix[4] * t + matrix[12];
        cy1 = matrix[1] * r + matrix[5] * t + matrix[13];
        cx2 = matrix[0] * r + matrix[4] * b + matrix[12];
        cy2 = matrix[1] * r + matrix[5] * b + matrix[13];
        cx3 = matrix[0] * l + matrix[4] * b + matrix[12];
        cy3 = matrix[1] * l + matrix[5] * b + matrix[13];
    }
    // 混合模式 → Layer 合成方法（软件 RenderManager 语义）：
    //   2（覆盖）→ BM_COPY；0（alpha）→ BM_ALPHA；1（乘）→ BM_MUL_RM；
    //   3（加）→ BM_ADD_RM
    int lbm = krkr::iTVPRenderBackend::BM_ALPHA;
    switch (blendMode)
    {
        case 2:
            lbm = krkr::iTVPRenderBackend::BM_COPY;
            break;
        case 1:
            lbm = krkr::iTVPRenderBackend::BM_MUL_RM;
            break;
        case 3:
            lbm = krkr::iTVPRenderBackend::BM_ADD_RM;
            break;
        default:
            lbm = krkr::iTVPRenderBackend::BM_ALPHA;
            break;
    }
    Backend->SetTarget(target);
    Backend->ClearTarget(false);
    if (matrix)
    {
        // 仿射四边形：走网格路径（矩形原语仅表达轴对齐矩形）。
        // 一次 SetBlend 定状态，不再重复设置 Layer/网格两套混合。
        Backend->SetBlend(LayerToMeshBlendMode(lbm), opacity, nullptr, nullptr);
        float tw = (float)Width, th = (float)Height;
        float v[16] = {
            cx0 / tw * 2.f, cy0 / th * 2.f, 0.f, 0.f, //
            cx1 / tw * 2.f, cy1 / th * 2.f, 1.f, 0.f, //
            cx2 / tw * 2.f, cy2 / th * 2.f, 1.f, 1.f, //
            cx3 / tw * 2.f, cy3 / th * 2.f, 0.f, 1.f, //
        };
        uint16_t idx[] = {0, 1, 2, 2, 3, 0};
        Backend->DrawMesh(v, 4, idx, 6, srcTexture, opacity);
    }
    else
    {
        Backend->SetBlend(lbm, opacity, nullptr, nullptr);
        Backend->DrawRect(srcTexture, l, t, r - l, b - t);
    }
}

void DrawDeviceD3D::ComposeLayerManager(int index, void* target, bool reuseLayerCache)
{
    if (index < 0 || index >= (tjs_int)Managers.size())
        return;
    iTVPLayerManager* mgr = Managers[index].Manager;
    if (!mgr || !Backend)
        return;
    // 合成图层树到 DrawBuffer（FrontBuff）：
    //  1) 先清为全透明 0,0,0,0 —— 空区域不留不透明黑（uibase 等独立 primary 的
    //     DrawBuffer 初始为 0xFF000000，直接整幅 BM_COPY 上传会得到"黑白表面"）；
    //  2) SetHoldAlpha(false) —— ltAlpha 图层以 bmAlphaOnAlpha（src-over，写入 alpha）
    //     合成，而不是 bmAlpha（保持目标 alpha=255 的不透明叠加）；
    //  3) 强制全矩形失效重绘 —— 否则旧帧内容残留在 DrawBuffer 里与本次绘制重叠。
    // 结果：DrawBuffer 的透明区域在 GPU 侧用 BM_ALPHA 上传，露出下层
    // （D3D 世界层）内容。
    tTVPLayerManager* lm = dynamic_cast<tTVPLayerManager*>(mgr);
    if (!lm)
        return;
    tTVPBaseTexture* buf = lm->GetOrCreateDrawBuffer();
    if (!buf)
        return;
    tjs_int pw = buf->GetWidth(), ph = buf->GetHeight();
    // 空闲帧重放：层内容自上次合成后没有变化（无 invalidate / 换页 / 尺寸变化），
    // 直接复用已上传的 DrawBuffer 贴图，避免每帧重跑 CPU 图层合成与全幅上传。
    if (reuseLayerCache && ScratchTexture && LayerCacheManager == mgr &&
        LayerCacheWidth == pw && LayerCacheHeight == ph)
    {
        DrawQuadTo(target, ScratchTexture, 0, 0, (float)Width, (float)Height, 0, 1.0f);
        return;
    }
    lm->SetHoldAlpha(false);
    buf->Fill(tTVPRect(0, 0, pw, ph), 0x00000000);
    {
        // This invalidation is consumed by the composition immediately below.
        // Do not turn it into another window update while delivering this one.
        struct RestoreFlag
        {
            bool& flag;
            bool previous;
            ~RestoreFlag() { flag = previous; }
        } restore{RequestingComposition, RequestingComposition};
        RequestingComposition = true;
        mgr->RequestInvalidation(tTVPRect(0, 0, pw, ph));
    }
    mgr->UpdateToDrawDevice();

    iTVPTexture2D* tex = buf->GetTexture();
    if (!tex)
        return;
    // DrawBuffer（软渲染位图）作为贴图画到合成目标（带 alpha）：
    // Layer 树在 CPU 上精细合成后，每帧只做一次 CPU→GPU 上传
    void* srcTex = nullptr;
    int bufW = tex->GetWidth(), bufH = tex->GetHeight();
    {
        // 软件贴图：读 CPU 像素 → 上传后端一般贴图
        tjs_uint8* data = nullptr;
        tjs_int pitch = 0;
        tex->GetTextureData(&data, pitch);
        if (data && bufW > 0 && bufH > 0)
        {
            if (ScratchTexture &&
                (ScratchTextureWidth != bufW || ScratchTextureHeight != bufH))
            {
                Backend->DestroyTexture(ScratchTexture);
                ScratchTexture = nullptr;
                ScratchTextureWidth = ScratchTextureHeight = 0;
                LayerCacheManager = nullptr;
            }
            if (!ScratchTexture)
            {
                ScratchTexture = Backend->CreateTexture(bufW, bufH);
                ScratchTextureWidth = bufW;
                ScratchTextureHeight = bufH;
            }
            if (ScratchTexture)
            {
                // 走入队契约：Vulkan 子矩形上传攒进暂存环、帧末一次提交；
                // GL/SW 后端默认实现回退到原来的整幅 UpdateTexture（行为/性能不变）。
                Backend->UploadTextureRect(ScratchTexture, 0, 0, bufW, bufH, data, pitch);
                srcTex = ScratchTexture;
                LayerCacheManager = mgr;
                LayerCacheWidth = bufW;
                LayerCacheHeight = bufH;
            }
        }
    }

    if (srcTex)
        // mode 0 = BM_ALPHA：透明区域露出下层（D3D 世界层等）
        DrawQuadTo(target, srcTex, 0, 0, (float)Width, (float)Height, 0, 1.0f);
}

// 绘制单个 D3D 层（Back/Front 平面共用）。
// D3D 层是 GPU 直通的"图层"，混合语义走渲染后端的 Layer 合成路径
// （软件 RenderManager bm* 语义，与普通 Layer 的合成基准一致）；
// 带仿射矩阵时退回网格路径（近似混合）。
static void DrawD3DLayerPictures(DrawDeviceD3D* dev, void* target, D3DLayer* layer,
                                 float offsetX, float offsetY)
{
    krkr::iTVPRenderBackend* backend = dev->GetBackend();
    const float* m = layer->Matrix;
    const float tw = (float)dev->GetWidth(), th = (float)dev->GetHeight();

    for (auto* pic : layer->Pictures)
    {
        if (!pic || !pic->Image || !pic->Image->Texture)
            continue;
        int mode = MapLayerTypeToBlendMode(pic->blendMode);
        int lbm = krkr::iTVPRenderBackend::BM_ALPHA;
        switch (mode)
        {
            case 2: lbm = krkr::iTVPRenderBackend::BM_COPY; break;
            case 3: lbm = krkr::iTVPRenderBackend::BM_ADD_RM; break;
            case 1: lbm = krkr::iTVPRenderBackend::BM_MUL_RM; break;
            default: lbm = krkr::iTVPRenderBackend::BM_ALPHA; break;
        }
        float opa = (float)pic->opacity / 255.0f;

        float px = (float)pic->DstX + pic->CoordX + offsetX;
        float py = (float)pic->DstY + pic->CoordY + offsetY;
        float pw = (float)pic->SrcW, ph = (float)pic->SrcH;
        float sw = (float)pic->Image->Width, sh = (float)pic->Image->Height;
        float u0 = (float)pic->SrcX / sw, v0 = (float)pic->SrcY / sh;
        float u1 = (float)(pic->SrcX + pic->SrcW) / sw, v1 = (float)(pic->SrcY + pic->SrcH) / sh;

        float l = px, t = py, r = px + pw, b = py + ph;
        float cx0 = m[0] * l + m[4] * t + m[12], cy0 = m[1] * l + m[5] * t + m[13];
        float cx1 = m[0] * r + m[4] * t + m[12], cy1 = m[1] * r + m[5] * t + m[13];
        float cx2 = m[0] * r + m[4] * b + m[12], cy2 = m[1] * r + m[5] * b + m[13];
        float cx3 = m[0] * l + m[4] * b + m[12], cy3 = m[1] * l + m[5] * b + m[13];
        // 所有 D3D 平面层（含 Back）统一使用以画面中心为原点的逻辑坐标
        float v[16] = {
            cx0 / tw * 2.f, cy0 / th * 2.f, u0, v0,
            cx1 / tw * 2.f, cy1 / th * 2.f, u1, v0,
            cx2 / tw * 2.f, cy2 / th * 2.f, u1, v1,
            cx3 / tw * 2.f, cy3 / th * 2.f, u0, v1,
        };
        uint16_t idx[] = {0, 1, 2, 2, 3, 0};
        backend->SetTarget(target);
        backend->ClearTarget(false);
        backend->SetBlend(LayerToMeshBlendMode(lbm), opa, nullptr, nullptr);
        backend->DrawMesh(v, 4, idx, 6, pic->Image->Texture, opa);
    }
}

void DrawDeviceD3D::DirectRedrawThunk(void* user)
{
    auto* self = static_cast<DrawDeviceD3D*>(user);
    if (!self || !self->Backend || !self->Window || !self->Window->IsMainWindow())
        return;
    self->RenderFrame(true);
}

void DrawDeviceD3D::RenderFrame(bool reuseLayerCache)
{
    EnsureBackend();
    if (!Backend)
        return;

    // 转场/换页结束后补一次输入状态：让新页按当前光标重新产生 mouseenter，
    // 而不是等用户再动一次鼠标（点击会触发 PrimaryMouseMove，看似“点一下才好”）
    ProcessInputResync();

    if (!Window || !Window->IsMainWindow())
        return;
    void* target = Backend->GetScreenTarget(Width, Height);
    if (!target)
        return;

    krkr::TVPSetDirectRedrawCallback(&DrawDeviceD3D::DirectRedrawThunk, this);
    // 同步窗口 sprite 逻辑几何（输入坐标映射 / overlay 共用），并通知 compositor
    // 跳过对该窗口贴图的二次合成。
    if (Window->pSprite)
    {
        Window->pSprite->width = Width;
        Window->pSprite->height = Height;
        krkr::TVPCompositorSetDirectPresented(Window->pSprite);
    }

    ComposeScreen(target, true, reuseLayerCache);

    if (TransitionActive && TransitionProgress >= 1.0f)
        stopTransition();
}

// 把当前画面合成到 target。
// includeSystemLayer=false 时跳过 SystemBaseLayer 系统 UI（存档缩略图只取游戏画面）。
void DrawDeviceD3D::ComposeScreen(void* target, bool includeSystemLayer, bool reuseLayerCache)
{
    if (!Backend || !target)
        return;

    // 清屏
    Backend->SetTarget(target);
    Backend->ClearTarget(true);

    // 合成顺序（对应 KAG 非 D3D 的表裏双页机制，见 docs/drawdevice-d3d.md）：
    //   - Back 平面 D3D 层 = "裏"画面（world.basePlane==1，转场期间世界层所在）。
    //     非 D3D 语义：裏（back.base）平时隐藏（initBaseVisible 置
    //     back.base.visible=false），仅在转场期间作为转场源参与合成；
    //     因此这里只在本设备转场进行中绘制 Back 平面层。
    //   - LayerManager（DrawBuffer） = 表画面的普通 Layer 树（软渲染合成），
    //     画在世界层之上（消息/UI 高于世界层，对应非 D3D 的 absolute 层序）；
    //     DrawBuffer 透明区域露出世界层。
    //   - Front/Both 平面 D3D 层 = "表"画面（world.basePlane==0，平时世界层所在）。
    std::vector<D3DLayer*> backLayers, frontLayers;
    for (auto* l : D3DLayers)
    {
        if (l->drawPlane == D3DLayer::DrawPlaneBack)
            backLayers.push_back(l);
        else
            frontLayers.push_back(l);
    }
    auto sortByIndex = [](std::vector<D3DLayer*>& v) {
        std::stable_sort(v.begin(), v.end(),
                         [](D3DLayer* a, D3DLayer* b) { return a->frontIndex < b->frontIndex; });
    };
    sortByIndex(backLayers);
    sortByIndex(frontLayers);

    // 只合成主 layer manager（layerManagerIndex，脚本可设；默认 0）。
    // 其它 manager 属于子窗口/辅助窗口，非 D3D 模式下不参与主窗口显示，
    // 若一并合成会以空白白底覆盖主画面。
   
    // 表/裏页面由 LayerDrawIndex 在 1 <-> 2 之间翻转：
    //   - 平时绘制 LayerDrawIndex 指向的当前页面；
    //   - startTransition() 已把开始转场前的完整当前画面保存到 PrevCompositeTarget；
    //   - 转场进行中只绘制下一页（LayerDrawIndex 的另一侧），旧页只通过
    //     PrevCompositeTarget 的快照参与淡出；不能再画旧页 LayerManager，
    //     否则旧页残留到 stopTransition() 才会突然消失。
    tjs_int activeLayerDrawIndex = LayerDrawIndex;
    if (TransitionActive)
        activeLayerDrawIndex = (LayerDrawIndex == 1 ? 2 : 1);

    // 先画 D3D 世界层，再在其上合成 LayerManager DrawBuffer（消息/UI）。
    // DrawBuffer 透明区域露出世界层。Back 平面不是“旧画面源”——旧画面已经在
    // PrevCompositeTarget 里；转场期间也应按 activeLayerDrawIndex 绘制下一页。
    for (auto* l : frontLayers)
    {
        l->EnsureUpdated();
        DrawD3DLayerPictures(this, target, l, (float)OffsetX, (float)OffsetY);
        l->DrawEmoteTarget(target);
    }
    if (TransitionActive || activeLayerDrawIndex == 2)
    {
        for (auto* l : backLayers)
        {
            l->EnsureUpdated();
            DrawD3DLayerPictures(this, target, l, (float)OffsetX, (float)OffsetY);
            l->DrawEmoteTarget(target);
        }
    }
    // EmotePlayer 属于其所属的 D3DLayer，由 D3DLayer 在对应平面绘制。
    if (activeLayerDrawIndex >= 1 && activeLayerDrawIndex < (tjs_int)Managers.size())
    {
        ComposeLayerManager(activeLayerDrawIndex, target,
                            reuseLayerCache && !TransitionActive);
    }
    if (includeSystemLayer && LayerManagerIndex == 3 && LayerManagerIndex < Managers.size())
    {
        ComposeLayerManager(LayerManagerIndex, target, false);
    }

    // 转场交叉淡化：结果 = prev*(1-p) + next*p。
    // 这里 next 已经完整绘入当前目标；再叠加 prev*(1-p)，视觉上等价于
    // 从开始快照逐渐露出下一页。
    if (TransitionActive && PrevCompositeTarget && TransitionProgress < 1.0f)
    {
        void* prevTex = Backend->GetTargetTexture(PrevCompositeTarget);
        if (prevTex)
        {
            float opa = 1.0f - TransitionProgress;
            float v[16] = {
                -1.f, -1.f, 0.f, 0.f, //
                1.f,  -1.f, 1.f, 0.f, //
                1.f,  1.f, 1.f, 1.f, //
                -1.f, 1.f, 0.f, 1.f, //
            };
            uint16_t idx[] = {0, 1, 2, 2, 3, 0};
            Backend->SetTarget(target);
            Backend->ClearTarget(false);
            Backend->SetBlend(krkr::iTVPRenderBackend::BM_NORMAL, opa, nullptr, nullptr);
            Backend->DrawMesh(v, 4, idx, 6, prevTex, opa);
        }
    }
}

void DrawDeviceD3D::ProcessInputResync()
{
    if (!InputResyncPending)
        return;
    InputResyncPending = false;
    if (!Window)
        return;

    // 非活动页的 hover 状态立即作废：隐藏页不应继续保留 mouseenter 高亮
    for (size_t i = 0; i < Managers.size(); ++i)
        if (Managers[i].Manager && (tjs_int)i != LayerManagerIndex)
            Managers[i].Manager->NotifyMouseOutOfWindow();

    // 活动页也先离开再重新进入：转场换页后 LastMouseMoveSent 可能仍指向光标下的
    // 同一图层，直接重发 move 会被判定为"位置没变"而不触发 mouseenter
    if (LayerManagerIndex < Managers.size())
        Managers[LayerManagerIndex].Manager->NotifyMouseOutOfWindow();

    // 用当前光标位置补发一次真实的窗口鼠标移动（走输入事件队列，与用户移动鼠标
    // 同一路径，KAG 的 onMouseMove / 光标 / hint 一并刷新）
    tjs_int x = 0, y = 0;
    Window->GetCursorPos(x, y);
    TVPPostInputEvent(new tTVPOnMouseMoveInputEvent(Window, x, y, 0));
}

void DrawDeviceD3D::Update()
{
    RenderFrame();
}

void DrawDeviceD3D::Show()
{
}

// ===========================================================================
// 脚本 API
// ===========================================================================
void DrawDeviceD3D::update(tjs_real diffTime)
{
    // 转场进度由脚本通过 transState 驱动
    if (TransitionActive)
    {
        TransitionProgress = 1.0 - TransState;
        if (TransitionProgress < 0)
            TransitionProgress = 0;
        if (TransitionProgress > 1)
            TransitionProgress = 1;
    }
    // 驱动各 D3DLayer 的脚本 onUpdate(diff)：
    // D3DAffineLayer 等脚本子类在此计算仿射矩阵（setMatrix）并同步 picture 属性，
    // 与普通 Layer 的 onPaint 链对应（KAG 每帧调用 drawDevice.update(diffTime)）。
    for (auto* l : D3DLayers)
    {
        if (l)
            l->DriveOnUpdate(diffTime);
    }
    // Script updates and Layer notifications share the window's update queue.
    // The dispatcher coalesces them into one composition/presentation, instead
    // of rendering here and again for each pending window invalidation.
    if (Window)
        Window->RequestUpdate();
    else
        RenderFrame();
}

void DrawDeviceD3D::capture(iTJSDispatch2* layerObj, tjs_int index)
{
    tTJSNI_BaseLayer* layer = nullptr;
    if (layerObj && layerObj->NativeInstanceSupport(TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
                                                    (iTJSNativeInstance**)&layer) < 0)
        return;
    if (!layer)
        return;

    // 索引语义（KAG 的 captureSnapshot / captureScreen）：
    //   >= 99999999      : 全屏截图（含 SystemBaseLayer 系统 UI）
    //   >= 5000000 + n   : 截至第 n 个 LayerManager 的画面（不含系统 UI），
    //                      存档缩略图走这里，避免把保存菜单等 UI 截进去
    //   其它             : 直接捕获对应 LayerManager 的 DrawBuffer（兼容旧行为）
    if (index >= 5000000)
    {
        EnsureBackend();
        if (!Backend)
            return;

        // 按当前层状态重新合成一帧，而不是取上一帧的窗口贴图：
        // KAG 在截图前可能刚隐藏了消息层，必须让这些改动反映到缩略图里。
        void* capTarget = Backend->CreateTarget(Width, Height);
        if (!capTarget)
            return;
        ComposeScreen(capTarget, index >= 99999999);

        iTVPRenderManager* rm = TVPGetRenderManager();
        iTVPTexture2D* tex =
            rm->CreateTexture2D(nullptr, 0, Width, Height, TVPTextureFormat::RGBA);
        if (tex)
        {
            int pitch = 0;
            uint8_t* pixels = Backend->LockTarget(capTarget, pitch);
            if (pixels)
            {
                tex->Update(pixels, TVPTextureFormat::RGBA, pitch, tTVPRect(0, 0, Width, Height));
                Backend->UnlockTarget(capTarget);
                // AssignTexture 会 AddRef，这里释放创建时持有的引用
                layer->AssignTexture(tex);
            }
            tex->Release();
        }
        Backend->DestroyTarget(capTarget);
        return;
    }

    // 兼容路径：捕获指定 LayerManager 的 DrawBuffer
    size_t mi = (size_t)index;
    if (mi >= Managers.size())
        return;
    iTVPLayerManager* mgr = Managers[mi].Manager;
    if (!mgr)
        return;
    mgr->UpdateToDrawDevice();
    iTVPBaseBitmap* buf = mgr->GetDrawBuffer();
    if (!buf)
        return;
    iTVPTexture2D* tex = buf->GetTexture();
    if (!tex)
        return;

    // 拷贝到目标 Layer 的 MainImage（GPU 拷贝；不共享）
    iTVPRenderManager* rm = TVPGetRenderManager();
    iTVPTexture2D* copy = rm->CreateTexture2D(tex->GetWidth(), tex->GetHeight(), tex);
    if (copy)
    {
        layer->AssignTexture(copy);
        copy->Release();
    }
}

void DrawDeviceD3D::startTransition(iTJSDispatch2* dict)
{
    if (!dict || !Backend)
        return;
    InvalidateLayerCache();
    // 保存当前画面快照（仅转场期间按需创建一个 FBO）：直绘模式没有常驻合成目标，
    // 直接按当前旧页面状态重绘到转场目标即可取得同等的旧画面。
    if (PrevCompositeTarget)
    {
        Backend->DestroyTarget(PrevCompositeTarget);
        PrevCompositeTarget = nullptr;
    }
    PrevCompositeTarget = Backend->CreateTarget(Width, Height);
    if (!PrevCompositeTarget)
        return;
    ComposeScreen(PrevCompositeTarget, true);
    TransitionActive = true;
    TransitionProgress = 0.0f;
    TransState = 1.0f;
}

void DrawDeviceD3D::stopTransition()
{
    TransitionActive = false;
    TransitionProgress = 1.0f;
    TransState = 1.0f;
    if (Backend && PrevCompositeTarget)
    {
        Backend->DestroyTarget(PrevCompositeTarget);
        PrevCompositeTarget = nullptr;
        LayerDrawIndex = (LayerDrawIndex == 1 ? 2 : 1);
        InvalidateLayerCache();
        InputResyncPending = true;
    }
}

void DrawDeviceD3D::setScreenRect(tjs_int x, tjs_int y, tjs_int w, tjs_int h)
{
    ScreenX = x;
    ScreenY = y;
    ScreenW = w;
    ScreenH = h;
}

void DrawDeviceD3D::setPrimarySize(tjs_int w, tjs_int h)
{
    Width = w;
    Height = h;
    if (Backend)
    {
        InvalidateLayerCache();
        stopTransition();
    }
}

void DrawDeviceD3D::setOffset(tjs_int x, tjs_int y)
{
    OffsetX = x;
    OffsetY = y;
}

void DrawDeviceD3D::recreate()
{
    // 设备重建（窗口重建时）：重取后端
    Backend = krkr::TVPGetRenderBackend();
}

void DrawDeviceD3D::finalize()
{
    //delete this;
}

tTJSVariant DrawDeviceD3D::getModule(tTJSString name)
{
    if (name == TJS_N("emote"))
    {
        iTJSDispatch2* dict = TJSCreateDictionaryObject();
        tTJSVariant maskMode(MaskMode);
        static tjs_uint hint = 0;
        dict->PropSet(TJS_MEMBERENSURE, TJS_N("maskMode"), &hint, &maskMode, dict);
        return tTJSVariant(dict, dict);
    }
    return tTJSVariant();
}

tTJSVariant DrawDeviceD3D::getPrimaryLayers()
{
    iTJSDispatch2* arr = TJSCreateArrayObject();
    tjs_int idx = 0;
    for (auto& mi : Managers)
    {
        if (mi.Primary)
        {
            iTJSDispatch2* owner = mi.Primary->GetOwnerNoAddRef();
            if (owner)
            {
                tTJSVariant v(owner, owner);
                arr->PropSetByNum(TJS_MEMBERENSURE, idx++, &v, arr);
            }
        }
    }
    return tTJSVariant(arr, arr);
}

tTJSVariant DrawDeviceD3D::getChildren()
{
    // children 属性：返回设备上全部 D3DLayer 的脚本对象数组。
    // 脚本侧用它（drawDevice.children*）+ 元素的 absolute 属性做命中判定排序，
    // 元素是带 checkTouch 的脚本层。此前无此属性，脚本侧取不到 D3D 层，
    // D3D 层上的触摸判定整体失效
    iTJSDispatch2* arr = TJSCreateArrayObject();
    tjs_int idx = 0;
    for (auto* layer : D3DLayers)
    {
        if (layer && layer->ScriptObject)
        {
            tTJSVariant v(layer->ScriptObject, layer->ScriptObject);
            arr->PropSetByNum(TJS_MEMBERENSURE, idx++, &v, arr);
        }
    }
    return tTJSVariant(arr, arr);
}

// ===========================================================================
// D3DLayer
// ===========================================================================
D3DLayer::D3DLayer(iTJSDispatch2* d3dDeviceObj, iTJSDispatch2* scriptObject)
{
    DrawDeviceD3D* dev = GetDrawDeviceInstance(d3dDeviceObj);
    if (dev)
    {
        Device = dev;
        Device->RegisterD3DLayer(this);
    }
    if (scriptObject)
    {
        ScriptObject = scriptObject;
        ScriptObject->AddRef();
    }
}

void D3DLayer::DriveOnUpdate(tjs_real diffTime)
{
    // D3DAffineLayer 等脚本子类在 onUpdate(diff) 里计算并 setMatrix / 更新 picture
    // 属性（见 out/data/system/D3D.tjs）。原生 D3DLayer 无此方法时静默跳过。
    if (!ScriptObject)
        return;
    try
    {
        tTJSVariant vDiff(diffTime);
        tTJSVariant* p = &vDiff;
        ScriptObject->FuncCall(0, TJS_N("onUpdate"), nullptr, nullptr, 1, &p, ScriptObject);
        Updated = true;
    }
    catch (...)
    {
        // onUpdate 不存在或抛异常：非致命
    }
}

D3DLayer::~D3DLayer()
{
    // 播放器可能比层对象后析构：先解除回指，避免其析构时访问已销毁的层
    for (auto* player : EmotePlayers)
    {
        if (player)
            player->OnLayerDestroyed();
    }
    EmotePlayers.clear();
    if (ScriptObject)
    {
        ScriptObject->Release();
        ScriptObject = nullptr;
    }
    if (Device)
        Device->UnregisterD3DLayer(this);
    // 图片对象由脚本（ncb native instance）持有，这里只解除回指并清空列表，
    // 否则 D3DPicture 析构时会访问已销毁的 Layer（悬垂崩溃）。
    for (auto* p : Pictures)
    {
        if (p)
            p->Layer = nullptr;
    }
    Pictures.clear();
}

void D3DLayer::setMatrix(tjs_real m11, tjs_real m12, tjs_real m13, tjs_real m14, tjs_real m21,
                         tjs_real m22, tjs_real m23, tjs_real m24, tjs_real m31, tjs_real m32,
                         tjs_real m33, tjs_real m34, tjs_real m41, tjs_real m42, tjs_real m43,
                         tjs_real m44)
{
    // 行优先 16 值；2D 仿射用 m0/m1/m4/m5/m12/m13
    Matrix[0] = (float)m11;
    Matrix[1] = (float)m12;
    Matrix[2] = (float)m13;
    Matrix[3] = (float)m14;
    Matrix[4] = (float)m21;
    Matrix[5] = (float)m22;
    Matrix[6] = (float)m23;
    Matrix[7] = (float)m24;
    Matrix[8] = (float)m31;
    Matrix[9] = (float)m32;
    Matrix[10] = (float)m33;
    Matrix[11] = (float)m34;
    Matrix[12] = (float)m41;
    Matrix[13] = (float)m42;
    Matrix[14] = (float)m43;
    Matrix[15] = (float)m44;
}

void D3DLayer::AddPicture(class D3DPicture* pic)
{
    Pictures.push_back(pic);
    // 新加入的图片默认 Coord 为 0,0；下次绘制前先跑一次 onUpdate 计算初始变换
    Updated = false;
}

void D3DLayer::RemovePicture(class D3DPicture* pic)
{
    for (auto it = Pictures.begin(); it != Pictures.end(); ++it)
    {
        if (*it == pic)
        {
            Pictures.erase(it);
            break;
        }
    }
}

void D3DLayer::AddEmotePlayer(class D3DEmotePlayer* player)
{
    if (!player)
        return;
    if (std::find(EmotePlayers.begin(), EmotePlayers.end(), player) == EmotePlayers.end())
        EmotePlayers.push_back(player);
}

void D3DLayer::RemoveEmotePlayer(class D3DEmotePlayer* player)
{
    auto it = std::find(EmotePlayers.begin(), EmotePlayers.end(), player);
    if (it != EmotePlayers.end())
        EmotePlayers.erase(it);
}

void D3DLayer::DrawEmoteTarget(void* target)
{
    if (!Device || !Device->GetBackend() || !target)
        return;
    // 扁平直绘：逐个 emote 播放器按注册顺序直接画到当前目标（不再有每层 EmoteTarget）
    for (auto* player : EmotePlayers)
    {
        if (player)
            player->DrawDirect(target);
    }
}

void D3DLayer::finalize()
{
    // 此函数只用于数据清理，不用于实例删除，否则析构函数会二次删除
    //delete this;
}

// ===========================================================================
// D3DImage
// ===========================================================================
D3DImage::D3DImage(iTJSDispatch2* drawDeviceObj)
{
    DrawDeviceD3D* dev = GetDrawDeviceInstance(drawDeviceObj);
    if (dev)
        Device = dev;
}

D3DImage::~D3DImage()
{
    if (Device && Device->GetBackend() && Texture)
        Device->GetBackend()->DestroyTexture(Texture);
    Texture = nullptr;
}

void D3DImage::load(iTJSDispatch2* layerObj)
{
    tTJSNI_BaseLayer* layer = nullptr;
    if (layerObj && layerObj->NativeInstanceSupport(TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
                                                    (iTJSNativeInstance**)&layer) < 0)
        return;
    if (!layer || !Device || !Device->GetBackend())
        return;
    tTVPBaseTexture* main = layer->GetMainImage();
    if (!main)
        return;
    tjs_int w = main->GetWidth(), h = main->GetHeight();
    if (w <= 0 || h <= 0)
        return;

    if (Texture)
        Device->GetBackend()->DestroyTexture(Texture);
    Texture = Device->GetBackend()->CreateTexture(w, h);
    if (!Texture)
        return;
    Width = w;
    Height = h;

    // 从 Layer 主图像拷贝像素（CPU 回读后上传；load 不频繁可接受）
    iTVPTexture2D* tex = main->GetTexture();
    if (tex)
    {
        tjs_uint8* data = nullptr;
        tjs_int pitch = 0;
        tex->GetTextureData(&data, pitch); // 返回值=是否需要释放，非失败标志
        if (data)
        {
            Device->GetBackend()->UpdateTexture(Texture, data, w, h, pitch);
        }
    }
}

void D3DImage::finalize()
{
    // 此函数只用于数据清理，不用于实例删除，否则析构函数会二次删除
    //delete this;
}

// ===========================================================================
// D3DPicture
// ===========================================================================
D3DPicture::D3DPicture(iTJSDispatch2* layerObj, iTJSDispatch2* imageObj)
{
    Layer = ncbInstanceAdaptor<D3DLayer>::GetNativeInstance(layerObj);
    if (Layer)
        Layer->AddPicture(this);
    Image = ncbInstanceAdaptor<D3DImage>::GetNativeInstance(imageObj); // 引用图片（不拥有）
}

D3DPicture::~D3DPicture()
{
    if (Layer)
        Layer->RemovePicture(this);
}

void D3DPicture::assignImageRange(tjs_int sx, tjs_int sy, tjs_int sw, tjs_int sh, tjs_int dx,
                                  tjs_int dy)
{
    SrcX = sx;
    SrcY = sy;
    SrcW = sw;
    SrcH = sh;
    DstX = dx;
    DstY = dy;
}

void D3DPicture::finalize()
{
    // 此函数只用于数据清理，不用于实例删除，否则析构函数会二次删除
    //delete this;
}

// ===========================================================================
// DrawDeviceD3D 内部
// ===========================================================================
void DrawDeviceD3D::UnregisterD3DLayer(class D3DLayer* layer)
{
    for (auto it = D3DLayers.begin(); it != D3DLayers.end(); ++it)
    {
        if (*it == layer)
        {
            D3DLayers.erase(it);
            break;
        }
    }
}

} // namespace drawdevice
