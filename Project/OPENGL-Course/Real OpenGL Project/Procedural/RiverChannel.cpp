#include "Procedural/RiverChannel.h"
#include "Procedural/ParallelRows.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace {

	const float NO_LAKE = -1.0e8f;

	float Smooth01(float t) { t = glm::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); }

	float Hash(uint32_t a, uint32_t b)
	{
		uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA6Bu;
		h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
		return (float)(h & 0xFFFFFFu) / 16777216.0f;
	}

	/// Smooth noise along a line, 0..1
	float Noise1(float x, uint32_t seed)
	{
		const float i = std::floor(x);
		return glm::mix(Hash(seed, (uint32_t)(int)i), Hash(seed, (uint32_t)((int)i + 1)), Smooth01(x - i));
	}

	/// Smooth noise over the ground, 0..1
	float Noise2(const glm::vec2& p, uint32_t seed)
	{
		const glm::vec2 i = glm::floor(p);
		const float u = Smooth01(p.x - i.x), v = Smooth01(p.y - i.y);
		auto at = [&](int dx, int dz) { return Hash(seed ^ (uint32_t)((int)i.x + dx) * 73856093u, (uint32_t)((int)i.y + dz)); };
		return glm::mix(glm::mix(at(0, 0), at(1, 0), u), glm::mix(at(0, 1), at(1, 1), u), v);
	}

	std::vector<float> Along(const RiverCourse& c)
	{
		std::vector<float> s(c.size(), 0.0f);
		for (size_t i = 1; i < c.size(); i++) s[i] = s[i - 1] + glm::length(c[i].pos - c[i - 1].pos);
		return s;
	}

	/// Mean of a value along a course over 'reach' metres each way
	void SmoothAlong(std::vector<float>& v, const std::vector<float>& s, float reach)
	{
		const size_t n = v.size();
		std::vector<double> sum(n + 1, 0.0);
		for (size_t i = 0; i < n; i++) sum[i + 1] = sum[i] + v[i];
		size_t lo = 0, hi = 0;
		for (size_t i = 0; i < n; i++) {
			// The same reach on both sides: at the ends the mean stays centred on the point
			const float r = std::min(reach, std::min(s[i] - s[0], s[n - 1] - s[i]));
			while (s[i] - s[lo] > r + 1e-3f) lo++;
			hi = std::max(hi, i);
			while (hi + 1 < n && s[hi + 1] - s[i] <= r + 1e-3f) hi++;
			while (hi > i && s[hi] - s[i] > r + 1e-3f) hi--;
			v[i] = (float)((sum[hi + 1] - sum[lo]) / (double)(hi + 1 - lo));
		}
	}
}

// ---------------------------------------------------------------------------------------------
// The course
// ---------------------------------------------------------------------------------------------

RiverCourse RiverChannel::Resample(const RiverCourse& course, float spacing)
{
	if (course.size() < 2) return course;
	const std::vector<float> s = Along(course);
	const int n = std::max(1, (int)std::lround(s.back() / std::max(spacing, 1e-3f)));
	RiverCourse out((size_t)n + 1);
	size_t k = 0;
	for (int i = 0; i <= n; i++) {
		const float q = s.back() * (float)i / (float)n;
		while (k + 2 < s.size() && s[k + 1] < q) k++;
		const float t = glm::clamp((q - s[k]) / std::max(s[k + 1] - s[k], 1e-6f), 0.0f, 1.0f);
		const RiverPoint& a = course[k], & b = course[k + 1];
		RiverPoint& o = out[(size_t)i];
		o.pos = glm::mix(a.pos, b.pos, t);
		o.width = glm::mix(a.width, b.width, t);
		o.depth = glm::mix(a.depth, b.depth, t);
		o.water = glm::mix(a.water, b.water, t);
		o.lake = glm::mix(a.lake, b.lake, t);
		o.ragged = glm::mix(a.ragged, b.ragged, t);
	}
	return out;
}

