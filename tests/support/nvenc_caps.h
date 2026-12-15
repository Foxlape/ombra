// What this machine's NVIDIA GPU encodes, for gpu tests that need a codec only some NVIDIA GPUs
// have (AV1: RTX 40 and newer). A GPU without it records H.264 instead, which those tests would
// misread as a failure.
#pragma once

namespace ombra::test {

// True when an NVIDIA adapter's NVENC records AV1 with this build and driver (ProbeNvenc).
bool NvencRecordsAv1();

}  // namespace ombra::test
