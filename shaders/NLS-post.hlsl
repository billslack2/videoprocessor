// Post-resize NLS for madVR. VP supplies the ratio of screen to movie aspect.
// Apply the curve in resized texture coordinates; madVR already handled the crop.
// $MinimumShaderProfile: ps_3_0
sampler s0 : register(s0);
float4 main(float2 tex : TEXCOORD0) : COLOR
{
    const float stretchRatio = clamp({{stretch_ratio}}, 1.0, 1.5);
    const float strength = saturate({{strength}});
    const float curve = clamp({{curve}}, 1.0, 2.9);
    const int geometry = (int)clamp({{geometry}}, 0.0, 1.0);
    const bool verticalWarp = {{warp_axis}} >= 0.5;
    float centeredCoordinate = (verticalWarp ? tex.y : tex.x) * 2.0 - 1.0;
    float radius = abs(centeredCoordinate);
	float mappedRadius;
	const float effectiveRatio = lerp(1.0, stretchRatio, strength);
	// A maximum central band of 45% leaves enough outer span for a monotonic
	// transition across every accepted stretch ratio and curve setting.
	const float centerProtection = clamp({{center_protection}}, 0.0, 0.45);
	if (geometry == 0 || centerProtection <= 0.0)
	{
		// Preserve the centre after the presentation layer's required linear
		// expansion, then return smoothly to the untouched source edge. The
		// previous r * localScale formulation had a 0.356 edge slope for the
		// default 16:9-to-scope ratio and curve=2, making the sides appear
		// crushed. This normalized power curve gives 0.678 instead: plainly
		// nonlinear while retaining believable edge geometry.
		mappedRadius = effectiveRatio * radius -
			(effectiveRatio - 1.0) * pow(radius, curve);
	}
	else if (radius <= centerProtection)
	{
		// Counter the renderer's final linear expansion throughout the protected
		// band so faces and other central geometry retain their original width.
		mappedRadius = radius * effectiveRatio;
	}
	else
	{
		// Join the protected band to the untouched source edge with a quintic
		// Hermite segment. Matching zero second derivative at both ends avoids a
		// visible change in curvature during horizontal camera movement.
		float span = 1.0 - centerProtection;
		float t = saturate((radius - centerProtection) / span);
		float t2 = t * t;
		float t3 = t2 * t;
		float t4 = t3 * t;
		float t5 = t4 * t;
		float h00 = 1.0 - 10.0 * t3 + 15.0 * t4 - 6.0 * t5;
		float h10 = t - 6.0 * t3 + 8.0 * t4 - 3.0 * t5;
		float h01 = 10.0 * t3 - 15.0 * t4 + 6.0 * t5;
		float h11 = -4.0 * t3 + 7.0 * t4 - 3.0 * t5;

		float startPosition = centerProtection * effectiveRatio;
		float startSlope = effectiveRatio;
		// Curve remains useful in protected mode: larger values place more
		// stretch near the sides. The lower bound preserves monotonic sampling.
		float edgeSlope = max(0.20,
			1.0 - 0.5 * (effectiveRatio - 1.0) * curve);
		mappedRadius = h00 * startPosition + h10 * span * startSlope +
			h01 + h11 * span * edgeSlope;
	}

	centeredCoordinate =
		(centeredCoordinate < 0.0 ? -mappedRadius : mappedRadius);
	float warpedCoordinate = centeredCoordinate * 0.5 + 0.5;
    float2 sampleTex = tex;
    if (verticalWarp)
        sampleTex.y = warpedCoordinate;
    else
        sampleTex.x = warpedCoordinate;
    return tex2D(s0, saturate(sampleTex));
}
