// Text for whoever is debugging the core, on the serial port.
#ifndef CORE_TRACE_H
#define CORE_TRACE_H

#include "record.h"

// Writes one line: the text, then the number in hexadecimal.
void trace(struct text text, uint64_t number);

#endif
