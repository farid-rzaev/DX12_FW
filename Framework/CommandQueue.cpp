#include "CommandQueue.h"

#include <Framework/Device.h>
#include <Framework/CommandList.h>
#include <Framework/ResourceStateTracker.h>

#include <Framework/Common/Helpers.h>

#include <cassert>

#include <thread>
#include <mutex>

using Microsoft::WRL::ComPtr;


// TODO:
// 1. Consider removing m_ProcessInFlightCommandListsThreadCV - it adds complexity without a clear benefit; We already have exclusive locks that are sufficient;
// 2. And in the case when Flush() was called before ProccessInFlightCommandLists() to drain all the m_InFlightCommandLists just modify Flush():
// 
//		void CommandQueue::Flush()
//		{
//			while (!m_InFlightCommandLists.Empty())
//			{
//				std::this_thread::sleep_for(std::chrono::milliseconds(1));
//			}
//		
//			std::unique_lock<std::mutex> lock(m_ProcessInFlightCommandListsThreadMutex);
//		
//			WaitForFenceValue(m_FenceValue);
//		}


CommandQueue::CommandQueue(Device& device, D3D12_COMMAND_LIST_TYPE type)
	: m_Device(device)
	, m_CommandListType(type)
	, m_FenceValue(0)
	, m_bProcessInFlightCommandLists(true)
{
	D3D12_COMMAND_QUEUE_DESC desc = {};
	desc.Type = type;
	desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
	desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
	desc.NodeMask = 0;

	ID3D12Device5* d3d12Device = m_Device.GetD3D12Device();

	ThrowIfFailed(d3d12Device->CreateCommandQueue(&desc, IID_PPV_ARGS(&m_d3d12CommandQueue)));
	ThrowIfFailed(d3d12Device->CreateFence(m_FenceValue, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_d3d12Fence)));

	switch (type)
	{
		case D3D12_COMMAND_LIST_TYPE_COPY:
			m_d3d12CommandQueue->SetName(L"Copy Command Queue");
			break;
		case D3D12_COMMAND_LIST_TYPE_COMPUTE:
			m_d3d12CommandQueue->SetName(L"Compute Command Queue");
			break;
		case D3D12_COMMAND_LIST_TYPE_DIRECT:
			m_d3d12CommandQueue->SetName(L"Direct Command Queue");
			break;
	}

	m_ProcessInFlightCommandListsThread = std::thread(&CommandQueue::ProccessInFlightCommandLists, this);
}


CommandQueue::~CommandQueue()
{
	m_bProcessInFlightCommandLists = false;
	m_ProcessInFlightCommandListsThread.join();
}


uint64_t CommandQueue::Signal() {
	// Signal() is being called from multiple threads (CommandQueue and Window threads) concurently, so m_FenceValue has to be atomic
	uint64_t fenceValue = ++m_FenceValue;
	m_d3d12CommandQueue->Signal(m_d3d12Fence.Get(), fenceValue);
	return fenceValue;
}


bool CommandQueue::IsFenceComplete(uint64_t fenceValue)
{
	return m_d3d12Fence->GetCompletedValue() >= fenceValue;
}


void CommandQueue::WaitForFenceValue(uint64_t fenceValue)
{
	if (!IsFenceComplete(fenceValue))
	{
		// nullptr instead of an event: the call itself doesn't return until the GPU reaches fenceValue,
		// so this thread sleeps until then. Same wait as CreateEvent + WaitForSingleObject, minus the handle.
		// If a timeout or wait on several objects at once is needed? Then we'd need a real event.
		ThrowIfFailed(m_d3d12Fence->SetEventOnCompletion(fenceValue, nullptr));
	}
}


void CommandQueue::Flush()
{
	std::unique_lock<std::mutex> lock(m_ProcessInFlightCommandListsThreadMutex);

	// Block this thread and wait for notification from a ProccessInFlightCommandLists() thread and Predicate
	m_ProcessInFlightCommandListsThreadCV.wait(lock, [this] { return m_InFlightCommandLists.Empty(); });

	// If the command queue was signaled directly using the CommandQueue::Signal() then the fence value
	// of the command queue might be higher than the fence value of any of the executed command lists.
	WaitForFenceValue(m_FenceValue);
}


std::shared_ptr<CommandList> CommandQueue::GetCommandList()
{
	std::shared_ptr<CommandList> commandList;

	// If there is a command list on the queue.
	if (!m_AvailableCommandLists.Empty())
	{
		m_AvailableCommandLists.TryPop(commandList);
	}
	else
	{
		// Otherwise create a new command list.
		commandList = std::make_shared<CommandList>(m_Device, m_CommandListType);
	}

	return commandList;
}


