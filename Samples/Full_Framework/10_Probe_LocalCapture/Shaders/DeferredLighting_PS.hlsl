// --------------------------------------------------------------------------------
//                                      STRUCTS
// --------------------------------------------------------------------------------
#define ACTIVATE_IBL

#include "Framework/Shaders/BRDF.hlsli"              // PI, D_GGX, F_Schlick, G_SmithGGX_Direct, CookTorranceSpecular
#include "Framework/Shaders/LightingViewModes.hlsli"  // LVM_*
#include "SunShadow.hlsli"                            // ShadowParams, SunShadowFactor

struct PointLight
{
    float4 PositionWS;
    float4 Color;
    float Intensity;
    float Attenuation;
    float2 Padding;
};

struct SpotLight
{
    float4 PositionWS;
    float4 DirectionWS;
    float4 Color;
    float Intensity;
    float SpotAngle;
    float Attenuation;
    float Padding;
};

// Mirrors DirectionalLight in Framework/Gameplay/Light.h.
struct DirectionalLight
{
    float3 DirectionWS;   // unit vector from the surface TOWARD the sun
    float  Intensity;
    float3 Color;
    float  _Padding;
};

struct DeferredLightingCommon
{
    matrix InverseViewProjectionMatrix;
    //----- (16*4 byte boundary) -----
    float3 CameraPositionWS;
    uint LightingViewMode;
    //-----  (16 byte boundary)  -----
    DirectionalLight Sun;             // the sun: see DirectionalLight in Light.h for the convention
    //----- (16*2 byte boundary) -----
    uint NumPointLights;
    uint NumSpotLights;
    uint2 _Padding;                   // the struct's tail padding: keeps its size a multiple of 16 bytes
    //-----  (16 byte boundary)  -----
};

// --------------------------------------------------------------------------------
//                                    FUNCs
// --------------------------------------------------------------------------------

float DoAttenuation(float attenuation, float distance)
{
    return 1.0f / (1.0f + attenuation * distance * distance);
}

float DoSpotCone(float3 spotDir, float3 L, float spotAngle)
{
    float minCos = cos(spotAngle);
    float maxCos = (minCos + 1.0f) / 2.0f;
    float cosAngle = dot(spotDir, -L);
    return smoothstep(minCos, maxCos, cosAngle);
}

// Decodes oct-encoded normal from [0,1] back to [-1,1]
float3 OctahedralDecode(float2 f)
{
    f = f * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    float t = saturate(-n.z);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}

// --------------------------------------------------------------------------------
//                                    RESOURCEs
// --------------------------------------------------------------------------------

ConstantBuffer<DeferredLightingCommon> LightPropertiesCB : register(b0);
ConstantBuffer<ShadowParams>           ShadowCB          : register(b1);

StructuredBuffer<PointLight> PointLights                 : register(t0);
StructuredBuffer<SpotLight> SpotLights                   : register(t1);

// G-Buffer textures
Texture2D GBufferAlbedo                                  : register(t2);  // RGB=albedo, A=AO
Texture2D GBufferNormal                                  : register(t3);  // RG=oct-encoded WS normal (world-space normal in [0,1]), BA unused
Texture2D GBufferPBR                                     : register(t4);  // R=roughness, G=metalness, B=emissive mask
Texture2D<float> Depth                                   : register(t5);  // Hardware NDC depth [0,1]

TextureCube<float4> AmbientIrradianceCube                : register(t6);
TextureCube<float4> SpecularPrefilterCube                : register(t7);
Texture2D<float2> BrdfLut                                : register(t8);

Texture2D<float> ScreenSpaceAO                           : register(t9);  // Blurred SSAO, 1 = unoccluded
Texture2D<float> ShadowMap                               : register(t10); // Sun shadow map, standard depth

// Samplers
SamplerState PointClampSampler                           : register(s0);
SamplerState linearClampSampler                          : register(s1);  // for LUT
SamplerComparisonState ShadowCmpSampler                  : register(s2);  // LESS_EQUAL, bilinear, white border (outside the map = lit)

// --------------------------------------------------------------------------------
//                                    MAIN
// --------------------------------------------------------------------------------

