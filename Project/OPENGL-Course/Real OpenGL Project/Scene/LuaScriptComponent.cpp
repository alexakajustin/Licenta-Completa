#include "LuaScriptComponent.h"
#include "Core/ScriptEngine.h"
#include "Simulation/PhysicsSystem.h"
#include "GameObject.h"
#include "Editor/ScriptEditor.h"
#include <iostream>
#include "imgui.h"
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include "Editor/ScriptReference.h"
#pragma comment(lib, "Comdlg32.lib")

LuaScriptComponent::LuaScriptComponent(GameObject* owner, const std::string& scriptPath)
    : Component(owner), filepath(scriptPath)
{
}

std::string LuaScriptComponent::GetScriptName() const
{
    std::string name = filepath;
    size_t slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    return name;
}

bool LuaScriptComponent::MatchesScript(const std::string& nameOrPath) const
{
    if (nameOrPath.empty() || filepath.empty()) return false;
    auto normalize = [](std::string s) {
        for (char& c : s) { if (c == '\\') c = '/'; c = (char)tolower((unsigned char)c); }
        return s;
    };
    std::string query = normalize(nameOrPath);
    std::string path = normalize(filepath);
    if (query == normalize(GetScriptName()) || query == path) return true;
    // "enemy.lua", "scripts/enemy.lua" or an absolute path ending with the stored relative one
    return (path.size() >= query.size() && path.compare(path.size() - query.size(), query.size(), query) == 0 &&
            (path.size() == query.size() || path[path.size() - query.size() - 1] == '/')) ||
           (query.size() > path.size() && query.compare(query.size() - path.size(), path.size(), path) == 0);
}

void LuaScriptComponent::Start()
{
    // Do nothing on add. Scripts should only run during Play Mode.
}

