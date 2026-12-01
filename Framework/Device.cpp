#include "Device.h"

#include <Framework/CommandQueue.h>
#include <Framework/DescriptorAllocator.h>
#include <Framework/Common/Helpers.h>

#include <cassert>
#include <stdexcept>

using Microsoft::WRL::ComPtr;

namespace
{
    Device* s_Device = nullptr;

    // Must run before the device is created: enabling the debug layer later releases the device.
    void EnableDebugLayer()
    {
        ComPtr<ID3D12Debug> debugInterface;
        ThrowIfFailed(D3D12GetDebugInterface(IID_PPV_ARGS(&debugInterface)));
        debugInterface->EnableDebugLayer();

        // Full validation, very slow:
        //debugInterface->SetEnableGPUBasedValidation(TRUE);
        //debugInterface->SetEnableSynchronizedCommandQueueValidation(TRUE);
    }

    // An attached debugger stops on every warning and error, apart from the known false alarms below.
    void ConfigureInfoQueue(ID3D12Device5* device)
    {
        ComPtr<ID3D12InfoQueue> infoQueue;
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&infoQueue))))
        {
            return;
        }

        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_WARNING, TRUE);

        D3D12_MESSAGE_SEVERITY severities[] =
        {
            D3D12_MESSAGE_SEVERITY_INFO
        };

        D3D12_MESSAGE_ID denyIds[] =
        {
            D3D12_MESSAGE_ID_COPY_DESCRIPTORS_INVALID_RANGES,               // false alarm of the validation layer on RTX cards
            D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,   // clears with a colour other than the optimized clear value
            D3D12_MESSAGE_ID_MAP_INVALID_NULLRANGE,                         // raised by graphics debuggers during frame capture
            D3D12_MESSAGE_ID_UNMAP_INVALID_NULLRANGE,                       // raised by graphics debuggers during frame capture
        };

        D3D12_INFO_QUEUE_FILTER filter = {};
        filter.DenyList.NumSeverities = _countof(severities);
        filter.DenyList.pSeverityList = severities;
        filter.DenyList.NumIDs        = _countof(denyIds);
        filter.DenyList.pIDList       = denyIds;
        ThrowIfFailed(infoQueue->PushStorageFilter(&filter));
    }

    ComPtr<IDXGIAdapter4> FindWarpAdapter(IDXGIFactory5* factory)
    {
        ComPtr<IDXGIAdapter4> adapter;
        ThrowIfFailed(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
        return adapter;
    }

    // The hardware adapter with the most dedicated video memory that reaches the minimum feature level.
    // Null if there is none.
    ComPtr<IDXGIAdapter4> FindHardwareAdapter(IDXGIFactory5* factory)
    {
        ComPtr<IDXGIAdapter1> candidate;
        ComPtr<IDXGIAdapter4> best;
        SIZE_T                bestVideoMemory = 0;

        for (UINT i = 0; factory->EnumAdapters1(i, &candidate) != DXGI_ERROR_NOT_FOUND; ++i)
        {
            DXGI_ADAPTER_DESC1 desc = {};
            candidate->GetDesc1(&desc);

            // A null output pointer only tests whether the device could be created.
            const bool isHardware   = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0;
            const bool canCreate    = SUCCEEDED(D3D12CreateDevice(candidate.Get(), DeviceCaps::MinFeatureLevel, __uuidof(ID3D12Device), nullptr));
            const bool hasMoreMemory = desc.DedicatedVideoMemory > bestVideoMemory;

            if (isHardware && canCreate && hasMoreMemory)
            {
                bestVideoMemory = desc.DedicatedVideoMemory;
                ThrowIfFailed(candidate.As(&best));
            }
        }

        return best;
    }

    // Can a frame be shown the moment it's ready ("tearing")? Background:
    // - vblank: the gap between two refreshes of the monitor (every 16.7 ms at 60 Hz). Swapping the image only
    //   then means no tearing: that's vsync. Present(1, ...) waits for the next vblank, Present(0, ...) doesn't.
    // - In a window (borderless fullscreen included) we don't own the screen: Windows' compositor (DWM) builds
    //   one picture from all windows once per refresh and shows that. So Present(0) alone just means DWM picks
    //   our newest frame at the next vblank and drops the rest: still no tearing, still waiting. vsync isn't
    //   really off, it only looks like it.
    // - DXGI_PRESENT_ALLOW_TEARING lets our frame skip that wait and go to the screen right away, even halfway
    //   through a refresh (the "tear" line where old and new image meet). Lowest latency, true vsync off.
    // - G-Sync / FreeSync (variable refresh rate) monitors refresh when our frame arrives instead of on a fixed
    //   clock. In a window that only works with tearing allowed, because otherwise DWM's fixed clock decides.
    // The flag needs OS and driver support, hence this check. The swap chain uses it (Window.cpp, Present).
    bool QueryTearingSupport(IDXGIFactory5* factory)
    {
        BOOL allowTearing = FALSE;
        if (FAILED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing, sizeof(allowTearing))))
        {
            return false;
        }
        return allowTearing == TRUE;
    }
}

