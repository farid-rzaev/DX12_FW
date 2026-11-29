#pragma once

#include <Framework/3RD_Party/Defines.h>

#include <chrono>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

class PipelineStage;

// Rebuilds pipeline stages whose HLSL files (or their #includes) were edited while the application runs.
//
// A stage that doesn't compile, or no longer fits the C++ code that binds its resources, keeps running
// with its previous shaders; the reason is shown on screen and in the Output window.
//
// Shaders may change freely as long as they don't declare NEW resources or change the declaration of
// existing ones - the C++ side can't follow that without a restart. Unused resources may disappear
// and come back.
//
// Only covers PipelineStage, not pipeline states built by hand from CompileShader.
class DX12_FW_API StageHotReload
{
public:
    static StageHotReload& Get();

    StageHotReload(const StageHotReload&)            = delete;
    StageHotReload& operator=(const StageHotReload&) = delete;

    // Once per frame, while no command list is being recorded. Never throws.
    void Update();

    // Draws the errors of the stages that couldn't be reloaded, if any.
    void DrawGUI();

private:
    friend class PipelineStage;

    StageHotReload() = default;

    void Add(PipelineStage* stage);
    void Remove(PipelineStage* stage);

    struct Entry
    {
        PipelineStage* Stage;
        std::string    Error;   // of the last reload, empty if it worked
    };

    std::mutex                            m_Mutex;
    std::vector<Entry>                    m_Entries;
    size_t                                m_NextEntry = 0;
    std::chrono::steady_clock::time_point m_NextCheck;
};
