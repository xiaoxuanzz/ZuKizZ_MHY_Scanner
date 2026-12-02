#pragma once

#include <iostream>

#include <d3d11.h>
#include <dxgi1_2.h>

#pragma comment(lib, "d3d11.lib")

class ScreenShotDXGI
{
public:
    ScreenShotDXGI() :
        m_Device(nullptr),
        m_DeskDupl(nullptr),
        m_AcquiredDesktopImage(nullptr),
        m_AcquiredDesktopImage_copy(nullptr),
        m_monitorIdx(0)
    {
    }
    ~ScreenShotDXGI()
    {
        ReleaseDevice();
    }
    /*
	 * @brief InitDevic
	 * @param 2
	 * @param 3
	 * @return Initialization Result
	 */
    bool InitDevice()
    {
        // 重建路径（切屏/锁屏后 frameRet==1）会再次调用本函数，而原来不清旧
        // 资源：旧 m_Device 直接泄漏；更致命的是 m_AcquiredDesktopImage_copy
        // 是「旧设备」创建的 staging 纹理，还被保留下来，新设备上
        // context->CopyResource(旧纹理, 新纹理) 属于跨设备调用，必然
        // E_INVALIDARG —— 于是重建之后每一帧都拷不出来，扫描静默失效。
        ReleaseDevice();

        ChooseAdapter();

        HRESULT hr{ S_OK };
        // Feature levels supported
        D3D_FEATURE_LEVEL FeatureLevels[] = {
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
            D3D_FEATURE_LEVEL_9_1
        };
        UINT NumFeatureLevels = ARRAYSIZE(FeatureLevels);

        D3D_FEATURE_LEVEL FeatureLevel;

        // Create device

        hr = D3D11CreateDevice(
            selectedAdapter,
            D3D_DRIVER_TYPE_UNKNOWN, // D3D_DRIVER_TYPE_UNKNOWN
            nullptr,
            /* D3D11_CREATE_DEVICE_BGRA_SUPPORT
		* This flag adds support for surfaces with a different
		* color channel ordering than the API default.
		* You need it for compatibility with Direct2D. */
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            FeatureLevels,
            NumFeatureLevels,
            D3D11_SDK_VERSION,
            &m_Device,
            &FeatureLevel,
            nullptr);
        if (SUCCEEDED(hr))
        {
            //trrlog::Log_debug("InitDevice success");
            return true;
        }
        //trrlog::Log_debug("InitDevice error");
        // 失败时必须把半成品清掉：D3D11CreateDevice 失败可能已写出非空的
        // m_Device，留着会让调用方误以为设备可用（后续全是无效调用）。
        if (m_Device)
        {
            m_Device->Release();
            m_Device = nullptr;
        }
        return false;
    }

    /// 释放设备与所有依赖它的资源（在 InitDevice 开头与析构里调用）。
    void ReleaseDevice()
    {
        // 顺序必须是「先子后父」：纹理 → duplication → 设备。
        if (m_AcquiredDesktopImage)
        {
            m_AcquiredDesktopImage->Release();
            m_AcquiredDesktopImage = nullptr;
        }
        if (m_AcquiredDesktopImage_copy)
        {
            m_AcquiredDesktopImage_copy->Release();
            m_AcquiredDesktopImage_copy = nullptr;
        }
        if (m_DeskDupl)
        {
            m_DeskDupl->Release();
            m_DeskDupl = nullptr;
        }
        m_DeskDupl_state = false;
        if (m_Device)
        {
            m_Device->Release();
            m_Device = nullptr;
        }
        // 适配器也归本对象持有（ChooseAdapter 里 AddRef 过来的），
        // 原来从头到尾没有 Release 过一次。
        if (selectedAdapter)
        {
            selectedAdapter->Release();
            selectedAdapter = nullptr;
        }
    }