uint64_t CommandQueue::ExecuteCommandList(std::shared_ptr<CommandList> commandList)
{
	return ExecuteCommandLists(std::vector<std::shared_ptr<CommandList> >({ commandList }));
}


uint64_t CommandQueue::ExecuteCommandLists(const std::vector<std::shared_ptr<CommandList> >& commandLists)
{
	ResourceStateTracker::Lock();

	// (I) Main D3D12 command lists to be executed.
	std::vector<ID3D12CommandList*> d3d12CommandLists;
	d3d12CommandLists.reserve(commandLists.size() * 2); // 2x size as each command list have a pendingBarriers command list (with barriers).

	// (I.1) A copy of Main command lists above but wrapped with CommandList:
	//		1. Used to queue CLs into m_InFlightCommandLists;
	//		2. Execute won't be called on them;
	//		3. It's needed to keep track of CommandList in flught:
	//				a) to be able to RESET them when execution is finished;
	//				b) put put them back to m_AvailableCommandLists.
	std::vector<std::shared_ptr<CommandList> > toBeQueued;
	toBeQueued.reserve(commandLists.size() * 2);        //  2x size as each command list have a pendingBarriers command list (with barriers).

	// (II) Secondary COMPUTE command lists. 
	//		1. Specifically for GenerateMips operations.
	//		2. Storing them separatemy as they will be executed in a different (COMPUTE) queue
	std::vector<std::shared_ptr<CommandList> > generateMipsCommandLists;
	generateMipsCommandLists.reserve(commandLists.size());

	for (auto commandList : commandLists)
	{
		auto pendingBarriersCommandList = GetCommandList();
		bool hasPendingBarriers = commandList->Close(*pendingBarriersCommandList);
		pendingBarriersCommandList->Close();

		// If there are no pending barriers on the pending command list, there is no reason to 
		// execute an empty command list on the command queue.
		if (hasPendingBarriers)
		{
			d3d12CommandLists.push_back(pendingBarriersCommandList->GetGraphicsCommandList().Get());
		}
		d3d12CommandLists.push_back(commandList->GetGraphicsCommandList().Get());

		toBeQueued.push_back(pendingBarriersCommandList);
		toBeQueued.push_back(commandList);

		if (auto genMipsCmdList = commandList->GetGenerateMipsCommandList())
		{
			generateMipsCommandLists.push_back(genMipsCmdList);
		}
	}

	UINT numCommandLists = static_cast<UINT>(d3d12CommandLists.size());
	m_d3d12CommandQueue->ExecuteCommandLists(numCommandLists, d3d12CommandLists.data());
	uint64_t fenceValue = Signal();

	ResourceStateTracker::Unlock();

	// Queue command lists for reuse.
	for (auto commandList : toBeQueued)
	{
		m_InFlightCommandLists.Push({ fenceValue, commandList });
	}

	// If there are any command lists that generate mips then execute those
	// after the initial resource command lists have finished.
	if (generateMipsCommandLists.size() > 0)
	{
		CommandQueue& computeQueue = m_Device.GetQueue(D3D12_COMMAND_LIST_TYPE_COMPUTE);
		computeQueue.Wait(*this);
		computeQueue.ExecuteCommandLists(generateMipsCommandLists);
	}

	return fenceValue;
}


void CommandQueue::Wait(const CommandQueue& other)
{
	m_d3d12CommandQueue->Wait(other.m_d3d12Fence.Get(), other.m_FenceValue);
}


ComPtr<ID3D12CommandQueue> CommandQueue::GetD3D12CommandQueue() const
{
	return m_d3d12CommandQueue;
}


void CommandQueue::ProccessInFlightCommandLists()
{
	std::unique_lock<std::mutex> lock(m_ProcessInFlightCommandListsThreadMutex, std::defer_lock);

	while (m_bProcessInFlightCommandLists)
	{
		CommandListEntry commandListEntry;

		lock.lock();
		{
			while (m_InFlightCommandLists.TryPop(commandListEntry))
			{
				auto fenceValue = std::get<0>(commandListEntry);
				auto commandList = std::get<1>(commandListEntry);

				WaitForFenceValue(fenceValue);

				commandList->Reset();

				m_AvailableCommandLists.Push(commandList);
			}
		}
		lock.unlock();

		m_ProcessInFlightCommandListsThreadCV.notify_one();

		std::this_thread::yield();
	}
}