void RiverChannel::Meander(RiverCourse& c, const std::function<float(glm::vec2)>& ground, const std::vector<float>& pinned, uint32_t seed)
{
	const size_t n = c.size();
	if (n < 8 || pinned.size() != n) return;
	const std::vector<float> s = Along(c);

	std::vector<glm::vec2> side(n);
	for (size_t i = 0; i < n; i++) {
		const glm::vec2 d = c[std::min(i + 3, n - 1)].pos - c[i > 3 ? i - 3 : 0].pos;
		const float len = glm::length(d);
		side[i] = len > 1e-5f ? Side(d / len) : glm::vec2(0.0f, 1.0f);
	}

	// How far it can go to either side: as far as the ground lies about as low (the valley's flat)
	std::vector<float> room[2] = { std::vector<float>(n), std::vector<float>(n) }, slope(n), swing(n);
	std::vector<float> height(n);
	for (size_t i = 0; i < n; i++) height[i] = ground(c[i].pos);
	for (size_t i = 0; i < n; i++) {
		size_t a = i, b = i;
		while (a > 0 && s[i] - s[a] < 40.0f) a--;
		while (b + 1 < n && s[b] - s[i] < 40.0f) b++;
		slope[i] = std::max(height[a] - height[b], 0.0f) / std::max(s[b] - s[a], 1.0f);
		const float most = 3.4f * c[i].width;
		for (int k = 0; k < 2; k++) {
			float reach = 0.0f;
			while (reach < most && ground(c[i].pos + side[i] * ((k ? -1.0f : 1.0f) * (reach + 2.0f))) < height[i] + 2.2f) reach += 2.0f;
			room[k][i] = glm::clamp(reach, 0.5f * c[i].width, most);
		}
	}
	for (int k = 0; k < 2; k++) SmoothAlong(room[k], s, 25.0f);

	// Two swings on top of each other: the meander (its wavelength about 11 channel widths:
	// Leopold), and a smaller one that keeps the bends from looking alike. Steep streams run
	// straighter
	float phase = Hash(seed, 1u) * 6.2831853f, phase2 = Hash(seed, 2u) * 6.2831853f;
	for (size_t i = 0; i < n; i++) {
		const float full = std::max(2.0f * c[i].width, 1.0f);
		if (i > 0) {
			const float ds = s[i] - s[i - 1];
			phase += 6.2831853f * ds / (11.0f * full) * glm::mix(0.65f, 1.45f, Noise1(s[i] / (9.0f * full), seed + 11u));
			phase2 += 6.2831853f * ds / (4.1f * full) * glm::mix(0.6f, 1.4f, Noise1(s[i] / (5.0f * full), seed + 12u));
		}
		const float lively = glm::mix(1.0f, 0.55f, Smooth01((slope[i] - 0.04f) / 0.14f));
		const float amplitude = glm::mix(0.35f, 1.15f, Noise1(s[i] / (14.0f * full), seed + 13u)) * lively;
		const float wave = std::sin(phase) * amplitude + 0.22f * std::sin(phase2);
		swing[i] = (wave > 0.0f ? wave * room[0][i] : wave * room[1][i]) * (1.0f - glm::clamp(pinned[i], 0.0f, 1.0f));
	}
	SmoothAlong(swing, s, 4.0f);
	for (size_t i = 0; i < n; i++) c[i].pos += side[i] * swing[i];

	// No kinks: a bend is never tighter than the channel is wide
	for (int pass = 0; pass < 24; pass++) {
		std::vector<glm::vec2> p(n);
		for (size_t i = 0; i < n; i++) p[i] = c[i].pos;
		for (size_t i = 1; i + 1 < n; i++) c[i].pos = glm::mix(p[i], (p[i - 1] + 2.0f * p[i] + p[i + 1]) * 0.25f, 1.0f - glm::clamp(pinned[i], 0.0f, 1.0f));
	}
}

void RiverChannel::StepProfile(RiverCourse& c, size_t first, size_t last, float minChute, uint32_t seed)
{
	if (c.empty()) return;
	last = std::min(last, c.size() - 1);
	if (last <= first + 2) return;
	const std::vector<float> s = Along(c);
	std::vector<float> graded(c.size());
	for (size_t i = 0; i < c.size(); i++) graded[i] = c[i].water;
	size_t k = first;
	auto levelAt = [&](float q) {
		q = glm::clamp(q, s[first], s[last]);
		while (k > first && s[k] > q) k--;
		while (k + 1 < last && s[k + 1] < q) k++;
		return glm::mix(graded[k], graded[k + 1], glm::clamp((q - s[k]) / std::max(s[k + 1] - s[k], 1e-6f), 0.0f, 1.0f));
	};

	const float end = s[last];
	float a = s[first];
	size_t i = first;
	for (uint32_t unit = 0; a < end - 0.5f; unit++) {
		while (i < last && s[i] < a) i++;
		const float full = std::max(2.0f * c[i].width, 1.0f);
		const float probe = glm::clamp(4.0f * full, 12.0f, 70.0f);
		const float slope = std::max(levelAt(a) - levelAt(a + probe), 0.0f) / probe;
		const float steep = Smooth01((slope - 0.008f) / 0.062f);

		// A pool and the chute that ends it: closer together where it is steep, and close enough
		// that no single drop is too high
		float length = full * glm::mix(6.0f, 2.6f, steep) * (0.55f + 1.6f * std::pow(Hash(seed + 21u, unit), 1.7f));
		const float highest = (0.7f + 0.08f * full) * (0.45f + 1.3f * std::pow(Hash(seed + 22u, unit), 1.4f));
		length = std::min(length, highest / std::max(slope, 1e-4f));
		length = std::max(length, 2.3f * minChute);
		float b = std::min(a + length, end);
		if (end - b < 0.6f * length) b = end;

		const float z0 = levelAt(a), z1 = levelAt(b), drop = z0 - z1, L = b - a;
		if (drop > 0.03f && L > 1.0f) {
			const float chute = glm::clamp(drop * glm::mix(6.0f, 2.8f, steep), std::min(minChute, 0.7f * L), 0.62f * L);
			const float middle = L * glm::mix(0.42f, 0.56f, Hash(seed + 23u, unit));
			const float top = glm::clamp(middle - 0.5f * chute, 0.0f, L - chute);
			for (size_t j = i > first ? i - 1 : first; j <= last && s[j] <= b; j++) {
				if (s[j] < a) continue;
				const float t = s[j] - a;
				c[j].water = z0 - drop * (0.05f * t / L + 0.95f * Smooth01((t - top) / chute));
			}
		}
		a = b;
	}
	for (size_t j = first + 1; j <= last; j++) c[j].water = std::min(c[j].water, c[j - 1].water);
}

