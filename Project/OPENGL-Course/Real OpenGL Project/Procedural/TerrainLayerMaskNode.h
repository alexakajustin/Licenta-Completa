#pragma once
#include <thread>
#include "Nodes/NodeGraph.h"
#include "Scene/SceneManager.h"
#include "Scene/GameObject.h"
#include "Rendering/InstancedGroup.h"
#include "Rendering/TextureLayer.h"
#include "Rendering/MeshData.h"
#include "Procedural/FlowRouting.h"
#include "Procedural/ParallelRows.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

// =====================================================================
// Terrain Layer Mask: where one texture layer of a surface (a terrain) shows, by the distance to
// other things - forest litter and moss under the trees, gravel around rocks, mud by the water,
// bare earth along a path, or a layer kept away from them. On top of the layer's own height and
// slope rules (it shows where both allow).
//
// "Near" what: scene objects (their position) and, for an object other graphs scattered as
// instances (a tree, a rock: Spawn Instances), every one of its instances, from any tab that ran
// before this one; plus any points linked into Near points.
//
// The mask is 1 within Inner, falling to 0 at Radius (Falloff shapes it); Breakup bends that
// border with noise so it frays like real ground cover instead of drawing circles. It is baked
// into a grid over the surface every run (GameObject::SetLayerMask), nothing to save.
//
// Or by the ground itself, from the way water runs over it (FlowRouting): gravel and silt on the
// valley floors, damp ground and moss along the gullies, bare rock on the crests and steep faces.
// =====================================================================
class TerrainLayerMaskNode : public GraphNode
{
public:
	explicit TerrainLayerMaskNode(NodeGraph& graph) : GraphNode(graph)
	{
		AddInput(PinType::Points, "Near points", "near");
		AddObjects("target", "Surface", &target, true).Tip("The object whose texture layer this masks (a terrain)");
		AddInt("layer", "Layer", &layer, 0.1f, 1, MAX_TEXTURE_LAYERS).Tip("Which of its texture layers (1 = the first)");
		AddObjects("nearObjects", "Near objects", &nearObjects, false)
			.Tip("Objects the layer gathers around. An object scattered as instances by another graph (a tree, a rock) counts with every instance");
		AddEnum("mode", "Show", &mode, { "Near them", "Away from them", "On valley floors", "Where water runs", "On crags and crests" })
			.Tip("Near / away from the objects, or by the ground itself: where rivers laid gravel and silt, where rain gathers, where bare rock sticks out");
		AddFloat("amount", "Amount", &amount, 0.01f, 0.0f, 1.0f, "%.2f").Tip("How much of the ground takes it").ShowIf([this] { return mode >= 2; });
		AddFloat("inner", "Inner", &inner, 0.1f, 0.0f, 500.0f, "%.1f m").Tip("Full strength within this distance").ShowIf([this] { return mode < 2; });
		AddFloat("radius", "Radius", &radius, 0.1f, 0.1f, 1000.0f, "%.1f m").Tip("Nothing beyond this distance").ShowIf([this] { return mode < 2; });
		AddFloat("falloff", "Falloff", &falloff, 0.05f, 0.1f, 8.0f, "%.2f").Tip("1 linear, higher = held closer to the objects");
		AddFloat("breakup", "Breakup", &breakup, 0.01f, 0.0f, 1.0f, "%.2f").Tip("How much noise frays the border (0 = clean circles)");
		AddFloat("breakupScale", "Breakup size", &breakupScale, 0.1f, 0.5f, 200.0f, "%.1f m");
		AddInt("resolution", "Resolution", &resolution, 4.0f, 64, 2048).Tip("Texels along each side of the surface");
	}

	std::vector<std::string> LegacyInputKeys() const override { return { "near" }; }

