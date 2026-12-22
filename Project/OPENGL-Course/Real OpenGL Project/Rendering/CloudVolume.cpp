#include "Rendering/CloudVolume.h"

#include "GraphicsSettings.h"
#include "Procedural/ParallelRows.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <vector>

namespace
{
	uint32_t Mix(uint32_t h)
	{
		h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
		return h;
	}
	float Hash(int x, int y, uint32_t seed) { return (Mix((uint32_t)x * 0x8DA6B343u ^ (uint32_t)y * 0xD8163841u ^ seed * 0xCB1AB31Fu) & 0xFFFFFF) / 16777216.0f; }
	int Wrap(int a, int n) { return ((a % n) + n) % n; }

	// Gradient noise over the unit square, px x py cells, wrapping; about -0.7 .. 0.7
	float Perlin(float x, float y, int px, int py, uint32_t seed)
	{
		x *= px; y *= py;
		const int ix = (int)std::floor(x), iy = (int)std::floor(y);
		const float fx = x - ix, fy = y - iy;
		auto g = [&](int i, int j) {
			const float a = 6.2831853f * Hash(Wrap(ix + i, px), Wrap(iy + j, py), seed);
			return std::cos(a) * (fx - i) + std::sin(a) * (fy - j);
		};
		auto s = [](float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); };
		const float u = s(fx), v = s(fy);
		return (g(0, 0) * (1 - u) + g(1, 0) * u) * (1 - v) + (g(0, 1) * (1 - u) + g(1, 1) * u) * v;
	}
	float Fbm(float x, float y, int px, int py, int octaves, uint32_t seed)
	{
		float sum = 0.0f, amp = 0.5f;
		for (int o = 0; o < octaves; o++) { sum += amp * Perlin(x, y, px << o, py << o, seed + o); amp *= 0.5f; }
		return sum;
	}
	// 1 at a cell's centre, falling to 0 between cells
	float Cells(float x, float y, int period, uint32_t seed)
	{
		x *= period; y *= period;
		const int ix = (int)std::floor(x), iy = (int)std::floor(y);
		float best = 9.0f;
		for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) {
			const int cx = Wrap(ix + i, period), cy = Wrap(iy + j, period);
			const float dx = ix + i + Hash(cx, cy, seed) - x, dy = iy + j + Hash(cx, cy, seed + 77u) - y;
			best = std::min(best, dx * dx + dy * dy);
		}
		return std::max(0.0f, 1.0f - std::sqrt(best));
	}
	// Each value becomes its rank, 0..1: a threshold t leaves exactly the share 1 - t above it
	void Equalize(std::vector<float>& v)
	{
		std::vector<int> order(v.size());
		std::iota(order.begin(), order.end(), 0);
		std::sort(order.begin(), order.end(), [&](int a, int b) { return v[a] != v[b] ? v[a] < v[b] : a < b; });
		std::vector<float> rank(v.size());
		for (size_t i = 0; i < order.size(); i++) rank[order[i]] = (float)i / (float)(order.size() - 1);
		v.swap(rank);
	}
}

void CloudVolume::Init()
{
	noiseShader.CreateComputeShader("Assets/Shaders/cloud_noise.glsl");
	auto generate = [&](GLuint& tex, int size, int mode) {
		glGenTextures(1, &tex);
		glBindTexture(GL_TEXTURE_3D, tex);
		glTexStorage3D(GL_TEXTURE_3D, 1 + (int)std::floor(std::log2((float)size)), GL_RGBA8, size, size, size);
		glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_REPEAT);
		glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_REPEAT);
		glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
		if (noiseShader.GetShaderID() == 0) return;
		noiseShader.UseShader();
		glUniform1i(glGetUniformLocation(noiseShader.GetShaderID(), "mode"), mode);
		glUniform1i(glGetUniformLocation(noiseShader.GetShaderID(), "size"), size);
		glBindImageTexture(0, tex, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA8);
		glDispatchCompute((size + 3) / 4, (size + 3) / 4, (size + 3) / 4);
		glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
		glGenerateMipmap(GL_TEXTURE_3D);
	};
	generate(shape, 128, 0);
	generate(detail, 64, 1);
	glBindTexture(GL_TEXTURE_3D, 0);
	glUseProgram(0);
	MakeWeather();
}

