#pragma once
#include <functional>

/**
 * @brief Runs fn(first, last) over [0, count) split between the machine's cores and waits for all.
 *
 * The threads are kept between calls (a terrain simulation makes thousands of short passes; starting
 * threads for each cost more than the passes). One caller at a time gets them: another one asking
 * meanwhile (the endless world builds several chunks at once) runs its range on its own thread.
 * fn must not write anything another range reads. Ranges do not depend on the machine's core count
 * being the same: results must not either.
 */
void ParallelRows(int count, const std::function<void(int, int)>& fn, int minPerThread = 16);
