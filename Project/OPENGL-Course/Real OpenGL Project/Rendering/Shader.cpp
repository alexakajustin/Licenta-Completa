#include "Rendering/Wind.h"
#include "Rendering/Shader.h"
#include "Rendering/CloudShadows.h"
#include "Rendering/TemporalAA.h"
#include "Rendering/GlobalIllumination.h"
#include <algorithm>
#include <array>
#include <functional>
#include <mutex>
#include <fstream>
#include <unordered_map>
#include <string>
#include "Core/AssetManager.h"
#include "Core/ServiceLocator.h"
#include "GraphicsSettings.h"
#include "Rendering/VolumetricFog.h"
#include "Core/GpuDispatch.h"

Shader::Shader()
{
	shaderID = 0;
	uniformModel = -1;
	uniformProjection = -1;
	uniformView = -1;
	uniformEyePosition = -1;
	uniformSpecularIntensity = -1;
	uniformShininess = -1;
	uniformTexture = -1;
	uniformNormalMap = -1;
	uniformUseNormalMap = -1;
	uniformDirectionalLightTransform = -1;
	uniformDirectionalShadowMap = -1;
	uniformDirectionalShadowColorMap = -1;
	uniformOmniLightPos = -1;
	uniformFarPlane = -1;
	uniformTiling = -1;
	uniformOffset = -1;
	
	uniformDirectionalLight.uniformColour = -1;
	uniformDirectionalLight.uniformAmbientIntensity = -1;
	uniformDirectionalLight.uniformDiffuseIntensity = -1;
	uniformDirectionalLight.uniformDirection = -1;

	uniformPointLightCount = -1;
	uniformSpotLightCount = -1;
	pointLightCount = 0;
	spotLightCount = 0;

	for (int i = 0; i < 6; i++) uniformLightMatrices[i] = -1;

	for (int i = 0; i < MAX_POINT_LIGHTS; i++) {
		uniformPointLight[i].uniformColour = -1;
		uniformPointLight[i].uniformAmbientIntensity = -1;
		uniformPointLight[i].uniformDiffuseIntensity = -1;
		uniformPointLight[i].uniformPosition = -1;
		uniformPointLight[i].uniformConstant = -1;
		uniformPointLight[i].uniformLinear = -1;
		uniformPointLight[i].uniformExponent = -1;
	}

	for (int i = 0; i < MAX_SPOT_LIGHTS; i++) {
		uniformSpotLight[i].uniformColour = -1;
		uniformSpotLight[i].uniformAmbientIntensity = -1;
		uniformSpotLight[i].uniformDiffuseIntensity = -1;
		uniformSpotLight[i].uniformPosition = -1;
		uniformSpotLight[i].uniformConstant = -1;
		uniformSpotLight[i].uniformLinear = -1;
		uniformSpotLight[i].uniformExponent = -1;
		uniformSpotLight[i].uniformDirection = -1;
		uniformSpotLight[i].uniformEdge = -1;
	}

	for (int i = 0; i < MAX_POINT_LIGHTS + MAX_SPOT_LIGHTS; i++) {
		uniformOmniShadowMap[i].shadowMap = -1;
		uniformOmniShadowMap[i].shadowColorMap = -1;
		uniformOmniShadowMap[i].farPlane = -1;
	}
}

Shader::~Shader()
{
	ClearShader();
}

void Shader::CreateFromString(const char* vertexCode, const char* fragmentCode)
{
	CompileShader(vertexCode, fragmentCode);
}

void Shader::CreateFromString(const char* vertexCode, const char* tcsCode, const char* tesCode, const char* fragmentCode)
{
	hasTessellation = true;
	CompileShader(vertexCode, tcsCode, tesCode, fragmentCode);
}

namespace
{
	struct SharedProgram
	{
		Shader* shader = nullptr;
		size_t sources = 0;		// Hash of the source files, includes and all
		bool checked = false;	// Compared with the files since the last CheckSharedSources
	};
	std::mutex g_SharedMutex;
	std::map<std::array<std::string, 4>, SharedProgram> g_Shared;
}

void Shader::CheckSharedSources()
{
	std::lock_guard<std::mutex> lock(g_SharedMutex);
	for (auto& [files, program] : g_Shared) program.checked = false;
}

Shader* Shader::GetShared(const std::string& vertexLocation, const std::string& fragmentLocation,
	const std::string& tcsLocation, const std::string& tesLocation)
{
	const std::array<std::string, 4> files{ vertexLocation, fragmentLocation, tcsLocation, tesLocation };
	SharedProgram known;
	{
		std::lock_guard<std::mutex> lock(g_SharedMutex);
		auto it = g_Shared.find(files);
		if (it != g_Shared.end()) known = it->second;
	}
	const bool usable = known.shader && known.shader->GetShaderID() != 0;
	if (known.shader && known.checked) return known.shader;	// (also one that does not compile: said once)

	size_t sources = 0;
	auto addSource = [&](const std::string& file) {
		if (!file.empty()) sources = sources * 1000003u ^ std::hash<std::string>()(ReadFile(file.c_str()));
	};
	for (const std::string& file : files) addSource(file);
	// CreateFromFiles adds the tessellation stages of water and rivers itself
	if (tcsLocation.empty() && vertexLocation.size() > 5) {
		const std::string stem = vertexLocation.substr(0, vertexLocation.size() - 5);
		for (const char* stage : { ".tcs", ".tes" })
			if (std::ifstream(stem + stage).good()) addSource(stem + stage);
	}

	// Not locked while compiling: a worker's compile waits for the main thread
	if (!usable || known.sources != sources) {
		Shader* shader = new Shader();
		if (tcsLocation.empty() || tesLocation.empty()) shader->CreateFromFiles(vertexLocation.c_str(), fragmentLocation.c_str());
		else shader->CreateFromFiles(vertexLocation.c_str(), tcsLocation.c_str(), tesLocation.c_str(), fragmentLocation.c_str());
		// Older materials keep the program they have
		known.shader = shader;
		known.sources = sources;
	}
	known.checked = true;
	std::lock_guard<std::mutex> lock(g_SharedMutex);
	g_Shared[files] = known;
	return known.shader;
}

