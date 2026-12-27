// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.

#pragma once

#include "doc/image_ref.h"

namespace doc
{
class Image;

namespace algorithm
{

// Applies horizontal (skewXDeg) and vertical (skewYDeg) shear in degrees,
// returning a newly allocated Image sized to fit the sheared pixels without clipping.
ImageRef skew_image(const Image* src, double skewXDeg, double skewYDeg);

} // namespace algorithm
} // namespace doc