void RiverChannel::FinishCourse(RiverCourse& c)
{
	const size_t n = c.size();
	if (n < 2) return;
	const std::vector<float> s = Along(c);
	std::vector<float> slope(n, 0.0f), bend(n, 0.0f);
	for (size_t i = 0; i < n; i++) {
		const size_t a = i > 0 ? i - 1 : 0, b = std::min(i + 1, n - 1);
		const glm::vec2 d = c[b].pos - c[a].pos;
		const float len = glm::length(d);
		c[i].along = s[i];
		c[i].dir = len > 1e-6f ? d / len : (i > 0 ? c[i - 1].dir : glm::vec2(1.0f, 0.0f));
		slope[i] = std::max(c[a].water - c[b].water, 0.0f) / std::max(len, 1e-3f);
	}
	for (size_t i = 1; i + 1 < n; i++) {
		const glm::vec2 a = c[i - 1].dir, b = c[i + 1].dir;
		bend[i] = std::asin(glm::clamp(a.x * b.y - a.y * b.x, -1.0f, 1.0f)) / std::max(s[i + 1] - s[i - 1], 1e-3f);
	}
	SmoothAlong(slope, s, 1.5f);
	SmoothAlong(bend, s, 6.0f);
	float carried = 0.0f;
	for (size_t i = 0; i < n; i++) {
		const float river = 1.0f - c[i].lake;
		// Chezy: the speed grows with the root of the slope; a wide river runs a little faster
		c[i].speed = std::min(0.38f + 0.02f * c[i].width + 4.2f * std::sqrt(slope[i]), 4.0f) * river;
		// White water: clear where it pours over the lip, whiter the further it has raced down, and
		// carried on into the pool below until its bubbles are gone
		const float ds = i > 0 ? s[i] - s[i - 1] : 0.0f;
		const float churn = Smooth01((slope[i] - 0.03f) / 0.2f);
		if (churn > carried) carried = glm::mix(churn, carried, std::exp(-ds / 1.3f));
		else carried = std::max(churn, carried * std::exp(-ds / (1.6f + 0.8f * c[i].width)));
		c[i].turbulence = carried * river;
		c[i].bend = bend[i];
	}
}

// ---------------------------------------------------------------------------------------------
// The field
// ---------------------------------------------------------------------------------------------

RiverField::RiverField(const std::vector<RiverCourse>& courses)
{
	std::vector<RiverPoint> all;
	glm::vec2 lo(1e30f), hi(-1e30f);
	for (const RiverCourse& c : courses) for (const RiverPoint& p : c) {
		if (p.width <= 0.02f) continue;
		all.push_back(p);
		lo = glm::min(lo, p.pos);
		hi = glm::max(hi, p.pos);
		m_MaxWidth = std::max(m_MaxWidth, p.width);
	}
	if (all.empty()) return;
	m_Min = lo;
	m_CellsX = (int)((hi.x - lo.x) / CELL) + 1;
	m_CellsZ = (int)((hi.y - lo.y) / CELL) + 1;
	auto cellOf = [&](const RiverPoint& p) { return (int)((p.pos.y - lo.y) / CELL) * m_CellsX + (int)((p.pos.x - lo.x) / CELL); };
	m_CellStart.assign((size_t)m_CellsX * m_CellsZ + 1, 0);
	for (const RiverPoint& p : all) m_CellStart[(size_t)cellOf(p) + 1]++;
	for (size_t i = 1; i < m_CellStart.size(); i++) m_CellStart[i] += m_CellStart[i - 1];
	std::vector<int> next(m_CellStart.begin(), m_CellStart.end() - 1);
	m_Points.resize(all.size());
	for (const RiverPoint& p : all) m_Points[(size_t)next[(size_t)cellOf(p)]++] = p;
}

