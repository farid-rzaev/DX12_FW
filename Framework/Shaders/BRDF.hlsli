#ifndef BRDF_HLSLI
#define BRDF_HLSLI

// Shared BRDF building blocks (GGX / Smith / Schlick) for the lighting pass and the IBL bakes.
// Roughness is always the perceptual roughness stored in the G-buffer; alpha = roughness^2.

static const float PI = 3.14159265359;

// GGX Normal Distribution Function
float D_GGX(float NdotH, float roughness)
{
    float a = roughness * roughness;
    float a2 = a * a;
    float d = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

// (1 - cosTheta)^5: the part of Schlick's Fresnel that doesn't depend on F0.
float F_SchlickWeight(float cosTheta)
{
    return pow(saturate(1.0 - cosTheta), 5.0);
}

// Schlick approximation of Fresnel
float3 F_Schlick(float cosTheta, float3 F0)
{
    return F0 + (1.0 - F0) * F_SchlickWeight(cosTheta);
}

// Schlick-GGX geometry term for one direction; k depends on the use (see the two Smith variants).
float G_SchlickGGX(float NdotX, float k)
{
    return NdotX / (NdotX * (1.0 - k) + k);
}

// Smith geometry term for DIRECT lights: k = (roughness + 1)^2 / 8 (Disney's remap, avoids hot highlights on rough surfaces).
float G_SmithGGX_Direct(float NdotV, float NdotL, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return G_SchlickGGX(NdotV, k) * G_SchlickGGX(NdotL, k);
}

// Smith geometry term for IBL: k = roughness^2 / 2. Must be the one the BRDF LUT is baked with.
float G_SmithGGX_IBL(float NdotV, float NdotL, float roughness)
{
    float r = roughness;
    float k = (r * r) * 0.5;
    return G_SchlickGGX(NdotV, k) * G_SchlickGGX(NdotL, k);
}

// Full Cook-Torrance specular lobe for a direct light. F_out is returned so the caller can split energy: kD = (1 - F) * (1 - metalness).
float3 CookTorranceSpecular(float3 N, float3 H, float3 V, float3 L, float3 F0, float roughness, out float3 F_out)
{
    float NdotH = saturate(dot(N, H));
    float NdotV = saturate(dot(N, V)) + 1e-5;
    float NdotL = saturate(dot(N, L)) + 1e-5;
    float HdotV = saturate(dot(H, V));

    // Surface Roughness
    float D = D_GGX(NdotH, roughness);

    // Geometric Self-Shadowing (tiny shadows cast by the surface itself)
    //   Tells how much of the surface is actually visible to both the light and camera.
    // Note: we use Schlick's approximation of Smith-GGX here; the exact Smith function is much more expensive
    // and the approximation is a good balance between accuracy and performance.
    float G = G_SmithGGX_Direct(NdotV, NdotL, roughness);

    // Both D & G are used in the Cook-Torrance formula to produce realistic specular highlights that vary based on:
    //  - Surface roughness
    //  - Viewing angle
    //  - Light direction
    // This creates the difference between a shiny plastic ball and a rough rubber ball under the same lighting.

    // Summary of the Cook-Torrance BRDF:
    //   - F is the Fresnel (specular) term
    //   - D+G are the shape/visibility parts of the specular lobe,
    //   and the diffuse term is derived from (1 - F)
    float3 F = F_Schlick(HdotV, F0);

    F_out = F;
    return (D * G * F) / (4.0 * NdotV * NdotL);
}

#endif