void CloudVolume::MakeWeather()
{
	const int N = 512;
	std::vector<float> field[4];
	for (auto& f : field) f.resize((size_t)N * N);
	ParallelRows(N, [&](int first, int last) {
		for (int j = first; j < last; j++) for (int i = 0; i < N; i++) {
			const float x = (i + 0.5f) / N, y = (j + 0.5f) / N;
			const size_t k = (size_t)j * N + i;
			// Cells of rising air, 2.3 km apart, pushed about so they stand in no rows, in streets
			// and clusters 5 km across; smaller ones crowd around them
			const float wx = x + 0.035f * Fbm(x, y, 9, 9, 2, 5), wy = y + 0.035f * Fbm(x, y, 9, 9, 2, 15);
			field[0][k] = 0.62f * Cells(wx, wy, 13, 21) + 0.24f * Cells(wx, wy, 29, 31) + 0.85f * Fbm(x, y, 6, 6, 4, 41);
			field[1][k] = Fbm(x, y, 5, 5, 3, 51);
			// Ice clouds: combed along the wind up there, the fibres bent into hooks
			field[2][k] = Fbm(x, y, 3, 4, 5, 61);
			const float bend = 0.05f * Fbm(x, y, 3, 3, 3, 71);
			float fibres = 0.0f, amp = 0.55f;
			for (int o = 0; o < 4; o++) {
				fibres += amp * (1.0f - 2.2f * std::abs(Perlin(x + bend * 0.5f, y + bend, 5 << o, 22 << o, 81u + o)));
				amp *= 0.55f;
			}
			field[3][k] = fibres;
		}
	});
	ParallelRows(4, [&](int first, int last) { for (int c = first; c < last; c++) Equalize(field[c]); }, 1);

	std::vector<uint16_t> px((size_t)N * N * 4);
	for (size_t k = 0; k < (size_t)N * N; k++) for (int c = 0; c < 4; c++)
		px[k * 4 + c] = (uint16_t)std::lround(std::clamp(field[c][k], 0.0f, 1.0f) * 65535.0f);
	glGenTextures(1, &weather);
	glBindTexture(GL_TEXTURE_2D, weather);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16, N, N, 0, GL_RGBA, GL_UNSIGNED_SHORT, px.data());
	glGenerateMipmap(GL_TEXTURE_2D);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	glBindTexture(GL_TEXTURE_2D, 0);
}

void CloudVolume::Bind(GLuint program, const GraphicsSettings& gs, float time) const
{
	auto U = [&](const char* n) { return glGetUniformLocation(program, n); };
	glUniform1f(U("time"), time);
	glUniform1f(U("cloudsDensity"), gs.cloudsDensity);
	glUniform1f(U("cloudsLayer"), gs.cloudsLayer);
	glUniform1f(U("cloudsSpeed"), gs.cloudsSpeed);
	glUniform1f(U("cloudsSharpness"), gs.cloudsSharpness);
	glUniform1f(U("cloudsHigh"), gs.cloudsHigh);
	// High units: the volumes never collide with material or shadow bindings
	glActiveTexture(GL_TEXTURE0 + SHAPE_UNIT);
	glBindTexture(GL_TEXTURE_3D, shape);
	glUniform1i(U("cloudShapeNoise"), SHAPE_UNIT);
	glActiveTexture(GL_TEXTURE0 + DETAIL_UNIT);
	glBindTexture(GL_TEXTURE_3D, detail);
	glUniform1i(U("cloudDetailNoise"), DETAIL_UNIT);
	glActiveTexture(GL_TEXTURE0 + WEATHER_UNIT);
	glBindTexture(GL_TEXTURE_2D, weather);
	glUniform1i(U("cloudWeather"), WEATHER_UNIT);
	glActiveTexture(GL_TEXTURE0);
}

void CloudVolume::Shutdown()
{
	if (shape) glDeleteTextures(1, &shape);
	if (detail) glDeleteTextures(1, &detail);
	if (weather) glDeleteTextures(1, &weather);
	shape = detail = weather = 0;
}
