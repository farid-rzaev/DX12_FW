#pragma once

/*
 *  Copyright(c) 2018 Jeremiah van Oosten
 *
 *  Permission is hereby granted, free of charge, to any person obtaining a copy
 *  of this software and associated documentation files(the "Software"), to deal
 *  in the Software without restriction, including without limitation the rights
 *  to use, copy, modify, merge, publish, distribute, sublicense, and / or sell
 *  copies of the Software, and to permit persons to whom the Software is
 *  furnished to do so, subject to the following conditions :
 *
 *  The above copyright notice and this permission notice shall be included in
 *  all copies or substantial portions of the Software.
 *
 *  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 *  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 *  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE
 *  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 *  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 *  FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 *  IN THE SOFTWARE.
 */

/**
 *  @file Light.h
 *  @date October 24, 2018
 *  @author Jeremiah van Oosten
 *
 *  @brief Light structures that match HLSL constant buffer padding rules.
 */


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