void Shader::CreateFromFiles(const char* vertexLocation, const char* fragmentLocation)
{
	// Water is tessellated (its shape near the camera: water_tess_eval.glsl), whichever material or
	// saved scene names only its vertex and fragment shaders
	{
		const std::string v = vertexLocation;
		const size_t dot = v.size() > 5 ? v.size() - 5 : 0, name = v.find_last_of("/\\") == std::string::npos ? 0 : v.find_last_of("/\\") + 1;
		const std::string file = v.substr(name);
		if (file == "water.vert" || file == "river.vert") {
			const std::string tcs = v.substr(0, dot) + ".tcs", tes = v.substr(0, dot) + ".tes";
			if (std::ifstream(tcs).good() && std::ifstream(tes).good()) {
				CreateFromFiles(vertexLocation, tcs.c_str(), tes.c_str(), fragmentLocation);
				return;
			}
		}
	}
	vertexPath = vertexLocation;
	fragmentPath = fragmentLocation;
	geometryPath = "";

	std::string vertexString = ReadFile(vertexLocation);
	std::string fragmentString = ReadFile(fragmentLocation);

	const char* vertexCode = vertexString.c_str();
	const char* fragmentCode = fragmentString.c_str();

	CompileShader(vertexCode, fragmentCode);
}

void Shader::CreateFromFiles(const char* vertexLocation, const char* geometryLocation, const char* fragmentLocation)
{
	vertexPath = vertexLocation;
	fragmentPath = fragmentLocation;
	geometryPath = geometryLocation;

	std::string vertexString = ReadFile(vertexLocation);
	std::string fragmentString = ReadFile(fragmentLocation);
	std::string geometryString = ReadFile(geometryLocation);

	const char* vertexCode = vertexString.c_str();
	const char* fragmentCode = fragmentString.c_str();
	const char* geometryCode = geometryString.c_str();

	CompileShader(vertexCode, geometryCode, fragmentCode);
}

void Shader::CreateFromFiles(const char* vertexLocation, const char* tcsLocation, const char* tesLocation, const char* fragmentLocation)
{
	vertexPath = vertexLocation;
	fragmentPath = fragmentLocation;
	tcsPath = tcsLocation;
	tesPath = tesLocation;
	geometryPath = "";
	hasTessellation = true;

	std::string vertexString = ReadFile(vertexLocation);
	std::string tcsString = ReadFile(tcsLocation);
	std::string tesString = ReadFile(tesLocation);
	std::string fragmentString = ReadFile(fragmentLocation);

	if (vertexString.empty() || tcsString.empty() || tesString.empty() || fragmentString.empty()) {
		printf("[Shader] Failed to read one or more tessellation shader files!\n");
		return;
	}

	CompileShader(vertexString.c_str(), tcsString.c_str(), tesString.c_str(), fragmentString.c_str());
}

void Shader::CreateComputeShader(const char* computePath)
{
	if (!GpuDispatch::OnMainThread()) { GpuDispatch::Run([&] { CreateComputeShader(computePath); }); return; }
	isComputeShader = true;
	vertexPath = computePath;
	fragmentPath = "";
	geometryPath = "";

	std::string computeString = ReadFile(computePath);
	if (computeString.empty()) {
		printf("[Shader] Failed to read compute shader: %s\n", computePath);
		return;
	}

	shaderID = glCreateProgram();
	if (!shaderID) {
		printf("[Shader] Error creating compute shader program!\n");
		return;
	}

	if (!AddShader(shaderID, computeString.c_str(), GL_COMPUTE_SHADER)) {
		ClearShader();
		return;
	}

	GLint result = 0;
	GLchar errorLog[1024] = { 0 };

	glLinkProgram(shaderID);
	BindSharedBlocks(shaderID); // Compute programs bypass CompileProgram
	glGetProgramiv(shaderID, GL_LINK_STATUS, &result);
	if (!result) {
		glGetProgramInfoLog(shaderID, sizeof(errorLog), NULL, errorLog);
		printf("[Shader] Compute shader link error: %s\n", errorLog);
		ClearShader();
		return;
	}

	// Register compute shaders too (they bypass CompileProgram)
	ServiceLocator::GetAssetManager()->RegisterShader(shaderID, std::string("Compute: ") + computePath);
	printf("[Shader] Compute shader compiled successfully: %s (ID: %u)\n", computePath, shaderID);
}


