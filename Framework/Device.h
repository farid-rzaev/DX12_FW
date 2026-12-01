#pragma once

#include <Framework/Common/Defines.h>
#include <Framework/DescriptorAllocation.h>
#include <Framework/DeviceCaps.h>
#include <Framework/Events/PixProfiler.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl.h>

#include <atomic>
#include <cstdint>
#include <memory>

class CommandQueue;
class DescriptorAllocator;

// Frames the CPU may record ahead of the GPU. EndFrame() blocks once this many are queued.
constexpr UINT32 MAX_FRAMES_IN_FLIGHT = 3;

struct DeviceDesc
{
    bool useWarp      = false;  // software adapter: tools, and machines without a suitable GPU
    bool debugLayer   = false;  // D3D12 debug layer; an attached debugger breaks on its warnings and errors
    bool stableClocks = false;  // fixed GPU clocks, so timings compare between runs (--stable-clocks, needs Developer Mode)
};

// The GPU: adapter, ID3D12Device5, the three queues, CPU descriptor heaps and frame pacing.
// One per process, owned by Application. Framework code reaches it through Device::Get().
class DX12_FW_API Device
{
public:
    explicit Device(const DeviceDesc& desc);    // throws on failure: there is no half-initialised Device
    ~Device();                                  // waits for the GPU before it releases anything

    Device(const Device&)            = delete;
    Device& operator=(const Device&) = delete;

    static Device& Get();                       // asserts that a Device exists

public: // Any thread.
    ID3D12Device5*    GetD3D12Device() const { return m_D3D12Device.Get(); }
    IDXGIFactory5*    GetFactory() const     { return m_Factory.Get(); }
    const DeviceCaps& GetCaps() const        { return m_Caps; }
    PixProfiler&      GetPixProfiler()       { return m_PixProfiler; }
    CommandQueue&     GetQueue(D3D12_COMMAND_LIST_TYPE type);

    UINT             GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE type) const;
    // The highest sample count up to numSamples that the format supports, with its best quality level.
    DXGI_SAMPLE_DESC GetMultisampleQualityLevels(DXGI_FORMAT format, UINT numSamples,
                                                 D3D12_MULTISAMPLE_QUALITY_LEVEL_FLAGS flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE) const;

    // CPU-only descriptors. A freed range is reused MAX_FRAMES_IN_FLIGHT frames later.
    DescriptorAllocation AllocateDescriptors(D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t numDescriptors = 1);

    // Number of EndFrame() calls so far. A freed descriptor range is stamped with it.
    uint64_t GetFrameNumber() const { return m_FrameNumber.load(); }

public: // Main thread only.
    // Once per frame, after Present: ends the frame, waits until a frame slot is free, retires descriptors.
    void EndFrame();
    // Waits until every queue is idle.
    void Flush();

private:
    void ReleaseStaleDescriptors(uint64_t completedFrame);

private:
    // Declared in construction order. ~Device releases the queues and allocators explicitly,
    // the rest goes in reverse declaration order.
    PixProfiler                            m_PixProfiler;   // first: the PIX capturer only attaches to devices created after its DLL loads
    Microsoft::WRL::ComPtr<IDXGIFactory5>  m_Factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter4>  m_Adapter;
    Microsoft::WRL::ComPtr<ID3D12Device5>  m_D3D12Device;
    DeviceCaps                             m_Caps;

    std::unique_ptr<DescriptorAllocator>   m_DescriptorAllocators[D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES];

    std::unique_ptr<CommandQueue>          m_DirectQueue;
    std::unique_ptr<CommandQueue>          m_ComputeQueue;
    std::unique_ptr<CommandQueue>          m_CopyQueue;

    uint64_t                               m_FrameFences[MAX_FRAMES_IN_FLIGHT] = {};   // direct-queue fence value that ends the frame in each slot
    std::atomic<uint64_t>                  m_FrameNumber = 0;                           // atomic: queue worker threads read it when they free descriptors
};
