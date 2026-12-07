#ifndef LIGHTING_VIEW_MODES_HLSLI
#define LIGHTING_VIEW_MODES_HLSLI

// Debug view modes of the deferred lighting pass: the one list shared by C++ and HLSL.
// Plain integer defines only, so the file is valid in both languages.
// Append new modes before LVM_COUNT; existing values keep their numbers (captures and notes refer to them).

#define LVM_FINAL                    0   // Normal lit output
#define LVM_ALBEDO                   1   // [RT0] raw albedo
#define LVM_NORMALS                  2   // [RT1] world-space normals as colour
#define LVM_PBR                      3   // [RT2] roughness / metalness / emissive
#define LVM_DEPTH                    4   // linear distance from the camera
#define LVM_DIRECT_DIFFUSE           5   // direct lights, diffuse only
#define LVM_DIRECT_SPECULAR          6   // direct lights, specular only
#define LVM_INDIRECT_DIFF_SPEC_IBL   7   // image-based lighting, diffuse + specular
#define LVM_INDIRECT_DIFFUSE_IBL     8   // image-based lighting, diffuse only
#define LVM_INDIRECT_SPECULAR_IBL    9   // image-based lighting, specular only
#define LVM_AO_RAW                   10  // SSAO before the blur
#define LVM_AO_BLURRED               11  // SSAO after the blur
#define LVM_SHADOW_MAP               12  // the sun's shadow map (depth, brightest = empty)
#define LVM_SHADOW_FACTOR            13  // sun shadow factor, brightest = lit (views are tonemapped)
#define LVM_COUNT                    14

#endif