void Shader::CompileShader(const char* vertexCode, const char* fragmentCode)
{
	// GL (and the asset registry) belong to the main thread: chunk workers load materials too
	if (!GpuDispatch::OnMainThread()) { GpuDispatch::Run([&] { CompileShader(vertexCode, fragmentCode); }); return; }
	// try to create shader program
	shaderID = glCreateProgram();

	if (!shaderID)
	{
		printf("Error creating shader program!");
		return;
	}

	// add the vertex and fragment shader to the shader program
	if (!AddShader(shaderID, vertexCode, GL_VERTEX_SHADER)) { ClearShader(); return; }
	if (!AddShader(shaderID, fragmentCode, GL_FRAGMENT_SHADER)) { ClearShader(); return; }

	CompileProgram();
	if (shaderID == 0) return;
}

void Shader::CompileShader(const char* vertexCode, const char* geometryCode, const char* fragmentCode)
{
	if (!GpuDispatch::OnMainThread()) { GpuDispatch::Run([&] { CompileShader(vertexCode, geometryCode, fragmentCode); }); return; }
	// try to create shader program
	shaderID = glCreateProgram();

	if (!shaderID)
	{
		printf("Error creating shader program!");
		return;
	}

	// add the vertex and fragment shader to the shader program
	if (!AddShader(shaderID, vertexCode, GL_VERTEX_SHADER)) { ClearShader(); return; }
	if (!AddShader(shaderID, geometryCode, GL_GEOMETRY_SHADER)) { ClearShader(); return; }
	if (!AddShader(shaderID, fragmentCode, GL_FRAGMENT_SHADER)) { ClearShader(); return; }

	CompileProgram();
	if (shaderID == 0) return;
}

void Shader::CompileShader(const char* vertexCode, const char* tcsCode, const char* tesCode, const char* fragmentCode)
{
	if (!GpuDispatch::OnMainThread()) { GpuDispatch::Run([&] { CompileShader(vertexCode, tcsCode, tesCode, fragmentCode); }); return; }
	shaderID = glCreateProgram();

	if (!shaderID)
	{
		printf("Error creating tessellation shader program!");
		return;
	}

	if (!AddShader(shaderID, vertexCode, GL_VERTEX_SHADER)) { ClearShader(); return; }
	if (!AddShader(shaderID, tcsCode, GL_TESS_CONTROL_SHADER)) { ClearShader(); return; }
	if (!AddShader(shaderID, tesCode, GL_TESS_EVALUATION_SHADER)) { ClearShader(); return; }
	if (!AddShader(shaderID, fragmentCode, GL_FRAGMENT_SHADER)) { ClearShader(); return; }

	hasTessellation = true;
	CompileProgram();
	if (shaderID == 0) return;

	printf("[Shader] Tessellation shader compiled successfully (ID: %u)\n", shaderID);
}

bool Shader::AddShader(GLuint theProgram, const char* shaderCode, GLenum shaderType)
{
	GLuint theShader = glCreateShader(shaderType);

	const GLchar* theCode[1];
	theCode[0] = shaderCode;
	
	GLint codeLenght[1];
	codeLenght[0] = (GLint)strlen(shaderCode);

	glShaderSource(theShader, 1, theCode, codeLenght);

	glCompileShader(theShader);

	GLint result = 0;
	GLchar errorLog[1024] = { 0 };

	glGetShaderiv(theShader, GL_COMPILE_STATUS, &result);

	if (!result)
	{
		glGetShaderInfoLog(theShader, sizeof(errorLog), NULL, errorLog);
		printf("error at shader compile status: %s\n", errorLog);
		return false;
	}

	glAttachShader(theProgram, theShader);
	return true;
}

void Shader::Validate()
{
	GLint result = 0;
	GLchar errorLog[1024] = { 0 };

	glValidateProgram(shaderID);
	glGetProgramiv(shaderID, GL_VALIDATE_STATUS, &result);
	if (!result)
	{
		glGetProgramInfoLog(shaderID, sizeof(errorLog), NULL, errorLog);
		printf("error at shader validation status: %s\n", errorLog);
		return;
	}
}




// The uniform blocks every program shares, each on its own binding point: the scene's wind
// (wind.glsl), the cloud shadows (cloud_shadow.glsl), the frame's jitter (frame.glsl) and the
// global illumination probes (gi_block.glsl)
void Shader::BindSharedBlocks(GLuint program)
{
	const struct { const char* name; GLuint binding; } blocks[] = {
		{ "WindBlock", WIND_UBO_BINDING },
		{ "CloudShadowBlock", CLOUD_SHADOW_UBO_BINDING },
		{ "FrameBlock", FRAME_UBO_BINDING },
		{ "GIBlock", GI_UBO_BINDING },
	};
	for (const auto& b : blocks) {
		GLuint index = glGetUniformBlockIndex(program, b.name);
		if (index != GL_INVALID_INDEX) glUniformBlockBinding(program, index, b.binding);
	}
}

