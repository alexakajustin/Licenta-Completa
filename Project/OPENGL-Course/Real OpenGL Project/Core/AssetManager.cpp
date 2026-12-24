#include "Core/GpuDispatch.h"
#include "Core/AssetManager.h"
#include "Rendering/Model.h"
#include "Rendering/StagingBuffer.h"
#include <chrono>
#include <filesystem>
#include <thread>

std::string AssetManager::GetShaderPath(const std::string& filename) const
{
    // Try the base path first
    std::string path = _baseShaderPath + filename;
    if (std::filesystem::exists(path)) {
        return path;
    }
    
    // Fallback path
    std::string fallback = _fallbackShaderPath + filename;
    if (std::filesystem::exists(fallback)) {
        return fallback;
    }

    // If neither exists, just return base path as default,
    // though this will likely fail to load later
    return path;
}

std::string AssetManager::GetTexturePath(const std::string& filename) const
{
    return _baseTexturePath + filename;
}

std::string AssetManager::GetModelPath(const std::string& filename) const
{
    return _baseModelPath + filename;
}

void AssetManager::RegisterShader(GLuint shaderID, const std::string& name)
{
    _shaderRegistry[shaderID] = name;
}

std::string AssetManager::GetShaderName(GLuint shaderID) const
{
    auto it = _shaderRegistry.find(shaderID);
    if (it != _shaderRegistry.end()) {
        return it->second;
    }
    return "Unknown Shader";
}

bool AssetManager::HasShader(GLuint shaderID) const
{
    return _shaderRegistry.find(shaderID) != _shaderRegistry.end();
}

const std::unordered_map<GLuint, std::string>& AssetManager::GetAllRegisteredShaders() const
{
    return _shaderRegistry;
}

// --- Async Model Loading ---

Model* AssetManager::GetModel(const std::string& path, bool loadIfMissing)
{
    std::lock_guard<std::mutex> lock(cacheMutex);

    auto it = modelCache.find(path);
    if (it != modelCache.end())
    {
        return it->second;
    }

    if (!loadIfMissing) {
        return nullptr;
    }

    // Create a new model and start loading it
    Model* newModel = new Model();
    modelCache[path] = newModel;

    // Start CPU loading on a background thread
    std::shared_ptr<StagingBuffer> staging = GpuDispatch::OnMainThread() ? StagingBuffer::Acquire() : StagingBuffer::Current();
    activeTasks.push_back({
        path,
        newModel,
        std::async(std::launch::async, [newModel, path]() {
            newModel->LoadModelCPU(path);
        }),
        staging
    });

    printf("[AssetManager] Started loading model: %s\n", path.c_str());
    return newModel;
}

void AssetManager::WaitForLoaders()
{
    if (GpuDispatch::OnMainThread()) GpuDispatch::WaitForWork(1);
    else std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

Model* AssetManager::GetLoadedModel(const std::string& path)
{
    Model* model = GetModel(path);
    while (model && !model->IsReady())
    {
        // The main thread finishes models (a worker asks it to: nobody else might be doing it now)
        GpuDispatch::Run([this] { Update(); });
        if (!model->IsReady()) WaitForLoaders();
    }
    return model;
}

int AssetManager::GetActiveTasksCount()
{
    std::lock_guard<std::mutex> lock(cacheMutex);
    return (int)activeTasks.size() + finishingTasks;
}

void AssetManager::Update()
{
    // Loader threads hand GL work (textures) to the main thread: serve it first
    GpuDispatch::Drain();
    if (std::shared_ptr<StagingBuffer> staging = StagingBuffer::Current()) staging->Recycle();

    // Not locked during the uploads: they may take a while, and other threads ask for models
    std::vector<LoadingTask> ready;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        for (auto it = activeTasks.begin(); it != activeTasks.end(); )
        {
            if (it->future.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            {
                ready.push_back(std::move(*it));
                it = activeTasks.erase(it);
            }
            else
            {
                ++it;
            }
        }
        finishingTasks += (int)ready.size();
    }
    for (LoadingTask& task : ready)
    {
        // CPU loading is done, now perform GPU upload on the main thread
        task.model->LoadModelGPU();
        printf("[AssetManager] Finished loading model: %s\n", task.path.c_str());
        std::lock_guard<std::mutex> lock(cacheMutex);
        finishingTasks--;
    }
}

void AssetManager::WaitForAll()
{
    while (GetActiveTasksCount() > 0)
    {
        GpuDispatch::Run([this] { Update(); });
        if (GetActiveTasksCount() > 0) WaitForLoaders();
    }
}

void AssetManager::Clear()
{
    std::lock_guard<std::mutex> lock(cacheMutex);
    
    // Wait for all tasks to finish before deleting (serving the GL work they wait for)
    for (auto& task : activeTasks)
    {
        if (task.future.valid())
            while (task.future.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) GpuDispatch::Drain();
    }
    activeTasks.clear();

    for (auto& pair : modelCache)
    {
        pair.second->ClearModel();
        delete pair.second;
    }
    modelCache.clear();
}