bool RiverField::At(const glm::vec2& p, float reach, Sample& out) const
{
	if (m_Points.empty()) return false;
	const float R = reach + m_MaxWidth;
	const int x0 = std::max(0, (int)std::floor((p.x - R - m_Min.x) / CELL)), x1 = std::min(m_CellsX - 1, (int)std::floor((p.x + R - m_Min.x) / CELL));
	const int z0 = std::max(0, (int)std::floor((p.y - R - m_Min.y) / CELL)), z1 = std::min(m_CellsZ - 1, (int)std::floor((p.y + R - m_Min.y) / CELL));
	if (x0 > x1 || z0 > z1) return false;

	float least = 1e30f, edge = 1e30f;
	for (int z = z0; z <= z1; z++)
		for (int i = m_CellStart[(size_t)z * m_CellsX + x0]; i < m_CellStart[(size_t)z * m_CellsX + x1 + 1]; i++) {
			const RiverPoint& q = m_Points[(size_t)i];
			const glm::vec2 d = p - q.pos;
			const float d2 = glm::dot(d, d);
			least = std::min(least, d2 - q.width * q.width);
			edge = std::min(edge, std::sqrt(d2) - q.width);
		}
	if (edge > reach) return false;

	// About a metre and a half of the course in the water, more of it further up the banks
	const float sigma = 1.5f + 0.15f * std::max(edge, 0.0f), k = -0.5f / (sigma * sigma);
	Sample o;
	float sum = 0.0f, uneven = 0.0f;
	glm::vec2 dir(0.0f);
	for (int z = z0; z <= z1; z++)
		for (int i = m_CellStart[(size_t)z * m_CellsX + x0]; i < m_CellStart[(size_t)z * m_CellsX + x1 + 1]; i++) {
			const RiverPoint& q = m_Points[(size_t)i];
			const glm::vec2 d = p - q.pos;
			const float d2 = glm::dot(d, d);
			const float e = (d2 - q.width * q.width - least) * k;
			if (e < -14.0f) continue;
			const float w = std::exp(e);
			sum += w;
			o.width += w * q.width;
			o.depth += w * q.depth;
			o.lake += w * q.lake;
			o.bend += w * q.bend;
			o.along += w * q.along;
			o.side += w * glm::dot(d, RiverChannel::Side(q.dir)) / q.width;
			dir += w * q.dir;
			uneven += w * q.ragged;
		}
	const float n = 1.0f / sum;
	o.width *= n; o.depth *= n; o.lake *= n; o.bend *= n; o.along *= n;
	o.side = glm::clamp(o.side * n, -1.0f, 1.0f);
	// The nearest edge, not a mean (that would lie further out: it includes points up and down the river)
	o.distance = edge;

	// The level, the current and the white water: read a little up or down the river from here, by
	// an uneven amount across it. Chutes then break in tongues and ragged steps between their rocks;
	// read straight across, each was a weir. (Not on a lake)
	const float length = glm::length(dir);
	glm::vec2 at = p;
	if (length > 1e-6f) {
		// Longer along the river than across it: read further on it still never runs uphill
		const float across = o.side * o.width;
		const float ragged = (Noise2(glm::vec2(o.along / 11.0f, across / 2.8f), 31u) - 0.5f) * std::min(1.1f * o.width, 7.0f)
			+ (Noise2(glm::vec2(o.along / 4.0f, across / 1.3f), 32u) - 0.5f) * 1.8f;
		const float tongue = (o.side * o.side - 0.35f) * std::min(0.45f * o.width, 4.0f);
		const float skew = (Noise1(o.along / 45.0f, 33u) - 0.5f) * o.side * std::min(1.6f * o.width, 12.0f);
		at += dir / length * (ragged + tongue + skew) * uneven * n * (1.0f - o.lake) * Smooth01(o.width / 2.5f);
	}
	float least2 = 1e30f;
	for (int z = z0; z <= z1; z++)
		for (int i = m_CellStart[(size_t)z * m_CellsX + x0]; i < m_CellStart[(size_t)z * m_CellsX + x1 + 1]; i++) {
			const RiverPoint& q = m_Points[(size_t)i];
			const glm::vec2 d = at - q.pos;
			least2 = std::min(least2, glm::dot(d, d) - q.width * q.width);
		}
	float sum2 = 0.0f;
	for (int z = z0; z <= z1; z++)
		for (int i = m_CellStart[(size_t)z * m_CellsX + x0]; i < m_CellStart[(size_t)z * m_CellsX + x1 + 1]; i++) {
			const RiverPoint& q = m_Points[(size_t)i];
			const glm::vec2 d = at - q.pos;
			const float e = (glm::dot(d, d) - q.width * q.width - least2) * k;
			if (e < -14.0f) continue;
			const float w = std::exp(e);
			sum2 += w;
			o.water += w * q.water;
			o.turbulence += w * q.turbulence;
			o.velocity += w * q.dir * q.speed;
		}
	o.water /= sum2; o.turbulence /= sum2; o.velocity /= sum2;
	out = o;
	return true;
}

// ---------------------------------------------------------------------------------------------
// The valley
// ---------------------------------------------------------------------------------------------

float RiverTerrain::HeightAt(const glm::vec2& p) const
{
	const glm::vec2 g = glm::clamp((p - origin) / cell, glm::vec2(0.0f), glm::vec2((float)(gridRes - 1)));
	const int x = std::min((int)g.x, gridRes - 2), z = std::min((int)g.y, gridRes - 2);
	const float tx = g.x - (float)x, tz = g.y - (float)z;
	const float h00 = Height(z * gridRes + x), h10 = Height(z * gridRes + x + 1), h01 = Height((z + 1) * gridRes + x), h11 = Height((z + 1) * gridRes + x + 1);
	return glm::mix(glm::mix(h00, h10, tx), glm::mix(h01, h11, tx), tz);
}

