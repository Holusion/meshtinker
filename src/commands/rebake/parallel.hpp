#pragma once

#include <cstddef>
#include <functional>

namespace meshtinker::rebake {

// Runs `work(begin, end)` over [0, count) in contiguous ranges, one per
// thread (image::threadCount). The first exception thrown is rethrown.
void parallelFor(std::size_t count, const std::function<void(std::size_t, std::size_t)>& work);

// Runs `work(i)` for each i in [0, count), each thread taking the next i
// when it is done with one: for tasks of uneven size. The first exception
// thrown is rethrown, and no task starts after it.
void parallelEach(std::size_t count, const std::function<void(std::size_t)>& work);

} // namespace meshtinker::rebake
