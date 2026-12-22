#pragma once

#include <GL/glew.h>
#include "Rendering/Shader.h"

struct GraphicsSettings;

/**
 * @class CloudVolume
 * @brief What the clouds are made of (cloud_common.glsl), for every pass that looks at them: the
 * sky, its cubemap, the reflections and the shadows on the ground bind the same volumes and settings.
 *
 *  - shape (128^3) and detail (64^3): tileable Worley noise, the billows that sculpt a cloud,
 *  - weather (512 x 512, 30 km): where clouds stand and how big each one grows. Red is ranked, so
 *    the coverage setting is the share of the sky that is covered; green: how tall clouds grow in a
 *    region; blue and alpha: patches and fibres of the high ice clouds.
 */
class CloudVolume
{
public:
	static constexpr int SHAPE_UNIT = 40, DETAIL_UNIT = 41, WEATHER_UNIT = 45; // 42..44: Atmosphere's

	void Init();
	void Shutdown();
	/// The clouds' textures and settings on a program (in use) that includes cloud_common.glsl
	void Bind(GLuint program, const GraphicsSettings& gs, float time) const;
	bool Ready() const { return weather != 0; }

private:
	void MakeWeather();

	Shader noiseShader;
	GLuint shape = 0, detail = 0, weather = 0;
};