void CarveRivers(const RiverTerrain& t, const RiverField& field, const std::vector<float>& ground, const std::vector<bool>& lakeMask, const std::vector<float>& keep, float shoulder)
{
	if (field.Empty()) return;
	const int g = t.gridRes;
	const float cell = t.cell;
	const float zone = 1.42f * cell;          // The farthest a vertex just across the water's edge can be: a cell's diagonal
	const float REACH = 60.0f;                // Valley walls and built-up banks run out within this
	ParallelRows(g, [&](int first, int last) {
		for (int z = first; z < last; z++) for (int x = 0; x < g; x++) {
			const int i = z * g + x;
			const glm::vec2 p = t.VertexPos(i);
			RiverField::Sample r;
			if (!field.At(p, REACH, r)) continue;
			// The lake has its own bed and shore; the river only cuts its channel on into the shallows
			if (lakeMask[i] && r.distance > 0.0f) continue;
			const float level = r.water, here = ground[i];
			float h;
			if (r.distance <= 0.0f) {
				// The bed: deepest toward the outside of a bend, shelving to the inside. Vertices a cell
				// apart hold a curve only as deep as it is wide (the triangles between them cut its
				// bottom short): about 0.3 x (half width / cell)^2
				const float inside = glm::clamp(r.bend * r.width * 1.6f, -0.55f, 0.55f);  // > 0: it turns toward 'side'
				const float thalweg = -inside;
				const float across = r.side > thalweg ? (r.side - thalweg) / (1.0f - thalweg) : (thalweg - r.side) / (1.0f + thalweg);
				const float rim = glm::clamp((r.width + r.distance) / std::max(r.width, 1e-3f), 0.0f, 1.0f);
				const float bowl = 1.0f - std::max(glm::min(across * across, 1.0f), rim * rim * rim * rim);
				const float holds = std::max(0.3f * (r.width / cell) * (r.width / cell), 0.4f);
				h = level - std::min(r.depth, holds) * bowl * glm::mix(0.8f, 1.2f, Noise2(p / 7.0f, 5u));
				if (lakeMask[i]) h = std::min(h, t.Height(i));
			}
			else {
				// Out of the water: a shore (a gravel bar inside a bend, a cut bank outside it), a bench
				// the floods keep flat, then the valley's wall at its angle of repose, rounded into the
				// ground. Ground lower than the water is built up into a bank instead, as a river does
				const float inside = glm::clamp(r.bend * r.width * 3.0f, -1.0f, 1.0f) * (r.side > 0.0f ? 1.0f : -1.0f);
				const float shore = glm::mix(0.10f, 0.34f, Noise2(p / 23.0f, 1u)) * glm::mix(1.7f, 0.6f, 0.5f + 0.5f * inside);
				const float bench = 1.0f + r.width * glm::mix(0.15f, 0.9f, Noise2(p / 31.0f, 2u)) * glm::mix(0.5f, 1.4f, 0.5f + 0.5f * inside);
				const float wall = std::tan(glm::radians(glm::mix(23.0f, 37.0f, Noise2(p / 47.0f, 3u))));
				const float d = std::max(r.distance, zone);
				const float target = level + 0.06f + shore * std::min(d, bench) + wall * std::max(d - bench, 0.0f);
				const float round = glm::clamp((here - level) * 0.22f, 0.15f, 4.0f) * shoulder;
				const float b = glm::clamp(0.5f + 0.5f * (here - target) / round, 0.0f, 1.0f);
				h = glm::mix(here, target, b) - round * b * (1.0f - b);
				h = std::max(h, level + 0.2f - std::max(d - 1.5f * cell, 0.0f) * 0.3f);
				// Up from the water's edge in one slope over the first cell, so the waterline follows the
				// channel's edge (a curve) and not the vertices (a staircase)
				if (r.distance < zone) h = level + glm::clamp((h - level) / zone, 0.035f, 0.8f) * r.distance;
				// Out here the river leaves the ground as it was
				h = glm::mix(h, here, Smooth01((r.distance - 0.75f * REACH) / (0.25f * REACH)));
				if (r.distance >= 0.5f * cell) h = std::max(h, keep[i]);
			}
			t.Height(i) = h;
		}
	});

	// Between its vertices the bed must stay under the water, also where a chute bends down faster
	// than the grid can follow, and the banks over it
	const int K = 3;
	for (int pass = 0; pass < 4; pass++) {
		std::vector<float> lower((size_t)g * g, 0.0f);
		ParallelRows(g - 1, [&](int first, int last) {
			for (int z = first; z < last; z++) for (int x = 0; x + 1 < g; x++) {
				const int i = z * g + x;
				RiverField::Sample r;
				if (!field.At(t.VertexPos(i) + glm::vec2(0.5f * cell), cell, r)) continue;
				for (int k = 0; k < K * K; k++) {
					const float u = ((float)(k % K) + 0.5f) / (float)K, v = ((float)(k / K) + 0.5f) / (float)K;
					const glm::vec2 q = t.VertexPos(i) + glm::vec2(u, v) * cell;
					if (!field.At(q, 0.0f, r) || r.distance > -0.25f * r.width) continue;
					const float clear = std::min(0.3f, 0.35f * r.depth);
					const float over = t.HeightAt(q) - (r.water - clear);
					if (over > 0.0f) lower[(size_t)i] = std::max(lower[(size_t)i], over);
				}
			}
		});
		bool any = false;
		for (int z = 0; z + 1 < g; z++) for (int x = 0; x + 1 < g; x++) {
			const float over = lower[(size_t)z * g + x];
			if (over <= 0.0f) continue;
			any = true;
			for (int k = 0; k < 4; k++) {
				const int i = (z + (k >> 1)) * g + x + (k & 1);
				RiverField::Sample r;
				if (!field.At(t.VertexPos(i), 0.0f, r)) continue;      // A bank keeps its height
				t.Height(i) -= over * 0.6f;
			}
		}
		if (!any) break;
	}
}

// ---------------------------------------------------------------------------------------------
// The stones
// ---------------------------------------------------------------------------------------------