// =====================================================================================
//                                   Lifetime
// =====================================================================================

Device& Device::Get()
{
    assert(s_Device && "No Device: Application::Initialize or InitializeHeadless creates it.");
    return *s_Device;
}

Device::Device(const DeviceDesc& desc)
{
    assert(!s_Device && "Only one Device per process.");

    if (desc.debugLayer)
    {
        EnableDebugLayer();
    }

    // The debug factory reports DXGI errors (adapter enumeration, swap chain creation).
    ThrowIfFailed(CreateDXGIFactory2(desc.debugLayer ? DXGI_CREATE_FACTORY_DEBUG : 0, IID_PPV_ARGS(&m_Factory)),
                  "Failed to create the DXGI factory.");

    m_Adapter = desc.useWarp ? FindWarpAdapter(m_Factory.Get()) : FindHardwareAdapter(m_Factory.Get());
    if (!m_Adapter)
    {
        LogMessage("[Device] No GPU supports feature level " + DeviceCaps::MinFeatureLevelName() + ". Using WARP (slow software rendering).\n");
        m_Adapter = FindWarpAdapter(m_Factory.Get());
    }

    ThrowIfFailed(D3D12CreateDevice(m_Adapter.Get(), DeviceCaps::MinFeatureLevel, IID_PPV_ARGS(&m_D3D12Device)),
                  "Failed to create the D3D12 device.");

    if (desc.debugLayer)
    {
        ConfigureInfoQueue(m_D3D12Device.Get());
    }

    m_Caps = DeviceCaps::Query(m_Adapter.Get(), m_D3D12Device.Get());
    m_Caps.TearingSupported = QueryTearingSupport(m_Factory.Get());
    m_Caps.ThrowIfBelowMinimum();

    // Below the normal boost clocks, but the same in every run.
    if (desc.stableClocks)
    {
        ThrowIfFailed(m_D3D12Device->SetStablePowerState(TRUE), "--stable-clocks needs Developer Mode (Windows Settings).");
        LogMessage("[Device] GPU clocks are fixed: only compare timings with other --stable-clocks runs.\n");
    }

    for (int i = 0; i < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; ++i)
    {
        m_DescriptorAllocators[i] = std::make_unique<DescriptorAllocator>(static_cast<D3D12_DESCRIPTOR_HEAP_TYPE>(i));
    }

    m_DirectQueue  = std::make_unique<CommandQueue>(*this, D3D12_COMMAND_LIST_TYPE_DIRECT);
    m_ComputeQueue = std::make_unique<CommandQueue>(*this, D3D12_COMMAND_LIST_TYPE_COMPUTE);
    m_CopyQueue    = std::make_unique<CommandQueue>(*this, D3D12_COMMAND_LIST_TYPE_COPY);

    // Registered only once complete, so Get() never hands out a half-built Device.
    s_Device = this;
}