float4 main(float2 texCoord : TEXCOORD /*UV space*/) : SV_Target
{    
    float hwDepth = Depth.Sample(PointClampSampler, texCoord);

    // Early out for skybox pixels (depth buffer cleared to 1.0)
    if (hwDepth >= 1.0) discard;
   
    float2 ndc = texCoord * float2(2.0, -2.0) + float2(-1.0, 1.0);
    float4 clipPos = float4(ndc, hwDepth, 1.0);
    float4 viewPos = mul(LightPropertiesCB.InverseViewProjectionMatrix, clipPos);
    float3 positionWS = viewPos.xyz / viewPos.w;
    
    float4 albedoAO     = GBufferAlbedo.Sample(PointClampSampler, texCoord);
    float4 normalPacked = GBufferNormal.Sample(PointClampSampler, texCoord);
    float4 pbrData      = GBufferPBR.Sample(PointClampSampler, texCoord);
    
    // Unpack normal from [0,1] to [-1,1]
    float3 normalWS = OctahedralDecode(normalPacked.rg);
    float3 albedo   = albedoAO.rgb;

    // Occludes ambient / indirect diffuse only - direct lights and specular IBL are left untouched.
    float ssao = ScreenSpaceAO.Sample(PointClampSampler, texCoord);
    
    uint lightingViewMode = LightPropertiesCB.LightingViewMode;
    // --
    if (lightingViewMode == LVM_ALBEDO) return float4(albedo, 1.0);                       // Albedo
    if (lightingViewMode == LVM_NORMALS) return float4(normalWS * 0.5 + 0.5, 1.0);        // Normals
    if (lightingViewMode == LVM_PBR) return float4(pbrData.r, pbrData.g, pbrData.b, 1.0); // PBR
    if (lightingViewMode == LVM_DEPTH)                                                    // Depth
    {
        // Raw NDC depth hwDepth in [0, 1] can be hard to read. A simple linear depth is better for visualization:
        float linearDepth = length(LightPropertiesCB.CameraPositionWS - positionWS); // view-space depth
        float normalized = 1.0 - saturate(linearDepth / 100.0); // map [0,100] to [0,1] -> [1,0] (near->bright)
        return float4(normalized.xxx, 1.0);
    }
    
    // View direction in world-space
    // Lighting loops now use PositionWS and DirectionWS from the light structs
    // (both are already stored on the PointLight/SpotLight structs as PositionWS/DirectionWS)
    float3 V = normalize(LightPropertiesCB.CameraPositionWS - positionWS.xyz);
    
    // Accumulate lighting
    float3 diffuseAccum = float3(0, 0, 0);
    float3 specularAccum = float3(0, 0, 0);
    
    float roughness = pbrData.r;
    float metalness = pbrData.g;
    
    // ======================================================================================================================
    //                               F0 - Fresnel reflectance at normal incidence
    // ======================================================================================================================
    // F0 is the Fresnel reflectance at 0° viewing angle (normal incidence - looking straight at the surface). 
    // It represents how much light is reflected when you're looking directly perpendicular to a surface.
    // --
    // For Dielectrics (non Metals), F0 Should Be Scalar F0 ~ 0.04 regardless of color. In reality most dielectrics: F0 in [0.02, 0.08], Water: F0 ~ 0.02. 
    // This means that for non-metals, about 4% of the light is reflected at normal incidence, and the rest is transmitted/refracted into the material.
    // The color of the material does not affect F0 for dielectrics, which is why it's typically set to a constant value.
    //   1. Light hits the surface
    //   2. ~4% (F0) bounces off immediately as specular reflection
    //   3. ~96% enters the material, gets absorbed/scattered by the material's pigments, and some re-emerges
    //   4. That re-emerged light represents the albedo color    
    //
    // The (1.0 - F) term then correctly accounts for the fact that whatever light isn't reflected specularly (F) becomes available for 
    //   diffuse contribution. The albedo then modulates that light.
    // So albedo is the color of light that survives the journey through the material and scatters back out, not surface reflection of light directly.
    
    // ======================================================================================================================
    //                          Why F0 is scalar/achromatic for dielectrics?
    // ======================================================================================================================
    //                As F0 is a specular term, and specular reflection is just an intensity highlight, 
    //                it should always be scalar. But then for Metals, F0 has a color... How come?
    // =======================================================================================================================
    
    // For Metals, F0 Should Be Higher (than for dielectrics) and Colored, often F0 > 0.3 and can be as high as 0.9 for 
    //   very reflective metals like silver or gold. 

    // Specular reflection itself is always just intensity - yes! The confusion comes from what causes that intensity to vary across wavelengths (colors).
    // Dielectrics (non-metals):
    //  * The specular reflection at the surface interface is achromatic (colorless)
    //  * When light bounces off glass, plastic, or ceramic, the reflection follows Fresnel equations that depend on 
    //    refractive index (IOR), not on pigment color
    //  * Most dielectrics have similar IOR across all wavelengths (~1.5 for glass, ~1.33 for water)
    //  * Result: F0 ~ 0.04 for all colors equally -> scalar value
    // Metals:
    //  * Metals have a frequency-dependent (wavelength-dependent) refractive index!!!!
    //  * Different wavelengths (R, G, B) have different absorption and reflection behaviors
    //  * Gold reflects red/yellow wavelengths more strongly than blue -> colored F0 like (1.0, 0.766, 0.336)
    //  * Copper reflects red wavelengths more than green/blue
    //  * This is physical - it's baked into the material's electromagnetic properties, not added pigment
    
    // Metallic mostly derived from the albedo as most of the light is reflected and we take/reflect the color from the surface (albedo).
    // Metallic F0 values are typically 0.3+:
    //   Gold: F0 ~ (1.0, 0.766, 0.336)
    //   Copper: F0 ~ (0.955, 0.637, 0.538)
    //   Iron: F0 ~ (0.562, 0.565, 0.578)
    
    // =======================================================================================================================
    //                                  More scientific and precise explanation
    // =======================================================================================================================
    
    // Physically F0 is a scalar for simple dielectrics and a colored (wavelength-dependent) value for metals. 
    // The shader encodes that difference by treating F0 as a float3 and blending between a constant dielectric F0 
    // and a colored F0 derived from the albedo using the metalness factor.

    // Why (intuition):
    // 1. Dielectrics (plastics, glass, most non-metals)
    //   * Light at the surface mostly either reflects a little (specular) or transmits into the material and 
    //     is scattered/absorbed then re-emitted (diffuse).
    //   * Fresnel at normal incidence is determined by the (real) index of refraction (IOR):
    //       F0 = ((n1 - n2) / (n1 + n2))^2 - that is a scalar and almost achromatic for most dielectrics -> typical ~0.02-0.08 (~4%).
    // Intuition: the visible color of a dielectric comes from the light that goes in and interacts with pigments / internal scattering (diffuse),
    //            so the specular reflection is small and essentially neutral (monochrome).
    
    // 2. Metals (conductors)
    //    Metals do not let light travel into a colored diffuse layer; instead light interacts with free electrons and is reflected with 
    //      wavelength dependent strength.
    //    The normal-incidence reflectance for conductors uses the complex refractive index n + i*k. For a single wavelength the formula becomes:
    //      R = ((n-1)^2 + k^2) / ((n+1)^2 + k^2) - different n,k per wavelength -> colored F0.
    // Intuition: metals are like colored mirrors - the specular reflection itself is tinted, and there is effectively no diffuse contribution.

    // How that maps to the shader
    //   * Shader uses float3 F0 = lerp(float3(0.04), albedo, metalness);
    //     * metalness = 0 -> F0 = neutral dielectric (monochrome).
    //     * metalness = 1 -> F0 = albedo (shader treats albedo as the metal's specular F0).
    //   * Diffuse is modulated/killed by (1 - metalness) and also by (1 - F) so:
    //     * Dielectric: small neutral/achromatic specular + diffuse colored albedo.
    //     * Metal: diffuse removed, color comes from specular (F) which is tinted by F0. And is often tinted by albedo proportionally to metalness.    
    
    // Practical artist / engine notes
    //  * In the metallic workflow the baseColor/albedo texture must be authored differently:
    //    * For dielectrics - it's the diffuse albedo (pigment).
    //    * For metals      - it should encode the surface reflectance (F0) — artists usually paint the baseColor so that metal pixels are the metal F0.
    //  * Ensure textures are in linear space for lighting calculations. Cuz artists often author albedo in sRGB space,
    //      so you may need to convert it to linear space before using it in lighting calculations in the shader.  
    //  * If you need higher physical accuracy, store measured n,k (or precomputed RGB F0) separately instead of overloading albedo.
    
    // Why does Diffuse reflection have color, but Specular reflection doesn't (achromatic, for non-metals)?
    //  * Specular - is light reflected at (or very near) the surface (didn't get too deep to sample pigments) -
    //    it hasn't sampled the material's pigments/absorption, so its color comes from the surface optical constants.
	//  * Diffuse - is light that enters deep in the material, scatters many times, is selectively absorbed by pigments, then re-emerges -
    //    that multiple scattering + wavelength-dependent absorption is what gives the diffuse color.
    
    // =======================================================================================================================
    //                              How to encode this difference in the shader?
    // =======================================================================================================================
    
    // Key Hint:
    //   Dielectrics:  specular intensity = 0.04 (same for R, G, B) + diffuse color = albedo (R, G, B vary)
    //   Metals:       specular intensity = varies per wavelength = colored F0 (take from albedo but tinted by metalness) 
    //                                                             + diffuse color (= almost zero [metals barely have diffuse])
    
    // In my shader below: F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metalness);
    // This is blending between "colorless specular" (for dielectric) and "colored specular" (for metal) — capturing this fundamental physical difference.

    // So we blend between the two based on the metalness value. This allows us to use a single float3 F0 value for both types of materials 
    // in our shader. So when it's less metallic (more diffuse), we use the constant dielectric F0 of 0.04, and as it becomes more metallic, we blend towards the colored F0 derived from the albedo.
    
    // =======================================================================================================================
    
    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metalness);
    
    // Sun: the same Cook-Torrance as the other lights, scaled by the shadow factor. Only the sun is shadowed;
    // SSAO doesn't touch it (it only occludes ambient light).
    float3 sunL      = LightPropertiesCB.Sun.DirectionWS;
    float  sunShadow = SunShadowFactor(ShadowMap, ShadowCmpSampler, ShadowCB, positionWS.xyz, normalWS);
    if (lightingViewMode == LVM_SHADOW_FACTOR) return float4(sunShadow.xxx, 1.0);   // Debug: brightest = lit
    {
        float3 H      = normalize(V + sunL);
        float  NdotL  = saturate(dot(normalWS, sunL));

        float3 F;
        float3 spec  = CookTorranceSpecular(normalWS, H, V, sunL, F0, roughness, F);
        float3 kD    = (1.0 - F) * (1.0 - metalness);
        float3 diff  = kD * albedo / PI;

        float3 sunRadiance = (NdotL * sunShadow) * LightPropertiesCB.Sun.Color * LightPropertiesCB.Sun.Intensity;

        diffuseAccum  += diff * sunRadiance;
        specularAccum += spec * sunRadiance;
    }

    // Point lights
    for (uint i = 0; i < LightPropertiesCB.NumPointLights; ++i)
    {
        PointLight light = PointLights[i];
        
        float3 L = light.PositionWS.xyz - positionWS.xyz;
        float distance = length(L);
        L = L / distance;
        
        float3 H      = normalize(V + L);
        float  NdotL  = saturate(dot(normalWS, L));
        float  atten  = DoAttenuation(light.Attenuation, distance);

        float3 F;
        float3 spec  = CookTorranceSpecular(normalWS, H, V, L, F0, roughness, F);
        float3 kD    = (1.0 - F) * (1.0 - metalness);   // metals have no diffuse
        float3 diff  = kD * albedo / PI;

        diffuseAccum  += diff  * NdotL * atten * light.Color.rgb * light.Intensity;
        specularAccum += spec  * NdotL * atten * light.Color.rgb * light.Intensity;
    }
    
    // Spot lights
    for (uint j = 0; j < LightPropertiesCB.NumSpotLights; ++j)
    {
        SpotLight light = SpotLights[j];
        
        float3 L = light.PositionWS.xyz - positionWS.xyz;
        float distance = length(L);
        L = L / distance;
        
        float spotIntensity = DoSpotCone(light.DirectionWS.xyz, L, light.SpotAngle);
        float atten         = DoAttenuation(light.Attenuation, distance);
        
        float3 H = normalize(V + L);
        float NdotL = saturate(dot(normalWS, L));

        float3 F;
        float3 spec = CookTorranceSpecular(normalWS, H, V, L, F0, roughness, F);
        
        float3 kD = (1.0 - F) * (1.0 - metalness); // metals have no diffuse
        float3 diff = kD * albedo / PI;

        diffuseAccum += diff * NdotL * atten * spotIntensity * light.Color.rgb * light.Intensity;
        specularAccum += spec * NdotL * atten * spotIntensity * light.Color.rgb * light.Intensity;
    }

