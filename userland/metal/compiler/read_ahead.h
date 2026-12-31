// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which loads the back end may do once for a whole draw, ahead of it.
#pragma once
#include "compiler/nir/nir.h"

namespace compiler {

// Whether it is the slot of a resource, or part of the address of a buffer, that is read from the argument record: that is there whether or
// not the code that uses it runs.
bool fromRecord(nir_def *slot);

// Lets the back end read constant buffers ahead of a draw even if only some of its fibers would. For a shader with its loops unrolled.
void readAhead(nir_shader *);

}  // namespace compiler
