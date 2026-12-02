#pragma once

#include <Framework/Common/Defines.h>
#include <Framework/3RD_Party/Threading/ThreadSafeQueue.h>

#include <d3d12.h>
#include <wrl.h>	// ComPtr

#include <atomic>
#include <condition_variable>
#include <memory>	// shared_ptr
#include <mutex>
#include <queue>
#include <thread>

class CommandList;
class Device;

class DX12_FW_API CommandQueue
{
public:
	// Created and owned by the Device.
	CommandQueue(Device& device, D3D12_COMMAND_LIST_TYPE type);
	~CommandQueue();

	uint64_t Signal();
	bool IsFenceComplete(uint64_t fenceValue);
	void WaitForFenceValue(uint64_t fenceValue);
	void Flush();

	// Wait for another command queue to finish.
	void Wait(const CommandQueue& other);

	// Returns the fence value to wait for this command list. Also enqueue compute follow-up work on top of primary quque.
	uint64_t ExecuteCommandList(std::shared_ptr<CommandList> commandList);
	uint64_t ExecuteCommandLists(const std::vector<std::shared_ptr<CommandList> >& commandLists);
	
	// Get an available command list from the command queue.
	std::shared_ptr<CommandList> GetCommandList();
	Microsoft::WRL::ComPtr<ID3D12CommandQueue> GetD3D12CommandQueue() const;

private /*helpers*/:

	// Worker thread body: resets command lists the GPU has finished and returns them to m_AvailableCommandLists.
	void ProccessInFlightCommandLists();

	// Wakes the worker after the caller changed what it waits for (new in-flight lists, or the stop flag).
	void WakeWorker();

	// Keep track of command allocators that are "in-flight"
	// The first member is the fence value to wait for, the second is the 
	// a shared pointer to the "in-flight" command list.
	using CommandListEntry = std::tuple<uint64_t, std::shared_ptr<CommandList>>;

private /*main*/:

	Device&											m_Device;

	// CommandQueue
	D3D12_COMMAND_LIST_TYPE							m_CommandListType;
	Microsoft::WRL::ComPtr<ID3D12CommandQueue>		m_d3d12CommandQueue;

	// Synchronization objects
	Microsoft::WRL::ComPtr<ID3D12Fence>				m_d3d12Fence;
	std::atomic_uint64_t							m_FenceValue = 0;

	// Command Lists
	ThreadSafeQueue<CommandListEntry>				m_InFlightCommandLists;
	ThreadSafeQueue<std::shared_ptr<CommandList>>	m_AvailableCommandLists;

	// The worker thread and its two waits. They use separate mutexes because one of them is held across GPU waits.
	// - m_WorkMutex / m_WorkCV: the worker sleeps here until ExecuteCommandLists pushes in-flight lists, or the
	//   destructor clears the stop flag. The destructor must wake it: at shutdown no more lists come, so a sleeping
	//   worker would never return and join() would hang. Both hold the mutex only for a moment (see WakeWorker).
	// - m_ProcessInFlightCommandListsThreadMutex / CV: the worker holds the mutex for a whole pass, including its
	//   fence waits. Flush() waits on the CV until the in-flight queue is empty; the worker notifies after each pass.
	//   If ExecuteCommandLists took this mutex to wake the worker, the main thread would wait for the GPU.
	std::thread										m_ProcessInFlightCommandListsThread;
	std::atomic_bool								m_bProcessInFlightCommandLists;	// false = stop; cleared by the destructor
	std::mutex										m_WorkMutex;
	std::condition_variable							m_WorkCV;
	std::mutex										m_ProcessInFlightCommandListsThreadMutex;
	std::condition_variable							m_ProcessInFlightCommandListsThreadCV;
};