#if !defined(ACTIVATE_IBL)
    float3 ambient = float3(0.1, 0.1, 0.1) * ssao; // Ambient light intensity (constant)
#else
    // --- IBL (indirect environment lighting) ---
    float NdotV = saturate(dot(normalWS, V));
    
    // Same energy split as direct lights, but using view-dependent Fresnel
    float3 F_ibl = F_Schlick(NdotV, F0);
    float3 kS_ibl = F_ibl;
    float3 kD_ibl = (1.0 - kS_ibl) * (1.0 - metalness);
    
    // DIFFUSE IBL: pre-convolved irradiance along normal
    // Do NOT divide by PI here, unlike the direct and local lights above (kD * albedo / PI).
    // The irradiance cubemap stores the hemisphere integral already divided by PI, 
    // so the "/ PI" of the diffuse BRDF is already in it (see IBL_IrradianceConv_CS.hlsl).
    float3 irradiance = AmbientIrradianceCube.Sample(linearClampSampler, normalWS).rgb;
    float3 indirectDiffuseIBL = kD_ibl * albedo * irradiance * ssao;
    
    // SPECULAR IBL: split-sum approximation
    // R = reflection direction; sample blurred env map by roughness
    float3 R = reflect(-V, normalWS);
    
    uint faceSize, mipCount;
    SpecularPrefilterCube.GetDimensions(faceSize, mipCount);
    float maxLod = float(mipCount) - 1.0;
    float lod = roughness * maxLod;
    
    // 128×128 cubemap => 8 mips (0..7) => maxLod=7 => lod (Mip index) = roughness * 7
    float3 prefilteredColor = SpecularPrefilterCube.SampleLevel(linearClampSampler, R, lod).rgb;
    
    // BRDF LUT stores (A, B) for: specularIBL
    // Correct physically based formula for specularIBL = prefilteredColor * (F0 * A + B);
    // But here we use non physically based approximation: specularIBL = prefilteredColor * (F_ibl * A + B);
    // The difference is an extra (1-F0)*(1-NdotV)^5 term in F_ibl instead of just F0. This double-counts the grazing-angle Fresnel.
    // It makes IBL specular look brighter and more dramatic at grazing angles. For more details see IBL_BRDF_LUT_CS.hlsl - section 7, NOTE_3.
    float2 envBRDF = BrdfLut.Sample(linearClampSampler, float2(NdotV, roughness)).rg;
    float3 indirectSpecularIBL = prefilteredColor * (F_ibl * envBRDF.x + envBRDF.y);