Device::~Device()
{
    Flush();

    // Get() must keep working while the queues go: resetting their command lists frees descriptors through it.
    // Queues first (each joins its worker thread and destroys its command lists), then the allocators.
    m_DirectQueue.reset();
    m_ComputeQueue.reset();
    m_CopyQueue.reset();

    for (auto& allocator : m_DescriptorAllocators)
    {
        allocator.reset();
    }

    s_Device = nullptr;
}

// =====================================================================================
//                                   Frames
// =====================================================================================

void Device::EndFrame()
{
    const uint64_t endingFrame = m_FrameNumber;
    m_FrameFences[endingFrame % MAX_FRAMES_IN_FLIGHT] = m_DirectQueue->Signal();

    const uint64_t nextFrame = ++m_FrameNumber;

    // The next frame reuses the slot of frame (nextFrame - MAX_FRAMES_IN_FLIGHT): wait until the GPU has finished it.
    m_DirectQueue->WaitForFenceValue(m_FrameFences[nextFrame % MAX_FRAMES_IN_FLIGHT]);

    // That frame and all before it are now complete on the direct queue.
    // CPU-only descriptors are read when commands are recorded, so for them this delay is a safety margin.
    // Stage 10's shader-visible heap will also need the compute queue's work to be complete.
    if (nextFrame >= MAX_FRAMES_IN_FLIGHT)
    {
        ReleaseStaleDescriptors(nextFrame - MAX_FRAMES_IN_FLIGHT);
    }
}

void Device::Flush()
{
    m_DirectQueue->Flush();
    m_ComputeQueue->Flush();
    m_CopyQueue->Flush();
}

// =====================================================================================
//                                   Descriptors
// =====================================================================================

DescriptorAllocation Device::AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t numDescriptors)
{
    return m_DescriptorAllocators[type]->Allocate(numDescriptors);
}

// Makes every range freed during completedFrame or earlier available again.
void Device::ReleaseStaleDescriptors(uint64_t completedFrame)
{
    for (auto& allocator : m_DescriptorAllocators)
    {
        allocator->ReleaseStaleDescriptors(completedFrame);
    }
}

UINT Device::GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE type) const
{
    return m_D3D12Device->GetDescriptorHandleIncrementSize(type);
}

// =====================================================================================
//                                   Queries
// =====================================================================================

CommandQueue& Device::GetQueue(D3D12_COMMAND_LIST_TYPE type)
{
    switch (type)
    {
    case D3D12_COMMAND_LIST_TYPE_DIRECT:  return *m_DirectQueue;
    case D3D12_COMMAND_LIST_TYPE_COMPUTE: return *m_ComputeQueue;
    case D3D12_COMMAND_LIST_TYPE_COPY:    return *m_CopyQueue;
    default:                              throw std::invalid_argument("Device::GetQueue: there is no queue for this command list type.");
    }
}

DXGI_SAMPLE_DESC Device::GetMultisampleQualityLevels(DXGI_FORMAT format, UINT numSamples, D3D12_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags) const
{
    DXGI_SAMPLE_DESC sampleDesc = { 1, 0 };

    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS qualityLevels = {};
    qualityLevels.Format      = format;
    qualityLevels.SampleCount = 1;
    qualityLevels.Flags       = flags;

    // Double the sample count until the format stops supporting it.
    while (qualityLevels.SampleCount <= numSamples &&
           SUCCEEDED(m_D3D12Device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &qualityLevels, sizeof(qualityLevels))) &&
           qualityLevels.NumQualityLevels > 0)
    {
        sampleDesc.Count   = qualityLevels.SampleCount;
        sampleDesc.Quality = qualityLevels.NumQualityLevels - 1;

        qualityLevels.SampleCount *= 2;
    }

    return sampleDesc;
}