	void Execute(NodeContext& ctx) override
	{
		if (target.empty()) { ctx.Warn("Pick the surface"); return; }
		GameObject* surface = ctx.scene.FindObject(target[0]);
		if (!surface) { ctx.Warn("Object '" + target[0] + "' not found"); return; }
		int layerIndex = std::clamp(layer, 1, MAX_TEXTURE_LAYERS) - 1;
		if (mode >= 2) { BakeFromGround(ctx, *surface, layerIndex); return; }

		std::vector<glm::vec2> sources;
		for (const auto& p : In("near").Points()) sources.push_back(glm::vec2(p.position.x, p.position.z));
		for (const auto& name : nearObjects) {
			size_t before = sources.size();
			for (InstancedGroup* g : ctx.scene.GetInstancedGroups()) {
				if (!g || !SpawnedFrom(g->GetName(), name)) continue;
				for (const auto& inst : g->cpuInstances) sources.push_back(glm::vec2(inst.positionAndScale.x, inst.positionAndScale.z));
			}
			if (sources.size() == before) {
				GameObject* obj = ctx.scene.FindObject(name);
				if (!obj) { ctx.Warn("Object '" + name + "' not found"); continue; }
				glm::vec3 p = glm::vec3(obj->GetWorldMatrix()[3]);
				sources.push_back(glm::vec2(p.x, p.z));
			}
		}

		// The grid: a square over the surface's world box
		glm::vec3 bmin, bmax;
		surface->GetWorldBounds(bmin, bmax);
		float size = std::max(bmax.x - bmin.x, bmax.z - bmin.z);
		if (size <= 0.0f) { ctx.Warn("The surface has no size"); return; }
		int res = std::clamp(resolution, 64, 2048);
		float texel = size / (float)(res - 1);

		const float reach = std::max(radius, inner) * (1.0f + breakup) + 1e-3f;
		std::unordered_map<int64_t, std::vector<int>> grid;
		auto Key = [](int x, int z) { return ((int64_t)x << 32) ^ (int64_t)(uint32_t)z; };
		for (int i = 0; i < (int)sources.size(); i++)
			grid[Key((int)std::floor(sources[i].x / reach), (int)std::floor(sources[i].y / reach))].push_back(i);

		ctx.Progress(10.0f, "Baking the mask...");
		std::vector<float> mask((size_t)res * res, mode == 1 ? 1.0f : 0.0f);
		// Texels are independent: rows in parallel
		auto bakeRows = [&](int k0, int k1) {
		for (int k = k0; k < k1; k++) {
			for (int i = 0; i < res; i++) {
				glm::vec2 xz(bmin.x + i * texel, bmin.z + k * texel);
				int cx = (int)std::floor(xz.x / reach), cz = (int)std::floor(xz.y / reach);
				float best = 1e30f;
				for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) {
					auto it = grid.find(Key(cx + dx, cz + dz));
					if (it == grid.end()) continue;
					for (int s : it->second) {
						glm::vec2 d = sources[s] - xz;
						best = std::min(best, d.x * d.x + d.y * d.y);
					}
				}
				if (best >= 1e29f) continue; // Far from everything: the default above
				float dist = std::sqrt(best);
				// The border frays: the distance bent by noise, as much as Breakup of the radius
				dist += (Noise(xz / std::max(breakupScale, 0.1f)) * 2.0f - 1.0f) * breakup * radius;
				float t = radius > inner ? std::clamp((dist - inner) / (radius - inner), 0.0f, 1.0f) : (dist <= inner ? 0.0f : 1.0f);
				float nearness = std::pow(1.0f - t, std::max(falloff, 0.1f));
				mask[(size_t)k * res + i] = mode == 0 ? nearness : 1.0f - nearness;
			}
		}
		};
		{
			unsigned threads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
			std::vector<std::thread> pool;
			int per = (res + (int)threads - 1) / (int)threads;
			for (unsigned t = 1; t < threads; t++) {
				int k0 = (int)t * per, k1 = std::min(res, k0 + per);
				if (k0 < k1) pool.emplace_back(bakeRows, k0, k1);
			}
			bakeRows(0, std::min(res, per));
			for (auto& th : pool) th.join();
		}
		surface->SetLayerMask(layerIndex, mask, res, bmin, size);
		if ((int)surface->GetTextureLayers().size() <= layerIndex) ctx.Warn("'" + target[0] + "' has no layer " + std::to_string(layerIndex + 1) + " yet");
		ctx.Info("Layer " + std::to_string(layerIndex + 1) + " of " + target[0] + ": " + std::to_string(sources.size()) + " objects, " + std::to_string(res) + "^2 texels");
	}

	// The masks that follow the ground (mode 2..4) over a height grid: 0..1 per cell
	static std::vector<float> GroundMask(const std::vector<float>& height, int res, float cell, int mode, float amount, float falloff, float breakup, float breakupScale)
	{
		const size_t n = (size_t)res * res;
		FlowRouting flow;
		flow.Route(height, res, nullptr, 0.35f, 7u); // Drawn paths: sheets of water, not single-cell lines
		std::vector<float> water;
		flow.Accumulate(water);
		// The ground's shape at the scale of a slope, not of a stone: heights averaged over ~10 m
		const int reach = std::clamp((int)std::lround(10.0f / cell), 1, 24);
		std::vector<float> broad = height, wet(n);
		for (size_t i = 0; i < n; i++) wet[i] = std::log2(std::max(water[i] * cell * cell, 1.0f));
		Blur(broad, res, reach);
		Blur(wet, res, std::max(1, (int)std::lround(3.0f / cell)));
		std::vector<float> mask(n);
		const float bias = (amount - 0.5f) * 2.0f;
		ParallelRows(res, [&](int z0, int z1) {
			for (int z = z0; z < z1; z++) for (int x = 0; x < res; x++) {
				const int i = z * res + x;
				const int xa = std::max(x - 1, 0), xb = std::min(x + 1, res - 1), za = std::max(z - 1, 0), zb = std::min(z + 1, res - 1);
				const float dx = (height[z * res + xb] - height[z * res + xa]) / ((xb - xa) * cell);
				const float dz = (height[zb * res + x] - height[za * res + x]) / ((zb - za) * cell);
				const float slope = std::sqrt(dx * dx + dz * dz);
				const float raised = (height[i] - broad[i]) / (reach * cell); // Above its surroundings: a crest
				float v;
				if (mode == 2)      v = (wet[i] - 11.0f) * 0.22f + (0.30f - slope) * 4.0f - raised * 6.0f; // Flat ground much water crosses
				else if (mode == 3) v = (wet[i] - 11.5f) * 0.45f - raised * 4.0f;                        // Gullies and river banks
				else                v = (slope - 0.75f) * 3.2f + raised * 9.0f;                         // Steep faces, sharp crests
				v += bias * 1.4f + (Noise(glm::vec2(x, z) * cell / std::max(breakupScale, 0.1f)) - 0.5f) * 2.0f * breakup;
				v = std::clamp(v * 0.8f + 0.5f, 0.0f, 1.0f);
				mask[i] = std::pow(v * v * (3.0f - 2.0f * v), std::max(falloff, 0.1f));
			}
		});
		return mask;
	}