#endif
    
    
    if (lightingViewMode == LVM_DIRECT_DIFFUSE) return float4(diffuseAccum, 1.0);                                     // Lighting: diffuse  term only
    if (lightingViewMode == LVM_DIRECT_SPECULAR) return float4(specularAccum, 1.0);                                   // Lighting: specular term only
 #if !defined(ACTIVATE_IBL)
    if (lightingViewMode == LVM_INDIRECT_DIFF_SPEC_IBL) return float4(ambient, 1.0);                                  // Lighting: ambient  term only
#else
    if (lightingViewMode == LVM_INDIRECT_DIFF_SPEC_IBL) return float4(indirectDiffuseIBL + indirectSpecularIBL, 1.0); // Lighting: Indirect Diffuse + Indirect Specular from image-based lighting
    if (lightingViewMode == LVM_INDIRECT_DIFFUSE_IBL) return float4(indirectDiffuseIBL, 1.0);                         // Lighting: Indirect Diffuse lighting from image-based lighting
    if (lightingViewMode == LVM_INDIRECT_SPECULAR_IBL) return float4(indirectSpecularIBL, 1.0);                       // Lighting: Indirect Specular lighting from image-based lighting
#endif
    
    // Final color: ambient + diffuse + specular
 #if !defined(ACTIVATE_IBL)
    float3 finalColor = ambient * albedo + diffuseAccum + specularAccum;
#else
    float3 finalColor = diffuseAccum + specularAccum + indirectDiffuseIBL + indirectSpecularIBL;
#endif
    
    float emissiveMask = pbrData.b;
    finalColor += albedo * emissiveMask * 2.0; // simple emissive boost
    
    return float4(finalColor, 1.0);
}