std::vector<RiverRock> PlaceRiverRocks(const RiverTerrain& t, const RiverField& field, const std::vector<RiverCourse>& courses, float amount, uint32_t seed)
{
	std::vector<RiverRock> rocks;
	if (amount <= 0.0f) return rocks;
	const float extent = t.cell * (float)(t.gridRes - 1), BIN = 2.5f;
	std::unordered_map<int64_t, std::vector<int>> bins;
	auto binOf = [&](const glm::vec2& p, int dx, int dz) { return ((int64_t)((int)std::floor(p.x / BIN) + dx) << 32) ^ (uint32_t)((int)std::floor(p.y / BIN) + dz); };
	uint32_t salt = seed * 7919u + 13u, k = 0;
	auto rnd = [&]() { return Hash(salt, ++k); };

	auto place = [&](const glm::vec2& p, float size) {
		const glm::vec2 g = p - t.origin;
		if (g.x < 0.0f || g.y < 0.0f || g.x > extent || g.y > extent) return;
		// Stones lean on each other, but do not stand in one another
		for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) {
			auto it = bins.find(binOf(p, dx, dz));
			if (it == bins.end()) continue;
			for (int i : it->second) {
				const float apart = 0.75f * (rocks[(size_t)i].size + size);
				const glm::vec2 d = glm::vec2(rocks[(size_t)i].pos.x, rocks[(size_t)i].pos.z) - p;
				if (glm::dot(d, d) < apart * apart) return;
			}
		}
		RiverRock rock;
		rock.size = size;
		rock.pos = glm::vec3(p.x, t.HeightAt(p) - 0.22f * size, p.y);
		rock.turn = rnd() * 360.0f;
		rock.up = glm::normalize(glm::vec3((rnd() - 0.5f) * 0.7f, 1.0f, (rnd() - 0.5f) * 0.7f));
		bins[binOf(p, 0, 0)].push_back((int)rocks.size());
		rocks.push_back(rock);
	};

	// The big ones first: the small ones fill in between them
	for (int pass = 0; pass < 3; pass++) for (size_t r = 0; r < courses.size(); r++) {
		const RiverCourse& c = courses[r];
		salt = seed * 7919u + (uint32_t)r * 104729u + (uint32_t)pass * 31u;
		k = 0;
		for (size_t i = 2; i + 2 < c.size(); i++) {
			const RiverPoint& q = c[i];
			if (q.lake > 0.25f || q.width < 0.8f) continue;
			const float ds = std::max(glm::length(c[i + 1].pos - c[i].pos), 1e-3f);
			const float slope = std::max(c[i - 2].water - c[i + 2].water, 0.0f) / std::max(c[i + 2].along - c[i - 2].along, 1e-3f);
			const float chute = Smooth01((slope - 0.03f) / 0.17f);
			const glm::vec2 side = RiverChannel::Side(q.dir);
			// How many per metre of river, and where across it. The biggest sit on the lip of a chute
			const float lip = Smooth01((c[i].water - c[i + 2].water - (c[i - 2].water - c[i].water)) / 0.25f);
			float number, reach, least, most;
			if (pass == 0) { number = (0.16f + 0.3f * lip) * chute * q.width; reach = 1.1f; least = 0.2f; most = 0.8f + 0.04f * q.width; }
			else if (pass == 1) { number = (0.32f * chute + 0.008f) * q.width; reach = 1.15f; least = 0.35f; most = 1.1f; }
			else { number = 0.42f; reach = 0.0f; least = 0.15f; most = 0.55f; }
			// Stones lie in groups
			const float group = Smooth01((Noise2(q.pos / 9.0f, seed + 91u + (uint32_t)pass) - 0.18f) / 0.5f);
			number *= amount * ds * 2.0f * (pass == 0 ? 0.5f + 0.5f * group : group);
			for (; number > 0.0f; number -= 1.0f) {
				const bool there = rnd() < number;
				const float u = rnd() * 2.0f - 1.0f, a = rnd(), s = rnd();
				if (!there) continue;
				// The smallest are the most: sizes fall off steeply
				float size = least + (most - least) * (pass == 0 ? s * s : s * s * s);
				const float across = reach > 0.0f ? u * reach * q.width : (u > 0.0f ? 1.0f : -1.0f) * (q.width + (std::abs(u) - 0.35f) * 2.4f);
				const glm::vec2 p = q.pos + side * across + q.dir * (a - 0.5f) * 2.0f;
				RiverField::Sample w;
				if (!field.At(p, 4.0f, w) || w.lake > 0.25f) continue;
				// None that would dam a brook
				if (pass == 0) size = (size + std::max(w.water - t.HeightAt(p), 0.0f)) / 0.78f;   // This much of it stands out of the water
				place(p, std::min(size, 0.35f + 0.27f * w.width));
			}
		}
	}
	return rocks;
}

// ---------------------------------------------------------------------------------------------
// The water
// ---------------------------------------------------------------------------------------------