void Shader::CompileProgram()
{
	GLint result = 0;
	GLchar errorLog[1024] = { 0 };

	glLinkProgram(shaderID); // create the shader exe on the graphics card

	glGetProgramiv(shaderID, GL_LINK_STATUS, &result);

	if (!result)
	{
		glGetProgramInfoLog(shaderID, sizeof(errorLog), NULL, errorLog);
		printf("error at shader linking status: %s\n", errorLog);
		ClearShader();
		return;
	}

	// Register for advanced debugging
	std::string name = vertexPath;
	if (!fragmentPath.empty()) name += " | " + fragmentPath;
	if (isComputeShader) name = "Compute: " + vertexPath;
	if (name.empty()) name = "(CreateFromString)";
	ServiceLocator::GetAssetManager()->RegisterShader(shaderID, name);
	printf("[ShaderRegistry] ID %u -> %s\n", shaderID, name.c_str());

	BindSharedBlocks(shaderID);

	uniformModel = glGetUniformLocation(shaderID, "model");
	uniformProjection = glGetUniformLocation(shaderID, "projection");
	uniformView = glGetUniformLocation(shaderID, "view");

	uniformDirectionalLight.uniformColour = glGetUniformLocation(shaderID, "directionalLight.base.colour");
	uniformDirectionalLight.uniformAmbientIntensity = glGetUniformLocation(shaderID, "directionalLight.base.ambientIntensity");
	uniformDirectionalLight.uniformDirection = glGetUniformLocation(shaderID, "directionalLight.direction");
	uniformDirectionalLight.uniformDiffuseIntensity = glGetUniformLocation(shaderID, "directionalLight.base.diffuseIntensity");

	uniformSpecularIntensity = glGetUniformLocation(shaderID, "material.specularIntensity");
	uniformShininess = glGetUniformLocation(shaderID, "material.shininess");
	uniformTiling = glGetUniformLocation(shaderID, "material.tiling");
	uniformOffset = glGetUniformLocation(shaderID, "material.offset");
	uniformEyePosition = glGetUniformLocation(shaderID, "eyePosition");

	uniformPointLightCount = glGetUniformLocation(shaderID, "pointLightCount");

	for (size_t i = 0; i < MAX_POINT_LIGHTS; i++)
	{
		char locBuff[100] = { '\0' };

		snprintf(locBuff, sizeof(locBuff), "pointLights[%zu].base.colour", i);
		uniformPointLight[i].uniformColour = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "pointLights[%zu].base.ambientIntensity", i);
		uniformPointLight[i].uniformAmbientIntensity = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "pointLights[%zu].base.diffuseIntensity", i);
		uniformPointLight[i].uniformDiffuseIntensity = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "pointLights[%zu].position", i);
		uniformPointLight[i].uniformPosition = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "pointLights[%zu].constant", i);
		uniformPointLight[i].uniformConstant = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "pointLights[%zu].linear", i);
		uniformPointLight[i].uniformLinear = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "pointLights[%zu].exponent", i);
		uniformPointLight[i].uniformExponent = glGetUniformLocation(shaderID, locBuff);
	}

	uniformSpotLightCount = glGetUniformLocation(shaderID, "spotLightCount");

	for (size_t i = 0; i < MAX_SPOT_LIGHTS; i++)
	{
		char locBuff[100] = { '\0' };

		snprintf(locBuff, sizeof(locBuff), "spotLights[%zu].base.base.colour", i);
		uniformSpotLight[i].uniformColour = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "spotLights[%zu].base.base.ambientIntensity", i);
		uniformSpotLight[i].uniformAmbientIntensity = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "spotLights[%zu].base.base.diffuseIntensity", i);
		uniformSpotLight[i].uniformDiffuseIntensity = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "spotLights[%zu].base.position", i);
		uniformSpotLight[i].uniformPosition = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "spotLights[%zu].base.constant", i);
		uniformSpotLight[i].uniformConstant = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "spotLights[%zu].base.linear", i);
		uniformSpotLight[i].uniformLinear = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "spotLights[%zu].base.exponent", i);
		uniformSpotLight[i].uniformExponent = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "spotLights[%zu].direction", i);
		uniformSpotLight[i].uniformDirection = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "spotLights[%zu].edge", i);
		uniformSpotLight[i].uniformEdge = glGetUniformLocation(shaderID, locBuff);
	}

	uniformTexture = glGetUniformLocation(shaderID, "theTexture");
	uniformNormalMap = glGetUniformLocation(shaderID, "normalMap");
	uniformUseNormalMap = glGetUniformLocation(shaderID, "useNormalMap");
	uniformDirectionalLightTransform = glGetUniformLocation(shaderID, "directionalLightTransform");
	uniformDirectionalShadowMap = glGetUniformLocation(shaderID, "directionalShadowMap");
	uniformDirectionalShadowColorMap = glGetUniformLocation(shaderID, "directionalShadowColorMap");

	uniformOmniLightPos = glGetUniformLocation(shaderID, "lightPos");
	uniformFarPlane = glGetUniformLocation(shaderID, "farPlane");

	for (size_t i = 0; i < 6; i++)
	{
		char locBuff[100] = { '\0' };

		snprintf(locBuff, sizeof(locBuff), "lightMatrices[%zu]", i);
		uniformLightMatrices[i] = glGetUniformLocation(shaderID, locBuff);
	}

	for (size_t i = 0; i < MAX_POINT_LIGHTS + MAX_SPOT_LIGHTS; i++)
	{
		char locBuff[100] = { '\0' };

		snprintf(locBuff, sizeof(locBuff), "omniShadowMaps[%zd].shadowMap", i);
		uniformOmniShadowMap[i].shadowMap = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "omniShadowMaps[%zd].shadowColorMap", i);
		uniformOmniShadowMap[i].shadowColorMap = glGetUniformLocation(shaderID, locBuff);

		snprintf(locBuff, sizeof(locBuff), "omniShadowMaps[%zd].farPlane", i);
		uniformOmniShadowMap[i].farPlane = glGetUniformLocation(shaderID, locBuff);
	}

	// --- PREVENT NVIDIA SAMPLER TYPE COLLISION ---
	// Uninitialized samplers default to texture unit 0. 
	// If a samplerCube (shadowMap) and a sampler2D (theTexture) both default to unit 0,
	// NVIDIA drivers throw GL_INVALID_OPERATION and silently drop the entire draw call.
	// We MUST initialize them to safe, unique texture units at compile time.
	UseShader();
	
	if (uniformTexture != -1) glUniform1i(uniformTexture, 0);
	if (uniformNormalMap != -1) glUniform1i(uniformNormalMap, 1);
	if (uniformDirectionalShadowMap != -1) glUniform1i(uniformDirectionalShadowMap, 3);
	if (uniformDirectionalShadowColorMap != -1) glUniform1i(uniformDirectionalShadowColorMap, 20);

	for (size_t i = 0; i < MAX_POINT_LIGHTS + MAX_SPOT_LIGHTS; i++)
	{
		if (uniformOmniShadowMap[i].shadowMap != -1) glUniform1i(uniformOmniShadowMap[i].shadowMap, 4 + (GLint)i);
		if (uniformOmniShadowMap[i].shadowColorMap != -1) glUniform1i(uniformOmniShadowMap[i].shadowColorMap, 21 + (GLint)i);
	}
	
	glUseProgram(0); // Unbind
	// ---------------------------------------------

	DiscoverUniforms();
}

