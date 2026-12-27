//-----------------------------------------------------------------------------------------------------------------------------------
// SHORT_DESCRIPTION:
//-----------------------------------------------------------------------------------------------------------------------------------
// This compute shader precomputes the BRDF integration for the split-sum approximation used in image-based lighting (IBL).
// --
// Full SPECULAR integral ~= Light × BRDF    <-  where Light = SpecularPrefilter (prefiltered cubemap environment)   and  BRDF = split-sum LUT (this shader).
// --
// Each BRDF LUT texel stores two numbers (A, B) that answer:
//    "For a GGX surface with this roughness, viewed at this grazingness (NdotV), what is the average Specular BRDF response over all 
//     incoming light directions?" It's split into a part that scales with F0 and a part that does not.
// --
// At runtime we combine that with the SpecularPrefilter (prefiltered cubemap environment) via split-sum.
//-----------------------------------------------------------------------------------------------------------------------------------

#include "IBL_Helpers.hlsli"

// -----------------------------------------------------------------------------------------------------------------------------------
// DETAILED_EXPLANATION:
// -----------------------------------------------------------------------------------------------------------------------------------
// 1. Rendering equation (from my notion):
// ---------------------------------------

// L_o(v) = L_e(v) + INT_[hemisphere] {f_r(v,l) * L_i(l) * cos(Theta) dw }    <-  where L_o(v) = OutgoingRadiance; L_e(v) = EmittedRadiance; 
//                                                                                L_i(l) = IncomingRadiance; f_r(v,l) = BRDF
//                                                                                L_i(l) * cos(Theta) dw = Irradiance contribution from incoming light direction l
// As INT_[hemisphere] {...} = L_o_diffuse(v) + L_o_spec(v):
// L_o(v) = L_e(v) + L_o_diffuse(v) + L_o_spec(v)                             
//
// Rendering equation SPECULAR only:
// L_o_spec(v) = INT_[hemisphere] {f_r_spec(v,l) * L_i(l) * cos(Theta) dw }   <-  f_r(v,l) = (Ro_d / PI) + (F(v,h) * D(h) * G(l,v)) / (4 * dot(n,l) * dot(n,v))
//                                                                                where (Ro_d / PI) is a diffuse term, and the rest is the specular term.
//                                                                                So we can drop (Ro_d/PI) to get SPECULAR f_r_spec:
//                                                                                f_r_spec(v,l) = (F(v,h) * D(h) * G(l,v)) / (4 * dot(n,l) * dot(n,v))
// L_o_spec(v) = INT f_r_spec(v,l) * L_i(l) * dot(N,L) dw

// -----------------------------------------------------------------------------------------------------------------------------------
// 2. Split-sum approximation (Karis / Epic) separates Environment from BRDF:
// --------------------------------------------------------------------------

// A) Split the integral into two factors.
//      We multiply and divide by the same number, INT f_r_spec * dot(n,l) dw, so this is a STRICT EQUALITY:
//      INT f_r_spec * L_i * dot(n,l) dw = [(INT L_i * f_r_spec * dot(n,l) dw) / (INT f_r_spec * dot(n,l) dw)] * (INT f_r_spec * dot(n,l) dw)
//
//   ------------  RECAP: THE WHOLE INTEGRAL TURNS INTO --------------
//   |
//   |      L_o_spec(v) = L_i_avg * LUT
//   |
//   |      L_i_avg = (INT L_i * f_r_spec * dot(n,l) dw) / (INT f_r_spec * dot(n,l) dw)     <- ENVIRONMENT: weighted average of L_i   ->  see B
//   |      LUT     = INT f_r_spec * dot(n,l) dw                                            <- BRDF: there is no L_i in it            ->  see C
//   -----------------------------------------------------------------

// B) ENVIRONMENT factor: L_i_avg
//
//   B1) Why can't we bake it as it is?
//      It is an average: SUM(value * weight) / SUM(weight), where value = L_i and weight = f_r_spec * dot(n,l).
//      This weight depends on view direction, light direction, F_0 and roughness, which is too much to bake into a cubemap.
//      That's why we use an approximation (see B2).
//
//   B2) Swap the weight. This is the ONLY place where the APPROXIMATION comes in:
//      We replace f_r_spec * dot(n,l) with a similar weight D * dot(n,l):
//        * D defines the shape of the specular lobe, while F and G change slowly across it, so the average stays close.
//        * We also assume V = N, so for a given N the weight depends only on roughness (one roughness per cubemap mip).
//
//      L_i_avg ~= (INT L_i * D * dot(n,l) dw) / (INT D * dot(n,l) dw)     <- prefiltered cubemap, baked in IBL_SpecularPrefilter_CS.hlsl
//
//      Sanity check: if L_i = L (constant) for all directions, L_i_avg must be exactly L. It is: L goes out of the integral and the rest cancels.
//      Without the division, a plain INT L_i dw would give 2*PI*L (2*PI is the solid angle of the hemisphere).

