#include "WindowPresenter.h"
#include "Log.h"

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace ds {

bool WindowPresenter::Initialize(const PresenterInit& init) {
    m_device = init.device;
    m_ctx = init.ctx;
    m_ctxMutex = init.ctxMutex;
    m_factory = init.factory;
    m_hwnd = init.hwnd;
    if (!m_device || !m_ctx || !m_factory || !m_hwnd) {
        DS_ERR(L"window presenter: missing initialisation parameters");
        return false;
    }

    BOOL allowTearing = FALSE;
    if (SUCCEEDED(init.factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                                    &allowTearing,
                                                    sizeof(allowTearing)))) {
        m_tearingSupported = allowTearing != FALSE;
    }
    DS_LOG(L"tearing support: %s", m_tearingSupported ? L"yes" : L"no");

    RECT rc = {};
    ::GetClientRect(init.hwnd, &rc);
    m_swapChainFlags = m_tearingSupported
                           ? static_cast<UINT>(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)
                           : 0u;

    return CreateSwapChain(static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
                           static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)));
}

bool WindowPresenter::CreateSwapChain(UINT width, UINT height) {
    DXGI_SWAP_CHAIN_DESC1 sc = {};
    sc.Width = width;
    sc.Height = height;
    sc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sc.Stereo = FALSE;
    sc.SampleDesc.Count = 1;
    sc.SampleDesc.Quality = 0;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc.BufferCount = 2;
    sc.Scaling = DXGI_SCALING_STRETCH;
    sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sc.Flags = m_swapChainFlags;

    const HRESULT hr = m_factory->CreateSwapChainForHwnd(
        m_device, m_hwnd, &sc, nullptr, nullptr, &m_swapChain);
    if (FAILED(hr)) {
        DS_ERR(L"CreateSwapChainForHwnd failed: %s", HrString(hr));
        return false;
    }
    m_factory->MakeWindowAssociation(
        m_hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    if (!CreateBackBufferView()) return false;
    m_width = width;
    m_height = height;
    DS_LOG(L"swapchain %ux%u FLIP_DISCARD B8G8R8A8_UNORM", m_width, m_height);

    return true;
}

bool WindowPresenter::CreateBackBufferView() {
    ComPtr<ID3D11Texture2D> backBuffer;
    HRESULT hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr)) {
        DS_ERR(L"swapchain GetBuffer failed: %s", HrString(hr));
        return false;
    }
    hr = m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, &m_rtv);
    if (FAILED(hr)) {
        DS_ERR(L"CreateRenderTargetView failed: %s", HrString(hr));
        return false;
    }
    return true;
}

void WindowPresenter::RequestResize(UINT width, UINT height) {
    m_pendingSize.store((static_cast<uint64_t>(width) << 32) | height, std::memory_order_release);
}

bool WindowPresenter::HandlePendingResize() {
    const uint64_t size = m_pendingSize.exchange(0, std::memory_order_acq_rel);
    const UINT w = static_cast<UINT>(size >> 32);
    const UINT h = static_cast<UINT>(size);
    if (w != 0 && h != 0) {
        m_rebuildWidth = w;
        m_rebuildHeight = h;
        m_rebuildAttempts = 0;
        m_retryAt = 0;
    }
    if (!m_rebuildWidth) return true;
    if (::GetTickCount64() < m_retryAt) return false;
    {
        std::lock_guard<std::mutex> lock(*m_ctxMutex);
        // Release the old HWND association before recreating the flip chain.
        m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        m_rtv.Reset();
        m_swapChain.Reset();
        m_ctx->Flush();
    }
    // DXGI may send messages to the window thread. Keep the shared context
    // unlocked so this call cannot block a capture thread holding it.
    if (CreateSwapChain(m_rebuildWidth, m_rebuildHeight)) {
        m_rebuildWidth = 0;
        DS_LOG(L"window swapchain rebuilt after display transition");
        return true;
    }
    m_failed = FAILED(m_device->GetDeviceRemovedReason()) || ++m_rebuildAttempts >= 3;
    m_retryAt = ::GetTickCount64() + 300;
    return false;
}

ID3D11RenderTargetView* WindowPresenter::BeginFrame() {
    if (!HandlePendingResize()) return nullptr;
    return m_rtv.Get();
}

HRESULT WindowPresenter::EndFrame() {
    if (!m_swapChain) return E_FAIL;
    return m_tearingSupported ? m_swapChain->Present(0, DXGI_PRESENT_ALLOW_TEARING)
                              : m_swapChain->Present(1, 0);
}

void WindowPresenter::Shutdown() {
    m_rtv.Reset();
    m_swapChain.Reset();
    m_device = nullptr;
    m_ctx = nullptr;
    m_ctxMutex = nullptr;
}

} // namespace ds
