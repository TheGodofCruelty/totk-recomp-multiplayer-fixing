// The world reference's weather in the other games (coop_weather.c). "host" below: the reference (TASK-117).
#pragma once
#include <stddef.h>
size_t coop_weather_lines(char *out, size_t cap, int all);   // host: "K" lines of the climates that changed since they were sent (all: every one)
void coop_weather_line(const char *line);                    // guest: one K line
void coop_weather_tick(double t);                            // guest, each present: the host's forecast into this game
void coop_weather_test(int value);
// TASK-117: this game became (1) or stopped being (0) the world reference: the weather it followed is forgotten (it sends its
// own now), and what it sent is forgotten (the next lines hold every climate)
void coop_weather_role(int ref);                           // host test: this weather in every block of the climate Link is in
// TASK-133: the weather each climate shows (main+0x22fed8's target), the reference's in every game (coop_hooks.c).
#include <stdint.h>
int coop_weather_targets_due(void);                          // reference: time to compute every climate's target again
uint64_t coop_weather_climate(int i);                        // climate entry i, 0 if none
void coop_weather_targets_mine(const int8_t *t);             // reference: its targets (52), sent with the next K lines
int coop_weather_target(uint64_t climate, int own, uint64_t area);   // follower: the reference's target (own if not known)
void coop_weather_left(void);                                // guest: the session ended (targets and forecasts forgotten)