// C) BRDF factor: LUT
//      No approximation here: we keep the full f_r_spec (F, D and G). This is what we solve in THIS SHADER:
//
//      LUT = INT f_r_spec * dot(n,l) dw
//
//      Let's put f_r_spec in:
//      LUT = INT f_r_spec * dot(n,l) dw = INT (F(v,h) * D(h) * G(l,v)) / (4 * dot(n,l) * dot(n,v)) * dot(n,l) dw =
//                                       = INT (F(v,h) * D(h) * G(l,v)) / (4 * dot(n,v)) dw = [we can take 4*dot(n,v) out of integral]
//                                       = (1/(4 * dot(n,v))) * INT (F(v,h) * D(h) * G(l,v)) dw

// -----------------------------------------------------------------------------------------------------------------------------------
// 3. Let's factorize the Fresnel (Schlick approximation) term F(v,h) into the LUT:
// --------------------------------------------------------------------------------

// F = F_0 + (1 - F_0) * (1 - dot(v,h))^5 = F_0 * (1 - F_c) + F_c                  <- where F_c = (1 - dot(v,h))^5 

// Let's change dw to dw_l for clarity in section 4:
//   LUT = (1/(4 * dot(n,v))) * INT (F(v,h) * D(h) * G(l,v)) dw = (1/(4 * dot(n,v))) * INT ([F_0 * (1 - F_c) + F_c] * D(h) * G(l,v)) dw_l

//   For ONE pixel of the LUT:
//     * FIXED (inputs):      dot(n,v) = pixel's x and roughness = pixel's y. So n and v don't change while we integrate.
//     * CHANGES per sample:  l and h, where h = normalize(l + v) by definition. So F_c, D and G change per sample as well:
//                              F_c - through dot(v,h);   D - through dot(n,h);   G - through dot(n,l)
//     * Roughness controls the shape of D and G, but it's the same for all samples of this pixel.
//
//   So we integrate over ALL incoming light directions l (dw_l), and each pixel ends up with a result for its own [dot(n,v), roughness].
//   NOTE: a pixel only gives us dot(n,v), not the full v. That's enough: rotating v around n doesn't change the result, so we can pick any v with this dot(n,v).

// -----------------------------------------------------------------------------------------------------------------------------------
// 4. Stop integrating over L, integrate over H instead:
// -----------------------------------------------------

// STEP_1: Why switch from L to H?
//   Because we want IMPORTANCE SAMPLING. Integrating over L is also correct, but there is no easy way to importance sample L. With H there is.
//
//   n and V are fixed for the pixel. What changes is L, and together with it H:
//     * L = direction the light comes from.
//     * H = normal of the microfacets that bounce this light into V. It points exactly halfway between L and V.
//   So when we switch from L to H, we stop asking "where does the light come from?" and start asking "which microfacets are tilted to bounce it into V?"
//   That's the natural question for Cook-Torrance, because it's a microfacet model: D(h) tells us how many microfacets point in the direction H.
//
//   Why is it easy to importance sample H?
//     * D(h) tells us how many microfacets point towards H. We want to pick H proportionally to what D tells us: more samples where D is big, fewer where it's small.
//     * ImportanceSampleGGX does exactly that: it turns random numbers + roughness into H that follows D.
//       You won't see D there, because its shape is already baked into the cosTheta line.
//     * So we pick H first, and then get L by reflecting V around it: L = 2 * dot(V,H) * H - V
//     * Most samples land where D is big (in the specular lobe). 
//       In contrast, with uniform sampling and low roughness, almost all of them would land where D is close to 0.
//       D close to 0 means that almost no microfacets face that H, so the sample adds almost nothing and is wasted.
//       On a smooth surface D is a narrow spike around N: only a few uniform samples would hit it, and that makes the result noisy.
//
//   Is it still the same integral? Yes. V is fixed, so each H gives exactly one L, and we still cover ALL light directions. We only need two corrections:
//     1. Variable L -> H:          equal patches of H don't cover equal patches of L   ->  multiply by 4 * dot(v,h)           (see STEP_2)
//     2. Uniform -> GGX sampling:  directions with big D are picked more often         ->  divide by p(h) = D(h) * dot(n,h)   (see "6.Applying Monte Carlo")
//   So the value we estimate doesn't change. What changes is the NOISE: the same 1024 samples get much closer to it.