bool Shader::IsEngineManagedUniform(const std::string& n)
{
	std::string n_lower = n;
	for (auto& c : n_lower) c = (char)tolower(c);

	return n.find("[") != std::string::npos || // Array members
		n_lower.find("layer") != std::string::npos ||
		n_lower == "depthprepass" || // Foliage depth pre-pass (InstancedGroup::DrawLODs)
		n_lower == "instancevariation" || // Per-instance shades (InstancedGroup::DrawLODs)
		n_lower.find("layermask") != std::string::npos || // Layer masks (GameObject::SetLayerMask)
		n_lower.find("light") != std::string::npos ||
		n_lower.find("shadow") != std::string::npos ||
		n_lower.find("transform") != std::string::npos ||
		n_lower.find("waterfoam") != std::string::npos || // Per-frame foam map (WaterFoamMap)
		n_lower == "watercaustics" ||
		n_lower.find("waterdetail") != std::string::npos || // Graphics Settings > Water
		n_lower.find("waterreflection") != std::string::npos || // Its clip map (SceneManager)
		n_lower.find("watermirror") != std::string::npos || // The planar mirrors (SceneManager)
		n_lower == "watervoting" ||
		n_lower.find("wind") != std::string::npos ||      // The scene's wind (WindBlock) and plant wind, set per draw
		n_lower.find("foliage") != std::string::npos ||   // Set per draw (isFoliage, foliageRadius)
		n_lower.find("lod") != std::string::npos ||       // LOD debug colouring, set per draw
		n_lower.find("fog") != std::string::npos ||       // Analytic fog (SetAnalyticFog), reflection depth
		n_lower.find("probe") != std::string::npos ||     // Reflection probe of the object, set per draw
		n == "reflectionDeferred" ||                      // SSR: set per draw (SceneManager)
		n == "model" || n == "projection" || n == "view" || n == "eyePosition" || n == "time" ||
		n == "theTexture" || n == "normalMap" || n == "farPlane" ||
		n == "useDiffuseTexture" || n == "useInstancing" || n == "useNormalMap" ||
		n == "textureLayerCount" ||
		n == "clipPlane" || n == "screenSize" || n == "selectionTint" ||
		n == "refractionMap" || n == "reflectionMap" || n == "reflectionMapBefore" || n == "sceneDepthMap" ||
		n == "viewMatrix" || n == "materialAlpha";
}

