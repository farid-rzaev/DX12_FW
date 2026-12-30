#ifndef ALPHA_TEST_HLSLI
#define ALPHA_TEST_HLSLI

// Alpha-test threshold shared by the G-buffer pass and the shadow pass, so both use the same cut-off between
// leaf and hole. The G-buffer pass samples with implicit mips and the shadow pass with mip 0, so at a distance
// the two can still differ slightly.
static const float ALPHA_TEST_THRESHOLD = 0.1f;

#endif
