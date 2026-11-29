// A module's built code (an ELF image), placed into a confined space.
#ifndef CORE_IMAGE_H
#define CORE_IMAGE_H

#include "memory.h"

// Places an image in a space and reports where it starts. On failure the space is
// left partly filled, for the caller to destroy.
bool image_load(uint64_t space, struct span image, uint64_t *entry);

#endif
