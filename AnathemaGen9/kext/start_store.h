// start_store: the start note's file (start_record.h) from the kext. All disk work is on a thread of its own; every call here
// returns at once but start_store_wait. An operation that does not come back in time counts as failed, and so does every later one.
// One thread calls these.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

bool start_store_init(void);
void start_store_load(void);
// 0: not yet. 1: n bytes of the file are in buf (0: no note yet). -1: it can't be read
int start_store_loaded(uint8_t *buf, size_t cap, size_t *n);
void start_store_write(const uint8_t *note);		// sizeof(g9start::Note) bytes; a later one replaces one still waiting
// 0: not yet. 1: the newest note is on the drive. -1: it is not and will not be
int start_store_done(void);
void start_store_wait(uint32_t ms);			// for the newest note, at most ms
