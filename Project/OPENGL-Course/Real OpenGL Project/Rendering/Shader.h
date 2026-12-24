#pragma once

#include <stdio.h>
#include <string>
#include <iostream>
#include <fstream>
#include <vector>
#include <map>
#include <set>

#include <GL/glew.h>

#include <glm\gtc\type_ptr.hpp>
#include <glm\glm.hpp>

#include "CommonValues.h"

#include "Lighting/DirectionalLight.h"
#include "Lighting/PointLight.h"
#include "Lighting/SpotLight.h"

struct GraphicsSettings;

class Shader
{
public:
	enum class UniformType {
		Float,
		Int,
		Vec2,
		Vec3,
		Vec4,
		Mat4,
		Sampler2D,
		Unknown
	};

	struct UniformProperty {
		std::string name;
		UniformType type;
		GLint location;
		// Its value in the freshly linked program
		GLfloat initial[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		GLint initialInt = 0;
	};

	Shader();
	~Shader();

	void CreateFromString(const char* vertexCode, const char* fragmentCode);
	void CreateFromString(const char* vertexCode, const char* tcsCode, const char* tesCode, const char* fragmentCode);
	void CreateFromFiles(const char* vertexLocation, const char* fragmentLocation);
	void CreateFromFiles(const char* vertexLocation, const char* geometryLocation, const char* fragmentLocation);
	void CreateFromFiles(const char* vertexLocation, const char* tcsLocation, const char* tesLocation, const char* fragmentLocation);
	void CreateComputeShader(const char* computePath);

	// The program of these files, one for every material that uses them (materials do not own their
	// shader). Compiled on first use and, after CheckSharedSources, again if a file has changed
	static Shader* GetShared(const std::string& vertexLocation, const std::string& fragmentLocation,
		const std::string& tcsLocation = "", const std::string& tesLocation = "");
	// The next GetShared of each program compares its sources with the ones it was compiled from
	static void CheckSharedSources();

	// Uniforms some material gave a value of its own: the program holds the last one bound, which
	// is nothing to go by for a material that does not have them
	void NoteMaterialUniform(const std::string& name) { materialUniforms.insert(name); }
	bool IsMaterialUniform(const std::string& name) const { return materialUniforms.count(name) != 0; }

	void Validate();

	// Reads a shader source, replacing '#include "file"' lines with that file (looked up next to
	// the including file, then in Assets/Shaders/): GLSL has no includes of its own
	static std::string ReadFile(const char* fileLocation);

	GLint GetProjectionLocation();
	GLint GetModelLocation();
	GLint GetViewLocation();
	GLint GetAmbientIntensityLocation();
	GLint GetAmbientColourLocation();
	GLint GetDiffuseIntensityLocation();
	GLint GetDirectionLocation();
	GLint GetSpecularIntensityLocation();
	GLint GetShininessLocation();
	GLint GetEyePositionLocation();
	GLint getOmniLightPosLocation();
	GLint getFarPlaneLocation();
	GLint GetTilingLocation() { return uniformTiling; }
	GLint GetOffsetLocation() { return uniformOffset; }

	void SetDirectionalLight(DirectionalLight* directionalLight);
	void SetPointLights(PointLight* pointLight, unsigned int lightCount, unsigned int textureUnit, unsigned int offset);
	void SetSpotLights(SpotLight* spotLight, unsigned int lightCount, unsigned int textureUnit, unsigned int offset);

	void SetTexture(GLuint textureUnit);
	void SetNormalMap(GLuint textureUnit);
	void SetUseNormalMap(bool useNormalMap);
	void SetDirectionalShadowMap(GLuint textureUnit);
	void SetDirectionalShadowColorMap(GLuint textureUnit);
	void SetDirectionalLightTransform(glm::mat4 lTransform);
	// Cascaded directional shadows: light matrices, split distances, cascade count, texel
	// sizes and depth ranges, as computed by DirectionalLight::CalculateCascadedLightMatrices
	void SetCascadedShadows(DirectionalLight& light);
	// Height fog parameters and the light it scatters (same as the volumetric fog), for
	// shaders that add fog themselves, e.g. along water reflections
	void SetAnalyticFog(const GraphicsSettings& gs, DirectionalLight& light);
	void SetLightMatrices(std::vector<glm::mat4> lightMatrices);