    bool InitDupl(UINT monitorIdx, int& duplWidth, int& duplHeight)
    {
        m_monitorIdx = monitorIdx;
        HRESULT hr = S_FALSE;
        // m_Device 为空时下面第一行就是空指针解引用（InitDevice 失败后必经此处）。
        if (!m_Device)
        {
            return false;
        }
        // 重建时旧的 duplication 必须先放掉：同一输出上重复 DuplicateOutput
        // 会拿到 DXGI_ERROR_NOT_CURRENTLY_AVAILABLE（每个输出最多 1 个
        // duplication），于是「重建一次」永远失败，扫描直接退出循环。
        if (m_DeskDupl)
        {
            m_DeskDupl->Release();
            m_DeskDupl = nullptr;
        }
        m_DeskDupl_state = false;
        // Get DXGI device
        IDXGIDevice* DxgiDevice = nullptr;
        hr = m_Device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&DxgiDevice));
        if (FAILED(hr))
        {
            return false;
        }

        // Get DXGI adapter
        IDXGIAdapter* DxgiAdapter = nullptr;
        hr = DxgiDevice->GetParent(__uuidof(IDXGIAdapter), reinterpret_cast<void**>(&DxgiAdapter));
        DxgiDevice->Release();
        DxgiDevice = nullptr;
        if (FAILED(hr))
        {
            return false;
        }

        // Get output
        IDXGIOutput* DxgiOutput = nullptr;
        hr = DxgiAdapter->EnumOutputs(m_monitorIdx, &DxgiOutput);
        DxgiAdapter->Release();
        DxgiAdapter = nullptr;
        if (FAILED(hr))
        {
            return false;
        }

        // QI for Output 1
        IDXGIOutput1* DxgiOutput1 = nullptr;
        hr = DxgiOutput->QueryInterface(__uuidof(DxgiOutput1), reinterpret_cast<void**>(&DxgiOutput1));

        DxgiOutput->Release();
        DxgiOutput = nullptr;

        if (FAILED(hr))
        {
            return false;
        }

        // Create desktop duplication
        hr = DxgiOutput1->DuplicateOutput(m_Device, &m_DeskDupl);
        DxgiOutput1->Release();
        DxgiOutput1 = nullptr;

        if (FAILED(hr))
        {
            if (hr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE)
            {
                //WRITELOG("DXGI_ERROR_NOT_CURRENTLY_AVAILABLE");
            }
            //切换屏幕创建duplication失败时触发的错误
            //char log[100];
            //sprintf_s(log, "[0x%08X]: DxgiOutput1->DuplicateOutput failed.", hr);
            //WRITELOG(log);
            //LOGE("[0x%08X]: DxgiOutput1->DuplicateOutput failed.", hr);

            return false;
        }

        DXGI_OUTDUPL_DESC outDuplDesc;
        m_DeskDupl->GetDesc(&outDuplDesc);

        duplWidth = outDuplDesc.ModeDesc.Width;
        duplHeight = outDuplDesc.ModeDesc.Height;

        m_DeskDupl_state = true;

        //this->showMonitorInfos();
        return true;
    }

    /*
	 * @brief Get
	 * @param timeout
	 * @return 0
	 * @return 1
	 * @return 2
	 */
    int getFrame(int timeout = 100)
    {
        if (!m_DeskDupl_state)
        {
            //LOGE("Duplication Abnormal, unable to getFrame");
            //return GETFRAME_DUPLICATION_ERROR;
            return 1;
        }
        // If still holding old frame, destroy it
        if (m_AcquiredDesktopImage)
        {
            m_AcquiredDesktopImage->Release();
            m_AcquiredDesktopImage = nullptr;
        }

        IDXGIResource* DesktopResource = nullptr;
        DXGI_OUTDUPL_FRAME_INFO FrameInfo;

        // Get new frame
        HRESULT hr = m_DeskDupl->AcquireNextFrame(timeout, &FrameInfo, &DesktopResource);

        if (FAILED(hr))
        {
            if (hr == DXGI_ERROR_WAIT_TIMEOUT)
            {
                //屏幕无变化可能引起该错误
                //LOGE("[0x%08X]: AcquireNextFrame failed.(May be caused by timeout)", hr);

                if (DesktopResource)
                {
                    DesktopResource->Release();
                    DesktopResource = nullptr;
                }

                //return GETFRAME_ERROR;
                return 2;
            }
            else
            {
                //切换屏幕，锁屏可能引起该错误，一旦进入该错误，需要重启Duplication才能重新使用
                //char log[100];
                //sprintf_s(log, "[0x%08X]: AcquireNextFrame failed.(May be caused by screen switching)", hr);
                //WRITELOG(log);

                if (DesktopResource)
                {
                    DesktopResource->Release();
                    DesktopResource = nullptr;
                }
                m_DeskDupl_state = false;
                //return GETFRAME_DUPLICATION_ERROR;
                return 1;
            }
        }

        // QI for IDXGIResource
        hr = DesktopResource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&m_AcquiredDesktopImage));

        DesktopResource->Release();
        DesktopResource = nullptr;

        if (FAILED(hr))
        {
            return 2;
        }
        //return GETFRAME_SUCCESS;
        return 0;
    }

    bool copyFrameToBuffer(BYTE** buffer, long bufferSize)
    {
        HRESULT hr;
        // GetImmediateContext 拿到的上下文是「加过引用的」，原来从头到尾没 Release
        // 过一次：每抓一帧漏一个引用计数，跑几分钟就把上下文/设备吃光，
        // 之后 CreateTexture2D/Map 全失效。另外 m_Device 为空时这一行就是空指针
        // 解引用（InitDevice 失败后 InitDupl 先崩、这里也会崩）。
        ID3D11DeviceContext* context = nullptr;
        if (!m_Device || !m_AcquiredDesktopImage)
        {
            return false;
        }
        m_Device->GetImmediateContext(&context);
        if (!context)
        {
            return false;
        }
        // 作用域收尾：下面有多条 return，一条条手写 Release 迟早漏一条。
        struct ContextGuard
        {
            ID3D11DeviceContext* ctx;
            ~ContextGuard() { if (ctx) ctx->Release(); }
        } guard{ context };

        // desc 在函数开头统一取一次：原来它只在「首次创建 staging 纹理」分支里
        // 定义，后面算 RowPitch*Height 时已经出了作用域。
        D3D11_TEXTURE2D_DESC desc;
        m_AcquiredDesktopImage->GetDesc(&desc);

        if (!m_AcquiredDesktopImage_copy)
        {
            // Create CPU access texture m_AcquiredDesktopImage_copy
            D3D11_TEXTURE2D_DESC copyImageDesc{};
            copyImageDesc.Width = desc.Width;
            copyImageDesc.Height = desc.Height;
            copyImageDesc.Format = desc.Format;
            copyImageDesc.ArraySize = 1;
            copyImageDesc.BindFlags = 0;
            copyImageDesc.MiscFlags = 0;
            copyImageDesc.SampleDesc.Count = 1;
            copyImageDesc.SampleDesc.Quality = 0;
            copyImageDesc.MipLevels = 1;
            copyImageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
            copyImageDesc.Usage = D3D11_USAGE_STAGING;
            hr = m_Device->CreateTexture2D(&copyImageDesc, NULL, &m_AcquiredDesktopImage_copy);

            if (FAILED(hr))
            {
                //LOGE("[0x%08X]: CreateTexture2D failed.", hr);
                return false;
            }
        }

        context->CopyResource(m_AcquiredDesktopImage_copy, m_AcquiredDesktopImage); //源Texture2D和目的Texture2D需要有相同的多重采样计数和质量时

        D3D11_MAPPED_SUBRESOURCE mapRes{};
        UINT subresource = D3D11CalcSubresource(0, 0, 0);

        hr = context->Map(m_AcquiredDesktopImage_copy, subresource, D3D11_MAP_READ, 0, &mapRes);
        if (FAILED(hr))
        {
            //LOGE("[0x%08X]: context->Map failed.", hr);
            return false;
        }
        BYTE* dptr = *buffer;
        // 源的可用长度是 RowPitch * Height（行尾还有 padding，比 w*h*4 大），
        // 目标长度是调用方给的 bufferSize。原来固定按 bufferSize 拷，缓冲区
        // 比实际像素小时会从 pData 后面多读一段（GDI 边界读越界），
        // 比它大时又会把未初始化内存当像素喂给解码器。取两者较小值。
        const size_t need = static_cast<size_t>(mapRes.RowPitch) * static_cast<size_t>(desc.Height);
        const size_t cap = (bufferSize > 0) ? static_cast<size_t>(bufferSize) : 0;
        const size_t n = (cap < need) ? cap : need;
        if (dptr && n > 0)
        {
            memcpy_s(dptr, cap, mapRes.pData, n);
        }
        context->Unmap(m_AcquiredDesktopImage_copy, subresource);
        return true;
    }

    bool doneWithFrame()
    {
        // m_DeskDupl 可能已因重建被释放；直接 ReleaseFrame 是空指针解引用。
        if (!m_DeskDupl)
        {
            if (m_AcquiredDesktopImage)
            {
                m_AcquiredDesktopImage->Release();
                m_AcquiredDesktopImage = nullptr;
            }
            return false;
        }
        HRESULT hr = m_DeskDupl->ReleaseFrame();
        if (FAILED(hr))
        {
            return false;
        }

        if (m_AcquiredDesktopImage)
        {
            m_AcquiredDesktopImage->Release();
            m_AcquiredDesktopImage = nullptr;
        }

        return true;
    }