void LuaScriptComponent::ReloadScript()
{
    if (filepath.empty()) return;

    sol::state& lua = ScriptEngine::GetInstance().GetState();
    
    // Create a new isolated environment for this component, with a fallback to the global state
    env = sol::environment(lua, sol::create, lua.globals());
    
    // Inject the GameObject reference into the environment
    env["gameObject"] = gameObject;
    
    try
    {
        // Load the script and run it within the environment
        sol::load_result script = lua.load_file(filepath);
        if (!script.valid())
        {
            sol::error err = script;
            std::cerr << "[LuaScriptComponent] Error loading '" << filepath << "': " << err.what() << std::endl;
            return;
        }
        
        // Execute script with environment
        sol::protected_function target = script;
        env.set_on(target);
        auto result = target();
        
        if (!result.valid())
        {
            sol::error err = result;
            std::cerr << "[LuaScriptComponent] Error executing '" << filepath << "': " << err.what() << std::endl;
        }
        
        // Clear old functions in case the new script doesn't define them
        startFunc = sol::nil;
        updateFunc = sol::nil;
        collisionEnterFunc = sol::nil;
        collisionStayFunc = sol::nil;
        collisionExitFunc = sol::nil;
        triggerEnterFunc = sol::nil;
        triggerStayFunc = sol::nil;
        triggerExitFunc = sol::nil;

        auto bindHook = [this](const char* name, sol::protected_function& out) {
            sol::optional<sol::protected_function> opt = env[name];
            if (opt) {
                out = opt.value();
                env.set_on(out);
            }
        };

        // Cache functions
        bindHook("Start", startFunc);
        bindHook("Update", updateFunc);
        bindHook("OnCollisionEnter", collisionEnterFunc);
        bindHook("OnCollisionStay", collisionStayFunc);
        bindHook("OnCollisionExit", collisionExitFunc);
        bindHook("OnTriggerEnter", triggerEnterFunc);
        bindHook("OnTriggerStay", triggerStayFunc);
        bindHook("OnTriggerExit", triggerExitFunc);
        
        // Call Start if it exists
        if (startFunc.valid())
        {
            auto res = startFunc();
            if (!res.valid()) {
                sol::error err = res;
                std::cerr << "[LuaScriptComponent] Error in Start(): " << err.what() << std::endl;
            }
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "[LuaScriptComponent] Exception starting script '" << filepath << "': " << e.what() << std::endl;
    }
}

void LuaScriptComponent::Stop()
{
    // Play ends: the script's OnStop() puts back what it changed (before the environment goes)
    if (env.valid()) {
        sol::optional<sol::protected_function> onStop = env["OnStop"];
        if (onStop) {
            auto res = onStop.value()();
            if (!res.valid()) {
                sol::error err = res;
                std::cerr << "[LuaScriptComponent] Error in OnStop(): " << err.what() << std::endl;
            }
        }
    }
    startFunc = sol::lua_nil;
    updateFunc = sol::lua_nil;
    collisionEnterFunc = sol::lua_nil;
    collisionStayFunc = sol::lua_nil;
    collisionExitFunc = sol::lua_nil;
    triggerEnterFunc = sol::lua_nil;
    triggerStayFunc = sol::lua_nil;
    triggerExitFunc = sol::lua_nil;
    env = sol::environment();
}

void LuaScriptComponent::Update(float deltaTime)
{
    if (updateFunc.valid())
    {
        auto res = updateFunc(deltaTime);
        if (!res.valid()) {
            sol::error err = res;
            std::cerr << "[LuaScriptComponent] Error in Update(): " << err.what() << std::endl;
        }
    }
}

void LuaScriptComponent::OnCollisionEnter(GameObject* other, const RaycastHit& hit)
{
    if (collisionEnterFunc.valid()) {
        auto res = collisionEnterFunc(other, hit);
        if (!res.valid()) { sol::error err = res; std::cerr << "[LuaScriptComponent] Error in OnCollisionEnter(): " << err.what() << std::endl; }
    }
}

void LuaScriptComponent::OnCollisionStay(GameObject* other, const RaycastHit& hit)
{
    if (collisionStayFunc.valid()) {
        auto res = collisionStayFunc(other, hit);
        if (!res.valid()) { sol::error err = res; std::cerr << "[LuaScriptComponent] Error in OnCollisionStay(): " << err.what() << std::endl; }
    }
}

void LuaScriptComponent::OnCollisionExit(GameObject* other)
{
    if (collisionExitFunc.valid()) {
        auto res = collisionExitFunc(other);
        if (!res.valid()) { sol::error err = res; std::cerr << "[LuaScriptComponent] Error in OnCollisionExit(): " << err.what() << std::endl; }
    }
}

void LuaScriptComponent::OnTriggerEnter(GameObject* other)
{
    if (triggerEnterFunc.valid()) {
        auto res = triggerEnterFunc(other);
        if (!res.valid()) { sol::error err = res; std::cerr << "[LuaScriptComponent] Error in OnTriggerEnter(): " << err.what() << std::endl; }
    }
}

void LuaScriptComponent::OnTriggerStay(GameObject* other)
{
    if (triggerStayFunc.valid()) {
        auto res = triggerStayFunc(other);
        if (!res.valid()) { sol::error err = res; std::cerr << "[LuaScriptComponent] Error in OnTriggerStay(): " << err.what() << std::endl; }
    }
}

void LuaScriptComponent::OnTriggerExit(GameObject* other)
{
    if (triggerExitFunc.valid()) {
        auto res = triggerExitFunc(other);
        if (!res.valid()) { sol::error err = res; std::cerr << "[LuaScriptComponent] Error in OnTriggerExit(): " << err.what() << std::endl; }
    }
}

void LuaScriptComponent::DrawInspector()
{
    std::string scriptName = filepath.empty() ? "None" : filepath;
    size_t pos = scriptName.find_last_of("/\\");
    if (pos != std::string::npos) scriptName = scriptName.substr(pos + 1);

    // Make the header look like Unity's script component header
    bool headerOpen = ImGui::CollapsingHeader((scriptName + " (Script)").c_str(), ImGuiTreeNodeFlags_DefaultOpen);
    ScriptReference::ComponentDragSource(this); // drag into code: gameObject:GetScript("name")
    if (headerOpen) {
        
        ImGui::Text("Script");
        ImGui::SameLine(80.0f); // align the button
        
        float availableWidth = ImGui::GetContentRegionAvail().x;
        float dotButtonWidth = 24.0f;
        float scriptButtonWidth = availableWidth - dotButtonWidth - ImGui::GetStyle().ItemSpacing.x;

        // Push a slight grey color for the button to look like Unity's disabled object field
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.2f, 0.2f, 0.2f, 1.0f));
        ImGui::Button(scriptName.c_str(), ImVec2(scriptButtonWidth, 0));
        ImGui::PopStyleColor();

        // A .lua file dragged from the Project window
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCRIPT_PATH"))
                filepath = (const char*)payload->Data; // Not reloaded in edit mode (top-level code would run)
            ImGui::EndDragDropTarget();
        }
        
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Double click to edit the script in the Script Editor");
            if (ImGui::IsMouseDoubleClicked(0) && !filepath.empty())
            {
                ScriptEditor::RequestOpen(filepath);
            }
        }
        
        ImGui::SameLine();
        if (ImGui::Button("O", ImVec2(dotButtonWidth, 0)))
        {
            OPENFILENAMEA ofn;
            CHAR szFile[260] = { 0 };
            ZeroMemory(&ofn, sizeof(OPENFILENAMEA));
            ofn.lStructSize = sizeof(OPENFILENAMEA);
            ofn.hwndOwner = NULL;
            ofn.lpstrFile = szFile;
            ofn.nMaxFile = sizeof(szFile);
            ofn.lpstrFilter = "Lua Scripts\0*.lua\0All Files\0*.*\0";
            ofn.nFilterIndex = 1;
            ofn.lpstrFileTitle = NULL;
            ofn.nMaxFileTitle = 0;
            ofn.lpstrInitialDir = NULL;
            ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;

            if (GetOpenFileNameA(&ofn) == TRUE)
            {
                filepath = ofn.lpstrFile;
                // Don't auto-reload script in edit mode to prevent executing top-level logic prematurely.
            }
        }
    }
}