// STEP_2: Jacobian — where dot(v,h) first appears (from STEP_1)
//   When H is the half-vector between FIXED V and VARIABLE L, the solid angles are related as follows (standard microfacet result, Walter/Karis):
//     * dw_l = 4 * dot(v,h) dw_h
//
//   Intuition (for above formula):
//   A small patch of half-vector directions dw_h maps to a patch of reflected light directions dw_l. Reflection geometry stretches/compresses solid angle. 
//   The stretch depends on how aligned V is with H as (VdotH). 
//   Picture it: take a handful of H directions bunched close together and reflect V around each one. You get a handful of L directions, spread differently:
//     * V and H line up (VdotH = 1):       the L patch covers 4 times the solid angle of the H patch (the biggest stretch).
//     * V and H are 60 deg apart (0.5):    the L patch is only 2 times bigger.
//     * Towards grazing (VdotH -> 0):      the L directions bunch up; below VdotH = 0.25 the L patch is even smaller than the H patch.
//   For unit vectors, the rate at which reflected directions L spread when you tilt the half-vector H by a small solid angle dw_h is:
//            dw_l / dw_h = 4 * dot(v,h)
//   The factor 4 comes from the reflection mapping [L=2*(VdotH)*H - V] doubling the angle (L moves twice as fast as H), 
//   and dot(v,h) accounts for how oblique the geometry is. There is no cosine with N here - it is purely about the reflection 
//   map geometry, not the surface orientation.
//   Why 4 and not 2? A patch of directions has two sides, and reflection doubles both: 2 * 2 = 4. One of the sides also shrinks by dot(v,h).
//
//   Let's factorise the dw_l:
//      LUT = (1/(4 * dot(n,v))) * INT ([F_0 * (1 - F_c) + F_c] * D(h) * G(l,v)) dw_l = 
//            (1/(4 * dot(n,v))) * INT ([F_0 * (1 - F_c) + F_c] * D(h) * G(l,v)) (4 * dot(v,h)) dw_h = [two fours cancel each other]
//            (1/dot(n,v)) * INT ([F_0 * (1 - F_c) + F_c] * D(h) * G(l,v)) * dot(v,h) dw_h

// -----------------------------------------------------------------------------------------------------------------------------------
// 5. Monte Carlo integration:
// ---------------------------
//  
//  I = INT_Omega f(x) dw                  <- Where f(x) is some complicated function (in our case: D*G*F*Jacobian).
//  
//  There is no closed-form solution, so we MUST APPROXIMATE IT NUMERICALLY:
//  A) Naive approach: uniform sampling
//     Pick N random points x_i uniformly on the hemisphere, evaluate f(), 
//     take the average, scale by the hemisphere area |Omega|:
//               I ~= (|Omega|/N) * SUM_[i=1->N] f(x_i)
//     This works, but most samples are wasted — if f() is near-zero everywhere except a small lobe, you mostly sample zeros.
//  B) Better: IMPORTANCE SAMPLING
//     Instead of sampling uniformly, sample more where f() is large: pick points from a distribution with PDF = p(x), where p is large wherever f is large.
//     The PDF is OUR choice. We can use any p() we like and the true answer stays the same (p only has to integrate to 1 and be above 0 wherever f isn't 0).
//     What the choice of p() changes is the noise: the closer the shape of p is to f, the fewer samples we need. In our case p follows D (see "6.Applying Monte Carlo").
//  
//     How do we get from I to something we can compute?
//     1. Make use of EXPECTATION: rewrite the integral as an expected value over p. This is exact, nothing is approximated yet:
//               I = INT_[Omega] f(x) dw = E[f(x)/p(x)]
//     2. Apply MONTE CARLO on top of it: draw N random samples x_i according to p and replace the expected value with their plain average.
//        This is where the approximation comes in:
//               E[f(x)/p(x)] ~= (1/N) * SUM_[i=1->N] f(x_i)/p(x_i)
//     Together:
//               I ~= (1/N) * SUM_[i=1->N] f(x_i)/p(x_i)
//  
//     We divide each sample by p(x_i) to undo the bias from non-uniform sampling.
//     
//     ------------  OFFTOP: WHY DOES DIVIDING BY P WORK? -----------------------------------------------------------------
//     |By definition of Expectation, for any PDF p:
//     |             E[f(x)/p(x)] = INT_[Omega] (f(x) / p(x)) * p(x) dw = INT_[Omega] f(x) dw = I
//     --------------------------------------------------------------------------------------------------------------------
//     |E denotes the expected value (expectation) with respect to the probability distribution whose density is p(x).
//     |Expectation operator by definition is:
//     |             E[g(X)] = INT_[Omega] g(x) * p(x) dx               <- g(x) is a function of the random variable x
//     |                                                                   p(x) is the probability density function and dx
//     |Then by drawing each sample x_i & p(x_i), in discrete form, we get:
//     |             I = E[g(X)] ~= (1/N) * SUM_[i=1->N] g(x_i)         <- in our case g(x) = f(x)/p(x)
//     --------------------------------------------------------------------------------------------------------------------