private:
    void ChooseAdapter()
    {
        // 先放掉上一次选中的适配器：InitDevice 在重建路径上会被再次调用，
        // 原来直接把 EnumAdapters1 的输出覆盖进 selectedAdapter，旧引用泄漏；
        // 而且成员在析构里也从没 Release 过。
        if (selectedAdapter)
        {
            selectedAdapter->Release();
            selectedAdapter = nullptr;
        }
        IDXGIFactory1* dxgiFactory{ nullptr };
        HRESULT hr{ CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&dxgiFactory) };

        if (FAILED(hr))
        {
            return;
        }
        // 两段式挑选：首选「非软件适配器」，挑不到就退回第一只（软件适配器）。
        // 原来是一个 for 里就地 break，且 for 条件直接写
        // dxgiFactory->EnumAdapters1(i, &selectedAdapter) != DXGI_ERROR_NOT_FOUND：
        // 枚举到底时 EnumAdapters1 会把输出指针写成 nullptr，循环体内紧接着
        // selectedAdapter->GetDesc1 就是空指针解引用 —— 适配器全是软件适配器
        // （虚拟机 / 远程桌面 / 无独显）时必然走到这条路径。
        IDXGIAdapter1* fallback = nullptr;
        for (UINT i = 0;; ++i)
        {
            IDXGIAdapter1* adapter = nullptr;
            if (dxgiFactory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND || !adapter)
            {
                break;
            }

            DXGI_ADAPTER_DESC1 desc{};
            const bool gotDesc = SUCCEEDED(adapter->GetDesc1(&desc));
            const bool isSoftware = gotDesc && ((desc.Flags & static_cast<UINT>(DXGI_ADAPTER_FLAG_SOFTWARE)) != 0);
            if (!isSoftware)
            {
                // 命中首选，后面的适配器不用再枚举。
                selectedAdapter = adapter;
                break;
            }
            if (!fallback)
            {
                fallback = adapter;
            }
            else
            {
                adapter->Release();
            }
        }
        if (!selectedAdapter)
        {
            // 全是软件适配器：退回第一只，让 D3D11CreateDevice 至少能试一次。
            selectedAdapter = fallback;
        }
        else if (fallback)
        {
            fallback->Release();
        }
        dxgiFactory->Release();
    }

private:
    ID3D11Device* m_Device;
    IDXGIOutputDuplication* m_DeskDupl;
    bool m_DeskDupl_state = false;

    UINT m_monitorIdx;
    ID3D11Texture2D* m_AcquiredDesktopImage;
    ID3D11Texture2D* m_AcquiredDesktopImage_copy;

    // 必须显式初始化：ChooseAdapter 里 EnumAdapters1 直接写这个指针，
    // D3D11CreateDevice 又拿它当适配器。原来是野指针，枚举失败（无适配器/
    // 远程桌面）时会把这个垃圾值送进 D3D11CreateDevice，崩在驱动里。
    IDXGIAdapter1* selectedAdapter = nullptr;
};