private:
	void BakeFromGround(NodeContext& ctx, GameObject& surface, int layerIndex)
	{
		const std::vector<GLfloat>& vertices = surface.GetCPUMeshData().vertices;
		const int side = (int)std::lround(std::sqrt((double)(vertices.size() / 14)));
		if (side < 8 || (size_t)side * side * 14 != vertices.size()) { ctx.Warn("'" + target[0] + "' is not a generated terrain (run its graph first)"); return; }
		glm::vec3 bmin, bmax;
		surface.GetWorldBounds(bmin, bmax);
		const float size = std::max(bmax.x - bmin.x, bmax.z - bmin.z);
		if (size <= 0.0f) { ctx.Warn("The surface has no size"); return; }
		ctx.Progress(10.0f, "Following the water...");
		// The terrain's own grid, in world metres (which way its rows run does not matter to water,
		// it does to the mask: laid out by world x, z)
		const glm::mat4 world = surface.GetWorldMatrix();
		const int res = std::min(side, 1025), step = std::max(1, (side - 1) / (res - 1));
		const int grid = (side - 1) / step + 1;
		std::vector<float> height((size_t)grid * grid, 0.0f);
		for (int z = 0; z < grid; z++) for (int x = 0; x < grid; x++) {
			const GLfloat* v = &vertices[((size_t)z * step * side + (size_t)x * step) * 14];
			const glm::vec3 p = glm::vec3(world * glm::vec4(v[0], v[1], v[2], 1.0f));
			const int gx = std::clamp((int)std::lround((p.x - bmin.x) / size * (grid - 1)), 0, grid - 1);
			const int gz = std::clamp((int)std::lround((p.z - bmin.z) / size * (grid - 1)), 0, grid - 1);
			height[(size_t)gz * grid + gx] = p.y;
		}
		const auto ground = GroundMask(height, grid, size / (float)(grid - 1), mode, amount, falloff, breakup, breakupScale);
		// Every mask of a surface shares one grid: to the asked resolution, like the others
		const int out = std::clamp(resolution, 64, 2048);
		std::vector<float> mask((size_t)out * out);
		double sum = 0.0;
		for (int z = 0; z < out; z++) for (int x = 0; x < out; x++) {
			const float fx = x * (float)(grid - 1) / (float)(out - 1), fz = z * (float)(grid - 1) / (float)(out - 1);
			const int x0 = std::min((int)fx, grid - 2), z0 = std::min((int)fz, grid - 2);
			const float u = fx - x0, w = fz - z0;
			const size_t i = (size_t)z0 * grid + x0;
			sum += mask[(size_t)z * out + x] = glm::mix(glm::mix(ground[i], ground[i + 1], u), glm::mix(ground[i + grid], ground[i + grid + 1], u), w);
		}
		surface.SetLayerMask(layerIndex, mask, out, bmin, size);
		if ((int)surface.GetTextureLayers().size() <= layerIndex) ctx.Warn("'" + target[0] + "' has no layer " + std::to_string(layerIndex + 1) + " yet");
		ctx.Info("Layer " + std::to_string(layerIndex + 1) + " of " + target[0] + ": on " + std::to_string((int)std::lround(100.0 * sum / mask.size())) + " % of the ground");
	}

	// Mean over a square of 2 * reach + 1 cells, twice (close to a Gaussian)
	static void Blur(std::vector<float>& v, int res, int reach)
	{
		std::vector<float> t(v.size());
		auto pass = [&](const std::vector<float>& in, std::vector<float>& out) { // Rows in, columns out: twice puts them back
			ParallelRows(res, [&](int z0, int z1) {
				for (int z = z0; z < z1; z++) {
					double sum = 0.0;
					auto at = [&](int x) { return (double)in[(size_t)z * res + std::clamp(x, 0, res - 1)]; };
					for (int x = -reach; x <= reach; x++) sum += at(x);
					for (int x = 0; x < res; x++) {
						out[(size_t)x * res + z] = (float)(sum / (2 * reach + 1));
						sum += at(x + reach + 1) - at(x - reach);
					}
				}
			});
		};
		pass(v, t); pass(t, v); pass(v, t); pass(t, v);
	}

	static bool SpawnedFrom(const std::string& group, const std::string& object)
	{
		const std::string prefix = "Scatter_Instanced_";
		if (group.rfind(prefix, 0) != 0) return false;
		size_t underscore = group.find('_', prefix.size());
		if (underscore == std::string::npos) return false;
		std::string rest = group.substr(underscore + 1);
		return rest == object || rest.rfind(object + "_", 0) == 0;
	}

	static float Hash(int x, int z)
	{
		uint32_t h = (uint32_t)x * 0x8DA6B343u ^ (uint32_t)z * 0xD8163841u;
		h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
		return (float)(h & 0xFFFFFF) / 16777216.0f;
	}
	// Two octaves of value noise, 0..1
	static float Noise(glm::vec2 p)
	{
		float sum = 0.0f, amp = 0.65f;
		for (int o = 0; o < 2; o++) {
			glm::vec2 i = glm::floor(p), f = p - i;
			f = f * f * (3.0f - 2.0f * f);
			int x = (int)i.x, z = (int)i.y;
			float v = glm::mix(glm::mix(Hash(x, z), Hash(x + 1, z), f.x), glm::mix(Hash(x, z + 1), Hash(x + 1, z + 1), f.x), f.y);
			sum += v * amp;
			p = p * 2.3f + glm::vec2(17.1f, 5.3f);
			amp = 0.35f;
		}
		return sum;
	}

	std::vector<std::string> target;
	int layer = 2;
	std::vector<std::string> nearObjects;
	int mode = 0;
	float amount = 0.5f;
	float inner = 1.5f;
	float radius = 7.0f;
	float falloff = 1.2f;
	float breakup = 0.4f;
	float breakupScale = 4.0f;
	int resolution = 512;
};
