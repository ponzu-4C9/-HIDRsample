#pragma once
#include <stdbool.h>
#include <stdint.h>

// All entry points run on core 1. A report is staged at submission and
// counted only once the corresponding endpoint has acknowledged it.
void telemetry_input(int dx, int dy);
void telemetry_stage(unsigned port, const uint8_t physical[9], const uint8_t output[9], uint32_t id);
void telemetry_finish(unsigned port, bool acknowledged);
void telemetry_connect(void);
bool telemetry_request(const uint8_t request[16]);
const uint8_t *telemetry_reply(unsigned *size);
void telemetry_sent(void);
