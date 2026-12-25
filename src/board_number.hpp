// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Lee Farrand
#pragma once

#include <string_view>

namespace hd {

enum class CoordStatus { Ok, Invalid, OutOfRange };

// Read one complete board coordinate in mm. Set nm only on success.
CoordStatus parse_coord(std::string_view text, double& nm);

}  // namespace hd