	void UseShader();
	void ClearShader();
	GLuint GetShaderID() const { return shaderID; }

	const std::map<std::string, UniformProperty>& GetUniformProperties() const { return uniformProperties; }

	// Uniforms the engine sets itself every frame/draw (matrices, lights, layers, foam map,
	// foliage flags...): never material properties, so a material must not snapshot or
	// re-upload them
	static bool IsEngineManagedUniform(const std::string& name);
	// Binds the engine's shared uniform blocks (wind, cloud shadows, frame, GI) of a linked program
	static void BindSharedBlocks(GLuint program);

	const std::string& GetVertexPath() const { return vertexPath; }
	const std::string& GetFragmentPath() const { return fragmentPath; }
	const std::string& GetTCSPath() const { return tcsPath; }
	const std::string& GetTESPath() const { return tesPath; }
	bool HasTessellation() const { return hasTessellation; }

	bool isComputeShader = false;

private:
	std::string vertexPath;
	std::string fragmentPath;
	std::string geometryPath;
	std::string tcsPath;
	std::string tesPath;
	bool hasTessellation = false;

	std::map<std::string, UniformProperty> uniformProperties;
	std::set<std::string> materialUniforms;
	void DiscoverUniforms();
	int pointLightCount;
	int spotLightCount;
	GLuint shaderID;
	// Locations of the cascaded-shadow uniforms (SetCascadedShadows), looked up per program
	struct CascadeLocations {
		GLuint program = 0;
		GLint matrix[4], split[4], texel[4], depthRange[4], count, distance;
	} cascadeLocs;
	// Locations of the analytic fog uniforms (SetAnalyticFog)
	struct FogLocations {
		GLuint program = 0;
		GLint enabled, density, baseHeight, falloff, range, anisotropy, albedo, sunRadiance, ambientRadiance;
	} fogLocs;
	GLint uniformProjection, uniformModel, uniformView, uniformEyePosition,
		uniformSpecularIntensity, uniformShininess,
		uniformTexture, uniformNormalMap, uniformUseNormalMap,
		uniformDirectionalLightTransform, uniformDirectionalShadowMap, uniformDirectionalShadowColorMap,
		uniformOmniLightPos, uniformFarPlane,
		uniformTiling, uniformOffset;

	GLint uniformLightMatrices[6];

	struct {
		GLint uniformColour;
		GLint uniformAmbientIntensity;
		GLint uniformDiffuseIntensity;

		GLint uniformDirection;
	} uniformDirectionalLight;

	GLint uniformPointLightCount;

	struct {
		GLint uniformColour;
		GLint uniformAmbientIntensity;
		GLint uniformDiffuseIntensity;

		GLint uniformPosition;
		GLint uniformConstant;
		GLint uniformLinear;
		GLint uniformExponent;
	} uniformPointLight[MAX_POINT_LIGHTS];

	GLint uniformSpotLightCount;

	struct {
		GLint uniformColour;
		GLint uniformAmbientIntensity;
		GLint uniformDiffuseIntensity;

		GLint uniformPosition;
		GLint uniformConstant;
		GLint uniformLinear;
		GLint uniformExponent;

		GLint uniformDirection;
		GLint uniformEdge;
	} uniformSpotLight[MAX_SPOT_LIGHTS];

	struct {
		GLint shadowMap;
		GLint shadowColorMap;
		GLint farPlane;
	} uniformOmniShadowMap[MAX_POINT_LIGHTS + MAX_SPOT_LIGHTS];
	
	void CompileShader(const char* vertexCode, const char* fragmentCode);
	void CompileShader(const char* vertexCode, const char* geometryCode, const char* fragmentCode);
	void CompileShader(const char* vertexCode, const char* tcsCode, const char* tesCode, const char* fragmentCode);
	bool AddShader(GLuint theProgram, const char* shaderCode, GLenum shaderType);
	void CompileProgram();
};