void Shader::DiscoverUniforms()
{
	uniformProperties.clear();

	GLint count;
	glGetProgramiv(shaderID, GL_ACTIVE_UNIFORMS, &count);

	for (GLint i = 0; i < count; i++) {
		const GLsizei bufSize = 64;
		GLchar name[bufSize];
		GLsizei length;
		GLint size;
		GLenum type;
		glGetActiveUniform(shaderID, (GLuint)i, bufSize, &length, &size, &type, name);

		UniformProperty prop;
		prop.name = name;
		prop.location = glGetUniformLocation(shaderID, name);

		switch (type) {
		case GL_FLOAT:      prop.type = UniformType::Float; break;
		case GL_INT:        prop.type = UniformType::Int; break;
		case GL_FLOAT_VEC2: prop.type = UniformType::Vec2; break;
		case GL_FLOAT_VEC3: prop.type = UniformType::Vec3; break;
		case GL_FLOAT_VEC4: prop.type = UniformType::Vec4; break;
		case GL_FLOAT_MAT4: prop.type = UniformType::Mat4; break;
		case GL_SAMPLER_2D: prop.type = UniformType::Sampler2D; break;
		default:            prop.type = UniformType::Unknown; break;
		}

		// Filter out internal engine uniforms, and members of uniform blocks (no location)
		if (IsEngineManagedUniform(prop.name) || prop.location == -1)
			continue;

		if (prop.type == UniformType::Unknown || prop.type == UniformType::Mat4 || prop.type == UniformType::Sampler2D) 
			continue;

		if (prop.type == UniformType::Int) glGetUniformiv(shaderID, prop.location, &prop.initialInt);
		else glGetUniformfv(shaderID, prop.location, prop.initial);

		uniformProperties[prop.name] = prop;
	}
}

void Shader::UseShader()
{
	glUseProgram(shaderID);
}

void Shader::ClearShader()
{
	if (shaderID != 0 && !GpuDispatch::OnMainThread()) { GpuDispatch::Run([this] { ClearShader(); }); return; }
	if (shaderID != 0)
	{
		glDeleteProgram(shaderID);
		shaderID = 0;
	}

	uniformModel = -1;
	uniformProjection = -1;
	uniformView = -1;
	uniformEyePosition = -1;
	uniformSpecularIntensity = -1;
	uniformShininess = -1;
	uniformTexture = -1;
	uniformNormalMap = -1;
	uniformUseNormalMap = -1;
	uniformDirectionalLightTransform = -1;
	uniformDirectionalShadowMap = -1;
	uniformDirectionalShadowColorMap = -1;
	uniformOmniLightPos = -1;
	uniformFarPlane = -1;
	uniformTiling = -1;
	uniformOffset = -1;

	uniformDirectionalLight.uniformColour = -1;
	uniformDirectionalLight.uniformAmbientIntensity = -1;
	uniformDirectionalLight.uniformDiffuseIntensity = -1;
	uniformDirectionalLight.uniformDirection = -1;

	uniformPointLightCount = -1;
	uniformSpotLightCount = -1;

	for (int i = 0; i < 6; i++) uniformLightMatrices[i] = -1;

	for (int i = 0; i < MAX_POINT_LIGHTS; i++) {
		uniformPointLight[i].uniformColour = -1;
		uniformPointLight[i].uniformAmbientIntensity = -1;
		uniformPointLight[i].uniformDiffuseIntensity = -1;
		uniformPointLight[i].uniformPosition = -1;
		uniformPointLight[i].uniformConstant = -1;
		uniformPointLight[i].uniformLinear = -1;
		uniformPointLight[i].uniformExponent = -1;
	}

	for (int i = 0; i < MAX_SPOT_LIGHTS; i++) {
		uniformSpotLight[i].uniformColour = -1;
		uniformSpotLight[i].uniformAmbientIntensity = -1;
		uniformSpotLight[i].uniformDiffuseIntensity = -1;
		uniformSpotLight[i].uniformPosition = -1;
		uniformSpotLight[i].uniformConstant = -1;
		uniformSpotLight[i].uniformLinear = -1;
		uniformSpotLight[i].uniformExponent = -1;
		uniformSpotLight[i].uniformDirection = -1;
		uniformSpotLight[i].uniformEdge = -1;
	}

	for (int i = 0; i < MAX_POINT_LIGHTS + MAX_SPOT_LIGHTS; i++) {
		uniformOmniShadowMap[i].shadowMap = -1;
		uniformOmniShadowMap[i].shadowColorMap = -1;
		uniformOmniShadowMap[i].farPlane = -1;
	}
}

std::string Shader::ReadFile(const char* fileLocation)
{
	std::string content;
	std::ifstream fileStream(fileLocation, std::ios::in);

	if (!fileStream.is_open())
	{
		printf("Failed to read %s!", fileLocation);
		return "";
	}

	std::string path = fileLocation;
	size_t slash = path.find_last_of("/\\");
	std::string directory = slash == std::string::npos ? "" : path.substr(0, slash + 1);

	std::string line = "";
	while (!fileStream.eof())
	{
		std::getline(fileStream, line);
		// #include "file": next to this file, else in Assets/Shaders/
		size_t first = line.find_first_not_of(" \t");
		if (first != std::string::npos && line.compare(first, 8, "#include") == 0) {
			size_t open = line.find('"', first), close = line.find('"', open + 1);
			if (open != std::string::npos && close != std::string::npos) {
				std::string name = line.substr(open + 1, close - open - 1);
				std::string candidate = directory + name;
				if (!std::ifstream(candidate).good()) candidate = "Assets/Shaders/" + name;
				content.append(ReadFile(candidate.c_str()));
				continue;
			}
		}
		content.append(line + "\n");
	}

	fileStream.close();

	return content;
}

GLint Shader::GetProjectionLocation()
{
	return uniformProjection;
}

GLint Shader::GetModelLocation()
{
	return uniformModel;
}

GLint Shader::GetViewLocation()
{
	return uniformView;
}

GLint Shader::GetAmbientIntensityLocation()
{
	return uniformDirectionalLight.uniformAmbientIntensity;
}