// -----------------------------------------------------------------------------------------------------------------------------------
// 6. Applying Monte Carlo to my integral:
// ---------------------------------------
//
//  In our previous step we got LUT:
//      LUT = (1/dot(n,v)) * INT (F(v,h) * D(h) * G(l,v)) * dot(v,h) dw_h                          <-  where F = [F_0 * (1 - F_c) + F_c]
//         ~= (1/dot(n,v)) * (1/N) * SUM_[i=1->N] [ F(v,h) * D(h) * G(l,v) * dot(v,h) ] / [ p(h) ]           F_c = (1 - dot(v,h))^5 
//
//  So the Probability Density Function (PDF) we chose is: p(h) = D(h) * dot(n,h).
//
//  D(h) is the GGX distribution: it tells how many microfacets point towards h. GGX is just the name of its shape.
//  D(h) alone is not a probability density, because its integral over the hemisphere is not 1.
//  Multiplying by dot(n,h) makes that integral equal to 1: INT D(h) * dot(n,h) dw_h = 1. That's what turns it into a probability density.
//  
//  ------------  OFFTOP: WHY DOES DIVIDING BY p(h) WORK? ---------------------------------------------------------------
//  | Why choose p(h) = D(h)*dot(n,h)?
//  ---------------------------------------------------------------------------------------------------------------------
//  | Our integrand f contains D(h). So we picked p so that it would have D(h) in it as well.
//  | How do we know that p is large where f is large (we mentioned it in "5. Monte Carlo integration" above)? 
//  | We don't measure it, we choose p to match the shape of f:
//  |     * D(h) has a sharp peak around N (the lower the roughness, the sharper), while F, G and dot(v,h) change slowly.
//  |       So f is large mostly where D is large.
//  |     * We know the shape of D in advance, because it depends only on roughness and the angle between N and H.
//  |     * The match is close but not perfect, because F, G and dot(v,h) still vary a little.
//  | The closer p gets to f (where f is our integrand), the lower is the variance.
//  | Ideal case: p=c*f exactly (same shape, different scale). Variance would be zero - every sample gives the same value, the exact answer.
//  | We can't reach it: p must integrate to 1, so c = 1/INT(f), and INT(f) is what we're looking for (F and G make it too complex to solve analytically).
//  | D(h)*dot(n,h) alone is simple enough to integrate and sample exactly, so we use that and accept a little noise.
//  |
//  | p(h)=D(h)*dot(n,h) is the natural PDF for GGX because D is already the NDF (it is normalized over the hemisphere 
//  | with the cosine weight). ImportanceSampleGGX in our helper file samples exactly this distribution.
//  ----------------------------------------------------------------------------------------------------------------------
//
//  So applying Monte Carlo to LUT with this PDF gives:
//     LUT = (1/dot(n,v)) * (1/N) * SUM_[i=1->N] [F(v,h) * D(h) * G(l,v) * dot(v,h)] / [D(h)*dot(n,h)]
//         = (1/N) * SUM_[i=1->N] (1/dot(n,v)) * [F(v,h) * D(h) * G(l,v) * dot(v,h) / (D(h)*dot(n,h))]
//         = (1/N) * SUM_[i=1->N] [F(v,h) * G(l,v) * dot(v,h)] / [dot(n,h) * dot(n,v)]               <-  where F = [F_0 * (1 - F_c) + F_c]
//
//   ------------  OFFTOP: WHERE DID D(h) GO? (this shader vs IBL_SpecularPrefilter_CS.hlsl) --------------
//   | Neither shader evaluates D(h) explicitly, but both depend on it, because both get H from ImportanceSampleGGX:
//   |     cosTheta = sqrt((1 - Xi.y) / (1 + (a^2 - 1) * Xi.y))      <- where a = roughness^2
//   | This is the inverse CDF of p(h) = D(h)*dot(n,h). It turns a UNIFORM random number into an angle that follows the GGX lobe:
//   |     many H where D is large, few H where D is small. So D is embedded in WHERE the samples land.
//   |
//   | What differs is what each shader does with these samples:
//   |   * SpecularPrefilter KEEPS the D weighting. It doesn't divide by p(h), it only normalizes by the sum of weights:
//   |         prefilteredColor = SUM [L_i(l) * dot(n,l)] / SUM [dot(n,l)]  ~=  (INT L_i * D * dot(n,l) dw) / (INT D * dot(n,l) dw)
//   |     We want a GGX-weighted AVERAGE of L_i here: wider lobe (higher roughness) -> samples spread wider -> blurrier mip.
//   |   * This LUT DIVIDES by p(h). We want the true value of the integral here, so the uneven density of the samples must be undone.
//   |     D(h) is a factor of f_r_spec and also a factor of p(h), so it cancels: that's why there is no D in the code below.
//   |     The result still depends on D, because the samples were placed according to it.
//   |
//   | NOTE: the LUT does NOT compensate for the D used in the prefilter. The two integrals are independent and only share the sampler.
//   |       Here p(h) undoes the LUT's OWN sampling density.
//   --------------------------------------------------------------------------------------------------------

