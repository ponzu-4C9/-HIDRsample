#pragma once
#include "shared.h"
#include "control.h"

void v2_j2_task(void);
void v2_forward(mouse_pending_t *pending, unsigned target, unsigned instance);
// True if a reply was handed to the serial port.
bool v2_replies(void);