void BuildWaterSurface(const RiverTerrain& t, const RiverField& field, const LakeCells& lakes, bool openEdges, MeshData& riverMesh, MeshData& lakeMesh)
{
	const int g = t.gridRes, cells = g - 1;
	const int K = std::max(1, (int)std::lround(t.cell / 1.3f));     // River cells are split this fine
	const int F = cells * K + 1;                                      // Fine vertices per side
	const float fine = t.cell / (float)K;
	const float REACH = 0.75f * t.cell + 1.0f;                       // Into the banks

	struct Node { float y, distance, turbulence, lake, depth, along, ground; glm::vec2 velocity; };
	auto lakeAt = [&](int fx, int fz, float& level) {   // The lake's level around a fine vertex
		const int x = std::min(fx / K, cells - 1), z = std::min(fz / K, cells - 1);
		for (int k = 0; k < 4; k++) {
			const int i = (z + (k >> 1)) * g + x + (k & 1);
			if (lakes.cover[(size_t)i] && lakes.level[(size_t)i] > NO_LAKE) { level = lakes.level[(size_t)i]; return true; }
		}
		return false;
	};
	auto nodeAt = [&](int fx, int fz, Node& o) {
		const glm::vec2 p = t.origin + glm::vec2((float)fx, (float)fz) * fine;
		o = Node{};
		o.ground = t.HeightAt(p);
		RiverField::Sample r;
		float lakeLevel = 0.0f;
		const bool river = field.At(p, REACH, r), lake = lakeAt(fx, fz, lakeLevel);
		if (!river && !lake) return false;
		if (!river) { o.y = lakeLevel; o.distance = -100.0f; o.lake = 1.0f; o.depth = 3.0f; return true; }
		// The river's own level in its channel; past its edge it goes over into the lake's (they are
		// the same at a mouth)
		const float w = lake ? 1.0f - Smooth01(r.distance / REACH) : 1.0f;
		o.y = lake ? glm::mix(lakeLevel, r.water, w) : r.water;
		o.lake = lake ? glm::mix(1.0f, r.lake, w) : r.lake;
		o.distance = lake ? glm::mix(-100.0f, std::min(r.distance, -0.01f), w * w) : r.distance;
		o.turbulence = r.turbulence * w;
		o.velocity = r.velocity * w;
		o.depth = r.depth;
		o.along = r.along;
		return true;
	};

	// What each terrain cell holds: 0 nothing, 1 the lake (one quad), 2 the river (K x K quads)
	std::vector<char> kind((size_t)cells * cells, 0);
	ParallelRows(cells, [&](int first, int last) {
		for (int z = first; z < last; z++) for (int x = 0; x < cells; x++) {
			const int i = z * g + x;
			const bool lake = lakes.cover[(size_t)i] && lakes.cover[(size_t)i + 1] && lakes.cover[(size_t)i + g] && lakes.cover[(size_t)i + g + 1];
			char& c = kind[(size_t)z * cells + x];
			c = lake ? 1 : 0;
			RiverField::Sample r;
			if (field.At(t.VertexPos(i) + glm::vec2(0.5f * t.cell), REACH + 0.71f * t.cell, r)) c = 2;
		}
	});

	std::vector<std::unordered_map<int, Node>> rows((size_t)cells);  // Fine nodes, by the cell row that owns them
	auto nodeOf = [&](int fx, int fz) -> const Node* {
		const auto& row = rows[(size_t)std::min(fz / K, cells - 1)];
		auto it = row.find(fz * F + fx);
		return it == row.end() ? nullptr : &it->second;
	};
	ParallelRows(cells, [&](int first, int last) {
		for (int z = first; z < last; z++) for (int x = 0; x < cells; x++) {
			// The nodes of this row: also those its lower neighbours' cells share with it
			bool needed = kind[(size_t)z * cells + x] != 0 || (z > 0 && kind[(size_t)(z - 1) * cells + x] != 0);
			if (!needed) continue;
			const bool dense = kind[(size_t)z * cells + x] == 2 || (z > 0 && kind[(size_t)(z - 1) * cells + x] == 2)
				|| (x > 0 && kind[(size_t)z * cells + x - 1] == 2) || (x + 1 < cells && kind[(size_t)z * cells + x + 1] == 2)
				|| (z + 1 < cells && kind[(size_t)(z + 1) * cells + x] == 2);
			const int step = dense ? 1 : K, rowsHere = z == cells - 1 ? K : K - 1;
			for (int dz = 0; dz <= rowsHere; dz += step) for (int dx = 0; dx <= K; dx += step) {
				const int fx = x * K + dx, fz = z * K + dz, key = fz * F + fx;
				if (rows[(size_t)z].count(key)) continue;
				Node n;
				if (nodeAt(fx, fz, n)) rows[(size_t)z].emplace(key, n);
			}
		}
	}, 1);

	// A quad whose corners all lie well under the ground shows nothing
	auto hidden = [&](const Node& n) { return n.distance > 0.6f && n.ground > n.y + 0.12f; };

	struct Target { MeshData* mesh; std::unordered_map<int, unsigned int> index; };
	Target target[2] = { { &riverMesh, {} }, { &lakeMesh, {} } };
	std::unordered_map<int, int> uses;                              // Corners filled per node: 4 (as angles) when surrounded
	auto vertexOf = [&](Target& to, int fx, int fz) {
		const int key = fz * F + fx;
		auto it = to.index.find(key);
		if (it != to.index.end()) return it->second;
		const Node& n = *nodeOf(fx, fz);
		const glm::vec2 p = t.origin + glm::vec2((float)fx, (float)fz) * fine;
		to.mesh->AddVertex(p.x, n.y, p.y, n.distance, -1.0f - glm::clamp(n.turbulence, 0.0f, 1.0f), 0, 1, 0,
			n.depth, n.lake, n.along, n.velocity.x, 0.0f, n.velocity.y);
		const unsigned int index = (unsigned int)to.mesh->GetVertexCount() - 1;
		to.index.emplace(key, index);
		return index;
	};

	for (int z = 0; z < cells; z++) for (int x = 0; x < cells; x++) {
		const char c = kind[(size_t)z * cells + x];
		if (c == 0) continue;
		if (c == 2) {
			for (int dz = 0; dz < K; dz++) for (int dx = 0; dx < K; dx++) {
				const int fx = x * K + dx, fz = z * K + dz;
				const Node* n[4] = { nodeOf(fx, fz), nodeOf(fx + 1, fz), nodeOf(fx, fz + 1), nodeOf(fx + 1, fz + 1) };
				if (!n[0] || !n[1] || !n[2] || !n[3]) continue;
				if (hidden(*n[0]) && hidden(*n[1]) && hidden(*n[2]) && hidden(*n[3])) continue;
				Target& to = target[0];
				const unsigned int a = vertexOf(to, fx, fz), b = vertexOf(to, fx + 1, fz), d = vertexOf(to, fx, fz + 1), e = vertexOf(to, fx + 1, fz + 1);
				// The diagonal along the level (a chute's lip stays straight)
				if (std::abs(n[1]->y - n[2]->y) <= std::abs(n[0]->y - n[3]->y)) { to.mesh->AddTriangle(a, d, b); to.mesh->AddTriangle(b, d, e); }
				else { to.mesh->AddTriangle(a, d, e); to.mesh->AddTriangle(a, e, b); }
				uses[fz * F + fx]++; uses[fz * F + fx + 1]++; uses[(fz + 1) * F + fx]++; uses[(fz + 1) * F + fx + 1]++;
			}
			continue;
		}
		// A lake's quad; along a side it shares with river cells it takes their vertices too, so no
		// gap can open between them
		Target& to = target[1];
		const int fx = x * K, fz = z * K;
		std::vector<std::pair<int, int>> loop;                      // Counter-clockwise seen from above
		auto fineAt = [&](int cx, int cz) { return cx >= 0 && cz >= 0 && cx < cells && cz < cells && kind[(size_t)cz * cells + cx] == 2; };
		auto side = [&](int ax, int az, int dx, int dz, bool split) {
			for (int k = 0; k < K; k += split ? 1 : K) loop.push_back({ ax + dx * k, az + dz * k });
		};
		side(fx, fz, 0, 1, fineAt(x - 1, z));
		side(fx, fz + K, 1, 0, fineAt(x, z + 1));
		side(fx + K, fz + K, 0, -1, fineAt(x + 1, z));
		side(fx + K, fz, -1, 0, fineAt(x, z - 1));
		bool whole = true;
		for (auto& v : loop) if (!nodeOf(v.first, v.second)) whole = false;
		if (!whole) continue;
		for (int k = 0; k < 4; k++) uses[(fz + (k >> 1) * K) * F + fx + (k & 1) * K]++;
		if (loop.size() == 4) {
			const unsigned int a = vertexOf(to, fx, fz), b = vertexOf(to, fx + K, fz), d = vertexOf(to, fx, fz + K), e = vertexOf(to, fx + K, fz + K);
			to.mesh->AddTriangle(a, d, b);
			to.mesh->AddTriangle(b, d, e);
			continue;
		}
		for (auto& v : loop) { const int key = v.second * F + v.first; if ((v.first % K) || (v.second % K)) uses[key] += 2; }
		// A fan around its middle
		std::vector<unsigned int> ring;
		float y = 0.0f;
		for (auto& v : loop) { ring.push_back(vertexOf(to, v.first, v.second)); y += nodeOf(v.first, v.second)->y; }
		const glm::vec2 middle = t.origin + (glm::vec2((float)fx, (float)fz) + 0.5f * (float)K) * fine;
		to.mesh->AddVertex(middle.x, y / (float)loop.size(), middle.y, -100.0f, -1.0f, 0, 1, 0, 3.0f, 1.0f, 0.0f, 0, 0, 0);
		const unsigned int centre = (unsigned int)to.mesh->GetVertexCount() - 1;
		for (size_t k = 0; k < ring.size(); k++) to.mesh->AddTriangle(centre, ring[k], ring[(k + 1) % ring.size()]);
	}

	// Normals over both meshes at once: the light does not change where they meet
	std::unordered_map<int, glm::vec3> normals;
	for (Target& to : target) {
		std::vector<int> keyOf((size_t)to.mesh->GetVertexCount(), -1);
		for (auto& e : to.index) keyOf[e.second] = e.first;
		auto& v = to.mesh->vertices;
		auto pos = [&](unsigned int i) { return glm::vec3(v[(size_t)i * 14], v[(size_t)i * 14 + 1], v[(size_t)i * 14 + 2]); };
		for (size_t i = 0; i + 2 < to.mesh->indices.size(); i += 3) {
			const unsigned int* q = &to.mesh->indices[i];
			const glm::vec3 n = glm::cross(pos(q[1]) - pos(q[0]), pos(q[2]) - pos(q[0]));
			for (int k = 0; k < 3; k++) if (keyOf[q[k]] >= 0) normals[keyOf[q[k]]] += n;
		}
	}
	for (Target& to : target) for (auto& e : to.index) {
		float* v = &to.mesh->vertices[(size_t)e.second * 14];
		const glm::vec3 n = normals[e.first];
		const float len = glm::length(n);
		if (len > 1e-9f && n.y > 0.0f) { v[5] = n.x / len; v[6] = n.y / len; v[7] = n.z / len; }
		// The sheet's outer edge goes under the ground: where a bank turned out lower than the water,
		// the water still ends in it, not in the air. At the map's edge it just ends (a river runs
		// off it), or goes on in the next chunk
		const int fx = e.first % F, fz = e.first / F;
		const bool mapEdge = fx == 0 || fz == 0 || fx == F - 1 || fz == F - 1;
		if (mapEdge && (openEdges || v[3] < 0.0f)) continue;
		const float under = nodeOf(fx, fz)->ground;
		// (Not down to a lake's own bed)
		const bool inLake = fx % K == 0 && fz % K == 0 && lakes.mask[(size_t)(fz / K) * g + fx / K];
		if (uses[e.first] < 4 && !inLake && under < v[1] + 0.05f) v[1] = std::min(v[1], under - 0.35f);
	}
}