// -----------------------------------------------------------------------------------------------------------------------------------
// 7. Let's break it down for our shader:
// ---------------------------------------
// NOTE_1: What is G_vis?
//   In our shader G_vis = G(l,v) * dot(v,h) / (dot(n,h) * dot(n,v))
//   Let's also factorise F:
//      LUT = (1/N) * SUM_[i=1->N] F * G_vis = (1/N) * SUM_[i=1->N] [F_0 * (1 - F_c) + F_c] * G_vis
//          = (1/N) * SUM_[i=1->N] [F_0 * (1 - F_c)] * G_vis + [F_c] * G_vis
//          = (1/N) * SUM_[i=1->N] [F_0] * [(1 - F_c) * G_vis] + [F_c * G_vis]
//
//   And in our shader:
//      A = (1 - F_c) * G_vis     <- "how much does Specular Scale with our material's F0?" - BAKED material-agnostic
//      B = F_c * G_vis           <- "how much is the Grazing-Angle Fresnel baseline regardless of F0?" — BAKED material-agnostic
//      F0                        <- supplied at RUNTIME per pixel

// NOTE_2: Why A doesn't contain F_0?
//   Notice that we have F_0 in the formula, but we didn't include it in A.
//   We didn't cuz: F_0 is actually CALCULATED AT RUNTIME and A is just a prebaked coefficient that it's multiplied by.
//   So we can rewrite the formula:
//       LUT = (1/N) * F_0 * SUM_[i=1->N] {(1 - F_c) * G_vis} + (1/N) * SUM_[i=1->N] {F_c * G_vis}
//   
//   F0 was pulled outside the integral because it is a constant per-pixel material property - it does not depend on H or L.
//   
//   As a result, the mathematically correct runtime formula is:
//       specularIBL = prefilteredColor * (F_0 * A + B)

// NOTE_3: Using non mathematically correct specularIBL?
//   Even though the mathematically correct formula for specularIBL is the one we mentioned above in NOTE_2.
//   Our DeferredLighting shader uses another one (physically incorrect one):
//       F_ibl = F_Schlick(NdotV, F0) = F0 + (1-F0)*(1-NdotV)^5
//       specularIBL  = prefilteredColor * (F_ibl * A + B);
//   The difference is an extra (1-F0)*(1-NdotV)^5 term. This double-counts the grazing-angle Fresnel - 
//   the grazing behaviour is already baked into B via the integration of F_c over all H directions.
//   Adding a second Fresnel boost at the macro NdotV angle is not derived from the math.
//   -- 
//   Why is it done this way anyway?
//     It is a widespread approximation that came from learnopengl.com tutorials and other resources. 
//     Reasons it persists:
//      - It makes IBL specular look brighter and more dramatic at grazing angles, which many people prefer visually
//      - The error is subtle for mid-roughness materials at non-grazing angles
//      - It is a common copy-paste that spread through many codebases
//   If one wants to stay consistent with the derivation, could just use: F0 instead of F_ibl.

