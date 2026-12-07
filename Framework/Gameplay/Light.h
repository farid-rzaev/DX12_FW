#pragma once

// Light structures that match HLSL constant buffer padding rules.


#include <DirectXMath.h>

struct PointLight
{
    PointLight()
        : PositionWS( 0.0f, 0.0f, 0.0f, 1.0f )
        , Color( 1.0f, 1.0f, 1.0f, 1.0f )
        , Intensity( 1.0f )
        , Attenuation( 0.0f )
    {}

    DirectX::XMFLOAT4    PositionWS; // Light position in world space.
    //----------------------------------- (16 byte boundary)
    DirectX::XMFLOAT4    Color;
    //----------------------------------- (16 byte boundary)
    float       Intensity;
    float       Attenuation;
    float       _Padding[2];             // Pad to 16 bytes.
    //----------------------------------- (16 byte boundary)
    // Total:                              16 * 3 = 48 bytes
};

struct SpotLight
{
    SpotLight()
        : PositionWS( 0.0f, 0.0f, 0.0f, 1.0f )
        , DirectionWS( 0.0f, 0.0f, 1.0f, 0.0f )
        , Color( 1.0f, 1.0f, 1.0f, 1.0f )
        , Intensity( 1.0f )
        , SpotAngle( DirectX::XM_PIDIV2 )
        , Attenuation( 0.0f )
    {}

    DirectX::XMFLOAT4    PositionWS; // Light position in world space.
    //----------------------------------- (16 byte boundary)
    DirectX::XMFLOAT4    DirectionWS; // Light direction in world space.
    //----------------------------------- (16 byte boundary)
    DirectX::XMFLOAT4    Color;
    //----------------------------------- (16 byte boundary)
    float       Intensity;
    float       SpotAngle;
    float       Attenuation;
    float       _Padding;                // Pad to 16 bytes.
    //----------------------------------- (16 byte boundary)
    // Total:                              16 * 5 = 80 bytes
};

// Sun / directional light convention (Stage 4 on):
//   DirectionWS = unit vector from the SURFACE TOWARD the light, i.e. the "L" of N.L.
//   Color       = hue, used like PointLight::Color; Intensity scales it (no attenuation):
//                 diffuse = kD * albedo / PI * N.L * Color * Intensity.
//   There is no view-space direction: lighting is done in world space.
struct DirectionalLight
{
    DirectionalLight()
        : DirectionWS( 0.0f, 0.0f, 1.0f )
        , Intensity( 1.0f )
        , Color( 1.0f, 1.0f, 1.0f )
        , _Padding( 0.0f )
    {}

    DirectX::XMFLOAT3    DirectionWS; // Unit vector from the surface toward the light, in world space.
    float                Intensity;
    //----------------------------------- (16 byte boundary)
    DirectX::XMFLOAT3    Color;
    float                _Padding;    // Pad to 16 bytes.
    //----------------------------------- (16 byte boundary)
    // Total:                              16 * 2 = 32 bytes
};
