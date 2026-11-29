#include "StageHotReload.h"

#include <Framework/Debugging/FrameCapture.h>
#include <Framework/Stages/PipelineStage.h>

#include <Framework/3RD_Party/Helpers.h>
#include <Framework/3RD_Party/IMGUI/imgui.h>

#include <algorithm>

namespace
{
    // One stage per interval, so the cost per frame doesn't grow with the number of stages.
    const auto kCheckInterval = std::chrono::milliseconds(20);
}

StageHotReload& StageHotReload::Get()
{
    // Never destroyed: every stage unregisters itself, however late it is destroyed.
    static StageHotReload* const s_Instance = new StageHotReload();
    return *s_Instance;
}

void StageHotReload::Add(PipelineStage* stage)
{
    std::lock_guard<std::mutex> lock(m_Mutex);

    const bool isKnown = std::any_of(m_Entries.begin(), m_Entries.end(), [&](const Entry& entry) { return entry.Stage == stage; });
    if (!isKnown)
    {
        m_Entries.push_back({ stage, "" });
    }
}

void StageHotReload::Remove(PipelineStage* stage)
{
    std::lock_guard<std::mutex> lock(m_Mutex);

    m_Entries.erase(std::remove_if(m_Entries.begin(), m_Entries.end(), [&](const Entry& entry) { return entry.Stage == stage; }),
                    m_Entries.end());
}

void StageHotReload::Update()
{
    // A capture must not depend on what happens to the files while it runs.
    if (FrameCapture::Get().IsActive())
    {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (now < m_NextCheck)
    {
        return;
    }
    m_NextCheck = now + kCheckInterval;

    std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_Entries.empty())
    {
        return;
    }

    m_NextEntry = (m_NextEntry + 1) % m_Entries.size();
    if (!m_Entries[m_NextEntry].Stage->NeedsReload())
    {
        return;
    }

    // The edited file may be a shared #include, so reload everything that uses it in the same frame.
    for (Entry& entry : m_Entries)
    {
        if (entry.Stage->NeedsReload())
        {
            entry.Error = entry.Stage->Reload();
        }
    }
}

void StageHotReload::DrawGUI()
{
    std::lock_guard<std::mutex> lock(m_Mutex);

    const bool hasErrors = std::any_of(m_Entries.begin(), m_Entries.end(), [](const Entry& entry) { return !entry.Error.empty(); });
    if (!hasErrors)
    {
        return;
    }

    // Below the main menu bar.
    const ImVec2 position(10.0f, 30.0f);
    const ImVec2 displaySize = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(position);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(displaySize.x - 2.0f * position.x, displaySize.y - 2.0f * position.y));
    ImGui::SetNextWindowBgAlpha(0.85f);

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##ShaderReloadErrors", nullptr, flags))
    {
        ImGui::PushTextWrapPos(displaySize.x - 4.0f * position.x);
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f), "Shader reload failed - still running the previous version");

        for (size_t i = 0; i < m_Entries.size(); ++i)
        {
            const std::string& error  = m_Entries[i].Error;
            const auto         isSame = [&](const Entry& entry) { return entry.Error == error; };
            if (error.empty() || std::any_of(m_Entries.begin(), m_Entries.begin() + i, isSame))
            {
                continue;
            }

            // Stages that share a shader fail with the same text.
            std::wstring names;
            for (const Entry& entry : m_Entries)
            {
                if (isSame(entry))
                {
                    names += (names.empty() ? L"" : L", ") + entry.Stage->GetName();
                }
            }

            ImGui::Separator();
            ImGui::TextUnformatted(ToUtf8(names).c_str());
            ImGui::TextUnformatted(error.c_str());
        }

        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}