// -----------------------------------------------------------------------------------------------------------------------------------
// Geometry term: G_SmithGGX_IBL (k = roughness^2 / 2) from BRDF.hlsli.

RWTexture2D<float2> OutBRDFLUT : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 DTid : SV_DispatchThreadID)
{
    uint2 dim;
    OutBRDFLUT.GetDimensions(dim.x, dim.y);
    
    if (DTid.x >= dim.x || DTid.y >= dim.y)
    {
        return;
    }

    // For each pixel in the BRDF LUT, we compute the integrated BRDF for a given: 1) NdotV and 2) roughness. 
    // The LUT will store two values (A and B) that can be used in the split-sum approximation of the specular IBL equation.
    // What the split-sum approximation is, in short:
    // - A corresponds to the "scale" factor for the specular reflection based on the Fresnel term and geometry;
    // - B corresponds to the "bias" factor that accounts for the Fresnel reflectance at grazing angles.
    // The split-sum approximation allows us to separate the BRDF integration into a precomputed LUT (this shader) and a runtime 
    //    evaluation that uses the LUT, which is much faster than doing the full integral at runtime.
    // The integration is done using Monte Carlo sampling, where we sample the hemisphere around the normal direction according to the 
    //    GGX distribution (importance sampling) and accumulate the contributions to A and B based on the geometry and Fresnel terms.
    float2 uv = (float2(DTid.xy) + 0.5) / float2(dim);
    float NdotV = uv.x;
    float roughness = uv.y;

    // We are integrating over the hemisphere of possible light directions (L) and half-vectors (H) for a given view direction (V) and roughness.
    // N and V are fixed for each pixel in the LUT, and we integrate over all possible L directions for that NdotV and roughness.
    // The normal N is fixed as (0,0,1) because we are precomputing the BRDF for a surface facing upwards. The view direction V is then defined such that its dot product with N gives us the NdotV value we are testing.
    // So for each pixel in the LUT, we are essentially asking: "If the surface normal is (0,0,1) and the view direction has a certain angle (NdotV) with respect to the normal, and the surface has a certain roughness, what is the integrated BRDF response over all possible light directions?"
    
    // We only know NdotV (the cosine of the angle between N and V), so we have to build a vector V that gives this NdotV:
    //   * V.z = NdotV, because N = (0,0,1), so dot(N,V) = V.z.
    //   * V.y = 0. Only the tilt of V away from N matters, not the side it leans to (the surface looks the same from every side around N).
    //     So we choose the simplest side: V leans along X.
    //   * V.x comes from Pythagoras. V, its height (V.z) and its sideways part (V.x) form a right triangle, where V is the long side with length 1:
    //         V.x^2 + V.z^2 = 1   =>   V.x^2 = 1 - NdotV^2   =>   V.x = sqrt(1 - NdotV^2)
    float3 V = float3(sqrt(1.0 - NdotV * NdotV), 0.0, NdotV);
    float3 N = float3(0.0, 0.0, 1.0);

    float A = 0.0;
    float B = 0.0;

    const uint SAMPLE_COUNT = 1024u;
    for (uint i = 0; i < SAMPLE_COUNT; ++i)
    {
        // Same Hammersley + ImportanceSampleGGX as in IBL_SpecularPrefilter_CS.hlsl, but now we use them to compute the BRDF integration for the split-sum approximation, instead of prefiltering a cubemap.
        float2 Xi = Hammersley(i, SAMPLE_COUNT);
        float3 H = ImportanceSampleGGX(Xi, N, roughness);  // gives H that follows D(h)
        
        // Reflected from V light direction L
        float3 L = normalize(2.0 * dot(V, H) * H - V);

        float NdotL = saturate(L.z);
        float NdotH = saturate(H.z);
        float VdotH = saturate(dot(V, H));

        if (NdotL > 0.0)
        {
            float G = G_SmithGGX_IBL(NdotV, NdotL, roughness);
            float G_Vis = (G * VdotH) / max(NdotH * NdotV, 1e-5);
            float Fc = F_SchlickWeight(VdotH);

            A += (1.0 - Fc) * G_Vis;
            B += Fc * G_Vis;
        }
    }

    float2 brdf = float2(A, B) / SAMPLE_COUNT;
    OutBRDFLUT[DTid.xy] = brdf;
}