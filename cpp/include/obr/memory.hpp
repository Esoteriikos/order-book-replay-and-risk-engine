#pragma once

namespace obr {

// Peak resident memory of this process in MiB, or 0 if the system does not say.
// Measured from inside: a parent asking about its child can be given the
// parent's own peak from before the child replaced it.
double peak_memory_mb();

}  // namespace obr