GLint Shader::GetAmbientColourLocation()
{
	return uniformDirectionalLight.uniformColour;
}

GLint Shader::GetDiffuseIntensityLocation()
{
	return uniformDirectionalLight.uniformDiffuseIntensity;
}

GLint Shader::GetDirectionLocation()
{
	return uniformDirectionalLight.uniformDirection;
}

GLint Shader::GetSpecularIntensityLocation()
{
	return uniformSpecularIntensity;
}

GLint Shader::GetShininessLocation()
{
	return uniformShininess;
}

GLint Shader::GetEyePositionLocation()
{
	return uniformEyePosition;
}

GLint Shader::getOmniLightPosLocation()
{
	return uniformOmniLightPos;
}

GLint Shader::getFarPlaneLocation()
{
	return uniformFarPlane;
}

void Shader::SetDirectionalLight(DirectionalLight* directionalLight)
{
	directionalLight->UseLight(uniformDirectionalLight.uniformAmbientIntensity, uniformDirectionalLight.uniformColour, uniformDirectionalLight.uniformDiffuseIntensity, uniformDirectionalLight.uniformDirection);

}

void Shader::SetPointLights(PointLight* pointLight, unsigned int lightCount, unsigned int textureUnit, unsigned int offset)
{
	if (lightCount > MAX_POINT_LIGHTS) lightCount = MAX_POINT_LIGHTS;

	glUniform1i(uniformPointLightCount, lightCount);

	for (size_t i = 0; i < lightCount; i++)
	{
		pointLight[i].UseLight(uniformPointLight[i].uniformAmbientIntensity, uniformPointLight[i].uniformColour,
			uniformPointLight[i].uniformDiffuseIntensity, uniformPointLight[i].uniformPosition,
			uniformPointLight[i].uniformConstant, uniformPointLight[i].uniformLinear, uniformPointLight[i].uniformExponent);

		pointLight[i].GetShadowMap()->Read(GL_TEXTURE0 + textureUnit + i);
		pointLight[i].GetShadowMap()->ReadColor(GL_TEXTURE0 + 21 + i); // Color Map on 21+
		glUniform1i(uniformOmniShadowMap[i + offset].shadowMap, textureUnit + i);
		glUniform1i(uniformOmniShadowMap[i + offset].shadowColorMap, 21 + i);
		glUniform1f(uniformOmniShadowMap[i + offset].farPlane, pointLight[i].GetFarPlane());

	}
}

void Shader::SetSpotLights(SpotLight* spotLight, unsigned int lightCount, unsigned int textureUnit, unsigned int offset)
{
	if (lightCount > MAX_SPOT_LIGHTS) lightCount = MAX_SPOT_LIGHTS;

	glUniform1i(uniformSpotLightCount, lightCount);

	for (size_t i = 0; i < lightCount; i++)
	{
		spotLight[i].UseLight(uniformSpotLight[i].uniformAmbientIntensity, uniformSpotLight[i].uniformColour,
			uniformSpotLight[i].uniformDiffuseIntensity, uniformSpotLight[i].uniformPosition, uniformSpotLight[i].uniformDirection,
			uniformSpotLight[i].uniformConstant, uniformSpotLight[i].uniformLinear, uniformSpotLight[i].uniformExponent, 
			uniformSpotLight[i].uniformEdge);

		spotLight[i].GetShadowMap()->Read(GL_TEXTURE0 + textureUnit + i);
		spotLight[i].GetShadowMap()->ReadColor(GL_TEXTURE0 + 25 + i); // Spot Color Map on 25+
		glUniform1i(uniformOmniShadowMap[i + offset].shadowMap, textureUnit + i);
		glUniform1i(uniformOmniShadowMap[i + offset].shadowColorMap, 25 + i);
		glUniform1f(uniformOmniShadowMap[i + offset].farPlane, spotLight[i].GetFarPlane());
	}
}

void Shader::SetTexture(GLuint textureUnit)
{
	if (uniformTexture != -1) glUniform1i(uniformTexture, textureUnit);
}

void Shader::SetNormalMap(GLuint textureUnit)
{
	if (uniformNormalMap != -1) glUniform1i(uniformNormalMap, textureUnit);
}

void Shader::SetUseNormalMap(bool useNormalMap)
{
	if (uniformUseNormalMap != -1) glUniform1i(uniformUseNormalMap, useNormalMap ? 1 : 0);
}

void Shader::SetDirectionalShadowMap(GLuint textureUnit)
{
	if (uniformDirectionalShadowMap != -1) glUniform1i(uniformDirectionalShadowMap, textureUnit);
}

void Shader::SetDirectionalShadowColorMap(GLuint textureUnit)
{
	if (uniformDirectionalShadowColorMap != -1) glUniform1i(uniformDirectionalShadowColorMap, textureUnit);
}

void Shader::SetDirectionalLightTransform(glm::mat4 lTransform)
{
	if (uniformDirectionalLightTransform != -1)
	{
		glUniformMatrix4fv(uniformDirectionalLightTransform, 1, GL_FALSE, glm::value_ptr(lTransform));
	}
}

