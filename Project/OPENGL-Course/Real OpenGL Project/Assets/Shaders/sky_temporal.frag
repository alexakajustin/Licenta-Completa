#version 460

/**
 * @file sky_temporal.frag
 * @brief Gathers the reduced-resolution sky marches of many frames into one full-resolution image.
 *
 * Every frame the march looks through another point of its pixels (SkyPass moves the projection),
 * so over a few frames each full-resolution pixel is hit almost exactly once; it takes a new sample
 * by how close that one fell to it. Where a pixel's cloud was in the previous frame follows from
 * how far it is, the wind and the camera's own way (clear sky: from the view direction alone). Found
 * by direction only, drifting clouds are smeared by the gathering and the raw samples' grid shows
 * on their edges. The history is clipped to the colour range of the current neighbourhood
 * (variance clipping, Salvi 2016), so what the motion does not explain does not ghost.
 */

out vec4 FragColor;

in vec2 TexCoord;
in vec3 WorldDir;

uniform sampler2D currentSky;  ///< This frame's noisy march (rgb = colour, a = cloud transmittance)
uniform sampler2D cloudDistance; ///< How far this frame's clouds are (m), 0 = clear sky
uniform sampler2D historySky;  ///< Accumulated result of the previous frame, at this pass' resolution
uniform mat4 prevViewProjRot;  ///< Previous projection * rotation-only view
uniform vec3 cloudShift;       ///< Where a cloud was a frame ago, seen from the camera, less where it is now (m)
uniform vec2 sampleOffset;     ///< Where in its texel this frame's march looked (texels, from the centre)
uniform int gathered;          ///< Frames in the history; 0 = none (first frame / resize)

vec4 History(vec2 uv)
{
    // Catmull-Rom in 5 bilinear taps (the corners left out): a turning camera does not blur it
    vec2 size = vec2(textureSize(historySky, 0));
    vec2 st = uv * size - 0.5, i = floor(st), f = st - i;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t0 = (i - 0.5) / size, t3 = (i + 2.5) / size, t12 = (i + 0.5 + w2 / w12) / size;
    vec4 r = texture(historySky, t12) * w12.x * w12.y
           + texture(historySky, vec2(t0.x, t12.y)) * w0.x * w12.y + texture(historySky, vec2(t3.x, t12.y)) * w3.x * w12.y
           + texture(historySky, vec2(t12.x, t0.y)) * w12.x * w0.y + texture(historySky, vec2(t12.x, t3.y)) * w12.x * w3.y;
    return max(r / (w12.x * w12.y + (w0.x + w3.x) * w12.y + w12.x * (w0.y + w3.y)), vec4(0.0));
}

void main()
{
    ivec2 size = textureSize(currentSky, 0);
    // This pixel in the march's texels, and the samples around it
    vec2 st = TexCoord * vec2(size) - 0.5 - sampleOffset;
    ivec2 c = ivec2(round(st));

    vec4 m1 = vec4(0.0), m2 = vec4(0.0), near = vec4(0.0);
    float nearW = 0.0, far = 1e9;
    for (int y = -1; y <= 1; y++)
    for (int x = -1; x <= 1; x++) {
        ivec2 n = clamp(c + ivec2(x, y), ivec2(0), size - 1);
        vec4 s = texelFetch(currentSky, n, 0);
        vec2 d = vec2(c + ivec2(x, y)) - st;
        float w = exp(-dot(d, d) * 3.0);
        near += s * w;
        nearW += w;
        m1 += s;
        m2 += s * s;
        // The nearest cloud around: its edge moves with it, not with the sky behind
        float cloud = texelFetch(cloudDistance, n, 0).r;
        if (cloud > 0.0) far = min(far, cloud);
    }
    vec4 current = near / nearW;
    m1 /= 9.0;
    m2 /= 9.0;
    vec4 sigma = sqrt(max(m2 - m1 * m1, vec4(0.0)));

    vec4 prevClip = prevViewProjRot * vec4(normalize(WorldDir) + cloudShift / far, 1.0);
    vec4 result = current;
    if (prevClip.w > 1e-4 && gathered > 0)
    {
        vec2 prevUV = prevClip.xy / prevClip.w * 0.5 + 0.5;
        if (all(greaterThanEqual(prevUV, vec2(0.0))) && all(lessThanEqual(prevUV, vec2(1.0))))
        {
            vec4 history = History(prevUV);
            history = clamp(history, m1 - 1.8 * sigma, m1 + 1.8 * sigma);
            // How close this frame's nearest sample fell to the pixel
            vec2 d = vec2(c) - st;
            float close = exp(-dot(d, d) * 10.0);
            // The first frames count alike, each where it fell; then new ones slowly replace old
            float share = max(0.07, 1.0 / (1.0 + 0.25 * float(gathered)));
            result = mix(history, current, mix(0.1 * share, share, close));
        }
    }
    FragColor = result;
}