void Shader::SetCascadedShadows(DirectionalLight& light)
{
	if (cascadeLocs.program != shaderID) {
		cascadeLocs.program = shaderID;
		char buf[64];
		for (int i = 0; i < 4; i++) {
			snprintf(buf, sizeof(buf), "directionalLightTransform[%d]", i);
			cascadeLocs.matrix[i] = glGetUniformLocation(shaderID, buf);
			snprintf(buf, sizeof(buf), "cascadeSplits[%d]", i);
			cascadeLocs.split[i] = glGetUniformLocation(shaderID, buf);
			snprintf(buf, sizeof(buf), "shadowCascadeTexel[%d]", i);
			cascadeLocs.texel[i] = glGetUniformLocation(shaderID, buf);
			snprintf(buf, sizeof(buf), "shadowCascadeDepthRange[%d]", i);
			cascadeLocs.depthRange[i] = glGetUniformLocation(shaderID, buf);
		}
		cascadeLocs.count = glGetUniformLocation(shaderID, "shadowCascadeCount");
		cascadeLocs.distance = glGetUniformLocation(shaderID, "shadowDistance");
	}

	const auto& matrices = light.GetCascadedLightMatrices();
	const auto& splits = light.GetCascadeSplitDistances();
	const auto& texels = light.GetCascadeTexelSizes();
	const auto& ranges = light.GetCascadeDepthRanges();
	int count = (int)std::min(matrices.size(), splits.size());
	for (int i = 0; i < 4; i++) {
		bool used = i < count;
		if (used && cascadeLocs.matrix[i] != -1) glUniformMatrix4fv(cascadeLocs.matrix[i], 1, GL_FALSE, glm::value_ptr(matrices[i]));
		if (cascadeLocs.split[i] != -1) glUniform1f(cascadeLocs.split[i], used ? splits[i] : 1.0e6f);
		if (cascadeLocs.texel[i] != -1) glUniform1f(cascadeLocs.texel[i], used && i < (int)texels.size() ? texels[i] : 1.0f);
		if (cascadeLocs.depthRange[i] != -1) glUniform1f(cascadeLocs.depthRange[i], used && i < (int)ranges.size() ? ranges[i] : 4000.0f);
	}
	if (cascadeLocs.count != -1) glUniform1i(cascadeLocs.count, count);
	if (cascadeLocs.distance != -1) glUniform1f(cascadeLocs.distance, splits.empty() ? light.GetShadowFrustumSize() : splits.back());
}

void Shader::SetAnalyticFog(const GraphicsSettings& gs, DirectionalLight& light)
{
	if (fogLocs.program != shaderID) {
		fogLocs.program = shaderID;
		fogLocs.enabled = glGetUniformLocation(shaderID, "fogEnabled");
		fogLocs.density = glGetUniformLocation(shaderID, "fogDensity");
		fogLocs.baseHeight = glGetUniformLocation(shaderID, "fogBaseHeight");
		fogLocs.falloff = glGetUniformLocation(shaderID, "fogHeightFalloff");
		fogLocs.range = glGetUniformLocation(shaderID, "fogRange");
		fogLocs.anisotropy = glGetUniformLocation(shaderID, "fogAnisotropy");
		fogLocs.albedo = glGetUniformLocation(shaderID, "fogAlbedo");
		fogLocs.sunRadiance = glGetUniformLocation(shaderID, "fogSunRadiance");
		fogLocs.ambientRadiance = glGetUniformLocation(shaderID, "fogAmbientRadiance");
	}
	if (fogLocs.enabled == -1) return; // The shader does no fog of its own

	glm::vec3 sunRadiance, ambientRadiance;
	VolumetricFog::LightRadiance(gs, light, sunRadiance, ambientRadiance);
	glUniform1i(fogLocs.enabled, gs.volumetricFogEnabled ? 1 : 0);
	if (fogLocs.density != -1) glUniform1f(fogLocs.density, std::max(gs.fogDensity, 0.0f));
	if (fogLocs.baseHeight != -1) glUniform1f(fogLocs.baseHeight, gs.fogBaseHeight);
	if (fogLocs.falloff != -1) glUniform1f(fogLocs.falloff, std::max(gs.fogHeightFalloff, 0.0f));
	if (fogLocs.range != -1) glUniform1f(fogLocs.range, std::max(gs.fogRange, 10.0f));
	if (fogLocs.anisotropy != -1) glUniform1f(fogLocs.anisotropy, std::clamp(gs.fogAnisotropy, -0.95f, 0.95f));
	if (fogLocs.albedo != -1) glUniform3fv(fogLocs.albedo, 1, glm::value_ptr(gs.fogAlbedo));
	if (fogLocs.sunRadiance != -1) glUniform3fv(fogLocs.sunRadiance, 1, glm::value_ptr(sunRadiance));
	if (fogLocs.ambientRadiance != -1) glUniform3fv(fogLocs.ambientRadiance, 1, glm::value_ptr(ambientRadiance));
}

void Shader::SetLightMatrices(std::vector<glm::mat4> lightMatrices)
{
	for (size_t i = 0; i < 6; i++)
	{
		if (uniformLightMatrices[i] != -1)
		{
			glUniformMatrix4fv(uniformLightMatrices[i], 1, GL_FALSE, glm::value_ptr(lightMatrices[i]));
		}
	}
}
